#pragma once
#include "history.hpp"
#include "egalis/raft/session.hpp"

namespace egalis::raft::history {
struct SessionAttempt {
  Group group;
  SessionRequest request;
  std::uint64_t invoked;
  std::optional<std::uint64_t> ended;
  Outcome outcome;
  std::optional<SessionOutcome> reply;
  bool operator==(const SessionAttempt&) const = default;
};

// Each extension starts after the preceding chunk's last observed event.
// Pending and timed-out calls may still execute, even after such a cut.
class SessionHistory {
 public:
  [[nodiscard]] Verdict extend(const std::vector<SessionAttempt>&, std::size_t budget = 100000);
 private:
  struct Client {
    std::uint64_t generation = 0, floor = 0;
    bool active = false;
    bool operator==(const Client&) const = default;
    std::map<std::uint64_t, std::pair<kv::Command, SessionOutcome>> completed;
  };
  struct State {
    std::map<std::pair<Group, std::uint64_t>, Client> clients;
    std::map<Group, std::map<std::string, std::string>> values;
    std::vector<SessionAttempt> outstanding;
    bool operator==(const State&) const = default;
    SessionOutcome apply(const SessionAttempt&);
  };
  std::vector<State> frontier_{1};
  std::optional<std::uint64_t> last_;
  Verdict verdict_ = Verdict::valid;
};
[[nodiscard]] Verdict check_sessions(const std::vector<SessionAttempt>&,
                                     std::size_t budget = 100000);
}  // namespace egalis::raft::history
