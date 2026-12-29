#include "egalis/raft/client.hpp"

#include <gtest/gtest.h>

namespace egalis::raft {
namespace {
constexpr Group g{1};
constexpr Node a{1}, b{2};
const Request create{1, 1, kv::CompareAndSwap{"k", std::nullopt, ""}};
const Request get{1, 2, kv::Get{"k"}};
const Request put{2, 1, kv::Put{"k", "v"}};

Apply at(unsigned i, Request request) {
  return {g, a, Index{i}, {Term{1}, request}};
}

TEST(RaftClient, CacheBothCasPathsAndGetAcrossInterveningWrites) {
  Application app(g, a);
  Request fail{1, 3, kv::CompareAndSwap{"k", "v", "wrong"}};
  const auto first = app.consume({at(1, create), at(2, get), at(3, fail), at(4, put)});
  ASSERT_EQ(first.size(), 4u);
  EXPECT_EQ(first[0].result, kv::Result(kv::CasResult{true, std::nullopt}));
  EXPECT_EQ(first[1].result, kv::Result(kv::GetResult{""}));
  EXPECT_EQ(first[2].result, kv::Result(kv::CasResult{false, ""}));
  EXPECT_EQ(first[3].result, kv::Result(kv::PutResult{}));
  auto retry = app.consume({at(5, create), at(6, get), at(7, fail)});
  ASSERT_EQ(retry.size(), 3u);
  for (unsigned i = 0; i < 3; ++i) {
    EXPECT_EQ(retry[i].request, first[i].request);
    EXPECT_EQ(retry[i].index, Index{i + 5});
    EXPECT_EQ(retry[i].group, g);
    EXPECT_EQ(retry[i].to, a);
    EXPECT_EQ(retry[i].result, first[i].result);
  }
  EXPECT_EQ(app.state().read("k"), "v");
  EXPECT_EQ(app.applied(), Index{7});
}

TEST(RaftClient, RejectIdentityReuseWithoutPoisoningOriginal) {
  Application app(g, a);
  auto replies = app.consume({at(1, put), at(2, {2, 1, kv::Put{"other", "x"}}),
                              at(3, {2, 1, kv::Put{"k", "x"}}), at(4, put)});
  ASSERT_EQ(replies.size(), 4u);
  EXPECT_FALSE(replies[1].result);
  EXPECT_FALSE(replies[2].result);
  EXPECT_EQ(replies[3].result, kv::Result(kv::PutResult{}));
  EXPECT_EQ(app.state().read("k"), "v");
  EXPECT_FALSE(app.state().read("other"));
  EXPECT_EQ(app.applied(), Index{4});
}

TEST(RaftClient, PreflightEntireBatchAndCompareDedupState) {
  Application app(g, a), peer(g, b), other(Group{2}, a);
  EXPECT_THROW((void)app.consume({at(1, put), at(3, get)}), std::invalid_argument);
  EXPECT_THROW((void)peer.consume({at(1, put)}), std::invalid_argument);
  EXPECT_THROW((void)other.consume({at(1, put)}), std::invalid_argument);
  EXPECT_EQ(app.applied(), Index{0});
  EXPECT_FALSE(app.state().read("k"));
  EXPECT_TRUE(app.equivalent(peer));
  EXPECT_FALSE(app.equivalent(other));
  (void)app.consume({at(1, get)});
  EXPECT_THROW((void)app.consume({at(1, get)}), std::invalid_argument);
  auto different = at(1, get);
  different.to = b;
  different.entry.request.sequence++;
  (void)peer.consume({different});
  EXPECT_FALSE(app.equivalent(peer));
}

TEST(RaftClient, ConsumeRealCommittedFollowerBatchOnly) {
  Core core(g, a, {a, b, Node{3}}, []{ return 0; }, [](auto, auto, const auto&){ return true; });
  Application app(g, a);
  (void)core.step(Start{g, a});
  Append append{1, Index{0}, Term{0}, {{Term{1}, create}, {Term{1}, get}}, Index{0}};
  EXPECT_TRUE(app.consume(core.step(Envelope{g, b, a, Term{1}, append}).apply).empty());
  append.commit = Index{2};
  auto replies = app.consume(core.step(Envelope{g, b, a, Term{1}, append}).apply);
  ASSERT_EQ(replies.size(), 2u);
  EXPECT_EQ(replies.back().result, kv::Result(kv::GetResult{""}));
  EXPECT_EQ(app.applied(), core.commit());
}
}  // namespace
}  // namespace egalis::raft
