#pragma once

#include "egalis/raft/core.hpp"

#include <cstddef>

namespace egalis::raft::history {
enum class Outcome { completed, pending, unknown, rejected };
struct Attempt {
  Group group;
  Request request;
  std::uint64_t invoked;
  std::optional<std::uint64_t> ended;
  Outcome outcome;
  std::optional<kv::Result> result;
};

enum class Verdict { valid, invalid, unknown };
[[nodiscard]] Verdict check(const std::vector<Attempt>& attempts, std::size_t budget = 100000);
}  // namespace egalis::raft::history
