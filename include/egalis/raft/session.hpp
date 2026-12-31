#pragma once
#include "egalis/raft/core.hpp"
#include <array>

namespace egalis::raft {
struct OpenSession { bool operator==(const OpenSession&) const = default; };
struct Expire { bool operator==(const Expire&) const = default; };
struct Ack {
  std::uint64_t through;
  bool operator==(const Ack&) const = default;
};
struct Operation {
  std::uint64_t sequence;
  kv::Command command;
  bool operator==(const Operation&) const = default;
};
using SessionAction = std::variant<OpenSession, Expire, Ack, Operation>;
struct SessionRequest {
  std::uint64_t slot, generation;
  SessionAction action;
  bool operator==(const SessionRequest&) const = default;
};
enum class SessionStatus { ok, uncertain, conflict, gap, window, capacity, invalid };
struct SessionOutcome {
  SessionStatus status;
  std::optional<kv::Result> result{};
  bool operator==(const SessionOutcome&) const = default;
};

inline constexpr std::size_t session_slots = 32, session_window = 16;
inline constexpr std::size_t session_field_limit = 4096, live_key_limit = 1024;
bool valid_session_request(const SessionRequest&);

Request session_entry(const SessionRequest&);
bool matches_profile(Profile, const Request&);

class SessionApplication {
 public:
  SessionApplication(Group group, Node self) : group_(group), self_(self) {}
  // Called exactly once per committed position, including rejected commands.
  SessionOutcome consume(const Apply&);
  SessionOutcome consume(Group, Node, Index, const SessionRequest&);
  Snapshot snapshot(Term, const std::vector<Node>& voters) const;
  void restore(const Snapshot&, const std::vector<Node>& voters, bool split = false);
  Index applied() const { require_healthy(); return applied_; }
  std::optional<std::string> read(const std::string& key) const {
    require_healthy();
    return state_.read(key);
  }

 private:
  // Allocation failure may interrupt a KV update or result copy. Rebuild
  // from committed state before allowing observations or another command.
  bool failed_ = false;
  void require_healthy() const {
    if (failed_) throw std::logic_error("session application requires reconstruction");
  }
  struct Slot {
    std::uint64_t generation = 0, floor = 0;
    bool active = false;
    std::map<std::uint64_t, std::pair<kv::Command, SessionOutcome>> cache;
  };
  SessionOutcome apply(const SessionRequest&);
  SessionOutcome execute(const kv::Command&);
  Group group_;
  Node self_;
  Index applied_{0};
  kv::StateMachine state_;
  std::array<Slot, session_slots> slots_{};
};
}  // namespace egalis::raft
