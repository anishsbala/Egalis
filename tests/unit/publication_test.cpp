#include "egalis/raft/wal.hpp"
#include "observe.hpp"

#include <gtest/gtest.h>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

namespace {
int fail_sync{};
bool fail_write{};
int retry_write{};
}
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
  if (fail_sync && --fail_sync == 0) {
    errno = EIO;
    return -1;
  }
  return __real_fsync(fd);
}

extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_write(int fd, const void* buf, size_t length) {
  if (retry_write == 2) {
    --retry_write;
    errno = EINTR;
    return -1;
  }
  if (retry_write == 1 && length > 1) {
    --retry_write;
    return __real_write(fd, buf, 1);
  }
  if (fail_write) {
    fail_write = false;
    errno = ENOSPC;
    return -1;
  }
  return __real_write(fd, buf, length);
}

namespace {
using namespace egalis::raft;
using er10::Kind;
const codec::Identity id{Group{1}, Node{1}, {Node{1}, Node{2}, Node{3}}};

struct Publication : testing::Test {
  std::filesystem::path dir;
  er10::Buffer buffer{64};
  void SetUp() override {
    char name[] = "/tmp/egalis-profile-XXXXXX";
    ASSERT_NE(mkdtemp(name), nullptr);
    dir = std::filesystem::path(name) / "node";
  }
  void TearDown() override {
    fail_sync = retry_write = 0;
    fail_write = false;
    if (!dir.empty()) std::filesystem::remove_all(dir.parent_path());
  }
  void create(Wal::Hook hook = {}) {
    er10::Binding active(buffer);
    Wal owner(dir, id, Open::create, [] { return 0; }, hook);
  }
  unsigned count(Kind kind, bool failed = false) const {
    unsigned n{};
    for (auto e : buffer.events())
      if (e.kind == kind && bool(e.error) == failed) ++n;
    return n;
  }
};

TEST_F(Publication, BootstrapBytesAndRecoverySync) {
  create();
  EXPECT_EQ(count(Kind::bootstrap), 1u);
  EXPECT_EQ(count(Kind::file_sync), 1u);
  EXPECT_EQ(count(Kind::directory_sync), 1u);
  EXPECT_EQ(count(Kind::parent_sync), 1u);
  std::uint64_t written{}, retained{};
  for (auto e : buffer.events()) {
    if (e.kind == Kind::write) written += e.bytes;
    if (e.kind == Kind::rename) retained = e.bytes;
  }
  EXPECT_EQ(written, std::filesystem::file_size(dir / "state.wal"));
  EXPECT_EQ(retained, written);
  {
    er10::Binding active(buffer);
    Wal recovered(dir, id, Open::recover, [] { return 0; });
  }
  EXPECT_EQ(count(Kind::recovery_sync), 1u);
  EXPECT_EQ(count(Kind::parent_sync), 2u);
  EXPECT_EQ(count(Kind::file_sync), 1u);
  EXPECT_EQ(buffer.lost(), 0u);
}

TEST_F(Publication, InterruptedAndShortWritesRemainOrdered) {
  retry_write = 2;
  create();
  std::vector<Kind> stages;
  std::uint64_t total{};
  for (auto e : buffer.events()) {
    stages.push_back(e.kind);
    if (e.kind == Kind::write) total += e.bytes;
  }
  const std::vector<Kind> expected{Kind::encode, Kind::stage, Kind::write, Kind::write,
      Kind::write, Kind::write, Kind::file_sync, Kind::close, Kind::rename,
      Kind::directory_sync, Kind::bootstrap, Kind::parent_sync};
  ASSERT_EQ(stages, expected);
  EXPECT_EQ(buffer.events()[2].error, EINTR);
  EXPECT_EQ(buffer.events()[3].bytes, 1u);
  EXPECT_EQ(total, buffer.events()[10].bytes);
  EXPECT_EQ(total, std::filesystem::file_size(dir / "state.wal"));
}

TEST_F(Publication, FailedVotePublicationStopsCore) {
  Wal owner(dir, id, Open::create, [] { return 0; });
  (void)owner.core().step(Start{id.group, id.self});
  const Envelope vote{id.group, Node{2}, id.self, Term{1}, Vote{Term{0}, Index{0}}};
  er10::Binding active(buffer);
  fail_sync = 2;
  EXPECT_THROW((void)owner.core().step(vote), std::system_error);
  EXPECT_TRUE(owner.core().stopped());
  const auto out = owner.core().step(vote);
  EXPECT_TRUE(out.send.empty() && out.apply.empty() && !out.restore && !out.arm);
  EXPECT_EQ(count(Kind::publish, true), 1u);
  EXPECT_EQ(count(Kind::rename), 1u);
  EXPECT_EQ(count(Kind::directory_sync, true), 1u);
}

TEST_F(Publication, FileFailurePreventsRename) {
  fail_sync = 1;
  EXPECT_THROW(create(), std::system_error);
  EXPECT_EQ(count(Kind::file_sync, true), 1u);
  EXPECT_EQ(count(Kind::rename), 0u);
  EXPECT_EQ(count(Kind::bootstrap, true), 1u);
  EXPECT_FALSE(std::filesystem::exists(dir / "state.wal"));
}

TEST_F(Publication, DirectoryFailureIsNotDurableSuccess) {
  fail_sync = 2;
  EXPECT_THROW(create(), std::system_error);
  EXPECT_EQ(count(Kind::file_sync), 1u);
  EXPECT_EQ(count(Kind::rename), 1u);
  EXPECT_EQ(count(Kind::directory_sync, true), 1u);
  EXPECT_EQ(count(Kind::bootstrap, true), 1u);
}

TEST_F(Publication, PartialFailureCountsOnlyPositiveBytes) {
  EXPECT_THROW(create([](Cut cut) { if (cut == Cut::partial) fail_write = true; }),
               std::system_error);
  EXPECT_EQ(count(Kind::write, true), 1u);
  EXPECT_EQ(count(Kind::bootstrap, true), 1u);
  EXPECT_EQ(count(Kind::file_sync), 0u);
  std::uint64_t written{};
  for (auto e : buffer.events()) if (e.kind == Kind::write) written += e.bytes;
  EXPECT_GT(written, 0u);
  EXPECT_EQ(written, std::filesystem::file_size(dir / "next.wal"));
}
}
