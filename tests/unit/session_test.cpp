#include "egalis/raft/session.hpp"
#include <gtest/gtest.h>
#include <limits>

namespace egalis::raft {
namespace {
using S = SessionStatus;
struct Sessions : testing::Test {
  SessionApplication app{Group{1}, Node{1}};
  SessionOutcome send(SessionAction action, std::uint64_t generation = 1, std::uint64_t slot = 1) {
    return app.consume(Group{1}, Node{1}, app.applied().next(), {slot, generation, action});
  }
};

TEST_F(Sessions, PrefixCannotCrossHolesOrReopenEvictedWrites) {
  ASSERT_EQ(send(OpenSession{}).status, S::ok);
  const Operation put{2, kv::Put{"k", "v"}};
  EXPECT_EQ(send(put).status, S::ok);
  EXPECT_EQ(send(Operation{3, kv::Get{"k"}}).status, S::ok);
  EXPECT_EQ(send(Ack{2}).status, S::gap);
  EXPECT_EQ(send(Operation{17, kv::Put{"k", "outside"}}).status, S::window);
  EXPECT_EQ(send(OpenSession{}).status, S::ok);
  EXPECT_EQ(send(Operation{2, kv::Get{"k"}}).status, S::conflict);
  EXPECT_EQ(send(Operation{1, kv::Put{"k", "later"}}).status, S::ok);
  EXPECT_EQ(send(put).status, S::ok);
  EXPECT_EQ(send(Ack{2}).status, S::ok);
  EXPECT_EQ(send(Ack{1}).status, S::ok);
  EXPECT_EQ(send(put).status, S::uncertain);
  EXPECT_EQ(app.read("k"), "later");
  EXPECT_EQ(send(Operation{18, kv::Get{"k"}}).status, S::ok);
  EXPECT_EQ(send(Operation{std::numeric_limits<std::uint64_t>::max(), kv::Get{"k"}}).status,
            S::window);
}

TEST_F(Sessions, ObservationsSurviveConcurrentChanges) {
  ASSERT_EQ(send(OpenSession{}).status, S::ok);
  Operation get{1, kv::Get{"a"}};
  Operation cas{2, kv::CompareAndSwap{"a", "x", "bad"}};
  auto miss = send(get);
  auto failure = send(cas);
  EXPECT_EQ(miss.result, kv::Result(kv::GetResult{std::nullopt}));
  EXPECT_EQ(failure.result, kv::Result(kv::CasResult{false, std::nullopt}));
  ASSERT_EQ(send(OpenSession{}, 1, 32).status, S::ok);
  EXPECT_EQ(send(Operation{1, kv::Put{"a", "x"}}, 1, 32).status, S::ok);
  EXPECT_EQ(send(get), miss);
  EXPECT_EQ(send(cas), failure);
  EXPECT_EQ(app.read("a"), "x");
}

TEST_F(Sessions, RetirementFencesDelayedControlsAndData) {
  const Operation write{1, kv::Put{"k", "old"}};
  EXPECT_EQ(send(OpenSession{}, 2).status, S::invalid);
  ASSERT_EQ(send(OpenSession{}).status, S::ok);
  EXPECT_EQ(send(OpenSession{}, 2).status, S::invalid);
  EXPECT_EQ(send(write).status, S::ok);
  EXPECT_EQ(send(Expire{}).status, S::ok);
  EXPECT_EQ(send(write).status, S::uncertain);
  EXPECT_EQ(send(OpenSession{}).status, S::uncertain);
  ASSERT_EQ(send(OpenSession{}, 2).status, S::ok);
  Operation fresh{1, kv::Put{"k", "new"}};
  ASSERT_EQ(send(fresh, 2).status, S::ok);
  EXPECT_EQ(send(Expire{}).status, S::uncertain);
  EXPECT_EQ(send(Ack{1}).status, S::uncertain);
  EXPECT_EQ(send(write).status, S::uncertain);
  EXPECT_EQ(send(fresh, 2).status, S::ok);
  EXPECT_EQ(app.read("k"), "new");
}

TEST_F(Sessions, ValidationAndRoutingPrecedeEffects) {
  SessionRequest open{1, 1, OpenSession{}};
  EXPECT_THROW(app.consume(Group{2}, Node{1}, Index{1}, open), std::invalid_argument);
  EXPECT_THROW(app.consume(Group{1}, Node{2}, Index{1}, open), std::invalid_argument);
  EXPECT_THROW(app.consume(Group{1}, Node{1}, Index{2}, open), std::invalid_argument);
  EXPECT_EQ(app.applied(), Index{0});
  EXPECT_EQ(send(OpenSession{}, 0).status, S::invalid);
  EXPECT_EQ(send(OpenSession{}, 1, 0).status, S::invalid);
  EXPECT_EQ(send(OpenSession{}, 1, 33).status, S::invalid);
  ASSERT_EQ(send(OpenSession{}).status, S::ok);
  EXPECT_EQ(send(Ack{0}).status, S::invalid);
  EXPECT_EQ(send(Operation{0, kv::Get{"a"}}).status, S::invalid);
  std::string large(4097, 'a');
  for (const kv::Command& cmd : std::vector<kv::Command>{
           kv::Get{large}, kv::Put{"k", large}, kv::CompareAndSwap{"k", large, ""},
           kv::CompareAndSwap{"k", {}, large}})
    EXPECT_EQ(send(Operation{1, cmd}).status, S::invalid);
  large.pop_back();
  EXPECT_EQ(send(Operation{1, kv::Put{large, large}}).status, S::ok);
}

TEST_F(Sessions, LiveCapacityStillAllowsUpdatesAndAck) {
  ASSERT_EQ(send(OpenSession{}).status, S::ok);
  for (unsigned i = 1; i <= 1024; ++i) {
    ASSERT_EQ(send(Operation{i, kv::Put{std::to_string(i), ""}}).status, S::ok);
    ASSERT_EQ(send(Ack{i}).status, S::ok);
  }
  Operation insert{1025, kv::CompareAndSwap{"new", {}, "bad"}};
  EXPECT_EQ(send(insert).status, S::capacity);
  EXPECT_EQ(send(Operation{1025, kv::Get{"new"}}).status, S::conflict);
  EXPECT_EQ(send(insert).status, S::capacity);
  EXPECT_EQ(send(Operation{1026, kv::Put{"new", "bad"}}).status, S::capacity);
  EXPECT_EQ(send(Operation{1027, kv::CompareAndSwap{"new", "x", "bad"}}).result,
            kv::Result(kv::CasResult{false, std::nullopt}));
  EXPECT_EQ(send(Operation{1028, kv::Put{"1", "updated"}}).status, S::ok);
  EXPECT_EQ(send(Ack{1028}).status, S::ok);
  EXPECT_FALSE(app.read("new"));
  EXPECT_EQ(app.read("1"), "updated");
}
}  // namespace
}  // namespace egalis::raft
