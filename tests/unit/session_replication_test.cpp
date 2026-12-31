#include "egalis/raft/session.hpp"
#include "egalis/raft/client.hpp"
#include "egalis/raft/wire.hpp"
#include <gtest/gtest.h>

namespace egalis::raft {
namespace {
constexpr Group group{1};
constexpr Node a{1}, b{2}, c{3};
const std::vector<Node> voters{a, b, c};

Persistent initial() {
  Persistent p;
  p.profile = Profile::sessions;
  return p;
}

Envelope to(const Effects& effects, Node target) {
  for (const auto& rpc : effects.send) if (rpc.to == target) return rpc;
  throw std::logic_error("missing session message");
}

struct Member {
  Persistent disk;
  bool available = true;
  Core core;
  SessionApplication app;
  Timer timer;
  std::vector<SessionOutcome> replies;

  explicit Member(Node self, Persistent image = initial())
      : disk(std::move(image)),
        core(group, self, voters, [] { return 0; },
             [this](Group, Node, const Persistent& state) {
               if (!available) return false;
               disk = state;
               return true;
             }, disk),
        app(group, self), timer{group, self, 0, 0} {
    step(Start{group, self});
  }

  Effects step(const Event& e) {
    auto out = core.step(e);
    if (out.arm) timer = *out.arm;
    for (const auto& effect : out.apply) {
      EXPECT_LE(effect.index, disk.commit);
      replies.push_back(app.consume(effect));
    }
    return out;
  }

  Effects round(Member& peer, Effects sent) {
    auto rpc = to(sent, peer.timer.to);
    EXPECT_EQ(rpc.profile, Profile::sessions);
    return step(to(peer.step(rpc), timer.to));
  }

  void elect(Member& peer) {
    auto elected = round(peer, step(timer));
    ASSERT_EQ(core.role(), Role::leader);
    round(peer, elected);
  }

