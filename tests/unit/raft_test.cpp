#include "egalis/raft/core.hpp"

#include <gtest/gtest.h>
#include <limits>

namespace egalis::raft {
namespace {
constexpr Group group{7};
constexpr Node a{1}, b{2}, c{3}, d{4}, e{5};
const std::vector<Node> three{a, b, c}, five{a, b, c, d, e};

Request put(unsigned id) { return {1, id, kv::Put{"k", std::to_string(id)}}; }

Envelope find(const Effects& out, Node to) {
  for (const auto& m : out.send) if (m.to == to) return m;
  throw std::logic_error("missing message");
}

struct Peer {
  Node me;
  bool ok = true;
  unsigned draws = 0;
  std::vector<Persistent> writes;
  Core core;
  Timer timer;

  explicit Peer(Node self, std::vector<Node> voters = three)
      : me(self), core(group, self, voters, [this]{ return draws++; },
          [this](Group g, Node n, const Persistent& state) {
            EXPECT_EQ(g, group);
            EXPECT_EQ(n, me);
            writes.push_back(state);
            return ok;
          }), timer(core.step(Start{group, self}).arm.value()) {}

  Effects run(Event event) {
    const auto before = core.applied();
    const auto committed = core.commit();
    const auto log = core.state().log;
    auto out = core.step(event);
    EXPECT_GE(core.commit(), committed);
    for (std::size_t i = 0; i < committed.value(); ++i) {
      EXPECT_EQ(core.state().log.at(i), log.at(i));
    }
    auto next = before;
    for (const auto& effect : out.apply) {
      next = next.next();
      EXPECT_EQ(effect.index, next);
      EXPECT_EQ(effect.entry, core.state().log.at(next.value() - 1));
      EXPECT_EQ(effect.group, group);
      EXPECT_EQ(effect.to, me);
    }
    EXPECT_EQ(core.applied(), next);
    if (out.arm) timer = *out.arm;
    EXPECT_EQ(core.commit(), core.applied());
    EXPECT_LE(core.commit().value(), core.state().log.size());
    for (const auto& m : out.send) {
      EXPECT_NE(m.to, me);
      EXPECT_EQ(m.from, me);
      EXPECT_EQ(m.group, group);
      EXPECT_EQ(m.term, core.state().term);
    }
    if (!writes.empty() && !core.stopped()) { EXPECT_EQ(core.state(), writes.back()); }
    return out;
  }
  Effects tick() { return run(timer); }
  Effects propose(unsigned id) { return run(Propose{group, me, put(id)}); }
  Effects rpc(Node from, unsigned term, Message body) {
    return run(Envelope{group, from, me, Term{term}, body});
  }
};

Effects round_trip(Peer& sender, Peer& peer, const Effects& out) {
  return sender.run(find(peer.run(find(out, peer.me)), sender.me));
}

TEST(RaftRecovery, EmptyAppendCommitRequiresDurability) {
  Peer y(b);
  y.rpc(a, 1, Append{1, Index{0}, Term{0}, {{Term{1}, put(1)}}, Index{0}});
  y.ok = false;
  auto out = y.core.step(Envelope{group, a, b, Term{1},
                                  Append{2, Index{1}, Term{1}, {}, Index{1}}});
  EXPECT_TRUE(y.core.stopped());
  EXPECT_TRUE(out.apply.empty());
  EXPECT_TRUE(out.send.empty());
  EXPECT_FALSE(out.arm);
}

TEST(Raft, CheckedConfiguration) {
  EXPECT_THROW(Node{0}, std::invalid_argument);
  EXPECT_THROW(Group{0}, std::invalid_argument);
  EXPECT_THROW(Term{std::numeric_limits<uint64_t>::max()}.next(), std::overflow_error);
  EXPECT_THROW(Index{std::numeric_limits<uint64_t>::max()}.next(), std::overflow_error);
  EXPECT_THROW(Peer(a, {a, b}), std::invalid_argument);
  EXPECT_THROW(Peer(a, {a, b, b}), std::invalid_argument);
  EXPECT_THROW(Peer(d, three), std::invalid_argument);
  Peer p(a, {c, b, a});
  EXPECT_EQ(p.tick().send.at(0).to, b);
}

TEST(Raft, SplitVoteAndGeneration) {
  Peer x(a), y(b), z(c);
  const auto old = x.timer;
  auto campaign = x.tick();
  y.tick();
  z.tick();
  EXPECT_EQ(x.writes.at(0).vote, a);
  EXPECT_EQ(x.writes.at(0).term, Term{1});
  EXPECT_EQ(campaign.send.size(), 2u);
  EXPECT_NE(old.delay, x.timer.delay);
  EXPECT_TRUE(x.run(old).send.empty());
  round_trip(x, y, campaign);
  round_trip(x, z, campaign);
  EXPECT_EQ(x.core.role(), Role::candidate);
  auto retry = x.tick();
  round_trip(x, y, retry);
  EXPECT_EQ(x.core.state().term, Term{2});
  EXPECT_EQ(x.core.role(), Role::leader);
  EXPECT_TRUE(x.run(*retry.arm).send.empty());
  EXPECT_EQ(x.tick().send.size(), 2u);
}

TEST(Raft, DelayedGrantCannotElectInNextTerm) {
  Peer x(a), y(b);
  const auto old = find(y.run(find(x.tick(), b)), a);
  ASSERT_TRUE(std::get<VoteReply>(old.body).granted);
  const auto retry = x.tick();
  EXPECT_TRUE(x.run(old).send.empty());
  EXPECT_EQ(x.core.role(), Role::candidate);
  EXPECT_EQ(x.core.state().term, Term{2});
  round_trip(x, y, retry);
  EXPECT_EQ(x.core.role(), Role::leader);
}

TEST(Raft, FiveDistinctVotersAndIdentityFences) {
  Peer x(a, five), y(b, five), z(c, five);
  auto campaign = x.tick();
  auto grant = find(y.run(find(campaign, b)), a);
  x.run(grant);
  x.run(grant);
  x.rpc(a, 9, VoteReply{true});
  x.rpc(Node{6}, 9, VoteReply{true});
  x.run(Envelope{Group{8}, c, a, Term{9}, VoteReply{true}});
  x.run(Envelope{group, c, b, Term{9}, VoteReply{true}});
  EXPECT_EQ(x.core.state().term, Term{1});
  EXPECT_EQ(x.core.role(), Role::candidate);
  auto beats = round_trip(x, z, campaign);
  EXPECT_EQ(x.core.role(), Role::leader);
  EXPECT_EQ(beats.send.size(), 4u);
  round_trip(x, y, beats);
  round_trip(x, z, beats);
  auto proposal = x.propose(1);
  EXPECT_TRUE(proposal.apply.empty());
  for (int i = 0; i < 4; ++i) {
    round_trip(x, y, i == 0 ? proposal : x.tick());
    EXPECT_EQ(x.core.commit(), Index{0});
  }
  auto committed = round_trip(x, z, x.tick());
  ASSERT_EQ(committed.apply.size(), 1u);
  EXPECT_EQ(committed.apply.front().entry.request, put(1));
  round_trip(x, z, x.tick());
  round_trip(x, y, x.tick());
  EXPECT_EQ(x.core.commit(), z.core.commit());
  EXPECT_EQ(x.core.state().log, y.core.state().log);
}

TEST(Raft, FreshnessVoteAndTimerPolicy) {
  Peer p(a);
  p.rpc(b, 2, Append{1, Index{0}, Term{0}, {{Term{1}, put(1)}, {Term{1}, put(2)}}, Index{0}});
  auto vote = [&](Node n, unsigned term, unsigned last, unsigned index) {
    auto out = p.rpc(n, term, Vote{Term{last}, Index{index}});
    return std::get<VoteReply>(find(out, n).body).granted;
  };
  auto before = p.timer;
  EXPECT_FALSE(vote(b, 3, 1, 1));
  EXPECT_EQ(before, p.timer);
  EXPECT_TRUE(vote(c, 3, 2, 1));
  EXPECT_NE(before, p.timer);
  before = p.timer;
  EXPECT_FALSE(vote(b, 3, 2, 2));
  EXPECT_FALSE(vote(c, 2, 2, 1));
  EXPECT_EQ(before, p.timer);
  EXPECT_TRUE(vote(c, 3, 2, 1));
}

TEST(Raft, SuffixRepairAndShortReplay) {
  Peer p(a);
  auto append = [&](Node from, unsigned term, Index prev, Term prior, std::vector<Entry> log) {
    return p.rpc(from, term, Append{1, prev, prior, log, Index{3}});
  };
  p.tick();
  p.rpc(b, 1, Append{1, Index{0}, Term{0}, {{Term{1}, put(1)}, {Term{1}, put(2)}}, Index{1}});
  EXPECT_EQ(p.core.role(), Role::follower);
  EXPECT_EQ(p.core.state().vote, a);
  append(c, 2, Index{1}, Term{1}, {});
  EXPECT_EQ(p.core.commit(), Index{1});
  EXPECT_EQ(p.core.state().log.size(), 2u);
  EXPECT_FALSE(p.core.state().vote);
  const auto deadline = p.timer;
  auto bad = append(c, 2, Index{1}, Term{2}, {});
  EXPECT_NE(deadline.generation, p.timer.generation);
  EXPECT_FALSE(std::get<AppendReply>(find(bad, c).body).success);
  auto fixed = append(c, 2, Index{1}, Term{1}, {{Term{2}, put(3)}, {Term{2}, put(4)}});
  ASSERT_EQ(fixed.apply.size(), 2u);
  EXPECT_EQ(fixed.apply.at(0).entry.request, put(3));
  EXPECT_EQ(fixed.apply.at(1).entry.request, put(4));
  auto saved = p.core.state().log;
  EXPECT_TRUE(append(c, 2, Index{1}, Term{1}, {}).apply.empty());
  EXPECT_EQ(p.core.commit(), Index{3});
  auto conflict = append(b, 3, Index{0}, Term{0}, {{Term{3}, put(5)}});
  EXPECT_FALSE(std::get<AppendReply>(find(conflict, b).body).success);
  EXPECT_EQ(p.core.state().log, saved);
  auto stale = append(c, 2, Index{0}, Term{0}, {});
  EXPECT_EQ(find(stale, c).term, Term{3});
  EXPECT_FALSE(std::get<AppendReply>(find(stale, c).body).success);
}

TEST(Raft, NewLeaderNeedsCurrentTermAfterLostCommitNotification) {
  Peer x(a), y(b), z(c);
  auto election = round_trip(x, y, x.tick());
  round_trip(x, y, election);
  auto write = round_trip(x, y, x.propose(1));
  ASSERT_EQ(write.apply.size(), 1u);
  ASSERT_EQ(y.core.commit(), Index{0});
  // Lose the notification and let a member with the replicated write
  // win a higher term. Even a matching majority cannot advance it yet.
  auto beats = round_trip(y, x, y.tick());
  ASSERT_EQ(y.core.role(), Role::leader);
  round_trip(y, x, beats);
  round_trip(y, x, y.tick());
  EXPECT_EQ(y.core.commit(), Index{0});
  EXPECT_EQ(y.core.progress(a).match, Index{1});
  Request read{10, 1, kv::Get{"k"}};
  auto out = round_trip(y, x, y.run(Propose{group, b, read}));
  ASSERT_EQ(out.apply.size(), 2u);
  EXPECT_EQ(out.apply[0].entry.request, put(1));
  EXPECT_EQ(out.apply[1].entry.request, read);
  EXPECT_EQ(y.core.commit(), Index{2});
  auto repair = round_trip(y, z, beats);
  if (!repair.send.empty()) round_trip(y, z, repair);
  auto heartbeat = y.tick();
  round_trip(y, x, heartbeat);
  auto catchup = round_trip(y, z, heartbeat);
  if (!catchup.send.empty()) round_trip(y, z, catchup);
  EXPECT_EQ(x.core.commit(), Index{2});
  EXPECT_EQ(z.core.commit(), Index{2});
}

TEST(Raft, PriorTermNeedsCurrentTermAndProbeCorrelation) {
  Peer x(a), y(b), z(c);
  round_trip(x, y, x.tick());
  x.propose(1);
  x.rpc(c, 2, AppendReply{99, false});
  EXPECT_EQ(x.core.role(), Role::follower);
  EXPECT_FALSE(x.core.state().vote);
  EXPECT_TRUE(x.propose(2).send.empty());
  auto beats = round_trip(x, y, x.tick());
  EXPECT_EQ(x.core.progress(b).next, Index{2});
  EXPECT_EQ(x.core.progress(b).match, Index{0});
  auto rejection = find(y.run(find(beats, b)), a);
  auto repair = x.run(rejection);
  EXPECT_EQ(x.core.progress(b).next, Index{1});
  auto ack = find(y.run(find(repair, b)), a);
  x.run(ack);
  EXPECT_EQ(x.core.commit(), Index{0});
  EXPECT_EQ(x.core.progress(b).match, Index{1});
  auto current = x.propose(3);
  EXPECT_TRUE(x.run(rejection).send.empty());
  EXPECT_TRUE(x.run(ack).apply.empty());
  EXPECT_EQ(x.core.progress(b).next, Index{2});
  auto result = round_trip(x, y, current);
  ASSERT_EQ(result.apply.size(), 2u);
  EXPECT_EQ(result.apply.at(0).entry.request, put(1));
  EXPECT_EQ(result.apply.at(1).entry.request, put(3));
  round_trip(x, y, x.tick());
  EXPECT_EQ(y.core.commit(), Index{2});
  EXPECT_EQ(y.core.state().log, x.core.state().log);
  EXPECT_TRUE(x.run(ack).apply.empty());
  EXPECT_TRUE(x.run(find(z.run(find(beats, c)), a)).apply.empty());
}

TEST(Raft, StorageFailureSuppressesVotesAndAppend) {
  Peer x(a), y(b), z(c);
  x.ok = false;
  auto out = x.tick();
  EXPECT_TRUE(x.core.stopped());
  EXPECT_TRUE(out.send.empty());
  EXPECT_FALSE(out.arm);
  EXPECT_TRUE(x.tick().send.empty());
  auto requests = y.tick();
  z.ok = false;
  EXPECT_TRUE(z.run(find(requests, c)).send.empty());
  EXPECT_TRUE(z.core.stopped());
  Peer f(c);
  auto beats = round_trip(y, f, requests);
  round_trip(y, f, beats);
  f.ok = false;
  auto proposal = y.propose(1);
  EXPECT_TRUE(f.run(find(proposal, c)).send.empty());
  EXPECT_TRUE(f.core.stopped());
  EXPECT_EQ(y.core.commit(), Index{0});
}

TEST(Raft, RoundTripLongerThanHeartbeat) {
  Peer x(a), y(b);
  auto beats = round_trip(x, y, x.tick());
  auto first = find(y.run(find(beats, b)), a);
  x.propose(1);
  x.tick();
  x.tick();
  auto entries = x.run(first);
  auto ack = find(y.run(find(entries, b)), a);
  for (int i = 0; i < 3; ++i) {
    auto retransmit = std::get<Append>(find(x.tick(), b).body);
    EXPECT_EQ(retransmit.probe, std::get<AppendReply>(ack.body).probe);
    EXPECT_EQ(retransmit.entries.size(), 1u);
  }
  EXPECT_EQ(x.core.commit(), Index{0});
  EXPECT_EQ(x.run(ack).apply.size(), 1u);
  EXPECT_EQ(x.core.commit(), Index{1});
}

TEST(Raft, FiveHealAfterReplacementAndLateSuccess) {
  Peer x(a, five), y(b, five), z(c, five), u(d, five), v(e, five);
  auto campaign = x.tick();
  round_trip(x, y, campaign);
  auto beats = round_trip(x, z, campaign);
  for (Peer* p : {&y, &z, &u, &v}) round_trip(x, *p, beats);

  // Partition {a, b} from {c, d, e} and hold b's term 1 success in transit.
  auto pending = x.propose(1);
  auto delayed = find(y.run(find(pending, b)), a);
  auto retry = z.tick();
  round_trip(z, u, retry);
  auto elected = round_trip(z, v, retry);
  for (Peer* p : {&u, &v}) round_trip(z, *p, elected);
  auto newer = z.propose(2);
  round_trip(z, u, newer);
  auto result = round_trip(z, v, newer);
  ASSERT_EQ(result.apply.size(), 1u);
  EXPECT_EQ(result.apply.at(0).entry.request, put(2));

  // Healing delivers z's initial heartbeat first, then its current suffix.
  auto catchup = round_trip(z, y, elected);
  auto healed = y.run(find(catchup, b));
  ASSERT_EQ(healed.apply.size(), 1u);
  EXPECT_EQ(healed.apply.at(0).entry, result.apply.at(0).entry);
  EXPECT_TRUE(x.run(delayed).apply.empty());
  EXPECT_EQ(x.core.commit(), Index{0});
  auto repair = round_trip(z, x, elected);
  EXPECT_EQ(x.core.role(), Role::follower);
  auto recovered = x.run(find(repair, a));
  ASSERT_EQ(recovered.apply.size(), 1u);
  EXPECT_EQ(recovered.apply.at(0).entry, result.apply.at(0).entry);
  EXPECT_TRUE(x.run(delayed).apply.empty());

  auto sync = z.tick();
  for (Peer* p : {&u, &v}) {
    auto applied = p->run(find(sync, p->me));
    ASSERT_EQ(applied.apply.size(), 1u);
    EXPECT_EQ(applied.apply.at(0).entry, result.apply.at(0).entry);
  }
  for (Peer* p : {&x, &y, &u, &v}) {
    EXPECT_EQ(p->core.state().log, z.core.state().log);
    EXPECT_EQ(p->core.applied(), Index{1});
  }
}

TEST(Raft, PersistenceCannotReenterAndExceptionsStopCore) {
  Core core(group, a, three, []{return 0;},
            [&](Group, Node, const Persistent&) -> bool {
              EXPECT_THROW((void)core.step(Start{group, a}), std::logic_error);
              throw std::runtime_error("write failed");
            });
  auto start = core.step(Start{group, a});
  ASSERT_TRUE(start.arm);
  EXPECT_THROW((void)core.step(*start.arm), std::runtime_error);
  EXPECT_TRUE(core.stopped());
  EXPECT_TRUE(core.step(*start.arm).send.empty());
}
}  // namespace
}  // namespace egalis::raft
