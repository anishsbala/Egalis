#include "observe.hpp"
#include <gtest/gtest.h>
#include <cerrno>
#include <type_traits>

namespace {
using namespace er10;
static_assert(!std::is_move_constructible_v<Buffer> && !std::is_move_assignable_v<Buffer>);
static_assert(!std::is_copy_constructible_v<Buffer> && !std::is_copy_assignable_v<Buffer>);

TEST(Observation, InvalidIntervalsCannotPolluteDistributions) {
  Buffer b(1);
  b.record({.begin=2, .end=1});
  b.record({.kind=Kind::count});
  EXPECT_TRUE(b.events().empty());
  EXPECT_EQ(b.lost(), 2u);
  EXPECT_EQ(b.histogram(Kind::poll).count, 0u);
}

TEST(Observation, PreservesFirstRecordsAndCountsLoss) {
  Buffer b(2);
  const auto* storage = b.events().data();
  for (unsigned i = 1; i <= 5; ++i)
    b.record({.begin=i, .end=i+1, .kind=Kind::poll});
  EXPECT_EQ(b.events().data(), storage);
  ASSERT_EQ(b.events().size(), 2u);
  EXPECT_EQ(b.events()[1].begin, 2u);
  EXPECT_EQ(b.lost(), 3u);
  EXPECT_EQ(b.histogram(Kind::poll).count, 5u);
  EXPECT_EQ(b.histogram(Kind::turn).count, 0u);
}

TEST(Observation, SeparatesZeroPowersOfTwoAndOverflow) {
  Histogram h;
  for (auto n : {0u, 1u, 2u, 3u, 4u, 0x80000000u, 0xffffffffu})
    h.add(n);
  h.add(UINT64_MAX);
  EXPECT_EQ(h.bins[0], 1u);
  EXPECT_EQ(h.bins[1], 1u);
  EXPECT_EQ(h.bins[2], 2u);
  EXPECT_EQ(h.bins[3], 1u);
  EXPECT_EQ(h.bins[32], 2u);
  EXPECT_EQ(h.overflow, 1u);
  EXPECT_EQ(h.maximum, UINT64_MAX);
  EXPECT_EQ(h.count, 8u);
}

TEST(Observation, NoSinkAndNestedRoutingPreserveErrno) {
  Buffer outer(1), inner(1);
  errno = EINTR;
  emit({});
  {
    Binding active(outer);
    { Binding nested(inner); emit({}); }
    emit({});
  }
  emit({});
  const auto error = errno;
  EXPECT_EQ(error, EINTR);
  EXPECT_EQ(inner.lost() + outer.lost(), 0u);
  EXPECT_EQ(inner.events().size(), 1u);
  EXPECT_EQ(outer.events().size(), 1u);
}

TEST(Observation, ClockCalibrationIsIsolatedAndMonotonic) {
  Buffer b(1);
  Binding active(b);
  const auto start = now();
  errno = EIO;
  const auto c = calibrate();
  const auto finish = now();
  const auto error = errno;
  EXPECT_EQ(error, EIO);
  EXPECT_GE(finish, start);
  EXPECT_GT(c.resolution_ns, 0u);
  EXPECT_EQ(c.pairs.count, 1024u);
  EXPECT_LE(c.pairs.maximum, finish-start);
  EXPECT_TRUE(b.events().empty());
}
}
