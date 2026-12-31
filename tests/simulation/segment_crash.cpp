#include "egalis/raft/segmented_wal.hpp"
#include <gtest/gtest.h>
#include <cerrno>
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>

namespace egalis::raft::segment {
namespace {
constexpr Group g{1};
constexpr Node a{1}, b{2}, c{3};
const Binding binding{31, {g, a, {a, b, c}}};
const auto jitter = [] { return 0; };
const Entry open{Term{1}, session_entry({1, 1, OpenSession{}})};
const Entry write{Term{1}, session_entry({1, 1, Operation{1, kv::Put{"k", "visible"}}})};
const Entry future{Term{1}, session_entry({1, 1, Operation{2, kv::Put{"k", "uncommitted"}}})};
const Envelope first{g, b, a, Term{1}, Append{1, Index{0}, Term{0}, {open}, Index{1}},
                     Profile::sessions};
const Envelope second{g, b, a, Term{1}, Append{2, Index{1}, Term{1}, {write, future}, Index{2}},
                      Profile::sessions};

struct Store {
  std::filesystem::path root, path;
  Store() {
    char name[] = "/tmp/egalis-crash-XXXXXX";
    if (!::mkdtemp(name)) throw std::runtime_error("mkdtemp");
    root = name;
    path = root / "wal";
  }
  ~Store() { std::filesystem::remove_all(root); }

  void initialize(bool populated) {
    SegmentedWal wal(path, binding, Open::create, jitter);
    (void)wal.core().step(Start{g, a});
    if (populated) { ASSERT_EQ(wal.core().step(first).apply.size(), 1u); }
  }

  void check(unsigned count) {
    for (int pass = 0; pass < 2; ++pass) {
      SegmentedWal wal(path, binding, Open::recover, jitter);
      const auto& p = wal.core().state();
      EXPECT_EQ(wal.cursor().number, count);
      ASSERT_EQ(p.log.size(), count == 2 ? 3u : count);
      if (count) { EXPECT_EQ(p.log.front(), open); }
      if (count == 2) {
        EXPECT_EQ(p.log.at(1), write);
        EXPECT_EQ(p.log.at(2), future);
      }
      ASSERT_EQ(p.commit, Index{count});
      auto out = wal.core().step(Start{g, a});
      ASSERT_EQ(out.apply.size(), count);
      SessionApplication app(g, a);
      for (auto& effect : out.apply) ASSERT_EQ(app.consume(effect).status, SessionStatus::ok);
      if (count == 2) { EXPECT_EQ(app.read("k"), "visible"); }
      else { EXPECT_FALSE(app.read("k")); }
    }
  }

  void crash(Boundary point, Open mode, const Envelope* input) {
    pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (!child) {
      try {
        SegmentedWal wal(path, binding, mode, jitter, [point](Boundary at) {
          if (at == point) ::_exit(71);
        });
        (void)wal.core().step(Start{g, a});
        if (input) (void)wal.core().step(*input);
        ::_exit(72);
      } catch (...) { ::_exit(73); }
    }
    int status = 0;
    pid_t seen;
    do { seen = ::waitpid(child, &status, 0); } while (seen < 0 && errno == EINTR);
    ASSERT_EQ(seen, child);
    ASSERT_TRUE(WIFEXITED(status));
    ASSERT_EQ(WEXITSTATUS(status), 71);
  }
};

TEST(SegmentCrash, ReopenAtEveryPublishBoundary) {
  for (bool populated : {false, true}) {
    for (auto cut : {Boundary::record_started, Boundary::record_written, Boundary::record_synced,
                     Boundary::segment_named, Boundary::manifest_started, Boundary::manifest_written,
                     Boundary::manifest_synced, Boundary::renamed, Boundary::published}) {
      SCOPED_TRACE(static_cast<int>(cut));
      Store db;
      ASSERT_NO_FATAL_FAILURE(db.initialize(populated));
      ASSERT_NO_FATAL_FAILURE(db.crash(cut, Open::recover, populated ? &second : &first));
      const bool visible = cut == Boundary::renamed || cut == Boundary::published;
      ASSERT_NO_FATAL_FAILURE(db.check(static_cast<unsigned>(populated) + visible));
      if (!visible) {
        SegmentedWal wal(db.path, binding, Open::recover, jitter);
        (void)wal.core().step(Start{g, a});
        ASSERT_EQ(wal.core().step(populated ? second : first).apply.size(), 1u);
      }
      ASSERT_NO_FATAL_FAILURE(db.check(populated ? 2 : 1));
    }
  }
}

TEST(SegmentCrash, CrashAgainWhileRepairingTheUnpublishedTail) {
  for (auto cut : {Boundary::selected, Boundary::truncated, Boundary::repaired}) {
    Store db;
    ASSERT_NO_FATAL_FAILURE(db.initialize(true));
    ASSERT_NO_FATAL_FAILURE(db.crash(Boundary::manifest_synced, Open::recover, &second));
    ASSERT_NO_FATAL_FAILURE(db.crash(cut, Open::recover, nullptr));
    ASSERT_NO_FATAL_FAILURE(db.check(1));
    EXPECT_FALSE(std::filesystem::exists(db.path / "pending.manifest"));
  }
}

TEST(SegmentCrash, NewSegmentRequiresPublishedManifestBeforeReplay) {
  auto batch = [](Term term) {
    std::string field(4096, 'x');
    Entry item{term, session_entry({1, 1, Operation{1, kv::CompareAndSwap{field, field, field}}})};
    return Envelope{g, b, a, term,
                    Append{1, Index{0}, Term{0}, std::vector<Entry>(345, item), Index{0}},
                    Profile::sessions};
  };
  Store db;
  {
    SegmentedWal wal(db.path, binding, Open::create, jitter);
    (void)wal.core().step(Start{g, a});
    auto reply = wal.core().step(batch(Term{1}));
    ASSERT_TRUE(std::get<AppendReply>(reply.send.at(0).body).success);
  }
  const auto next = batch(Term{2});
  for (auto cut : {Boundary::record_started, Boundary::segment_named,
                   Boundary::manifest_synced, Boundary::renamed}) {
    ASSERT_NO_FATAL_FAILURE(db.crash(cut, Open::recover, &next));
    const auto expected = cut == Boundary::renamed ? 2u : 1u;
    for (int pass = 0; pass < 2; ++pass) {
      SegmentedWal wal(db.path, binding, Open::recover, jitter);
      ASSERT_EQ(wal.cursor().segment, expected);
      ASSERT_EQ(wal.core().state().log.size(), 345u);
      EXPECT_EQ(wal.core().state().log.back().term, Term{expected});
      EXPECT_TRUE(wal.core().step(Start{g, a}).apply.empty());
    }
  }
}

TEST(SegmentCrash, NeverInitializeOverInterruptedGenesis) {
  for (auto cut : {Boundary::manifest_started, Boundary::manifest_written, Boundary::manifest_synced,
                   Boundary::renamed, Boundary::published}) {
    Store db;
    ASSERT_NO_FATAL_FAILURE(db.crash(cut, Open::create, nullptr));
    EXPECT_ANY_THROW(SegmentedWal(db.path, binding, Open::create, jitter));
    if (cut == Boundary::renamed || cut == Boundary::published) {
      ASSERT_NO_FATAL_FAILURE(db.check(0));
    } else {
      EXPECT_ANY_THROW(SegmentedWal(db.path, binding, Open::recover, jitter));
    }
  }
}
}  // namespace
}  // namespace egalis::raft::segment
