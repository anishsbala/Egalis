#include "egalis/raft/wal.hpp"
#ifdef EGALIS_ER10
#include "observe.hpp"
extern "C" void er10_wal() {}
#endif

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace egalis::raft {
namespace {
constexpr char live[] = "state.wal";
constexpr char stage[] = "next.wal";
constexpr int directory_flags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;

void check(int status, const char* op) {
  if (status < 0) throw std::system_error(errno, std::generic_category(), op);
}

struct File {
  int fd;
  explicit File(int raw) : fd(raw) { check(fd, "open"); }
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  ~File() { if (fd >= 0) ::close(fd); }
  void finish() { check(::close(std::exchange(fd, -1)), "close"); }
  void sync() const { check(::fsync(fd), "fsync"); }
};

void write_all(int fd, std::string_view bytes) {
  while (!bytes.empty()) {
    auto n = ::write(fd, bytes.data(), bytes.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) throw std::system_error(errno, std::generic_category(), "write");
    if (!n) throw std::runtime_error("zero WAL write");
    bytes.remove_prefix(n);
  }
}

Persistent read_image(int dir, const codec::Identity& id) {
  File f(::openat(dir, live, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  struct stat info{};
  check(::fstat(f.fd, &info), "stat");
  if (!S_ISREG(info.st_mode) || info.st_size <= 0 ||
      static_cast<std::uint64_t>(info.st_size) > codec::max_bytes)
    throw std::runtime_error("invalid WAL file");
  std::string bytes(info.st_size, '\0');
  std::size_t pos = 0;
  while (pos < bytes.size()) {
    auto n = ::read(f.fd, bytes.data() + pos, bytes.size() - pos);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) throw std::system_error(errno, std::generic_category(), "read");
    if (!n) throw std::runtime_error("truncated WAL");
    pos += n;
  }
  f.finish();
  return codec::decode(id, bytes);
}
}  // namespace

struct Wal::Owner {
  codec::Identity id;
  Hook hook;
  std::optional<File> dir;
  std::optional<Core> machine;

  Owner(const std::filesystem::path& path, codec::Identity identity, Open mode,
        Core::Jitter jitter, Hook observer)
      : id(std::move(identity)), hook(std::move(observer)) {
    std::sort(id.voters.begin(), id.voters.end());
    const auto name = path.filename();
    if (name.empty() || name == "." || name == ".." ||
        path.native().find('\0') != std::string::npos)
      throw std::invalid_argument("invalid WAL directory");
    File parent(::open(path.has_parent_path() ? path.parent_path().c_str() : ".", directory_flags));
    if (mode == Open::create)
      check(::mkdirat(parent.fd, name.c_str(), 0700), "create WAL directory");
    dir.emplace(::openat(parent.fd, name.c_str(), directory_flags));
    check(::flock(dir->fd, LOCK_EX | LOCK_NB), "lock WAL directory");
    auto persist = [this](Group group, Node self, const Persistent& image) {
      if (group != id.group || self != id.self) return false;
      publish(image);
      return true;
    };
    auto image = mode == Open::create ? Persistent{} : read_image(dir->fd, id);
    machine.emplace(id.group, id.self, id.voters, std::move(jitter), persist, std::move(image));
    if (mode == Open::create) publish(machine->state());
    else dir->sync();  // Resolve a process crash between rename and directory fsync.
    parent.sync();
    parent.finish();
  }

  void cut(Cut point) const {
    if (hook) hook(point);
  }

  void publish(const Persistent& image) const {
    const auto bytes = codec::encode(id, image);
    const auto fd = dir->fd;
    cut(Cut::before);
    // Remove only private, unpublished staging debris. Never open it for reuse.
    if (::unlinkat(fd, stage, 0) < 0 && errno != ENOENT)
      throw std::system_error(errno, std::generic_category(), "unlink stage");
    File f(::openat(fd, stage, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
    std::string_view data(bytes);
    write_all(f.fd, data.substr(0, data.size() / 2));
    cut(Cut::partial);
    write_all(f.fd, data.substr(data.size() / 2));
    cut(Cut::written);
    f.sync();
    f.finish();
    cut(Cut::flushed);
    check(::renameat(fd, stage, fd, live), "publish WAL");
    cut(Cut::renamed);
    dir->sync();
    cut(Cut::durable);
  }
};

Wal::Wal(const std::filesystem::path& path, codec::Identity id, Open mode,
         Core::Jitter jitter, Hook hook)
    : owner_(std::make_unique<Owner>(path, std::move(id), mode, std::move(jitter),
                                     std::move(hook))) {}
Wal::~Wal() = default;
Core& Wal::core() { return owner_->machine.value(); }
}  // namespace egalis::raft
