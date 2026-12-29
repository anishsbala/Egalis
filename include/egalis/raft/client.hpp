#pragma once

#include "egalis/raft/core.hpp"

#include <utility>

namespace egalis::raft {
struct Reply {
  Group group;
  Node to;
  Index index;
  Request request;
  std::optional<kv::Result> result;  // Empty only for identity reuse with a changed command.
};

class Application {
 public:
  Application(Group group, Node self) : group_(group), self_(self) {}
  [[nodiscard]] std::vector<Reply> consume(const std::vector<Apply>& batch);
  Index applied() const { return applied_; }
  const kv::StateMachine& state() const { return state_; }
  bool equivalent(const Application& other) const;

 private:
  Group group_;
  Node self_;
  Index applied_{0};
  kv::StateMachine state_;
  using Id = std::pair<std::uint64_t, std::uint64_t>;
  std::map<Id, std::pair<kv::Command, kv::Result>> cache_;
};
}  // namespace egalis::raft
