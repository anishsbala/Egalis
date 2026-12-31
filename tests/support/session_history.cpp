#include "session_history.hpp"
#include <algorithm>

namespace egalis::raft::history {
namespace {
using S = SessionStatus;

bool valid(const SessionAttempt& a) {
  if (a.ended && *a.ended <= a.invoked) return false;
  switch (a.outcome) {
    case Outcome::completed: return a.ended && a.reply;
    case Outcome::pending: return !a.ended && !a.reply;
    case Outcome::unknown:
    case Outcome::rejected: return a.ended && !a.reply;
  }
  return false;
}

// Independent of production admission, encoding, application and KV execution.
bool legal(const Operation& op) {
  if (!op.sequence) return false;
  if (auto get = std::get_if<kv::Get>(&op.command)) return get->key.size() <= 4096;
  if (auto put = std::get_if<kv::Put>(&op.command))
    return put->key.size() <= 4096 && put->value.size() <= 4096;
  const auto& cas = std::get<kv::CompareAndSwap>(op.command);
  return cas.key.size() <= 4096 && cas.desired.size() <= 4096 &&
         (!cas.expected || cas.expected->size() <= 4096);
}
}  // namespace

SessionOutcome SessionHistory::State::apply(const SessionAttempt& a) {
  const auto& [slot, generation, action] = a.request;
  auto ack = std::get_if<Ack>(&action);
  auto op = std::get_if<Operation>(&action);
  if (slot < 1 || slot > 32 || !generation || (ack && !ack->through) || (op && !legal(*op)))
    return {S::invalid};
  auto& client = clients[{a.group, slot}];
  if (generation < client.generation || (!client.active && generation == client.generation))
    return {S::uncertain};
  if (generation > client.generation) {
    if (client.active || generation - client.generation != 1 || !std::holds_alternative<OpenSession>(action))
      return {S::invalid};
    client = Client{generation, 0, true, {}};
    return {S::ok};
  }
  if (std::holds_alternative<Expire>(action)) {
    client = Client{generation, 0, false, {}};
    return {S::ok};
  }
  if (ack) {
    auto prefix = client.floor;
    for (const auto& item : client.completed) {
      if (prefix >= ack->through || item.first - prefix != 1) break;
      prefix = item.first;
    }
    if (prefix < ack->through) return {S::gap};
    client.floor = prefix;
    std::erase_if(client.completed, [prefix](const auto& item) { return item.first <= prefix; });
    return {S::ok};
  }
  if (!op) return {S::ok};
  const auto& [q, command] = *op;
  if (q <= client.floor) return {S::uncertain};
  auto found = client.completed.find(q);
  if (found != client.completed.end()) {
    if (found->second.first == command) return found->second.second;
    return {S::conflict};
  }
  if (q - client.floor > 16) return {S::window};
  auto& data = values[a.group];
  const auto& key = std::visit([](const auto& cmd) -> const std::string& { return cmd.key; }, command);
  std::optional<std::string> before;
  if (data.contains(key)) before = data.at(key);
  std::optional<std::string> after;
  SessionOutcome answer{S::ok};
  if (auto put = std::get_if<kv::Put>(&command)) {
    answer.result = kv::PutResult{};
    after = put->value;
  } else if (auto cas = std::get_if<kv::CompareAndSwap>(&command)) {
    if (before == cas->expected) after = cas->desired;
    answer.result = kv::CasResult{after.has_value(), before};
  } else answer.result = kv::GetResult{before};
  if (after) {
    if (!before && data.size() == 1024) answer = {S::capacity};
    else data[key] = *after;
  }
  client.completed.emplace(q, std::pair{command, answer});
  return answer;
}

Verdict SessionHistory::extend(const std::vector<SessionAttempt>& chunk, std::size_t budget) {
  if (verdict_ != Verdict::valid) return verdict_;
  std::set<std::uint64_t> times;
  std::vector<SessionAttempt> calls;
  for (const auto& a : chunk) {
    if (!valid(a) || (last_ && a.invoked <= *last_) || !times.insert(a.invoked).second ||
        (a.ended && !times.insert(*a.ended).second))
      return verdict_ = Verdict::invalid;
    if (a.outcome != Outcome::rejected) calls.push_back(a);
  }
  if (!times.empty()) last_ = *times.rbegin();

  // A completed call ending before another invocation is a predecessor.
  // A timeout is only an observation, never an upper bound on execution.
  // After the last required call any optional suffix can be deferred to
  // the next chunk without changing a reply or breaking real-time order.
  std::vector<State> next;
  auto visit = [&](auto&& self, const State& state) -> bool {
    const auto& pending = state.outstanding;
    if (pending.size() > 32) return false;
    std::optional<std::uint64_t> deadline;
    for (const auto& a : pending)
      if (a.reply && (!deadline || *a.ended < *deadline)) deadline = a.ended;
    if (!deadline) {
      if (std::find(next.begin(), next.end(), state) != next.end()) return true;
      if (next.size() >= 256) return false;
      next.push_back(state);
      return true;
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto& a = pending[i];
      if (a.invoked > *deadline) continue;
      if (!budget) return false;
      --budget;
      State candidate = state;
      auto observed = candidate.apply(a);
      if (a.reply && observed != *a.reply) continue;
      candidate.outstanding.erase(candidate.outstanding.begin() + i);
      if (!self(self, candidate)) return false;
    }
    return true;
  };
  for (auto& state : frontier_) {
    state.outstanding.insert(state.outstanding.end(), calls.begin(), calls.end());
    if (!visit(visit, state)) return verdict_ = Verdict::unknown;
  }
  frontier_ = std::move(next);
  if (frontier_.empty()) verdict_ = Verdict::invalid;
  return verdict_;
}

Verdict check_sessions(const std::vector<SessionAttempt>& calls, std::size_t budget) {
  return SessionHistory{}.extend(calls, budget);
}
}  // namespace egalis::raft::history