  Effects propose(SessionAction action, std::uint64_t generation = 1) {
    return step(Propose{group, timer.to, session_entry({1, generation, action})});
  }
};

TEST(SessionReplication, LostReplyReelectionAndRecoveryPreserveFences) {
  Member first(a), second(b);
  first.elect(second);
  const Operation original{1, kv::Put{"k", "old"}};
  for (SessionAction action : std::vector<SessionAction>{
           OpenSession{}, original, Operation{2, kv::Put{"k", "new"}}, Ack{2}}) {
    auto sent = first.propose(action);
    EXPECT_TRUE(sent.apply.empty());
    ASSERT_EQ(first.round(second, sent).apply.size(), 1u);
  }
  // The final commit notification was lost. A new leader must apply the
  // inherited acknowledgment before it can execute the delayed retry.
  EXPECT_EQ(second.disk.commit, Index{3});
  second.elect(first);
  auto decided = second.round(first, second.propose(original));
  ASSERT_EQ(decided.apply.size(), 2u);
  EXPECT_EQ(second.replies.back().status, SessionStatus::uncertain);
  EXPECT_EQ(second.app.read("k"), "new");
  second.step(Compact{group, b});
  EXPECT_EQ(second.disk.log.size(), 5u);
  Member rebooted(b, second.disk);
  ASSERT_EQ(rebooted.replies.size(), 5u);
  EXPECT_EQ(rebooted.replies.back().status, SessionStatus::uncertain);
  EXPECT_EQ(rebooted.app.read("k"), "new");
}

TEST(SessionReplication, RetainReferenceCeilingUntilReclamationIsSafe) {
  auto image = initial();
  image.term = Term{1};
  image.log.resize(512, Entry{Term{1}, session_entry({1, 1, OpenSession{}})});
  Member leader(a, image), follower(b, image);
  leader.elect(follower);
  EXPECT_TRUE(leader.propose(Operation{1, kv::Get{"k"}}).send.empty());
  EXPECT_EQ(leader.core.state().log.size(), 512u);
  auto extra = image.log.back();
  follower.step(Envelope{group, a, b, Term{2},
                         Append{2, Index{512}, Term{1}, {extra}, Index{0}}, Profile::sessions});
  EXPECT_EQ(follower.core.state().log.size(), 512u);
  image.log.push_back(extra);
  EXPECT_THROW(Member(a, image), std::invalid_argument);
}

TEST(SessionReplication, RetiredGenerationCannotAffectSuccessorOnReplay) {
  Member leader(a), follower(b);
  leader.elect(follower);
  auto submit = [&](SessionAction action, unsigned generation) {
    return leader.round(follower, leader.propose(action, generation)).apply.size();
  };
  ASSERT_EQ(submit(OpenSession{}, 1), 1u);
  ASSERT_EQ(submit(Expire{}, 1), 1u);
  ASSERT_EQ(submit(OpenSession{}, 2), 1u);
  ASSERT_EQ(submit(Operation{1, kv::Put{"k", "new"}}, 2), 1u);
  ASSERT_EQ(submit(Operation{2, kv::Put{"k", "late"}}, 1), 1u);
  Member restarted(a, leader.disk);
  ASSERT_EQ(restarted.replies.size(), 5u);
  EXPECT_EQ(restarted.replies.back().status, SessionStatus::uncertain);
  EXPECT_EQ(restarted.app.read("k"), "new");
}

TEST(SessionReplication, FailedCommitCannotReleaseApplication) {
  Member leader(a), follower(b);
  leader.elect(follower);
  auto open = leader.propose(OpenSession{});
  leader.available = false;
  auto out = leader.round(follower, open);
  EXPECT_TRUE(leader.core.stopped());
  EXPECT_TRUE(out.apply.empty());
  EXPECT_TRUE(out.send.empty());
  EXPECT_EQ(leader.disk.commit, Index{0});
  Member rebooted(a, leader.disk);
  EXPECT_TRUE(rebooted.replies.empty());
}

TEST(SessionReplication, RejectMixedProfilesAndLegacySerialization) {
  Member leader(a), follower(b);
  leader.elect(follower);
  const Request old{1, 1, kv::Get{"x"}};
  EXPECT_TRUE(leader.step(Propose{group, a, old}).send.empty());
  EXPECT_TRUE(leader.disk.log.empty());
  const auto term = leader.disk.term;
  leader.step(Envelope{group, b, a, term.next(), Vote{Term{0}, Index{0}}});
  EXPECT_EQ(leader.core.role(), Role::leader);
  EXPECT_EQ(leader.disk.term, term);
  auto sent = leader.propose(OpenSession{});
  auto rpc = to(sent, b);
  EXPECT_THROW(wire::encode(Envelope{group, a, b, term, Vote{Term{0}, Index{0}},
                                     Profile::sessions}), std::invalid_argument);
  EXPECT_THROW(codec::encode({group, a, voters}, initial()), std::invalid_argument);
  Persistent malformed;
  malformed.term = term;
  malformed.log.push_back({term, session_entry({1, 1, Operation{1, kv::Get{"x"}}})});
  EXPECT_THROW(codec::encode({group, a, voters}, malformed), std::invalid_argument);
  EXPECT_THROW(wire::encode(rpc), std::invalid_argument);
  EXPECT_THROW(wire::encode(Propose{group, a, session_entry({1, 1, Operation{1, kv::Get{"x"}}})}),
               std::invalid_argument);
  EXPECT_THROW(codec::encode({group, a, voters}, leader.disk), std::invalid_argument);
  EXPECT_THROW(wire::validate(initial()), std::invalid_argument);
  auto mixed = leader.disk;
  mixed.profile = Profile::reference;
  EXPECT_THROW(Member(a, mixed), std::invalid_argument);
  std::get<Append>(rpc.body).entries.front().request = old;
  follower.step(rpc);
  EXPECT_TRUE(follower.disk.log.empty());
  Application legacy(group, a);
  EXPECT_THROW((void)legacy.consume({{group, a, Index{1}, leader.disk.log.front()}}),
               std::invalid_argument);
}
}  // namespace
}  // namespace egalis::raft
