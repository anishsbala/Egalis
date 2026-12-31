#include "history.hpp"

#include <limits>
#include <bit>
#include <tuple>

namespace egalis::raft::history {
namespace {
using Value = std::optional<std::string>;
using Mask = std::uint64_t;

struct Operation {
  kv::Command command;
  std::optional<std::uint64_t> start;
  std::optional<std::uint64_t> finish;
  std::optional<kv::Result> result;
};

bool well_formed(const Attempt& a) {
  if (a.ended && *a.ended <= a.invoked) return false;
  switch (a.outcome) {
    case Outcome::completed: return a.ended && a.result;
    case Outcome::pending: return !a.ended && !a.result;
    case Outcome::unknown:
    case Outcome::rejected: return a.ended && !a.result;
  }
  return false;
}

// Independent specification for one key, starting absent. Missing result
// means execution is optional, but if chosen it still follows these rules.
bool matches(const Operation& op, Value& value) {
  if (std::holds_alternative<kv::Get>(op.command)) {
    return !op.result || *op.result == kv::Result{kv::GetResult{value}};
  }
  if (const auto* put = std::get_if<kv::Put>(&op.command)) {
    value = put->value;
    return !op.result || std::holds_alternative<kv::PutResult>(*op.result);
  }
  const auto& cas = std::get<kv::CompareAndSwap>(op.command);
  const bool exchange = cas.expected == value;
  if (op.result && *op.result != kv::Result{kv::CasResult{exchange, value}}) return false;
  if (exchange) value = cas.desired;
  return true;
}

struct Search {
  const std::vector<Operation>& ops;
  std::size_t& budget;
  Mask required = 0;
  std::vector<Mask> predecessors{};
  std::set<std::pair<Mask, Value>> dead{};

  Verdict run() {
    if (ops.size() > std::numeric_limits<Mask>::digits) return Verdict::unknown;
    Mask all = 0;
    for (std::size_t i = 0; i < ops.size(); ++i) {
      all |= Mask{1} << i;
      if (ops[i].finish) required |= Mask{1} << i;
      Mask earlier = 0;
      for (std::size_t j = 0; j < ops.size(); ++j) {
        if (ops[j].finish && *ops[j].finish < *ops[i].start) earlier |= Mask{1} << j;
      }
      predecessors.push_back(earlier);
    }
    return visit(all, std::nullopt);
  }

  Verdict visit(Mask remaining, const Value& value) {
    // Pending calls have no outgoing real-time edges. Any left here can be omitted.
    if (!(remaining & required)) return Verdict::valid;
    if (dead.contains({remaining, value})) return Verdict::invalid;
    if (!budget) return Verdict::unknown;
    --budget;
    for (auto choices = remaining; choices; choices &= choices - 1) {
      const auto i = std::countr_zero(choices);
      if (remaining & predecessors[i]) continue;
      auto next = value;
      if (!matches(ops[i], next)) continue;
      const auto answer = visit(remaining ^ (Mask{1} << i), next);
      if (answer != Verdict::invalid) return answer;
    }
    dead.emplace(remaining, value);
    return Verdict::invalid;
  }
};
}  // namespace

Verdict check(const std::vector<Attempt>& attempts, std::size_t budget) {
  using Id = std::tuple<Group, std::uint64_t, std::uint64_t>;
  std::map<Id, Operation> calls;
  std::set<std::uint64_t> events;
  for (const auto& a : attempts) {
    if (a.request.session || !well_formed(a) || !events.insert(a.invoked).second ||
        (a.ended && !events.insert(*a.ended).second)) return Verdict::invalid;
    const auto& r = a.request;
    const Id id{a.group, r.client, r.sequence};
    auto it = calls.try_emplace(id, Operation{r.command, {}, {}, {}}).first;
    auto& op = it->second;
    if (op.command != r.command) return Verdict::invalid;
    if (a.outcome == Outcome::rejected) continue;
    if (!op.start || a.invoked < *op.start) op.start = a.invoked;
    if (a.result) {
      if (op.result && op.result != a.result) return Verdict::invalid;
      op.result = a.result;
      if (!op.finish || *a.ended < *op.finish) op.finish = a.ended;
    }
  }

  std::map<std::pair<Group, std::string>, std::vector<Operation>> partitions;
  for (const auto& [id, op] : calls) {
    if (!op.start) continue;
    const auto key = std::visit([](const auto& cmd){ return cmd.key; }, op.command);
    partitions[{std::get<0>(id), key}].push_back(op);
  }
  for (const auto& [key, ops] : partitions) {
    const auto answer = Search{ops, budget}.run();
    if (answer != Verdict::valid) return answer;
  }
  return Verdict::valid;
}
}  // namespace egalis::raft::history
