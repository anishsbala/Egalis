#include "egalis/raft/wire.hpp"
#include <gtest/gtest.h>

namespace egalis::raft::wire {
namespace {
const Group group{42};
const Node self{2};
const Request request{9, 10, kv::CompareAndSwap{"x", {}, "y"}};
const Propose proposal{group, self, request};
const codec::Identity local{group, self, {Node{1}, self, Node{3}}};

TEST(RaftWire, RoundTripsAndRejectsBadRouting) {
  for (const Message& msg : std::vector<Message>{
         Vote{Term{0}, Index{0}}, VoteReply{true},
         Append{1, Index{0}, Term{0}, {{Term{1}, request}}, Index{0}},
         AppendReply{2, false}}) {
    const auto bytes = encode(Envelope{group, Node{1}, self, Term{1}, msg});
    EXPECT_EQ(encode(decode(bytes, local)), bytes);
  }
  for (const Frame& msg : std::vector<Frame>{proposal, Status{group, self},
         Response{group, self, Index{1}, true, request, kv::CasResult{true, {}}}}) {
    auto bytes = encode(msg);
    EXPECT_EQ(encode(decode(bytes, local)), bytes);
    EXPECT_THROW(decode(bytes, {Group{1}, self, local.voters}), std::invalid_argument);
    EXPECT_THROW(decode(bytes, {group, Node{1}, local.voters}), std::invalid_argument);
  }
  for (Node from : {self, Node{4}})
    EXPECT_THROW(decode(encode(Envelope{group, from, self, Term{1}, VoteReply{true}}), local),
                 std::invalid_argument);
}

TEST(RaftWire, RejectsMalformedPeerFields) {
  for (const auto& body : std::vector<Message>{
           Vote{Term{2}, Index{1}}, Vote{Term{0}, Index{1}}, AppendReply{0, true},
           Append{1, Index{capacity}, Term{1}, {{Term{1}, request}}, Index{0}},
           Append{1, Index{0}, Term{0}, {}, Index{capacity + 1}}}) {
    auto frame = encode(Envelope{group, Node{1}, self, Term{1}, body});
    EXPECT_THROW(decode(frame, local), std::invalid_argument);
  }
  auto frame = encode(Envelope{group, Node{1}, self, Term{1}, VoteReply{true}});
  for (std::size_t i : {31, 39, 47, 55, 63}) {
    auto corrupt = frame;
    corrupt[i] = static_cast<char>(i == 63 || i == 39 ? 100 : 0);
    EXPECT_THROW(decode(corrupt, local), std::invalid_argument);
  }
}

TEST(RaftWire, SnapshotAndReplayBounds) {
  Snapshot s{Index{1}, Term{1}, {{"x","y"}},
             {{{9,10}, {request.command, kv::CasResult{true,{}}}}}};
  auto bytes = encode(Envelope{group, Node{1}, self, Term{2}, InstallSnapshot{2, s}});
  EXPECT_EQ(encode(decode(bytes, local)), bytes);
  Persistent image{Term{2}, {}, {}, s.index, s};
  image.log.assign(capacity, Entry{Term{1}, request});
  EXPECT_THROW(validate(image), std::invalid_argument);
  image.log.pop_back();
  EXPECT_NO_THROW(validate(image));
  image.snapshot.index = Index{capacity + 1};
  EXPECT_THROW(validate(image), std::invalid_argument);
}

TEST(RaftWire, FramingAndResourceBounds) {
  auto bytes = encode(proposal);
  EXPECT_EQ(length(bytes.substr(0,8)), bytes.size() - 8);
  for (std::size_t i = 0; i < bytes.size(); ++i)
    EXPECT_THROW(decode(bytes.substr(0,i), local), std::invalid_argument);
  EXPECT_THROW(decode(bytes + "x", local), std::invalid_argument);
  bytes[15] ^= 1;
  EXPECT_THROW(decode(bytes, local), std::invalid_argument);
  EXPECT_THROW(length(std::string(8, 'x')), std::invalid_argument);
  auto bad = proposal;
  bad.request.command = kv::Get{std::string(129, 'a')};
  EXPECT_THROW(encode(bad), std::invalid_argument);
  Persistent image;
  image.term = Term{1};
  image.log.push_back({Term{1}, bad.request});
  EXPECT_THROW(validate(image), std::invalid_argument);
  image.log.assign(capacity, Entry{Term{1}, request});
  EXPECT_NO_THROW(validate(image));
  image.log.push_back({Term{1}, request});
  EXPECT_THROW(validate(image), std::invalid_argument);
}
}
}  // namespace egalis::raft::wire
