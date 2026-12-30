#include "egalis/raft/client.hpp"
#include "history.hpp"

#include <gtest/gtest.h>
#include <memory>

namespace egalis::raft {
namespace {
constexpr Group group{1};
constexpr Node a{1}, b{2}, c{3};
const std::vector<Node> voters{a, b, c};
const Request first{1, 1, kv::CompareAndSwap{"x", {}, "first"}};
const Request later{1, 2, kv::Put{"x", "later"}};
const Request read{1, 3, kv::Get{"x"}};

Envelope to(const Effects& out, Node node) {
  for (auto& m : out.send) if (m.to == node) return m;
  throw std::logic_error("missing envelope");
}

struct Machine {
  Node id;
  Persistent disk;
  std::unique_ptr<Core> core;
  Application app;
  std::optional<Timer> timer;
  std::vector<Reply> replies;
  bool fail = false;

  explicit Machine(Node n) : id(n), app(group, n) { restart(); }

  void restart() {
    core.reset();
    app = Application(group, id);
    fail = false;
    core = std::make_unique<Core>(group, id, voters, [] { return 0; },
      [this](Group g, Node n, const Persistent& p) {
        if (fail || g != group || n != id) return false;
        disk = p;
        return true;
      }, disk);
    run(Start{group, id});
    replies.clear();  // No client delivery on replay.
  }

  Effects run(Event e) {
    auto out = core->step(e);
    if (core->stopped()) {
      EXPECT_TRUE(out.send.empty() && out.apply.empty() && !out.restore && !out.arm);
      return out;
    }
    EXPECT_EQ(core->state(), disk);
    if (out.arm) timer = out.arm;
    if (out.restore) app.restore(*out.restore);
    replies = app.consume(out.apply);
    EXPECT_EQ(app.applied(), disk.commit);
    return out;
  }

