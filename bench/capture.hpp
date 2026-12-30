#pragma once
#include "timing.hpp"
#include <ctime>
#include <ostream>
#include <stdexcept>

namespace er10 {
inline constexpr const char* names[] = {
    "poll", "client_poll", "turn", "timer", "service", "dispatch",
    "accept", "publish", "bootstrap", "encode", "stage", "write",
    "file_sync", "close", "rename", "directory_sync", "recovery_sync", "parent_sync",
    "core", "apply", "restore", "compact", "reply", "role",
    "read", "send", "connect", "lifetime", "attempt", "timeout",
    "peer_drop", "admission_drop", "listener", "call", "proposal", "queued",
    "sent", "received", "decision", "before", "after", "ready",
    "observer"};
static_assert(std::size(names) == static_cast<unsigned>(Kind::count));

inline Ns process_cpu() {
#ifdef __linux__
  timespec value{};
  if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &value))
    throw std::runtime_error("process CPU clock unavailable");
  return static_cast<Ns>(value.tv_sec)*1000000000 + value.tv_nsec;
#else
  return static_cast<Ns>(std::clock() * (1e9 / CLOCKS_PER_SEC));
#endif
}

struct Capture {
  Buffer buffer;
  Calibration clock = calibrate();
  Ns begin = now(), cpu = process_cpu(), end{}, cpu_end{};
  explicit Capture(std::size_t capacity) : buffer(capacity) {}

  void stop() {
    end = now();
    cpu_end = process_cpu();
  }

  void write(std::ostream& out, unsigned node, unsigned worker) const {
    if (!end || end < begin || cpu_end < cpu) throw std::logic_error("invalid capture window");
    out << "C 1 " << node << ' ' << worker << ' ' << begin << ' ' << end << ' '
        << (node ? cpu_end-cpu : 0) << ' ' << clock.resolution_ns << ' ' << buffer.events().size()
        << ' ' << buffer.lost() << '\n';
    auto histogram = [&](const char* name, const Histogram& h) {
      out << "H " << name << ' ' << h.count << ' ' << h.overflow << ' ' << h.maximum;
      for (auto n : h.bins) out << ' ' << n;
      out << '\n';
    };
    histogram("calibration", clock.pairs);
    for (unsigned i=0; i<std::size(names); ++i) {
      const auto& h = buffer.histogram(static_cast<Kind>(i));
      if (h.count) histogram(names[i], h);
    }
    for (const auto& e : buffer.events()) {
      const auto& k = e.key;
      out << "E " << names[static_cast<unsigned>(e.kind)] << ' ' << e.begin << ' ' << e.end
          << ' ' << e.site.group << ' ' << e.site.role << ' ' << e.requested << ' ' << e.result
          << ' ' << e.error << ' ' << e.reference << ' ' << e.bytes << ' ' << k.leader
          << ' ' << k.peer << ' ' << k.term << ' ' << k.probe << ' ' << k.first << ' ' << k.index
          << ' ' << k.client << ' ' << k.sequence << ' ' << k.ack << ' ' << e.generation
          << ' ' << e.fd << ' ' << e.interest << '\n';
    }
    if (!out || !clock.resolution_ns || buffer.lost())
      throw std::runtime_error("incomplete capture");
  }
};
}  // namespace er10
