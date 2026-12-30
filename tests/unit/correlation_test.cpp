#include "correlation.hpp"
#include <gtest/gtest.h>

namespace {
using namespace egalis::raft;
const Request req{9, 3, egalis::kv::Put{"private", "value"}};
TEST(Correlation, ProbeDirectionAndAbsoluteRange) {
  Envelope packet{Group{2}, Node{1}, Node{3}, Term{8},
                  Append{44, Index{15}, Term{7}, {{Term{8}, req}}, Index{14}}};
  const auto key = er10::identify(packet);
  ASSERT_TRUE(key);
  EXPECT_EQ(key->first, 16u);
  EXPECT_EQ(key->index, 16u);
  EXPECT_EQ(key->leader, 1u);
  EXPECT_EQ(key->peer, 3u);
  EXPECT_EQ(key->probe, 44u);
  packet = {Group{2}, Node{3}, Node{1}, Term{8}, AppendReply{44, true}};
  const auto answer = er10::identify(packet);
  ASSERT_TRUE(answer);
  EXPECT_TRUE(answer->ack);
  EXPECT_EQ(answer->leader, key->leader);
  EXPECT_EQ(answer->peer, key->peer);
  EXPECT_EQ(answer->term, key->term);
  EXPECT_EQ(answer->probe, key->probe);
  packet.body = AppendReply{44, false};
  EXPECT_FALSE(er10::identify(packet));
  packet.body = Append{45, Index{16}, Term{8}, {}, Index{16}};
  auto heartbeat = er10::identify(packet);
  ASSERT_TRUE(heartbeat);
  EXPECT_GT(heartbeat->first, heartbeat->index);
  packet.body = Vote{Term{7}, Index{15}};
  EXPECT_FALSE(er10::identify(packet));
}

TEST(Correlation, DecisiveReplyTagsEveryNewlyAppliedPosition) {
  er10::Buffer b(4);
  er10::Binding active(b);
  Envelope ack{Group{1}, Node{2}, Node{1}, Term{8}, AppendReply{34, true}};
  Effects effects;
  const er10::Site site{1, static_cast<int>(Role::leader)};
  er10::decisions(ack, effects, site, 100, 200);
  EXPECT_TRUE(b.events().empty());
  effects.apply.push_back({Group{1}, Node{1}, Index{18}, {Term{8}, req}});
  effects.apply.push_back({Group{1}, Node{1}, Index{19}, {Term{8}, {9, 4, req.command}}});
  er10::decisions(ack, effects, site, 100, 200);
  er10::decisions(ack, effects, {1, 0}, 100, 200);
  ASSERT_EQ(b.events().size(), 2u);
  EXPECT_EQ(b.events()[0].key.client, 9u);
  EXPECT_EQ(b.events()[0].key.sequence, 3u);
  EXPECT_EQ(b.events()[1].key.index, 19u);
  EXPECT_EQ(b.events()[1].key.sequence, 4u);
  EXPECT_EQ(b.events()[1].key.probe, 34u);
  EXPECT_EQ(b.events()[1].begin, 100u);
  EXPECT_EQ(b.events()[1].end, 200u);
}
}
