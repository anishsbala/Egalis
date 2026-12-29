#include "egalis/raft/wal.hpp"
#include "egalis/raft/client.hpp"
#include "history.hpp"

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <cstdlib>
#include <cerrno>

// Fail the actual fsync call through the Linux test executable's linker wrap.
static int fail_sync = 0;
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
  if (fail_sync && --fail_sync == 0) {
    errno = EIO;
    return -1;
  }
  return __real_fsync(fd);
}

namespace egalis::raft {
namespace {
constexpr Group g{1};
constexpr Node a{1}, b{2}, c{3};
const codec::Identity id{g, a, {a, b, c}};
const Request first{1, 1, kv::CompareAndSwap{"x", {}, "first"}};
const Request later{1, 2, kv::Put{"x", "later"}};
const Request read{1, 3, kv::Get{"x"}};
const Entry one{Term{1}, first}, two{Term{1}, later};
const Snapshot snap{Index{1}, Term{1}, {{"x", "first"}},
                    {{{1, 1}, {first.command, kv::CasResult{true, {}}}}}};
const Envelope append{g, b, a, Term{1}, Append{1, Index{0}, Term{0}, {one, two}, Index{1}}};
const Envelope vote{g, b, a, Term{1}, Vote{Term{0}, Index{0}}};
const Envelope install{g, b, a, Term{1}, InstallSnapshot{2, snap}};
auto jitter = [] { return 0; };

struct Temp {
  std::filesystem::path root;
  Temp() {
    char name[] = "/tmp/egalis-XXXXXX";
    if (!::mkdtemp(name)) throw std::runtime_error("mkdtemp");
    root = name;
  }
  ~Temp() { std::filesystem::remove_all(root); }
};

TEST(RaftWal, IdentityLockAndDamage) {
  Temp t;
  auto dir = t.root / "a";
  EXPECT_ANY_THROW(Wal(dir, id, Open::recover, jitter));
  {
    Wal owner(dir, id, Open::create, jitter);
    EXPECT_ANY_THROW(Wal(dir, id, Open::recover, jitter));
    (void)owner.core().step(Start{g, a});
    auto effects = owner.core().step(vote);
    ASSERT_TRUE(std::get<VoteReply>(effects.send.at(0).body).granted);
  }
  EXPECT_ANY_THROW(Wal(dir, id, Open::create, jitter));
  EXPECT_ANY_THROW(Wal(dir, (codec::Identity{g, b, id.voters}), Open::recover, jitter));
  {
    Wal owner(dir, id, Open::recover, jitter);
    (void)owner.core().step(Start{g, a});
    auto other = vote;
    other.from = c;
    auto effects = owner.core().step(other);
    EXPECT_FALSE(std::get<VoteReply>(effects.send.at(0).body).granted);
  }
  auto file = dir / "state.wal";
  std::fstream(file, std::ios::binary | std::ios::in | std::ios::out).seekp(5).put('!');
  EXPECT_ANY_THROW(Wal(dir, id, Open::recover, jitter));
  std::filesystem::resize_file(file, codec::max_bytes + 1);
  EXPECT_ANY_THROW(Wal(dir, id, Open::recover, jitter));
  std::filesystem::remove(file);
  EXPECT_ANY_THROW(Wal(dir, id, Open::recover, jitter));
  EXPECT_ANY_THROW(Wal(dir, id, Open::create, jitter));
}

TEST(RaftWal, SyncErrorsStopWithoutEffects) {
  for (auto stage : {Cut::written, Cut::renamed}) {
    for (const Event& event : std::vector<Event>{vote, append, install}) {
      Temp t;
      auto dir = t.root / "a";
      Wal(dir, id, Open::create, jitter);
      {
        Wal wal(dir, id, Open::recover, jitter);
        fail_sync = stage == Cut::written ? 1 : 2;
        (void)wal.core().step(Start{g, a});
        EXPECT_THROW((void)wal.core().step(event), std::system_error);
        EXPECT_TRUE(wal.core().stopped());
        auto out = wal.core().step(event);
        EXPECT_TRUE(out.send.empty() && out.apply.empty() && !out.restore && !out.arm);
      }
      Wal reopened(dir, id, Open::recover, jitter);
      EXPECT_EQ(reopened.core().state().term, Term{stage == Cut::renamed ? 1u : 0u});
    }
  }
}

void crash(const std::function<void()>& run) {
  auto pid = ::fork();
  ASSERT_GE(pid, 0);
  if (!pid) {
    try { run(); } catch (...) { ::_exit(9); }
    ::_exit(10);
  }
  int status = 0;
  ASSERT_EQ(::waitpid(pid, &status, 0), pid);
  ASSERT_TRUE(WIFEXITED(status));
  ASSERT_EQ(WEXITSTATUS(status), 42);
}

TEST(RaftWal, CrashBoundaries) {
  const Persistent suffix{Term{1}, {}, {one, two}, Index{1}, {}};
  const Persistent compacted{Term{1}, {}, {two}, Index{1}, snap};
  const Persistent installed{Term{1}, {}, {}, Index{1}, snap};
  for (const Event& event : std::vector<Event>{append, Compact{g, a}, install}) {
    bool compact = std::holds_alternative<Compact>(event);
    auto after = compact ? compacted :
      (std::holds_alternative<Append>(std::get<Envelope>(event).body) ? suffix : installed);
    for (auto stage : {Cut::before, Cut::partial, Cut::written, Cut::flushed,
                       Cut::renamed, Cut::durable}) {
      SCOPED_TRACE(static_cast<int>(stage));
      Temp t;
      auto dir = t.root / "a";
      {
        Wal wal(dir, id, Open::create, jitter);
        (void)wal.core().step(Start{g, a});
        if (compact) (void)wal.core().step(append);
      }
      ASSERT_NO_FATAL_FAILURE(crash([&] {
        Wal wal(dir, id, Open::recover, jitter, [=](Cut point) {
          if (point == stage) ::_exit(42);
        });
        (void)wal.core().step(Start{g, a});
        (void)wal.core().step(event);
      }));
      auto expected = stage >= Cut::renamed ? after : (compact ? suffix : Persistent{});
      for (int i = 0; i < 2; ++i) {
        Wal wal(dir, id, Open::recover, jitter);
        ASSERT_EQ(wal.core().state(), expected);
        auto replay = wal.core().step(Start{g, a});
        Application app(g, a);
        if (replay.restore) app.restore(*replay.restore);
        (void)app.consume(replay.apply);
        EXPECT_EQ(app.applied(), expected.commit);
        EXPECT_EQ(app.snapshot(Term{expected.commit.value()}),
                  expected.commit.value() ? snap : Snapshot{});
      }
    }
  }
}

Envelope to(const Effects& out, Node n) {
  for (const auto& e : out.send) if (e.to == n) return e;
  throw std::logic_error("missing message");
}

struct Replica {
  Node self;
  Wal wal;
  Application app;
  std::optional<Timer> timer;
  std::vector<Reply> replies;

