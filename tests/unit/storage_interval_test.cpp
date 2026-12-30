#include "timing.hpp"
#include <gtest/gtest.h>
#include <stdexcept>

TEST(StorageIntervals, PropagatesFailureAndMarksBothLevels) {
  er10::Buffer buffer(2);
  er10::Binding active(buffer);
  EXPECT_THROW({
    er10::Interval publish(er10::Kind::publish, {});
    er10::Interval sync(er10::Kind::file_sync, {});
    throw std::runtime_error("sync");
  }, std::runtime_error);
  ASSERT_EQ(buffer.events().size(), 2u);
  EXPECT_NE(buffer.events()[0].error, 0);
  EXPECT_NE(buffer.events()[1].error, 0);
}
