#include "egalis/raft/session.hpp"
#include "session_format.hpp"
#include <gtest/gtest.h>

namespace egalis::raft {
namespace {
constexpr Group group{1};
constexpr Node a{1}, b{2}, c{3};
const std::vector<Node> voters{a, b, c};
using S = SessionStatus;

struct SessionImage : testing::Test {
  SessionApplication app{group, a};
  SessionOutcome apply(SessionAction action, std::uint64_t slot = 1) {
    return app.consume(group, a, app.applied().next(), {slot, 1, action});
  }
};

TEST_F(SessionImage, PreserveEvictedKVRetiredFencesAndOriginalResults) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  ASSERT_EQ(apply(Operation{1, kv::Put{"key", "v"}}).status, S::ok);
  ASSERT_EQ(apply(Ack{1}).status, S::ok);
  Operation read{3, kv::Get{"key"}};
  Operation fail{2, kv::CompareAndSwap{"key", "x", "bad"}};
  auto result = apply(read);
  auto failed = apply(fail);
  ASSERT_EQ(apply(OpenSession{}, 2).status, S::ok);
  ASSERT_EQ(apply(Operation{1, kv::Put{"key", "x"}}, 2).status, S::ok);
  ASSERT_EQ(apply(Expire{}, 2).status, S::ok);
  const auto image = app.snapshot(Term{2}, voters);
  EXPECT_FALSE(valid_snapshot(image));
  SessionApplication follower(group, b);
  follower.restore(image, voters);
  EXPECT_EQ(follower.snapshot(Term{2}, voters), image);
  auto retry = [&](SessionAction action, unsigned slot = 1) {
    return follower.consume(group, b, follower.applied().next(), {slot, 1, action});
  };
  EXPECT_EQ(retry(read), result);
  EXPECT_EQ(retry(fail), failed);
  EXPECT_EQ(retry(Operation{1, kv::Put{"key", "v"}}).status, S::uncertain);
  EXPECT_EQ(retry(OpenSession{}, 2).status, S::uncertain);
  EXPECT_EQ(follower.read("key"), "x");
  EXPECT_THROW(follower.restore(image, voters), std::invalid_argument);
}

TEST_F(SessionImage, RejectForeignDamagedOrMixedBeforeMutation) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  ASSERT_EQ(apply(Operation{1, kv::Put{"z", "x"}}).status, S::ok);
  auto image = app.snapshot(Term{2}, voters);
  SessionApplication target(group, b);
  EXPECT_THROW(target.restore(image, voters, true), std::invalid_argument);
  EXPECT_THROW(target.restore(image, {a, b, Node{4}}), std::invalid_argument);
  EXPECT_THROW(SessionApplication(Group{2}, b).restore(image, voters), std::invalid_argument);
  auto bad = image;
  bad.values.emplace("k", "v");
  EXPECT_THROW(target.restore(bad, voters), std::invalid_argument);
  bad = image;
  bad.term = Term{3};
  EXPECT_THROW(target.restore(bad, voters), std::invalid_argument);
  bad = image;
  bad.session_image.at(7) ^= 1;
  EXPECT_THROW(target.restore(bad, voters), std::invalid_argument);
  bad = image;
  bad.session_image.pop_back();
  EXPECT_THROW(target.restore(bad, voters), std::invalid_argument);
  EXPECT_EQ(target.applied(), Index{0});
  EXPECT_FALSE(target.read("z"));
  target.restore(image, voters);
  EXPECT_EQ(target.read("z"), "x");
}

TEST_F(SessionImage, RecomputedChecksumCannotAuthorizeImpossibleFences) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  auto image = app.snapshot(Term{1}, voters);
  // Header, group, position, term, voter count, three voters, KV count,
  // slot count, then generation, active, floor and result count.
  for (unsigned word : {9u, 10u, 11u, 12u, 13u}) {
    auto bad = image;
    auto& bytes = bad.session_image;
    bytes.at(8 * word + 7) = 99;
    bytes.resize(bytes.size() - 8);
    codec::Writer crc;
    crc.number(codec::crc(bytes));
    bytes += crc.bytes();
    SessionApplication target(group, b);
    EXPECT_THROW(target.restore(bad, voters), std::invalid_argument);
    EXPECT_EQ(target.applied(), Index{0});
  }
}

TEST_F(SessionImage, RejectValueWithoutAPossibleWriter) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  ASSERT_EQ(apply(Operation{1, kv::Put{"k", "only-writer"}}).status, S::ok);
  auto s = app.snapshot(Term{1}, voters);
  auto& bytes = s.session_image;
  auto first = bytes.find("only-writer");
  ASSERT_NE(first, std::string::npos);
  bytes[first] = 'x';
  bytes.resize(bytes.size() - 8);
  codec::Writer crc;
  crc.number(codec::crc(bytes));
  bytes += crc.bytes();
  SessionApplication target(group, b);
  EXPECT_THROW(target.restore(s, voters), std::invalid_argument);
  EXPECT_FALSE(target.read("k"));
}

