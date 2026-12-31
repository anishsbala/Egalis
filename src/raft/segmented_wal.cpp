#include "egalis/raft/segmented_wal.hpp"
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace egalis::raft::segment {
namespace {
constexpr int directory = O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC;
constexpr char manifest[] = "manifest";
constexpr char stage[] = "pending.manifest";

void check(int result, const char* operation) {
  if (result < 0) throw std::system_error(errno, std::generic_category(), operation);
}

void require(bool condition) {
  if (!condition) throw std::runtime_error("invalid segmented WAL directory or extent");
}

std::string name(std::uint64_t number) { return "segment-" + std::to_string(number); }

struct File {
  int fd;
  explicit File(int raw) : fd(raw) { check(fd, "open"); }
  File(int dir, const std::string& path, int flags)
      : File(::openat(dir, path.c_str(), flags | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0600)) {
    (void)size();
  }
  File(File&& other) noexcept : fd(std::exchange(other.fd, -1)) {}
  File(const File&) = delete;
  File& operator=(const File&) = delete;
  ~File() { if (fd >= 0) ::close(fd); }

  std::uint64_t size() const {
    struct stat info{};
    check(::fstat(fd, &info), "stat");
    require(S_ISREG(info.st_mode) && info.st_nlink == 1 && info.st_size >= 0);
    return static_cast<std::uint64_t>(info.st_size);
  }
  void sync() const { check(::fsync(fd), "fsync"); }
  void finish() { check(::close(std::exchange(fd, -1)), "close"); }

  std::string read(std::size_t n) const {
    require(n <= segment_limit);
    std::string bytes(n, '\0');
    for (std::size_t at = 0; at < n;) {
      auto got = ::read(fd, bytes.data() + at, n - at);
      if (got < 0 && errno == EINTR) continue;
      if (got < 0) throw std::system_error(errno, std::generic_category(), "read");
      require(got != 0);
      at += static_cast<std::size_t>(got);
    }
    return bytes;
  }
  void write(std::string_view bytes) const {
    while (!bytes.empty()) {
      auto n = ::write(fd, bytes.data(), bytes.size());
      if (n < 0 && errno == EINTR) continue;
      if (n < 0) throw std::system_error(errno, std::generic_category(), "write");
      require(n != 0);
      bytes.remove_prefix(static_cast<std::size_t>(n));
    }
  }
};

// O_NOFOLLOW protects only the final path component of each open.
File open_parent(const std::filesystem::path& path) {
  File parent(::open(path.is_absolute() ? "/" : ".", directory));
  for (const auto& component : path.parent_path().relative_path()) {
    if (component.empty() || component == ".") continue;
    File child(::openat(parent.fd, component.c_str(), directory));
    std::swap(parent.fd, child.fd);
  }
  return parent;
}
}  // namespace

struct SegmentedWal::Owner {
  Binding id;
  Hook hook;
  std::optional<File> dir;
  Persistent previous;
  Cursor live;
  std::optional<Core> machine;

  Owner(const std::filesystem::path& path, Binding binding, Open mode, Core::Jitter jitter, Hook observer)
      : id(std::move(binding)), hook(std::move(observer)) {
    const auto leaf = path.filename();
    require(!leaf.empty() && leaf != "." && leaf != ".." &&
            path.native().find('\0') == std::string::npos);
    previous.profile = Profile::sessions;
    const auto genesis = encode_manifest(id, {});
    auto parent = open_parent(path);
    if (mode == Open::create) check(::mkdirat(parent.fd, leaf.c_str(), 0700), "create directory");
    dir.emplace(::openat(parent.fd, leaf.c_str(), directory));
    check(::flock(dir->fd, LOCK_EX | LOCK_NB), "exclusive WAL lock");
    if (mode == Open::create) publish(genesis);
    else recover();
    parent.sync();
    parent.finish();
    machine.emplace(id.member.group, id.member.self, id.member.voters, std::move(jitter),
        [this](Group g, Node n, const Persistent& image) {
          require(g == id.member.group && n == id.member.self);
          persist(image);
          return true;
        }, previous);
  }

  void cut(Boundary point) const { if (hook) hook(point); }

  void publish(std::string_view bytes) const {
    File tmp(dir->fd, stage, O_CREAT | O_EXCL | O_WRONLY);
    tmp.write(bytes.substr(0, bytes.size() / 2));
    cut(Boundary::manifest_started);
    tmp.write(bytes.substr(bytes.size() / 2));
    cut(Boundary::manifest_written);
    tmp.sync();
    tmp.finish();
    cut(Boundary::manifest_synced);
    check(::renameat(dir->fd, stage, dir->fd, manifest), "publish manifest");
    cut(Boundary::renamed);
    dir->sync();
    cut(Boundary::published);
  }

  void persist(const Persistent& image) {
    auto record = encode_record(id, live, previous, image);
    auto bytes = encode_manifest(id, record.next);
    const bool rotate = record.next.segment != live.segment;
    File data(dir->fd, name(record.next.segment),
              O_WRONLY | O_APPEND | (rotate ? O_CREAT | O_EXCL : 0));
    require(data.size() == (rotate ? 0 : live.offset));
    std::string_view part = record.bytes;
    data.write(part.substr(0, part.size() / 2));
    cut(Boundary::record_started);
    data.write(part.substr(part.size() / 2));
    cut(Boundary::record_written);
    data.sync();
    data.finish();
    cut(Boundary::record_synced);
    if (rotate) dir->sync();
    cut(Boundary::segment_named);
    publish(bytes);
    previous = image;
    live = record.next;
  }

  void discard_unpublished(const std::string& file, std::uint64_t limit) const {
    struct stat info{};
    if (::fstatat(dir->fd, file.c_str(), &info, AT_SYMLINK_NOFOLLOW) < 0) {
      if (errno == ENOENT) return;
      throw std::system_error(errno, std::generic_category(), "inspect unpublished file");
    }
    require(S_ISREG(info.st_mode) && info.st_nlink == 1 && info.st_size >= 0 &&
            static_cast<std::uint64_t>(info.st_size) <= limit);
    check(::unlinkat(dir->fd, file.c_str(), 0), "discard unpublished file");
  }

  void recover() {
    File current(dir->fd, manifest, O_RDONLY);
    require(current.size() <= 128);
    const auto target = decode_manifest(id, current.read(current.size()));
    current.finish();
    for (std::uint64_t segment = 1; segment <= target.segment; ++segment) {
      const bool last = segment == target.segment;
      File data(dir->fd, name(segment), O_RDONLY);
      auto size = data.size();
      auto end = last ? target.offset : size;
      require(end && end <= size && size <= segment_limit);
      for (std::uint64_t at = 0; at < end;) {
        require(end - at >= 16);
        auto bytes = data.read(16);
        auto length = record_size(bytes);
        require(length <= end - at);
        bytes += data.read(length - 16);
        auto next = replay(id, live, previous, bytes);
        at += length;
        require(next.cursor.segment == segment && next.cursor.offset == at &&
                next.cursor.number <= target.number);
        previous = std::move(next.image);
        live = next.cursor;
      }
      if (last) break;
    }
    require(live == target);
    // A second crash must not roll back the selected name after cleanup.
    dir->sync();
    cut(Boundary::selected);
    if (live.segment) {
      File tail(dir->fd, name(live.segment), O_RDWR);
      if (tail.size() > live.offset) {
        check(::ftruncate(tail.fd, static_cast<off_t>(live.offset)), "trim unpublished tail");
        cut(Boundary::truncated);
      }
      tail.sync();
      tail.finish();
    }
    discard_unpublished(stage, 128);
    if (live.segment < UINT64_MAX) discard_unpublished(name(live.segment + 1), segment_limit);
    dir->sync();
    cut(Boundary::repaired);
  }
};

SegmentedWal::SegmentedWal(const std::filesystem::path& path, Binding id, Open mode,
                           Core::Jitter jitter, Hook hook)
    : owner_(std::make_unique<Owner>(path, std::move(id), mode, std::move(jitter), std::move(hook))) {}
SegmentedWal::~SegmentedWal() = default;
Core& SegmentedWal::core() { return owner_->machine.value(); }
Cursor SegmentedWal::cursor() const { return owner_->live; }
}  // namespace egalis::raft::segment
