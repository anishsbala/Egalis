#pragma once

#include "egalis/raft/wal.hpp"
#include "egalis/raft/wire.hpp"
#include <chrono>

namespace egalis::raft::loopback {
struct Cluster {
  Group group;
  unsigned count, base;
  Cluster(Group, unsigned, unsigned);
  codec::Identity identity(Node) const;
};

void serve(const Cluster&, Node, const std::filesystem::path&, Open);
std::optional<wire::Response> status(const Cluster&, Node);
std::optional<wire::Response> call(const Cluster&, const Request&, std::chrono::milliseconds);
}  // namespace egalis::raft::loopback
