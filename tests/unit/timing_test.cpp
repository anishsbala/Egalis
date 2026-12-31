#include "timing.hpp"
#include <gtest/gtest.h>
#ifdef __linux__
#include <poll.h>
#include <unistd.h>
#endif

namespace {
using namespace er10;
TEST(Timing, DeadlineWinsOverReadinessAndNormalClosure) {
  Buffer b(6);
  Binding active(b);
  using Clock = std::chrono::steady_clock;
  const auto due = Clock::now();
  for (const int mask : {0, 1, 1}) {
    const bool expired = b.events().size() < 4;
    Interval turn(Kind::turn, {1, 2});
    if (mask) turn.event.result |= 2;
    Interval service(Kind::service, {1, 2}, mask ? now() : 0);
    service.event.requested = mask;
    EXPECT_EQ(check_expiry(expired ? due : due-Clock::duration{1}, due, turn), expired);
  }
  ASSERT_EQ(b.events().size(), 6u);
  for (unsigned i = 0; i < 6; i += 2) {
    const auto& service = b.events()[i];
    const auto& turn = b.events()[i+1];
    EXPECT_EQ(turn.result, i == 0 ? 4 : (i == 2 ? 6 : 2));
    EXPECT_LE(turn.begin, service.begin);
    EXPECT_GE(turn.end, service.end);
    EXPECT_EQ(service.reference == 0, i == 0);
  }
}

TEST(Timing, SeparatesTimeoutOvershootAndServiceDelay) {
  Event timeout{.begin=100, .end=5500100, .kind=Kind::poll, .requested=5};
  EXPECT_EQ(overshoot(timeout), 500000u);
  timeout.result = 1;
  EXPECT_EQ(overshoot(timeout), 0u);
  timeout.result = -1;
  EXPECT_EQ(overshoot(timeout), 0u);
  EXPECT_EQ(lateness(5, 6), 0u);
  EXPECT_EQ(lateness(9, 6), 3u);
}

TEST(Timing, InterruptedAndFailedCallsRemainSingleAttempts) {
  Buffer b(2);
  Binding active(b);
  int calls{};
  for (const auto error : {EINTR, EBADF}) {
    auto r = measure_poll(Kind::poll, {2, 1}, 5, [&] {
      ++calls;
      errno = error;
      return -1;
    });
    const int saved = errno;
    EXPECT_EQ(saved, error);
    EXPECT_EQ(r.result, -1);
    EXPECT_EQ(r.error, error);
  }
  ASSERT_EQ(b.events().size(), 2u);
  EXPECT_EQ(calls, 2);
  EXPECT_EQ(b.events()[0].site.group, 2u);
  EXPECT_EQ(b.events()[1].requested, 5);
}

#ifdef __linux__
TEST(Timing, NonConsumingReadyAndEmptyPoll) {
  Buffer b(2);
  Binding active(b);
  int pipefd[2];
  ASSERT_EQ(pipe(pipefd), 0);
  pollfd p{pipefd[0], POLLIN, 0};
  EXPECT_EQ(measure_poll(Kind::client_poll, {}, 0, [&]{ return poll(&p, 1, 0); }).result, 0);
  EXPECT_EQ(write(pipefd[1], "a", 1), 1);
  EXPECT_EQ(measure_poll(Kind::poll, {}, 5, [&]{ return poll(&p, 1, 5); }).result, 1);
  EXPECT_TRUE(p.revents & POLLIN);
  EXPECT_EQ(poll(&p, 1, 0), 1);
  close(pipefd[0]);
  close(pipefd[1]);
  EXPECT_EQ(b.histogram(Kind::client_poll).count, 1u);
  EXPECT_EQ(b.histogram(Kind::poll).count, 1u);
}
#endif
}
