#include "egalis/raft/client.hpp"

namespace egalis::raft {
bool valid_snapshot(const Snapshot& s) {
  if (!s.session_image.empty()) return false;
  if (!s.index.value()) return s == Snapshot{};
  if (!s.term.value() || s.cache.empty() || s.cache.size() > s.index.value() ||
      s.cache.size() > max_snapshot_records || s.values.size() > s.cache.size())
    return false;
  auto remaining = max_snapshot_payload;
  auto fits = [&](const std::string& value) {
    if (value.size() > remaining) return false;
    remaining -= value.size();
    return true;
  };
  for (const auto& [key, value] : s.values)
    if (!fits(key) || !fits(value)) return false;

  std::set<std::string> witnessed;
  for (const auto& item : s.cache) {
    const auto& [cmd, result] = item.second;
    const auto& key = std::visit([](const auto& op) -> const std::string& { return op.key; }, cmd);
    if (!fits(key) || cmd.index() != result.index()) return false;
    auto write = [&](const std::string& value) {
      auto it = s.values.find(key);
      if (it == s.values.end()) return false;
      if (it->second == value) witnessed.insert(key);
      return true;
    };
    if (auto get = std::get_if<kv::GetResult>(&result)) {
      if (get->value && (!fits(*get->value) || !s.values.contains(key))) return false;
    } else if (auto put = std::get_if<kv::Put>(&cmd)) {
      if (!fits(put->value) || !write(put->value)) return false;
    } else {
      const auto& cas = std::get<kv::CompareAndSwap>(cmd);
      const auto& reply = std::get<kv::CasResult>(result);
      if (!fits(cas.desired) || (cas.expected && !fits(*cas.expected)) ||
          (reply.observed && (!fits(*reply.observed) || !s.values.contains(key))) ||
          reply.exchanged != (reply.observed == cas.expected) ||
          (reply.exchanged && !write(cas.desired))) return false;
    }
  }
  return witnessed.size() == s.values.size();
}

void Application::restore(const Snapshot& s) {
  if (s.index <= applied_ || !valid_snapshot(s)) throw std::invalid_argument("invalid snapshot");
  kv::StateMachine replacement;
  for (const auto& [key, value] : s.values) replacement.apply(kv::Put{key, value});
  cache_ = s.cache;
  state_ = std::move(replacement);
  applied_ = s.index;
}

Snapshot Application::snapshot(Term term) const {
  Snapshot result{applied_, term, {}, cache_};
  for (const auto& item : cache_) {
    std::visit([&](const auto& op) {
      if (auto value = state_.read(op.key)) result.values.emplace(op.key, *value);
    }, item.second.first);
  }
  return result;
}

std::vector<Reply> Application::consume(const std::vector<Apply>& batch) {
  auto next = applied_;
  for (const auto& effect : batch) {
    next = next.next();
    if (effect.entry.request.session || effect.group != group_ || effect.to != self_ || effect.index != next)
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