  Effects tick() { return run(timer.value()); }
  Effects compact() { return run(Compact{group, id}); }
  Effects exchange(Machine& peer, const Effects& out) {
    return run(to(peer.run(to(out, peer.id)), id));
  }
  Effects elect(Machine& peer) {
    auto out = exchange(peer, tick());
    EXPECT_EQ(core->role(), Role::leader);
    exchange(peer, out);
    return out;
  }
  Reply submit(Machine& peer, const Request& request) {
    exchange(peer, run(Propose{group, id, request}));
    return replies.at(replies.size() - 1);
  }
};

TEST(RaftRecovery, LostResponseRestartTurnoverAndRetries) {
  Machine x(a), y(b);
  x.elect(y);
  auto lost = x.submit(y, first);
  x.restart();
  EXPECT_EQ(x.app.state().read("x"), "first");
  EXPECT_EQ(y.app.applied(), Index{0});
  y.restart();
  EXPECT_FALSE(y.app.state().read("x"));
  y.elect(x);
  auto put = y.submit(x, later);
  EXPECT_EQ(y.app.applied(), Index{2});
  y.compact();
  EXPECT_TRUE(y.disk.log.empty());
  y.restart();
  y.restart();
  EXPECT_EQ(y.app.state().read("x"), "later");
  y.elect(x);
  auto retry = y.submit(x, first);
  EXPECT_EQ(retry.result, lost.result);
  auto get = y.submit(x, read);
  EXPECT_EQ(std::get<kv::GetResult>(*get.result).value, "later");
  using history::Outcome;
  EXPECT_EQ(history::check({
      {group, first, 1, 2, Outcome::unknown, {}},
      {group, later, 3, 4, Outcome::completed, put.result},
      {group, first, 5, 6, Outcome::completed, retry.result},
      {group, read, 7, 8, Outcome::completed, get.result}}), history::Verdict::valid);
  EXPECT_FALSE(y.submit(x, {1, 1, kv::Put{"x", "changed"}}).result);
  y.restart();
  EXPECT_EQ(y.app.applied(), Index{5});
  EXPECT_EQ(y.app.state().read("x"), "later");
}

TEST(RaftRecovery, CompactionFencesProbesAndInstallsOnlyAfterSuccess) {
  Machine x(a), y(b), z(c);
  auto delayed = to(z.run(to(x.elect(y), c)), a);
  x.submit(y, first);
  x.submit(y, later);
  x.fail = true;
  x.compact();
  ASSERT_TRUE(x.core->stopped());
  EXPECT_EQ(x.disk.log.size(), 2u);
  x.restart();
  auto heartbeat = x.elect(y);
  auto stale = to(z.run(to(heartbeat, c)), a);
  x.compact();
  auto current = x.tick();
  auto probe = x.core->progress(c).probe;
  x.run(delayed);
  x.run(stale);
  EXPECT_EQ(x.core->progress(c).probe, probe);
  ASSERT_TRUE(x.core->progress(c).through);
  auto install = to(x.exchange(z, current), c);
  ASSERT_TRUE(std::holds_alternative<InstallSnapshot>(install.body));
  z.fail = true;
  z.run(install);
  ASSERT_TRUE(z.core->stopped());
  z.restart();
  EXPECT_EQ(z.app.applied(), Index{0});
  x.run(to(z.run(install), a));
  EXPECT_EQ(x.core->progress(c).match, Index{2});
  z.restart();
  EXPECT_TRUE(z.app.equivalent(x.app));
  x.submit(z, read);
  x.exchange(z, x.tick());
  EXPECT_TRUE(z.app.equivalent(x.app));
  auto before = z.disk;
  EXPECT_FALSE(z.run(install).restore);
  EXPECT_EQ(before, z.disk);
  z.restart();
  EXPECT_TRUE(z.app.equivalent(x.app));
}

TEST(RaftRecovery, LostAckAcrossFollowerCompactionCanStillFormMajority) {
  Machine x(a), y(b), z(c);
  x.exchange(z, x.elect(y));
  auto proposal = x.run(Propose{group, a, first});
  z.run(to(proposal, c));  // Lose the first success.
  x.exchange(y, proposal);
  auto retry = to(x.tick(), c);
  z.run(retry);  // Same frozen range, now committed. Lose the reply again.
  ASSERT_EQ(z.disk.commit, Index{1});
  z.compact();
  z.restart();

  // Only z remains reachable. Recover the outstanding range before sending later.
  auto pending = x.run(Propose{group, a, later});
  ASSERT_EQ(std::get<Append>(to(pending, c).body).probe, std::get<Append>(retry.body).probe);
  auto next = x.exchange(z, pending);
  ASSERT_EQ(x.core->progress(c).match, Index{1});
  x.exchange(z, next);
  ASSERT_EQ(x.disk.commit, Index{2});
  x.exchange(z, x.tick());
  EXPECT_TRUE(z.app.equivalent(x.app));

  // A delayed copy shorter than the new base is already covered.
  z.compact();
  auto before = z.disk;
  EXPECT_TRUE(std::get<AppendReply>(to(z.run(retry), a).body).success);
  EXPECT_EQ(z.disk, before);
}

TEST(RaftRecovery, OverlapRequiresBoundaryTermBeforeMergingSuffix) {
  Machine z(c);
  auto append = [&](Term term) {
    return z.run(Envelope{group, a, c, Term{2}, Append{2, Index{0}, Term{0},
        {{term, first}, {Term{2}, later}}, Index{2}}});
  };
  z.run(Envelope{group, a, c, Term{1}, Append{1, Index{0}, Term{0},
        {{Term{1}, first}}, Index{1}}});
  z.compact();
  EXPECT_FALSE(std::get<AppendReply>(to(append(Term{2}), a).body).success);
  EXPECT_TRUE(z.disk.log.empty());
  EXPECT_TRUE(std::get<AppendReply>(to(append(Term{1}), a).body).success);
  EXPECT_EQ(z.disk.log.size(), 1u);
  EXPECT_EQ(z.app.state().read("x"), "later");
}

TEST(RaftRecovery, ReplaceOnlyUncommittedSuffixAcrossRestart) {
  Machine y(b);
  y.run(Envelope{group, a, b, Term{1}, Append{1, Index{0}, Term{0},
      {{Term{1}, first}, {Term{1}, later}}, Index{1}}});
  y.compact();
  y.restart();
  EXPECT_EQ(y.disk.log.size(), 1u);
  EXPECT_EQ(y.app.state().read("x"), "first");
  y.run(Envelope{group, c, b, Term{2}, Append{2, Index{1}, Term{1},
      {{Term{2}, read}}, Index{2}}});
  y.restart();
  EXPECT_EQ(y.disk.log.at(0).request, read);
  EXPECT_EQ(y.app.applied(), Index{2});
  EXPECT_EQ(y.app.state().read("x"), "first");
  y.compact();
  y.restart();
  EXPECT_EQ(y.disk.snapshot.term, Term{2});
  EXPECT_EQ(y.disk.snapshot.cache.size(), 2u);
}

TEST(RaftRecovery, RejectInconsistentImagesAndOversizeInstall) {
  Machine x(a), y(b);
  x.elect(y);
  x.submit(y, first);
  x.compact();
  auto good = x.disk;
  x.disk.vote = Node{4};
  EXPECT_THROW(x.restart(), std::invalid_argument);
  x.disk = good;
  x.disk.commit = Index{0};
  EXPECT_THROW(x.restart(), std::invalid_argument);
  x.disk = good;
  x.disk.log.push_back({Term{2}, read});
  EXPECT_THROW(x.restart(), std::invalid_argument);
  x.disk = good;
  x.disk.snapshot.cache.begin()->second.second = kv::PutResult{};
  EXPECT_THROW(x.restart(), std::invalid_argument);
  good.snapshot.values.at("x").resize(max_snapshot_payload + 1);
  auto out = y.run(Envelope{group, a, b, Term{1}, InstallSnapshot{5, good.snapshot}});
  EXPECT_FALSE(std::get<AppendReply>(to(out, a).body).success);
  EXPECT_FALSE(out.restore);
}
}  // namespace
}  // namespace egalis::raft
