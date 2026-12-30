#pragma once
#include "timing.hpp"
#include <poll.h>
#include <stdexcept>

namespace er10 {
inline thread_local std::uint64_t next_socket{}, next_wait{};

struct Scratch {
  std::array<pollfd, 49> fds{};
  std::array<std::uint64_t, 49> generations{};
  std::size_t size{};

  void add(int fd, short mask, std::uint64_t generation) {
    if (size == fds.size()) throw std::length_error("observer capacity");
    fds[size] = {fd, mask, 0};
    generations[size++] = generation;
  }

  void sample(Kind kind, Site site, Ns ref) {
    const auto start = now();
    const int rc = poll(fds.data(), size, 0);
    const int error = rc < 0 ? errno : 0;
    const auto end = now();
    for (std::size_t i=0; i<size; ++i) {
      emit({.begin=start, .end=end, .kind=kind, .site=site, .result=fds[i].revents,
            .error=error, .reference=ref, .generation=generations[i],
            .fd=fds[i].fd, .interest=fds[i].events});
    }
  }
};
}  // namespace er10