TEST_F(SessionImage, RejectSelfJustifyingCasWithoutAnEarlierWriter) {
  codec::Writer w;
  for (auto n : std::vector<std::uint64_t>{0x4547414c534e5001ULL, 1, 3, 1, 3, 1, 2, 3, 1})
    w.number(n);
  w.string("k");
  w.string("x");
  for (unsigned n : {32, 1, 1, 0, 2, 1}) w.number(n);
  w.command(kv::CompareAndSwap{"k", "v", "v"});
  w.number(0);
  w.result(kv::CasResult{true, "v"});
  // Balance alone passes. No write can seed the conditional v -> v cycle.
  w.number(2);
  w.command(kv::Put{"k", "x"});
  w.number(0);
  w.result(kv::PutResult{});
  for (unsigned n = 0; n < 31 * 4; ++n) w.number(0);
  w.number(codec::crc(w.bytes()));
  Snapshot forged{Index{3}, Term{1}, {}, {}, w.bytes()};
  EXPECT_THROW(app.restore(forged, voters), std::invalid_argument);
  EXPECT_EQ(app.applied(), Index{0});
}

TEST_F(SessionImage, RejectTwoExchangesSpendingOneObservedValue) {
  codec::Writer w;
  for (auto n : std::vector<std::uint64_t>{0x4547414c534e5001ULL, 1, 4, 1, 3, 1, 2, 3, 1})
    w.number(n);
  w.string("k");
  w.string("y");
  for (unsigned n : {32, 1, 1, 0, 3, 1}) w.number(n);
  w.command(kv::Put{"k", "v"});
  w.number(0);
  w.result(kv::PutResult{});
  unsigned sequence = 1;
  for (auto desired : {"x", "y"}) {
    w.number(++sequence);
    w.command(kv::CompareAndSwap{"k", "v", desired});
    w.number(0);
    w.result(kv::CasResult{true, "v"});
  }
  for (unsigned n = 0; n < 31 * 4; ++n) w.number(0);
  w.number(codec::crc(w.bytes()));
  Snapshot forged{Index{4}, Term{1}, {}, {}, w.bytes()};
  EXPECT_THROW(app.restore(forged, voters), std::invalid_argument);
}

TEST_F(SessionImage, RetainedCasChainMayBeginAtAnEvictedWrite) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  ASSERT_EQ(apply(Operation{1, kv::Put{"k", "v"}}).status, S::ok);
  ASSERT_EQ(apply(Ack{1}).status, S::ok);
  ASSERT_EQ(apply(Operation{3, kv::CompareAndSwap{"k", "v", "x"}}).status, S::ok);
  ASSERT_EQ(apply(Operation{2, kv::CompareAndSwap{"k", "x", "v"}}).status, S::ok);
  SessionApplication target(group, b);
  target.restore(app.snapshot(Term{1}, voters), voters);
  EXPECT_EQ(target.read("k"), "v");
}

TEST_F(SessionImage, NeverRollBackCommittedKeysOrFences) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  ASSERT_EQ(apply(Operation{1, kv::Put{"k", "v"}}).status, S::ok);
  SessionApplication unrelated(group, b);
  for (unsigned i = 1; i <= 5; ++i)
    (void)unrelated.consume(group, b, Index{i}, {1, 1, OpenSession{}});
  EXPECT_THROW(app.restore(unrelated.snapshot(Term{1}, voters), voters), std::invalid_argument);
  EXPECT_EQ(app.read("k"), "v");
  ASSERT_EQ(apply(Ack{1}).status, S::ok);
  (void)unrelated.consume(group, b, Index{6}, {1, 1, Operation{1, kv::Put{"k", "v"}}});
  EXPECT_THROW(app.restore(unrelated.snapshot(Term{1}, voters), voters), std::invalid_argument);
  EXPECT_EQ(apply(Operation{1, kv::Put{"k", "v"}}).status, S::uncertain);
}

TEST_F(SessionImage, CacheCapacityRefusalAcrossRestore) {
  ASSERT_EQ(apply(OpenSession{}).status, S::ok);
  for (unsigned q = 1; q <= 1024; ++q) {
    ASSERT_EQ(apply(Operation{q, kv::Put{std::to_string(q), ""}}).status, S::ok);
    ASSERT_EQ(apply(Ack{q}).status, S::ok);
  }
  Operation full{1025, kv::Put{"extra", "value"}};
  ASSERT_EQ(apply(full).status, S::capacity);
  SessionApplication target(group, b);
  target.restore(app.snapshot(Term{2}, voters), voters);
  EXPECT_EQ(target.consume(group, b, target.applied().next(), {1, 1, full}).status, S::capacity);
  EXPECT_FALSE(target.read("extra"));
}
}  // namespace
}  // namespace egalis::raft
