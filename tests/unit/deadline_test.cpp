#include "deadline.hpp"
#include <gtest/gtest.h>

namespace {
using namespace std::chrono_literals;
using egalis::raft::loopback::Deadline;
using Time = Deadline::Time;

TEST(SplitDeadline, EarliestAcrossBothGroupsAndConnections) {
  const auto now = Time{}+1s;
  Deadline left(now+80ms), right(now+40ms);
  left.include(now+11ms);
  right.include(now+3ms+1ns);
  left.include(right.at());
  EXPECT_EQ(left.timeout(now), 4);
  EXPECT_EQ(left.timeout(now+1ns), 3);
  EXPECT_EQ(left.timeout(now+3ms), 1);
  EXPECT_EQ(left.timeout(now+3ms+1ns), 0);
}

TEST(SplitDeadline, InterruptOrSlowWorkDoesNotRestartWait) {
  const auto now = Time{}+500ms;
  Deadline wake(now+19ms);
  EXPECT_EQ(wake.timeout(now), 10);
  EXPECT_EQ(wake.timeout(now+12ms), 7);
  EXPECT_EQ(wake.timeout(now+20ms), 0);
  wake.include(now+1s);
  EXPECT_EQ(wake.timeout(now+20ms), 0);
}

TEST(SplitDeadline, BoundsShutdownAndAvoidsOverflow) {
  Deadline far(Time::max());
  EXPECT_EQ(far.timeout(Time::min()), 10);
  EXPECT_EQ(far.timeout(Time::max()-1ms), 1);
  EXPECT_EQ(far.timeout(Time::max()), 0);
  far.include(Time::min());
  EXPECT_EQ(far.timeout(Time::max()), 0);
}
}
