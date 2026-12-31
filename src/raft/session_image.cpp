#include "session_format.hpp"

namespace egalis::raft {
namespace {
constexpr std::uint64_t magic = 0x4547414c534e5001ULL;
constexpr std::size_t limit = 17 * 1024 * 1024;

void require(bool condition) {
  if (!condition) throw std::invalid_argument("invalid session snapshot");
}

void validate_result(const kv::Command& cmd, const SessionOutcome& answer,
                     const kv::StateMachine& state) {
  const auto& key = std::visit([](const auto& op) -> const std::string& { return op.key; }, cmd);
  bool present = state.values().contains(key);
  if (answer.status == SessionStatus::capacity) {
    auto cas = std::get_if<kv::CompareAndSwap>(&cmd);
    require(!present && state.values().size() == live_key_limit &&
            (std::holds_alternative<kv::Put>(cmd) || (cas && !cas->expected)));
    return;
  }
  require(answer.result && answer.result->index() == cmd.index());
  if (auto get = std::get_if<kv::GetResult>(&*answer.result)) {
    require(!get->value || present);
  } else if (auto cas = std::get_if<kv::CasResult>(&*answer.result)) {
    require(cas->exchanged == (cas->observed == std::get<kv::CompareAndSwap>(cmd).expected));
    require(present || (!cas->exchanged && !cas->observed));
  } else require(present);
}
}  // namespace

Snapshot SessionApplication::snapshot(Term term, const std::vector<Node>& voters) const {
  require_healthy();
  require(applied_.value() && term.value() && term.value() != UINT64_MAX);
  codec::session_identity({group_, self_, voters});
  codec::Writer w;
  w.number(magic);
  w.number(group_.value());
  w.number(applied_.value());
  w.number(term.value());
  w.number(voters.size());
  for (Node member : voters) w.number(member.value());
  w.number(state_.values().size());
  for (const auto& [key, value] : state_.values()) {
    w.string(key);
    w.string(value);
  }
  w.number(slots_.size());
  for (const auto& slot : slots_) {
    w.number(slot.generation);
    w.number(slot.active);
    w.number(slot.floor);
    w.number(slot.cache.size());
    for (const auto& [number, entry] : slot.cache) {
      w.number(number);
      w.command(entry.first);
      w.number(entry.second.status == SessionStatus::capacity);
      if (entry.second.result) w.result(*entry.second.result);
    }
  }
  w.number(codec::crc(w.bytes()));
  require(w.bytes().size() <= limit);
  return {applied_, term, {}, {}, w.bytes()};
}

void SessionApplication::restore(const Snapshot& s, const std::vector<Node>& voters, bool split) {
  require_healthy();
  require(s.index > applied_ && s.index.value() != UINT64_MAX &&
          s.term.value() && s.term.value() != UINT64_MAX && s.values.empty() && s.cache.empty());
  codec::Identity id{group_, self_, voters, split ? Layout::split : Layout::single};
  codec::session_identity(id);
  std::string_view bytes = s.session_image;
  require(bytes.size() >= 8 && bytes.size() <= limit);
  auto body = bytes.substr(0, bytes.size() - 8);
  require(codec::Reader(bytes.substr(body.size())).number() == codec::crc(body));
  codec::Reader r(body, session_field_limit);
  require(r.number() == magic && r.number() == group_.value() &&
          r.number() == s.index.value() && r.number() == s.term.value() &&
          r.number() == voters.size());
  for (Node member : voters) require(r.number() == member.value());

  SessionApplication replacement(group_, self_);
  auto& data = replacement.state_;
  auto count = r.number();
  require(count <= live_key_limit && count <= s.index.value());
  for (; count; --count) {
    auto key = r.string();
    require(data.values().empty() || data.values().rbegin()->first < key);
    if (split) require(partition(key) == group_);
    data.apply(kv::Put{std::move(key), r.string()});
  }

  // Each generation needs an open, each retired one an expiry. A floor
  // requires at least that many completed calls and one ack per window.
  auto remaining = s.index.value();
  auto charge = [&](std::uint64_t n) {
    require(n <= remaining);
    remaining -= n;
  };
  // A hidden operation can explain at most one distinct key/value
  // observation. Retired streams may have forgotten their entire history.
  using Fact = std::pair<std::string, std::string>;
  std::set<Fact> observations(data.values().begin(), data.values().end()), writes;
  std::map<Fact, int> balance;
  for (const auto& value : observations) --balance[value];
  std::multimap<Fact, Fact> transitions;
  std::set<std::string> created;
  bool retired = false;
  std::uint64_t forgotten = 0;
  require(r.number() == session_slots);
  for (auto& slot : replacement.slots_) {
    slot.generation = r.number();
    slot.active = r.boolean();
    slot.floor = r.number();
    auto n = r.number();
    require(n <= session_window && (slot.active ? slot.generation > 0 : (!n && !slot.floor)));
    charge(slot.generation);
    charge(slot.generation - slot.active);
    if (slot.generation > static_cast<unsigned>(slot.active)) retired = true;
    charge(slot.floor);
    forgotten += slot.floor;
    charge(slot.floor / session_window + (slot.floor % session_window != 0));
    charge(n);
    for (; n; --n) {
      auto q = r.number();
      require(q > slot.floor && q - slot.floor <= session_window &&
              (slot.cache.empty() || slot.cache.rbegin()->first < q));
      auto cmd = r.command();
      id.validate(cmd);
      SessionOutcome answer{SessionStatus::capacity};
      if (!r.boolean()) answer = {SessionStatus::ok, r.result()};
      validate_result(cmd, answer, data);
      if (answer.result) {
        if (auto put = std::get_if<kv::Put>(&cmd)) {
          writes.emplace(put->key, put->value);
          ++balance[Fact{put->key, put->value}];
        }
        if (auto get = std::get_if<kv::Get>(&cmd)) {
          const auto& value = std::get<kv::GetResult>(*answer.result).value;
          if (value) observations.emplace(get->key, *value);
        }
        if (auto cas = std::get_if<kv::CompareAndSwap>(&cmd)) {
          const auto& result = std::get<kv::CasResult>(*answer.result);
          if (result.observed) observations.emplace(cas->key, *result.observed);
          if (result.exchanged) {
            ++balance[Fact{cas->key, cas->desired}];
            if (!result.observed) {
              require(created.insert(cas->key).second);
              writes.emplace(cas->key, cas->desired);
            } else {
              --balance[Fact{cas->key, *result.observed}];
              transitions.emplace(Fact{cas->key, *result.observed}, Fact{cas->key, cas->desired});
            }
          }
        }
      }
      slot.cache.emplace(q, std::make_pair(std::move(cmd), std::move(answer)));
    }
  }
  r.finish();
  if (retired) forgotten += remaining;
  // Each successful exchange consumes a prior value. The final KV value
  // must also have a producer left over, even if it equals an earlier one.
  for (const auto& [fact, net] : balance) {
    if (net >= 0) continue;
    auto missing = static_cast<unsigned>(-net);
    require(forgotten >= missing);
    forgotten -= missing;
    writes.insert(fact);
  }
  // Conditional CAS edges cannot bootstrap their own preconditions.
  // Visit in decreasing DFS finish time so one hidden write suffices
  // per otherwise unreachable source component, even for cycles. At
  // most 512 retained operations can contribute edges.
  std::set<Fact> visited;
  std::vector<Fact> order;
  auto visit = [&](auto&& self, const Fact& fact, bool record) -> void {
    if (!visited.insert(fact).second) return;
    auto [begin, end] = transitions.equal_range(fact);
    for (; begin != end; ++begin) self(self, begin->second, record);
    if (record) order.push_back(fact);
  };
  for (const auto& fact : observations) visit(visit, fact, true);
  visited.clear();
  for (const auto& fact : writes) visit(visit, fact, false);
  for (auto it = order.rbegin(); it != order.rend(); ++it) {
    if (visited.contains(*it)) continue;
    require(forgotten > 0);
    --forgotten;
    visit(visit, *it, false);
  }

  // This application has no delete command. An extension of our applied
  // prefix cannot forget a key or retract an acknowledgment.
  for (const auto& item : state_.values()) require(data.values().contains(item.first));
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    const auto& old = slots_[i];
    const auto& next = replacement.slots_[i];
    require(next.generation >= old.generation);
    if (next.generation != old.generation || !next.active) continue;
    require(old.active && next.floor >= old.floor);
    for (const auto& [q, result] : old.cache) {
      if (q <= next.floor) continue;
      auto it = next.cache.find(q);
      require(it != next.cache.end() && it->second == result);
    }
  }
  replacement.applied_ = s.index;
  *this = std::move(replacement);
}
}  // namespace egalis::raft
