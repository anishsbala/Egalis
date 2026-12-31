#pragma once

#include "egalis/kv/command.hpp"

#include <compare>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <variant>
#include <vector>

namespace egalis::raft {
template<class Tag, bool positive = false>
class Number {
 public:
  constexpr explicit Number(std::uint64_t value) : value_(value) {
    if (positive && !value) throw std::invalid_argument("zero identity");
  }
  constexpr auto value() const { return value_; }
  Number next() const {
    if (value_ == std::numeric_limits<std::uint64_t>::max())
      throw std::overflow_error("Raft counter exhausted");
    return Number{value_ + 1};
  }
  auto operator<=>(const Number&) const = default;
 private:
  std::uint64_t value_;
};
using Group = Number<struct GroupTag, true>;
using Node = Number<struct NodeTag, true>;
using Term = Number<struct TermTag>;
using Index = Number<struct IndexTag>;

enum class Profile { reference, sessions };
enum class SessionKind { open, expire, ack, operation };
struct SessionTag {
  std::uint64_t generation;
  SessionKind kind;
  bool operator==(const SessionTag&) const = default;
};

struct Request {
  std::uint64_t client, sequence;
  kv::Command command;
  std::optional<SessionTag> session{};
  bool operator==(const Request&) const = default;
};
struct Entry {
  Term term;
  Request request;
  bool operator==(const Entry&) const = default;
};
using Id = std::pair<std::uint64_t, std::uint64_t>;
using Cache = std::map<Id, std::pair<kv::Command, kv::Result>>;
struct Snapshot {
  Index index{0};
  Term term{0};
  std::map<std::string, std::string> values;
  Cache cache;
  std::string session_image{};
  bool operator==(const Snapshot&) const = default;
};
inline constexpr std::size_t max_snapshot_records = 65536;
inline constexpr std::size_t max_snapshot_payload = 8 * 1024 * 1024;
bool valid_snapshot(const Snapshot&);

struct Persistent {
  Term term{0};
  std::optional<Node> vote;
  std::vector<Entry> log;
  Index commit{0};
  Snapshot snapshot{};
  Profile profile = Profile::reference;
  bool operator==(const Persistent&) const = default;
};

struct Vote { Term last_term; Index last_index; };
struct VoteReply { bool granted; };
struct Append {
  std::uint64_t probe;
  Index prev;
  Term prev_term;
  std::vector<Entry> entries;
  Index commit;
};
struct AppendReply { std::uint64_t probe; bool success; };
struct InstallSnapshot { std::uint64_t probe; Snapshot snapshot; };
using Message = std::variant<Vote, VoteReply, Append, AppendReply, InstallSnapshot>;
struct Envelope { Group group; Node from, to; Term term; Message body; Profile profile = Profile::reference; };
struct Start { Group group; Node to; };
struct Timer {
  Group group;
  Node to;
  std::uint64_t generation, delay;
  bool operator==(const Timer&) const = default;
};
struct Propose { Group group; Node to; Request request; };
struct Compact { Group group; Node to; };
using Event = std::variant<Start, Timer, Envelope, Propose, Compact>;
struct Apply { Group group; Node to; Index index; Entry entry; };
struct Effects {
  std::optional<Timer> arm;
  std::vector<Envelope> send;
  std::vector<Apply> apply;
  std::optional<Snapshot> restore;
};

enum class Role { follower, candidate, leader };
struct Progress {
  Index next, match;
  std::uint64_t probe = 0;
  std::optional<Index> through;
};

class Core {
 public:
  using Jitter = std::function<std::uint64_t()>;
  using Persist = std::function<bool(Group, Node, const Persistent&)>;
  Core(Group group, Node self, std::vector<Node> voters, Jitter jitter, Persist persist,
       Persistent recovered = {});
  Core(const Core&) = delete;
  Core& operator=(const Core&) = delete;

  [[nodiscard]] Effects step(const Event&);
  const Persistent& state() const { return state_; }
  Role role() const { return role_; }
  Index commit() const { return state_.commit; }
  Index applied() const { return applied_; }
  bool stopped() const { return stopped_; }
  const Progress& progress(Node peer) const { return peers_.at(peer); }

 private:
  Index tail() const { return Index{state_.snapshot.index.value() + state_.log.size()}; }
  std::uint64_t offset(Index index) const { return index.value() - state_.snapshot.index.value(); }
  Term term_at(Index index) const;
  bool member(Node node) const;
  void arm();
  void send(Node to, Message body);
  void handle(const Start&);
  void handle(const Compact&);
  void handle(const Timer&);
  void handle(const Propose&);
  void handle(const Envelope&);
  void follow();
  void receive(Node from, const Vote&);
  void receive(Node from, const VoteReply&);
  void receive(Node from, const InstallSnapshot&);
  void receive(Node from, const Append&);
  void receive(Node from, const AppendReply&);
  void replicate(Node to);
  void broadcast();
  bool merge(const Append&);
  void decide();

  Group group_;
  Node self_;
  std::vector<Node> voters_;
  Jitter jitter_;
  Persist persist_;
  Persistent state_;
  Role role_ = Role::follower;
  Index applied_{0};
  bool stopped_ = false, busy_ = false, dirty_ = false;
  std::uint64_t generation_ = 0;
  Effects pending_;
  std::set<Node> grants_;
  std::map<Node, Progress> peers_;
};
}  // namespace egalis::raft
