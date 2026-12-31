#include "egalis/raft/session.hpp"
#include "egalis/raft/client.hpp"

#include <algorithm>
#include <utility>

namespace egalis::raft {
namespace {
// Until segmented recovery and transfer are verified, sessions must also
// fit the reference lifetime limit, even when driven without a wire adapter.
constexpr std::size_t session_capacity = 512;
void increment(std::uint64_t& counter) {
  if (counter == std::numeric_limits<std::uint64_t>::max())
    throw std::overflow_error("Raft counter exhausted");
  ++counter;
}
}  // namespace

Core::Core(Group group, Node self, std::vector<Node> voters, Jitter jitter, Persist persist,
           Persistent recovered)
    : group_(group), self_(self), voters_(std::move(voters)),
      jitter_(std::move(jitter)), persist_(std::move(persist)), state_(std::move(recovered)) {
  std::sort(voters_.begin(), voters_.end());
  if ((voters_.size() != 3 && voters_.size() != 5) || !member(self_) ||
      std::adjacent_find(voters_.begin(), voters_.end()) != voters_.end() ||
      !jitter_ || !persist_)
    throw std::invalid_argument("invalid Raft configuration");
  const auto& s = state_.snapshot;
  if ((state_.profile != Profile::reference && state_.profile != Profile::sessions) ||
      (state_.profile == Profile::sessions &&
       (s.index.value() || state_.log.size() > session_capacity)) ||
      (state_.vote && (!state_.term.value() || !member(*state_.vote))) ||
      !valid_snapshot(s) || s.term > state_.term ||
      state_.log.size() >= std::numeric_limits<std::uint64_t>::max() - s.index.value() ||
      state_.commit < s.index || state_.commit > tail())
    throw std::invalid_argument("invalid Raft image");
  auto previous = s.term;
  for (const auto& entry : state_.log) {
    if (!matches_profile(state_.profile, entry.request) || !entry.term.value() ||
        entry.term < previous || entry.term > state_.term)
      throw std::invalid_argument("invalid Raft suffix");
    previous = entry.term;
  }
}

bool Core::member(Node node) const {
  return std::binary_search(voters_.begin(), voters_.end(), node);
}

Term Core::term_at(Index index) const {
  return index == state_.snapshot.index ? state_.snapshot.term : state_.log.at(offset(index) - 1).term;
}

Effects Core::step(const Event& event) {
  if (stopped_) return {};
  if (busy_) throw std::logic_error("reentrant Raft transition");
  busy_ = true;
  try {
    pending_ = {};
    dirty_ = false;
    const Index before = state_.commit;
    std::visit([&](const auto& input) {
      if (input.group == group_ && input.to == self_ &&
          (generation_ || std::holds_alternative<Start>(event))) handle(input);
    }, event);

    // Hold the entire batch until storage confirms this transition.
    if ((dirty_ || before != state_.commit) && !persist_(group_, self_, state_)) stopped_ = true;
    if (!stopped_ && generation_) {
      if (applied_ < state_.snapshot.index) {
        pending_.restore = state_.snapshot;
        applied_ = state_.snapshot.index;
      }
      while (applied_ < state_.commit) {
        applied_ = applied_.next();
        pending_.apply.push_back({group_, self_, applied_, state_.log.at(offset(applied_) - 1)});
      }
    }
  } catch (...) {
    stopped_ = true;
    busy_ = false;
    throw;
  }
  busy_ = false;
  if (stopped_) return {};
  return std::move(pending_);
}

void Core::arm() {
  increment(generation_);
  const auto delay = role_ == Role::leader ? 2 : 10 + jitter_() % 10;
  pending_.arm = Timer{group_, self_, generation_, delay};
}

void Core::send(Node to, Message body) {
  pending_.send.push_back({group_, self_, to, state_.term, std::move(body), state_.profile});
}

void Core::handle(const Start&) {
  if (!generation_) arm();
}

void Core::handle(const Compact&) {
  // Reference snapshots cannot represent evicted results or generation fences.
  if (state_.profile == Profile::sessions) return;
  if (state_.commit == state_.snapshot.index) return;
  Application app(group_, self_);
  if (state_.snapshot.index.value()) app.restore(state_.snapshot);
  const auto count = offset(state_.commit);
  for (std::uint64_t i = 0; i < count; ++i)
    (void)app.consume({{group_, self_, app.applied().next(), state_.log.at(i)}});
  auto snapshot = app.snapshot(term_at(state_.commit));
  if (!valid_snapshot(snapshot)) return;  // Capacity reached. Keep the original log.
  state_.log.erase(state_.log.begin(), state_.log.begin() + count);
  state_.snapshot = std::move(snapshot);
  dirty_ = true;
  for (auto& peer : peers_) peer.second.through.reset();
}

void Core::handle(const Timer& timer) {
  if (timer.generation != generation_) return;
  if (role_ == Role::leader) {
    broadcast();
  } else {
    role_ = Role::candidate;
    state_.term = state_.term.next();
    state_.vote = self_;
    dirty_ = true;
    grants_ = {self_};
    for (Node n : voters_) {
      if (n != self_) send(n, Vote{term_at(tail()), tail()});
    }
  }
  arm();
}

void Core::handle(const Propose& proposal) {
  if (role_ != Role::leader) return;
  if (state_.profile == Profile::sessions && state_.log.size() >= session_capacity) return;
  if (!matches_profile(state_.profile, proposal.request)) return;
  (void)tail().next().next();  // Reserve a representable next index.
  state_.log.push_back({state_.term, proposal.request});
  dirty_ = true;
  broadcast();
}

void Core::follow() {
  role_ = Role::follower;
  grants_.clear();
  peers_.clear();
}

void Core::handle(const Envelope& rpc) {
  if (rpc.profile != state_.profile) return;
  if (state_.profile == Profile::sessions && std::holds_alternative<InstallSnapshot>(rpc.body))
    return;
  if (auto append = std::get_if<Append>(&rpc.body))
    for (const auto& entry : append->entries)
      if (!matches_profile(state_.profile, entry.request)) return;
  if (rpc.from == self_ || !member(rpc.from) || !rpc.term.value()) return;
  if (rpc.term < state_.term) {
    if (std::holds_alternative<Vote>(rpc.body)) send(rpc.from, VoteReply{false});
    if (auto append = std::get_if<Append>(&rpc.body))
      send(rpc.from, AppendReply{append->probe, false});
    if (auto install = std::get_if<InstallSnapshot>(&rpc.body))
      send(rpc.from, AppendReply{install->probe, false});
    return;
  }

  // A leader has no election deadline. Others keep their existing deadline
  // on higher-term denials or responses, unless the handler resets it.
  const bool was_leader = role_ == Role::leader;
  if (rpc.term > state_.term) {
    follow();
    state_.term = rpc.term;
    state_.vote.reset();
    dirty_ = true;
  }
  std::visit([&](const auto& body) { receive(rpc.from, body); }, rpc.body);
  if (was_leader && role_ == Role::follower && !pending_.arm) arm();
}

void Core::receive(Node from, const Vote& vote) {
  const auto ours = std::pair{term_at(tail()), tail()};
  const bool grant = (!state_.vote || state_.vote == from) &&
                     std::pair{vote.last_term, vote.last_index} >= ours;
  if (grant) {
    if (!state_.vote) {
      state_.vote = from;
      dirty_ = true;
    }
    arm();
  }
  send(from, VoteReply{grant});
}

void Core::receive(Node from, const VoteReply& reply) {
  if (role_ != Role::candidate || !reply.granted) return;
  grants_.insert(from);
  if (grants_.size() <= voters_.size() / 2) return;

  role_ = Role::leader;
  for (Node n : voters_) {
    if (n != self_) peers_.emplace(n, Progress{tail().next(), Index{0}, 0, {}});
  }
  broadcast();
  arm();
}

void Core::receive(Node from, const Append& append) {
  follow();
  arm();
  send(from, AppendReply{append.probe, merge(append)});
}

void Core::receive(Node from, const InstallSnapshot& install) {
  follow();
  arm();
  const auto& s = install.snapshot;
  if (!s.index.value() || s.term > state_.term || !valid_snapshot(s) ||
      s.index.value() == std::numeric_limits<std::uint64_t>::max()) {
    send(from, AppendReply{install.probe, false});
    return;
  }
  if (s.index > state_.commit) {
    if (s.term < term_at(state_.commit)) {
      send(from, AppendReply{install.probe, false});
      return;
    }
    if (s.index <= tail() && term_at(s.index) == s.term)
      state_.log.erase(state_.log.begin(), state_.log.begin() + offset(s.index));
    else
      state_.log.clear();
    state_.snapshot = s;
    state_.commit = s.index;
  }
  // An already committed boundary is covered under Raft's non-Byzantine contract.
  send(from, AppendReply{install.probe, true});
}

bool Core::merge(const Append& append) {
  if (state_.profile == Profile::sessions &&
      (append.prev.value() > session_capacity ||
       append.entries.size() > session_capacity - append.prev.value())) return false;
  const auto base = state_.snapshot.index;
  if (append.prev > tail() || (append.prev == Index{0}) != (append.prev_term == Term{0}) ||
      append.entries.size() >= std::numeric_limits<std::uint64_t>::max() - append.prev.value() ||
      (append.prev >= base && term_at(append.prev) != append.prev_term)) return false;
  auto previous = append.prev_term;
  for (const auto& entry : append.entries) {
    if (!entry.term.value() || entry.term < previous || entry.term > state_.term) return false;
    previous = entry.term;
  }

  // A lost success can leave the leader retrying a now-compacted range.
  // An earlier end is covered by the committed prefix. For an overlap
  // verify the last included term before mutating the surviving suffix.
  if (append.prev < base && append.prev.value() + append.entries.size() < base.value())
    return previous <= state_.snapshot.term;
  Index matched = append.prev;
  for (const auto& entry : append.entries) {
    matched = matched.next();
    if (matched < base) continue;
    if (matched == base) {
      if (entry.term != state_.snapshot.term) return false;
      continue;
    }
    if (matched <= tail()) {
      if (state_.log.at(offset(matched) - 1) == entry) continue;
      if (matched <= state_.commit || term_at(matched) == entry.term) return false;
      state_.log.erase(state_.log.begin() + (offset(matched) - 1), state_.log.end());
    }
    state_.log.push_back(entry);
    dirty_ = true;
  }
  state_.commit = std::max(state_.commit, std::min(append.commit, matched));
  return true;
}

void Core::broadcast() {
  for (const auto& peer : peers_) replicate(peer.first);
}

void Core::replicate(Node to) {
  auto& peer = peers_.at(to);
  // Retry the same range until a reply arrives, even across heartbeats.
  // Replacing the token every tick could starve a slow but healthy link.
  if (!peer.through) {
    increment(peer.probe);
    peer.through = peer.next <= state_.snapshot.index ? state_.snapshot.index : tail();
  }
  if (peer.next <= state_.snapshot.index) {
    send(to, InstallSnapshot{peer.probe, state_.snapshot});
    return;
  }
  const Index prev{peer.next.value() - 1};
  const auto begin = state_.log.begin();
  send(to, Append{peer.probe, prev, term_at(prev),
                  {begin + offset(prev), begin + offset(*peer.through)}, state_.commit});
}

void Core::receive(Node from, const AppendReply& reply) {
  if (role_ != Role::leader) return;
  auto& peer = peers_.at(from);
  if (!peer.through || reply.probe != peer.probe) return;
  const Index end = *peer.through;
  peer.through.reset();
  if (reply.success) {
    peer.match = end;
    peer.next = end.next();
    decide();
    if (end < tail()) replicate(from);
  } else if (peer.next > peer.match.next()) {
    peer.next = Index{peer.next.value() - 1};
    replicate(from);
  }
}

void Core::decide() {
  std::vector<Index> copies{tail()};
  for (const auto& peer : peers_) copies.push_back(peer.second.match);
  std::sort(copies.begin(), copies.end());
  const auto majority = copies[copies.size() / 2];
  if (majority > state_.commit && term_at(majority) == state_.term) state_.commit = majority;
}
}  // namespace egalis::raft
