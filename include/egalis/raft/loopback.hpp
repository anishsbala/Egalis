#pragma once

#include "egalis/raft/wal.hpp"
#include "egalis/raft/wire.hpp"
#include <chrono>

namespace egalis::raft::loopback {
struct Cluster {
  Group group;
  unsigned count, base;
  Layout layout;
  Cluster(Group g, unsigned n, unsigned port, Layout l = Layout::single)
      : group(g), count(n), base(port), layout(l) {
    if ((n != 3 && n != 5) || port < 1024 || port > 65536 - n)
      throw std::invalid_argument("need 3 or 5 contiguous unprivileged ports");
  }

  codec::Identity identity(Node self) const {
    if (self.value() > count) throw std::invalid_argument("unknown replica");
    codec::Identity id{group, self, {}, layout};
    for (unsigned i = 1; i <= count; ++i) id.voters.emplace_back(i);
    return id;
  }

};

class Split {
  unsigned count_, base_;
 public:
  Split(unsigned n, unsigned base) : count_(n), base_(base) {
    if ((n != 3 && n != 5) || base < 1024 || base > 65536 - 2*n)
      throw std::invalid_argument("need two consecutive blocks of 3 or 5 unprivileged ports");
  }

  Cluster cluster(Group group) const {
    if (group.value() > 2) throw std::invalid_argument("expected group 1 or 2");
    return {group, count_, base_ + (group == Group{1} ? 0 : count_), Layout::split};
  }
};

void serve(const Split&, Node, const std::filesystem::path&, Open);
std::optional<wire::Response> call(const Split&, const Request&, std::chrono::milliseconds);
void serve(const Cluster&, Node, const std::filesystem::path&, Open);
std::optional<wire::Response> status(const Cluster&, Node);
std::optional<wire::Response> call(const Cluster&, const Request&, std::chrono::milliseconds);
}  // namespace egalis::raft::loopback
