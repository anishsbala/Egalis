#include "capture.hpp"
#include <gtest/gtest.h>
#include <sstream>
#include <thread>

TEST(Capture, WorkerIsolationAndDeferredOutput) {
  er10::Capture main(4), worker(4);
  std::ostringstream out;
  {
    er10::Binding bind(main.buffer);
    std::thread task([&] {
      er10::Binding own(worker.buffer);
      er10::emit({.begin=4, .end=5, .kind=er10::Kind::poll});
      worker.stop();
    });
    er10::emit({.begin=2, .end=3, .kind=er10::Kind::turn});
    task.join();
  }
  EXPECT_TRUE(out.str().empty());
  EXPECT_THROW(main.write(out, 1, 0), std::logic_error);
  main.stop();
  main.write(out, 1, 0);
  worker.write(out, 1, 1);
  EXPECT_NE(out.str().find("E turn 2 3 "), std::string::npos);
  EXPECT_NE(out.str().find("E poll 4 5 "), std::string::npos);
  ASSERT_EQ(main.buffer.events().size(), 1u);
  ASSERT_EQ(worker.buffer.events().size(), 1u);
  EXPECT_EQ(main.buffer.events()[0].kind, er10::Kind::turn);
  EXPECT_EQ(worker.buffer.events()[0].kind, er10::Kind::poll);
}

TEST(Capture, RejectsLostRecordsAndFailedOutput) {
  er10::Capture capture(0);
  capture.buffer.record({});
  capture.stop();
  std::ostringstream out;
  EXPECT_THROW(capture.write(out, 1, 0), std::runtime_error);
  er10::Capture empty(1);
  empty.stop();
  out.setstate(std::ios::badbit);
  EXPECT_THROW(empty.write(out, 1, 0), std::runtime_error);
}
