#include "egalis/raft/core.hpp"

#include <algorithm>
#include <utility>

namespace egalis::raft {
namespace {
void increment(std::uint64_t& counter) {
  if (counter == std::numeric_limits<std::uint64_t>::max())
    throw std::overflow_error("Raft counter exhausted");
  ++counter;
}
}  // namespace

Core::Core(Group group, Node self, std::vector<Node> voters, Jitter jitter, Persist persist)
    : group_(group), self_(self), voters_(std::move(voters)),
      jitter_(std::move(jitter)), persist_(std::move(persist)) {
  std::sort(voters_.begin(), voters_.end());
  if ((voters_.size() != 3 && voters_.size() != 5) || !member(self_) ||
      std::adjacent_find(voters_.begin(), voters_.end()) != voters_.end() ||
      !jitter_ || !persist_)
    throw std::invalid_argument("invalid Raft configuration");
}

bool Core::member(Node node) const {
  return std::binary_search(voters_.begin(), voters_.end(), node);
}

Term Core::term_at(Index index) const {
  return index.value() ? state_.log.at(index.value() - 1).term : Term{0};
}

Effects Core::step(const Event& event) {
  if (stopped_) return {};
  if (busy_) throw std::logic_error("reentrant Raft transition");
  busy_ = true;
  try {
    pending_ = {};
    dirty_ = false;
    std::visit([&](const auto& input) {
      if (input.group == group_ && input.to == self_ &&
          (generation_ || std::holds_alternative<Start>(event))) handle(input);
    }, event);

    // Hold the entire batch until storage confirms this transition.
    if (dirty_ && !persist_(group_, self_, state_)) stopped_ = true;
    if (!stopped_) {
      while (applied_ < commit_) {
        applied_ = applied_.next();
        pending_.apply.push_back({group_, self_, applied_, state_.log.at(applied_.value() - 1)});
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
  pending_.send.push_back({group_, self_, to, state_.term, std::move(body)});
}

void Core::handle(const Start&) {
  if (!generation_) arm();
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
  if (rpc.from == self_ || !member(rpc.from) || !rpc.term.value()) return;
  if (rpc.term < state_.term) {
    if (std::holds_alternative<Vote>(rpc.body)) send(rpc.from, VoteReply{false});
    if (auto append = std::get_if<Append>(&rpc.body))
      send(rpc.from, AppendReply{append->probe, false});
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

bool Core::merge(const Append& append) {
  if (append.prev > tail() || term_at(append.prev) != append.prev_term) return false;
  auto previous = append.prev_term;
  for (const auto& entry : append.entries) {
    if (!entry.term.value() || entry.term < previous || entry.term > state_.term) return false;
    previous = entry.term;
  }

  Index matched = append.prev;
  for (const auto& entry : append.entries) {
    matched = matched.next();
    if (matched <= tail()) {
      if (state_.log.at(matched.value() - 1) == entry) continue;
      if (matched <= commit_ || term_at(matched) == entry.term) return false;
      state_.log.erase(state_.log.begin() + (matched.value() - 1), state_.log.end());
    }
    state_.log.push_back(entry);
    dirty_ = true;
  }
  commit_ = std::max(commit_, std::min(append.commit, matched));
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
    peer.through = tail();
  }
  const Index prev{peer.next.value() - 1};
  const auto begin = state_.log.begin();
  send(to, Append{peer.probe, prev, term_at(prev),
                  {begin + prev.value(), begin + peer.through->value()}, commit_});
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
  if (majority > commit_ && term_at(majority) == state_.term) commit_ = majority;
}
}  // namespace egalis::raft
