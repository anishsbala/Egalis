#pragma once

#include "history.hpp"
#include "egalis/sim/trace.hpp"

namespace egalis::raft::simulation {
class Certificates {
 public:
  bool election(Term, const std::vector<Entry>&);
  bool decision(Term, const std::vector<Entry>&);
 private:
  std::map<Term, std::vector<Entry>> elections_;
  std::vector<std::pair<Term, std::vector<Entry>>> decisions_;
};

struct Plan {
  std::uint64_t nodes = 3, seed = 0, budget = 5000, ticks = 300;
  bool mutant = false;
  std::string faults = "";  // Overrides for the first sends.
  bool compact = false;
};
struct Report {
  sim::TraceData trace;
  std::vector<history::Attempt> history;
  std::map<std::string, unsigned> coverage;
  std::string stop;
  std::uint64_t events = 0;
};
Report run(Plan plan);
Report replay(const sim::TraceData& trace);
Plan minimize(Plan plan);
}  // namespace egalis::raft::simulation
