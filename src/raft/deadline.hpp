#pragma once
#include <chrono>

namespace egalis::raft::loopback {
// Rebuild after callbacks that can re-arm a timer or retire a connection.
// Re-read the clock immediately before poll, including after interruption.
class Deadline {
 public:
  using Time = std::chrono::steady_clock::time_point;
  explicit Deadline(Time first) : due_(first) {}
  void include(Time other) {
    if (other < due_) due_ = other;
  }
  Time at() const { return due_; }

  int timeout(Time now) const {
    using namespace std::chrono;
    constexpr milliseconds shutdown{10};
    if (due_ <= now) return 0;
    // Bound the distance before subtracting widely separated time points.
    if (now <= Time::max()-shutdown && due_ >= now+shutdown)
      return static_cast<int>(shutdown.count());
    return static_cast<int>(ceil<milliseconds>(due_-now).count());
  }

 private:
  Time due_;
};
}  // namespace egalis::raft::loopback
