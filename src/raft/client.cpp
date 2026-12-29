#include "egalis/raft/client.hpp"

namespace egalis::raft {
std::vector<Reply> Application::consume(const std::vector<Apply>& batch) {
  auto next = applied_;
  for (const auto& effect : batch) {
    next = next.next();
    if (effect.group != group_ || effect.to != self_ || effect.index != next)
      throw std::invalid_argument("misrouted or noncontiguous Raft application batch");
  }

  std::vector<Reply> replies;
  replies.reserve(batch.size());
  for (const auto& effect : batch) {
    const auto& request = effect.entry.request;
    const Id id{request.client, request.sequence};
    auto found = cache_.find(id);
    if (found == cache_.end()) {
      auto result = state_.apply(request.command);
      found = cache_.emplace(id, std::make_pair(request.command, std::move(result))).first;
    }
    const auto& [original, result] = found->second;
    replies.push_back({group_, self_, effect.index, request, std::nullopt});
    if (original == request.command) replies.back().result = result;
    applied_ = effect.index;
  }
  return replies;
}

bool Application::equivalent(const Application& other) const {
  return group_ == other.group_ && applied_ == other.applied_ &&
         state_ == other.state_ && cache_ == other.cache_;
}
}  // namespace egalis::raft
