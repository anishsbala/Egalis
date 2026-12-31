#include "egalis/raft/session.hpp"

namespace egalis::raft {
namespace {
using S = SessionStatus;
}

bool valid_session_request(const SessionRequest& r) {
  if (!r.slot || r.slot > session_slots || !r.generation) return false;
  if (auto ack = std::get_if<Ack>(&r.action)) return ack->through != 0;
  auto op = std::get_if<Operation>(&r.action);
  if (!op) return !r.action.valueless_by_exception();
  if (!op->sequence || !std::visit([](const auto& cmd) {
        return cmd.key.size() <= session_field_limit;
      }, op->command)) return false;
  if (auto put = std::get_if<kv::Put>(&op->command))
    return put->value.size() <= session_field_limit;
  if (auto cas = std::get_if<kv::CompareAndSwap>(&op->command))
    return cas->desired.size() <= session_field_limit &&
           (!cas->expected || cas->expected->size() <= session_field_limit);
  return true;
}

SessionOutcome SessionApplication::consume(Group group, Node to, Index index,
                                            const SessionRequest& request) {
  require_healthy();
  if (group != group_ || to != self_ || index != applied_.next())
    throw std::invalid_argument("misrouted or noncontiguous session application");
  try {
    auto outcome = apply(request);
    applied_ = index;
    return outcome;
  } catch (...) {
    failed_ = true;
    throw;
  }
}

SessionOutcome SessionApplication::apply(const SessionRequest& r) {
  if (!valid_session_request(r)) return {S::invalid};
  auto& slot = slots_[r.slot - 1];
  if (r.generation < slot.generation || (r.generation == slot.generation && !slot.active))
    return {S::uncertain};
  if (std::holds_alternative<Open>(r.action)) {
    if (slot.active) return {r.generation == slot.generation ? S::ok : S::invalid};
    if (r.generation - 1 != slot.generation) return {S::invalid};
    slot.generation = r.generation;
    slot.active = true;
    return {S::ok};
  }
  if (!slot.active || r.generation != slot.generation) return {S::invalid};
  if (std::holds_alternative<Expire>(r.action)) {
    slot.active = false;
    slot.floor = 0;
    slot.cache.clear();
    return {S::ok};
  }
  if (auto ack = std::get_if<Ack>(&r.action)) {
    if (ack->through <= slot.floor) return {S::ok};
    if (ack->through - slot.floor > slot.cache.size()) return {S::gap};
    for (auto q = slot.floor; q < ack->through; ++q)
      if (!slot.cache.contains(q + 1)) return {S::gap};
    slot.floor = ack->through;
    slot.cache.erase(slot.cache.begin(), slot.cache.upper_bound(slot.floor));
    return {S::ok};
  }

  const auto& op = std::get<Operation>(r.action);
  if (op.sequence <= slot.floor) return {S::uncertain};
  if (op.sequence - slot.floor > session_window) return {S::window};
  auto [it, inserted] = slot.cache.try_emplace(op.sequence, op.command, SessionOutcome{S::invalid});
  auto& [original, outcome] = it->second;
  if (original != op.command) return {S::conflict};
  if (inserted) outcome = execute(original);
  return outcome;
}

SessionOutcome SessionApplication::execute(const kv::Command& command) {
  if (state_.values().size() >= live_key_limit) {
    if (auto put = std::get_if<kv::Put>(&command);
        put && !state_.values().contains(put->key)) return {S::capacity};
    if (auto cas = std::get_if<kv::CompareAndSwap>(&command);
        cas && !cas->expected && !state_.values().contains(cas->key)) return {S::capacity};
  }
  return {S::ok, state_.apply(command)};
}
}  // namespace egalis::raft
