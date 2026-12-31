#include "egalis/raft/segmented_wal.hpp"
#include <gtest/gtest.h>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <unistd.h>

namespace {
int fail_sync = 0, fail_write = 0;
bool interrupt_write = false, shorten = false;
}
extern "C" int __real_fsync(int);
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" int __wrap_fsync(int fd) {
  if (fail_sync && --fail_sync == 0) {
    errno = EIO;
    return -1;
  }
  return __real_fsync(fd);
}
extern "C" ssize_t __wrap_write(int fd, const void* bytes, size_t n) {
  if (interrupt_write) {
    interrupt_write = false;
    errno = EINTR;
    return -1;
  }
  if (fail_write && --fail_write == 0) {
    errno = ENOSPC;
    return -1;
  }
  return __real_write(fd, bytes, shorten && n > 1 ? n / 2 : n);
}

namespace egalis::raft::segment {
namespace {
constexpr Group g{1};
constexpr Node a{1}, b{2}, c{3};
const Binding id{77, {g, a, {a, b, c}}};
const auto jitter = [] { return 0; };
const Envelope vote{g, b, a, Term{1}, Vote{Term{0}, Index{0}}, Profile::sessions};
const Entry open{Term{1}, session_entry({1, 1, OpenSession{}})};
const Envelope append{g, b, a, Term{1}, Append{1, Index{0}, Term{0}, {open}, Index{1}},
                      Profile::sessions};

struct Temp {
  std::filesystem::path root;
  Temp() {
    char name[] = "/tmp/egalis-segment-XXXXXX";
    if (!::mkdtemp(name)) throw std::runtime_error("mkdtemp");
    root = name;
  }
  ~Temp() { std::filesystem::remove_all(root); }
};

TEST(SegmentedWal, RejectRedirectedAncestorOnCreateAndReopen) {
  Temp t;
  std::filesystem::create_directories(t.root / "real" / "sub");
  std::filesystem::create_directory_symlink("real", t.root / "alias");
  auto direct = t.root / "real" / "sub" / "wal";
  auto alias = t.root / "alias" / "sub" / "wal";
  EXPECT_ANY_THROW(SegmentedWal(alias, id, Open::create, jitter));
  ASSERT_FALSE(std::filesystem::exists(direct));
  SegmentedWal(direct, id, Open::create, jitter);
  EXPECT_ANY_THROW(SegmentedWal(alias, id, Open::recover, jitter));
}

TEST(SegmentedWal, ExclusiveIdentityAndDurableVote) {
  Temp t;
  auto dir = t.root / "wal";
  EXPECT_ANY_THROW(SegmentedWal(dir, id, Open::recover, jitter));
  {
    SegmentedWal owner(dir, id, Open::create, jitter);
    EXPECT_ANY_THROW(SegmentedWal(dir, id, Open::recover, jitter));
    (void)owner.core().step(Start{g, a});
    interrupt_write = shorten = true;
    auto result = owner.core().step(vote);
    shorten = false;
    ASSERT_FALSE(interrupt_write);
    ASSERT_TRUE(std::get<VoteReply>(result.send.at(0).body).granted);
  }
  EXPECT_ANY_THROW(SegmentedWal(dir, id, Open::create, jitter));
  auto foreign = id;
  ++foreign.cluster;
  EXPECT_THROW(SegmentedWal(dir, foreign, Open::recover, jitter), std::invalid_argument);
  SegmentedWal recovered(dir, id, Open::recover, jitter);
  (void)recovered.core().step(Start{g, a});
  auto other = vote;
  other.from = c;
  auto result = recovered.core().step(other);
  EXPECT_FALSE(std::get<VoteReply>(result.send.at(0).body).granted);
}

TEST(SegmentedWal, FailedWritesAndBarriersStopBeforeEffects) {
  for (int cut = 1; cut <= 8; ++cut) {
    Temp t;
    auto dir = t.root / "wal";
    {
      SegmentedWal owner(dir, id, Open::create, jitter);
      (void)owner.core().step(Start{g, a});
      if (cut <= 4) fail_sync = cut;
      else fail_write = cut - 4;
      EXPECT_THROW((void)owner.core().step(append), std::system_error);
      fail_sync = fail_write = 0;
      ASSERT_TRUE(owner.core().stopped());
      auto out = owner.core().step(append);
      EXPECT_TRUE(out.apply.empty() && out.send.empty() && !out.arm && !out.restore);
    }
    for (int reopen = 0; reopen < 2; ++reopen) {
      SegmentedWal recovered(dir, id, Open::recover, jitter);
      auto out = recovered.core().step(Start{g, a});
      EXPECT_EQ(out.apply.size(), cut == 4 ? 1u : 0u);
    }
  }
}

TEST(SegmentedWal, RotateOnLargeSuffixReplacementAndVerifyInterior) {
  Temp t;
  auto dir = t.root / "wal";
  const std::string field(4096, 'k');
  auto replace = [&](SegmentedWal& wal, Term term) {
    const auto request = session_entry({1, 1, Operation{1, kv::CompareAndSwap{field, field, field}}});
    std::vector<Entry> entries(345, Entry{term, request});
    Envelope rpc{g, b, a, term, Append{1, Index{0}, Term{0}, std::move(entries), Index{0}},
                 Profile::sessions};
    auto effects = wal.core().step(rpc);
    EXPECT_TRUE(effects.apply.empty());
    EXPECT_TRUE(std::get<AppendReply>(effects.send.at(0).body).success);
  };
  {
    SegmentedWal wal(dir, id, Open::create, jitter);
    (void)wal.core().step(Start{g, a});
    replace(wal, Term{1});
    EXPECT_EQ(wal.cursor().segment, 1u);
    replace(wal, Term{2});
    EXPECT_EQ(wal.cursor().segment, 2u);
  }
  {
    SegmentedWal wal(dir, id, Open::recover, jitter);
    EXPECT_EQ(wal.cursor().segment, 2u);
    EXPECT_EQ(wal.core().state().log.size(), 345u);
    ASSERT_EQ(wal.core().state().log.back().term, Term{2});
    EXPECT_TRUE(wal.core().step(Start{g, a}).apply.empty());
  }
  std::ofstream(dir / "segment-1", std::ios::binary | std::ios::app) << 'x';
  EXPECT_ANY_THROW(SegmentedWal(dir, id, Open::recover, jitter));
}

TEST(SegmentedWal, IgnoreOnlyUnpublishedTailAndRejectPublishedDamage) {
  Temp t;
  auto dir = t.root / "wal";
  {
    SegmentedWal owner(dir, id, Open::create, jitter);
    (void)owner.core().step(Start{g, a});
    (void)owner.core().step(vote);
    (void)owner.core().step(append);
  }
  auto file = dir / "segment-1";
  auto size = std::filesystem::file_size(file);
  std::ofstream(file, std::ios::app | std::ios::binary) << "torn";
  {
    SegmentedWal recovered(dir, id, Open::recover, jitter);
    EXPECT_EQ(std::filesystem::file_size(file), size);
    EXPECT_EQ(recovered.core().commit(), Index{1});
  }
  std::filesystem::create_hard_link(file, t.root / "link");
  EXPECT_ANY_THROW(SegmentedWal(dir, id, Open::recover, jitter));
  std::filesystem::remove(t.root / "link");
  std::fstream(file, std::ios::binary | std::ios::in | std::ios::out).seekp(5).put('!');
  EXPECT_ANY_THROW(SegmentedWal(dir, id, Open::recover, jitter));
  EXPECT_EQ(std::filesystem::file_size(file), size);
}
}  // namespace
}  // namespace egalis::raft::segment
