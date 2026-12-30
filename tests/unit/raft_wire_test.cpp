#include "egalis/raft/loopback.hpp"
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

namespace egalis::raft::wire {
namespace {
TEST(MultiRaft, Endpoints) {
  loopback::Split pair{3,65530};
  EXPECT_EQ(pair.cluster(Group{1}).base, 65530u);
  EXPECT_EQ(pair.cluster(Group{2}).base, 65533u);
  EXPECT_THROW(pair.cluster(Group{3}), std::invalid_argument);
  EXPECT_THROW((loopback::Split{5,65527}), std::invalid_argument);
  EXPECT_THROW((loopback::Split{4,2000}), std::invalid_argument);
  EXPECT_THROW((loopback::Split{3,1023}), std::invalid_argument);
  EXPECT_THROW((loopback::Split{3,UINT32_MAX}), std::invalid_argument);
}

TEST(MultiRaft, UnsignedSplit) {
  EXPECT_EQ(partition(""), Group{1});
  for (unsigned i = 0; i < 256; ++i)
    EXPECT_EQ(partition(std::string(1, static_cast<char>(i)) + "z"), Group{i < 109 ? 1u : 2u});
}

TEST(MultiRaft, LayoutAndGroupFence) {
  const codec::Identity a{Group{1}, self, local.voters, Layout::split};
  const codec::Identity b{Group{2}, self, local.voters, Layout::split};
  const codec::Identity single{a.group, self, local.voters};
  const codec::Identity five{a.group, self, {Node{1}, self, Node{3}, Node{4}, Node{5}}, Layout::split};
  for (const auto& m : std::vector<Message>{Vote{Term{0}, Index{0}}, VoteReply{true}, AppendReply{1,true}}) {
    const Envelope e{a.group, Node{1}, self, Term{42}, m};
    auto bytes = encode(e, a);
    EXPECT_NO_THROW(decode(bytes, a));
    EXPECT_THROW(decode(bytes, single), std::invalid_argument);
    EXPECT_THROW(decode(bytes, b), std::invalid_argument);
    EXPECT_THROW(decode(bytes, five), std::invalid_argument);
    EXPECT_THROW(decode(encode(e), a), std::invalid_argument);
  }
  auto image = codec::encode(a, {});
  EXPECT_THROW(codec::decode(single, image), std::invalid_argument);
  EXPECT_THROW(codec::decode(b, image), std::invalid_argument);
  EXPECT_THROW(codec::decode(a, codec::encode(single, {})), std::invalid_argument);
}

TEST(MultiRaft, ChecksEveryKeyBeforeDispatchOrReplay) {
  const codec::Identity a{Group{1}, self, local.voters, Layout::split};
  const Request read{1,1,kv::Get{"left"}};
  const Entry entry{Term{1}, read};
  Snapshot snap{Index{1}, Term{1}, {}, {{{1,1}, {read.command, kv::GetResult{}}}}};
  for (const Frame& frame : std::vector<Frame>{
      Propose{a.group,self,read}, Response{a.group,self,Index{1},true,read,kv::GetResult{}},
      Envelope{a.group,Node{1},self,Term{1},Append{1,Index{0},Term{0},{entry,entry},Index{0}}},
      Envelope{a.group,Node{1},self,Term{1},InstallSnapshot{1,snap}}}) {
    auto bytes = encode(frame, a);
    EXPECT_NO_THROW(decode(bytes, a));
    bytes.at(bytes.rfind("left")) = 'z';
    EXPECT_THROW(decode(bytes, a), std::invalid_argument);
  }
  Persistent p{Term{1},{},{entry},snap.index,snap};
  EXPECT_EQ(codec::decode(a, codec::encode(a,p)), p);
  p.log.front().request = request;
  EXPECT_THROW(codec::encode(a,p), std::invalid_argument);
  p.log.clear();
  p.snapshot.cache.begin()->second.first = kv::Get{"z"};
  EXPECT_THROW(codec::encode(a,p), std::invalid_argument);
}
}
}
