#include "probe.hpp"
#include <gtest/gtest.h>
#include <unistd.h>

TEST(Observer, PassiveAndBounded) {
  int fds[2];
  ASSERT_EQ(pipe(fds), 0);
  er10::Buffer buffer(2);
  er10::Binding active(buffer);
  er10::Scratch scratch;
  scratch.add(fds[0], POLLIN, 19);
  scratch.sample(er10::Kind::before, {2, 0}, 77);
  EXPECT_EQ(write(fds[1], "x", 1), 1);
  scratch.sample(er10::Kind::after, {2, 0}, 77);
  pollfd p{fds[0], POLLIN, 0};
  EXPECT_EQ(poll(&p, 1, 0), 1);
  if (p.revents & POLLIN) {
    char c{};
    EXPECT_EQ(read(fds[0], &c, 1), 1);
    EXPECT_EQ(c, 'x');
  }
  close(fds[0]);
  close(fds[1]);
  ASSERT_EQ(buffer.events().size(), 2u);
  EXPECT_EQ(buffer.events()[0].result, 0);
  EXPECT_EQ(buffer.events()[1].result, POLLIN);
  EXPECT_EQ(buffer.events()[1].generation, 19u);
  EXPECT_EQ(buffer.events()[1].reference, 77u);
  for (int i=0; i<48; ++i) scratch.add(-1, POLLIN, 20+i);
  EXPECT_THROW(scratch.add(-1, POLLIN, 68), std::length_error);
}
