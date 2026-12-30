#include "timing.hpp"
#include <gtest/gtest.h>

namespace {
using namespace er10;
TEST(TransitionTiming, SeparatesCorePublicationAndReplies) {
  Buffer b(8);
  Binding active(b);
  const Site site{1, 2};
  auto n = measured(Kind::core, site, 3, [&] {
    Interval publication(Kind::publish, site);
    return 5;
  });
  auto replies = measured(Kind::apply, site, n, [] { return 2; });
  for (int i = 0; i < replies; ++i) {
    Interval reply(Kind::reply, site);
  }
  ASSERT_EQ(b.events().size(), 5u);
  auto e = b.events();
  EXPECT_EQ(e[0].kind, Kind::publish);
  EXPECT_EQ(e[1].kind, Kind::core);
  EXPECT_EQ(e[1].result, 3);
  EXPECT_LE(e[1].begin, e[0].begin);
  EXPECT_GE(e[1].end, e[0].end);
  EXPECT_LE(e[1].end, e[2].begin);
  EXPECT_EQ(e[2].result, 5);
  EXPECT_EQ(e[2].kind, Kind::apply);
  EXPECT_LE(e[2].end, e[3].begin);
  EXPECT_EQ(e[3].kind, Kind::reply);
  EXPECT_EQ(e[4].kind, Kind::reply);
}

TEST(TransitionTiming, RecordsOnlyPositiveSocketProgress) {
  Buffer b(3);
  Binding active(b);
  for (int n : {-1, 0, 7}) {
    auto result = transfer(Kind::read, {2, 0}, 14, [&] { errno = EAGAIN; return n; });
    const int saved = errno;
    EXPECT_EQ(saved, EAGAIN);
    EXPECT_EQ(result, n);
  }
  ASSERT_EQ(b.events().size(), 3u);
  EXPECT_EQ(b.events()[0].error, EAGAIN);
  EXPECT_EQ(b.events()[0].bytes, 0u);
  EXPECT_EQ(b.events()[1].error, 0);
  EXPECT_EQ(b.events()[1].bytes, 0u);
  EXPECT_EQ(b.events()[2].bytes, 7u);
  EXPECT_EQ(b.events()[2].requested, 14);
}
}
