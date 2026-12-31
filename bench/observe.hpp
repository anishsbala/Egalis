#pragma once

#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <span>
#include <vector>
#ifdef __linux__
#include <time.h>
#endif

namespace er10 {
using Ns = std::uint64_t;
enum class Kind : unsigned { poll, client_poll, turn, timer, service, dispatch, accept,
  publish, bootstrap, encode, stage, write, file_sync, close, rename,
  directory_sync, recovery_sync, parent_sync,
  core, apply, restore, compact, reply, role, read, send, connect, lifetime,
  attempt, timeout, peer_drop, admission_drop, listener, call, proposal, queued, sent,
  received, decision, before, after, ready, observer, count };

struct Site {
  std::uint64_t group{};
  int role{-1};
};

struct Correlation {
  std::uint64_t leader{}, peer{}, term{}, probe{}, first{}, index{}, client{}, sequence{};
  bool ack{};
};

struct Event {
  Ns begin{}, end{};
  Kind kind{};
  Site site{};
  int requested{}, result{}, error{};
  Ns reference{};
  std::uint64_t bytes{};
  Correlation key{};
  std::uint64_t generation{};
  int fd{-1}, interest{};
};

// Bin zero holds zero. Bin k covers [2^(k-1), 2^k) nanoseconds.
struct Histogram {
  std::array<std::uint64_t, 33> bins{};
  std::uint64_t count{}, overflow{};
  Ns maximum{};

  void add(Ns value) noexcept {
    ++count;
    if (value > maximum) maximum = value;
    const auto bin = static_cast<unsigned>(std::bit_width(value));
    if (bin >= bins.size()) ++overflow;
    else ++bins[bin];
  }
};

// Single writer. Consume after the owning thread has stopped emitting.
class Buffer {
  std::vector<Event> storage;
  std::size_t used{};
  std::uint64_t dropped{};
  std::array<Histogram, static_cast<unsigned>(Kind::count)> distributions{};

 public:
  explicit Buffer(std::size_t capacity) : storage(capacity) {}
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  Buffer(Buffer&&) = delete;
  Buffer& operator=(Buffer&&) = delete;
  void record(Event e) noexcept {
    const auto index = static_cast<unsigned>(e.kind);
    if (index >= distributions.size() || e.end < e.begin) {
      ++dropped;
      return;
    }
    distributions[index].add(e.end - e.begin);
    if (used == storage.size()) ++dropped;
    else storage[used++] = e;
  }
  std::span<const Event> events() const noexcept { return {storage.data(), used}; }
  std::uint64_t lost() const noexcept { return dropped; }
  const Histogram& histogram(Kind kind) const { return distributions.at(static_cast<unsigned>(kind)); }
};

inline thread_local Buffer* sink{};
class Binding {
  Buffer* previous = sink;
 public:
  explicit Binding(Buffer& buffer) noexcept { sink = &buffer; }
  Binding(const Binding&) = delete;
  Binding& operator=(const Binding&) = delete;
  ~Binding() { sink = previous; }
};

inline void emit(Event event) noexcept {
  const int saved = errno;
  if (sink) sink->record(event);
  errno = saved;
}

inline Ns now() noexcept {
  const int saved = errno;
  const auto t = std::chrono::steady_clock::now().time_since_epoch();
  errno = saved;
  return static_cast<Ns>(std::chrono::duration_cast<std::chrono::nanoseconds>(t).count());
}

struct Calibration {
  Ns resolution_ns{};
  Histogram pairs;
};

inline Calibration calibrate() noexcept {
  const int saved = errno;
  Calibration result{};
#ifdef __linux__
  timespec resolution{};
  if (clock_getres(CLOCK_MONOTONIC, &resolution) == 0)
    result.resolution_ns = static_cast<Ns>(resolution.tv_sec)*1000000000 + resolution.tv_nsec;
#else
  // Nominal tick only for portable controls. Trials require Linux.
  result.resolution_ns = std::chrono::ceil<std::chrono::nanoseconds>(
      std::chrono::steady_clock::duration{1}).count();
#endif
  for (unsigned i = 0; i < 1024; ++i) {
    const auto start = now();
    result.pairs.add(now()-start);
  }
  errno = saved;
  return result;
}
}  // namespace er10
