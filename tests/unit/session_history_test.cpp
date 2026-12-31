#include "session_history.hpp"
#include <gtest/gtest.h>

namespace egalis::raft::history {
namespace {
using S = SessionStatus;
constexpr Group group{1};
SessionAttempt done(unsigned t, SessionAction action, SessionOutcome reply = {S::ok},
                    unsigned generation = 1, unsigned slot = 1) {
  return {group, {slot, generation, action}, t, t + 1, Outcome::completed, reply};
}
const auto open = done(1, OpenSession{});
const Operation put{1, kv::Put{"k", "v"}}, update{2, kv::Put{"k", "x"}};
const SessionOutcome written{S::ok, kv::PutResult{}};
SessionAttempt read(unsigned t, unsigned q, std::optional<std::string> result) {
  return done(t, Operation{q, kv::Get{"k"}}, {S::ok, kv::GetResult{result}});
}

TEST(SessionHistory, OriginalResultsConflictAndStaleRead) {
  auto first = done(3, put, written);
  auto second = done(5, update, written);
  auto retry = done(7, put, written);
  EXPECT_EQ(check_sessions({open, first, second, retry, read(9, 3, "v")}), Verdict::invalid);
  EXPECT_EQ(check_sessions({open, first, second, retry, read(9, 3, "x")}), Verdict::valid);
  EXPECT_EQ(check_sessions({open, first, done(5, Operation{1, kv::Get{"k"}}, {S::conflict})}),
            Verdict::valid);
  EXPECT_EQ(check_sessions({open, first, read(5, 1, "v")}), Verdict::invalid);
  EXPECT_EQ(check_sessions({open, read(3, 3, {}), done(5, put, written), read(7, 3, "v")}),
            Verdict::invalid);
}

TEST(SessionHistory, ConcurrentCasCannotBothSucceed) {
  auto win = done(3, Operation{1, kv::CompareAndSwap{"k", {}, "v"}},
                  {S::ok, kv::CasResult{true, {}}});
  win.ended = 7;
  auto other = win;
  other.request.action = Operation{2, kv::CompareAndSwap{"k", {}, "x"}};
  other.invoked = 4;
  other.ended = 6;
  EXPECT_EQ(check_sessions({open, win, other}), Verdict::invalid);
  other.reply = SessionOutcome{S::ok, kv::CasResult{false, "v"}};
  EXPECT_EQ(check_sessions({other, open, win}), Verdict::valid);
  EXPECT_EQ(check_sessions({open, win, other}, 1), Verdict::unknown);
}

TEST(SessionHistory, ReclaimOnlyCompletedPrefixAndKeepRetirementFence) {
  auto second = done(3, update, written);
  EXPECT_EQ(check_sessions({open, second, done(5, Ack{2})}), Verdict::invalid);
  EXPECT_EQ(check_sessions({open, second, done(5, Ack{2}, {S::gap})}), Verdict::valid);
  std::vector<SessionAttempt> calls{open, second, done(5, put, written), done(7, Ack{2}),
                                    done(9, put, {S::uncertain}), done(11, Expire{}),
                                    done(13, OpenSession{}, {S::ok}, 2), done(15, update, {S::uncertain})};
  EXPECT_EQ(check_sessions(calls), Verdict::valid);
  calls.back().reply = written;
  EXPECT_EQ(check_sessions(calls), Verdict::invalid);
}

TEST(SessionHistory, CarryAllPossibleStatesAndUnresolvedWrites) {
  for (auto outcome : {Outcome::pending, Outcome::unknown, Outcome::rejected}) {
    SessionAttempt lost{group, {1, 1, put}, 3, 4, outcome, {}};
    if (outcome == Outcome::pending) lost.ended.reset();
    SessionHistory oracle;
    ASSERT_EQ(oracle.extend({open, lost, read(5, 2, {})}), Verdict::valid);
    EXPECT_EQ(oracle.extend({read(7, 3, "v")}),
              outcome == Outcome::rejected ? Verdict::invalid : Verdict::valid);
  }
  SessionHistory h;
  ASSERT_EQ(h.extend({open, done(3, put, written)}), Verdict::valid);
  EXPECT_EQ(h.extend({read(4, 2, "v")}), Verdict::invalid);
}

TEST(SessionHistory, AForcedTimeoutCannotDisappearAcrossACut) {
  SessionAttempt lost{group, {1, 1, put}, 3, 4, Outcome::unknown, {}};
  SessionHistory h;
  ASSERT_EQ(h.extend({open, lost, read(5, 2, "v")}), Verdict::valid);
  EXPECT_EQ(h.extend({read(7, 3, {})}), Verdict::invalid);
}

TEST(SessionHistory, EquivalentRetriesDoNotExhaustDistinctStateLimit) {
  std::vector<SessionAttempt> calls;
  for (unsigned i = 1; i <= 6; ++i) {
    auto retry = done(i, OpenSession{});
    retry.ended = i + 6;
    calls.push_back(retry);
  }
  EXPECT_EQ(check_sessions(calls), Verdict::valid);
  EXPECT_EQ(check_sessions(calls, 10), Verdict::unknown);
}

TEST(SessionHistory, InterleavingsSurviveCutsAndLongSerialStreams) {
  SessionHistory h;
  auto one = done(3, put, written);
  one.ended = 8;
  ASSERT_EQ(h.extend({open, one, done(5, update, written)}), Verdict::valid);
  auto alternate = h;
  EXPECT_EQ(h.extend({read(9, 3, "x")}), Verdict::valid);
  EXPECT_EQ(alternate.extend({read(9, 3, "v")}), Verdict::valid);
  ASSERT_EQ(h.extend({done(11, Ack{3})}), Verdict::valid);
  for (unsigned q = 4; q <= 10003; ++q) {
    ASSERT_EQ(h.extend({read(4 * q, q, "x"), done(4 * q + 2, Ack{q})}), Verdict::valid);
  }
  EXPECT_EQ(h.extend({done(50000, put, written)}), Verdict::invalid);
}

TEST(SessionHistory, InconclusiveOrMalformedNeverPasses) {
  SessionHistory h;
  EXPECT_EQ(h.extend({open}, 0), Verdict::unknown);
  EXPECT_EQ(h.extend({open}), Verdict::unknown);
  EXPECT_EQ(check_sessions({open, open}), Verdict::invalid);
  auto missing = open;
  missing.reply.reset();
  EXPECT_EQ(check_sessions({missing}), Verdict::invalid);
  EXPECT_EQ(check({{group, session_entry({1, 1, put}), 1, 2, Outcome::completed, kv::PutResult{}}}),
            Verdict::invalid);
}
}  // namespace
}  // namespace egalis::raft::history
