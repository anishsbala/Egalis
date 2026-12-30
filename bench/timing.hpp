#pragma once
#include "observe.hpp"
#include <exception>

namespace er10 {
inline Ns lateness(Ns observed, Ns scheduled) noexcept {
  return observed > scheduled ? observed - scheduled : 0;
}

inline Ns overshoot(const Event& wait) noexcept {
  if (wait.result != 0 || wait.requested < 0) return 0;
  return lateness(wait.end - wait.begin, static_cast<Ns>(wait.requested)*1000000);
}

inline Ns stamp(std::chrono::steady_clock::time_point t) noexcept {
  return static_cast<Ns>(std::chrono::duration_cast<std::chrono::nanoseconds>(
      t.time_since_epoch()).count());
}

template<class Call>
Event measure_poll(Kind kind, Site site, int timeout, Call call, Ns reference = 0) {
  Event e{.kind=kind, .site=site, .requested=timeout, .reference=reference};
  e.begin = now();
  e.result = call();
  const int saved = errno;
  e.end = now();
  if (e.result < 0) e.error = saved;
  emit(e);
  errno = saved;
  return e;
}

// Record on all exits including interruption, expiration and exceptions.
struct Interval {
  Event event;
  int exceptions = std::uncaught_exceptions();
  Interval(Kind kind, Site site, Ns reference = 0, int detail = 0) noexcept
      : event{.begin=now(), .kind=kind, .site=site, .result=detail, .reference=reference} {}
  Interval(const Interval&) = delete;
  Interval& operator=(const Interval&) = delete;
  ~Interval() {
    event.end = now();
    if (std::uncaught_exceptions() > exceptions && !event.error) event.error = -1;
    emit(event);
  }
};

inline bool check_expiry(std::chrono::steady_clock::time_point current,
                         std::chrono::steady_clock::time_point expires, Interval& turn) noexcept {
  if (current < expires) return false;
  turn.event.result |= 4;
  return true;
}

template<class Call>
decltype(auto) measured(Kind kind, Site site, int detail, Call call) {
  Interval span(kind, site, 0, detail);
  return call();
}

template<class Call>
auto transfer(Kind kind, Site site, int fd, Call call) {
  Interval span(kind, site);
  span.event.requested = fd;
  auto n = call();
  if (n < 0) span.event.error = errno;
  else span.event.bytes = static_cast<std::uint64_t>(n);
  return n;
}

// Socket helpers share the current thread's host turn or client exchange.
inline thread_local Site current{};
struct Context {
  Site prior = current;
  explicit Context(Site site) noexcept { current = site; }
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
  ~Context() { current = prior; }
};
}  // namespace er10