  Replica(const Temp& t, Node n, Open mode)
      : self(n), wal(t.root / std::to_string(n.value()), {g, n, id.voters}, mode, jitter),
        app(g, n) {
    run(Start{g, self});
    replies.clear();
  }
  Effects run(Event event) {
    auto effects = wal.core().step(event);
    if (effects.restore) app.restore(*effects.restore);
    replies = app.consume(effects.apply);
    if (effects.arm) timer = effects.arm;
    return effects;
  }
  Effects exchange(Replica& peer, const Effects& batch) {
    return run(to(peer.run(to(batch, peer.self)), self));
  }
  void elect(Replica& peer) {
    auto heartbeat = exchange(peer, run(timer.value()));
    exchange(peer, heartbeat);
  }
  Reply submit(Replica& peer, Request request) {
    exchange(peer, run(Propose{g, self, request}));
    return replies.at(replies.size() - 1);
  }
};

TEST(RaftWal, ApplicationCrashTurnoverCatchupAndRetry) {
  Temp t;
  ASSERT_NO_FATAL_FAILURE(crash([&] {
    Replica x(t, a, Open::create), y(t, b, Open::create);
    x.elect(y);
    auto lost = x.submit(y, first);
    if (lost.result && x.app.state().read("x") == "first") ::_exit(42);
  }));
  Replica x(t, a, Open::recover);
  EXPECT_EQ(x.app.state().read("x"), "first");
  std::optional<kv::Result> put;
  {
    Replica y(t, b, Open::recover);
    EXPECT_EQ(y.app.applied(), Index{0});
    y.elect(x);
    put = y.submit(x, later).result;
    y.run(Compact{g, b});
  }
  Replica y(t, b, Open::recover);
  y.elect(x);
  {
    Replica z(t, c, Open::create);
    auto install_batch = y.exchange(z, y.run(y.timer.value()));
    ASSERT_TRUE(std::holds_alternative<InstallSnapshot>(to(install_batch, c).body));
    y.exchange(z, install_batch);
  }
  Replica z(t, c, Open::recover);
  EXPECT_TRUE(z.app.equivalent(y.app));
  auto retry = y.submit(z, first);
  auto get = y.submit(z, read);
  ASSERT_TRUE(get.result);
  EXPECT_EQ(std::get<kv::GetResult>(*get.result).value, "later");
  using history::Outcome;
  EXPECT_EQ(history::check({
    {g, first, 1, 2, Outcome::unknown, {}},
    {g, later, 3, 4, Outcome::completed, put},
    {g, first, 5, 6, Outcome::completed, retry.result},
    {g, read, 7, 8, Outcome::completed, get.result}}), history::Verdict::valid);
  EXPECT_FALSE(y.submit(z, {1, 1, kv::Put{"x", "wrong"}}).result);
}
}  // namespace
}  // namespace egalis::raft
