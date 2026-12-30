#include "raft_sim.hpp"

#include <gtest/gtest.h>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace egalis::raft::simulation {
namespace {
TEST(RaftSimulation, ReplicatedConcurrentCasAndRetry) {
  for (auto size : {3u, 5u}) {
    const auto r = run({size});
    ASSERT_EQ(r.stop, "complete");
    ASSERT_EQ(r.history.size(), 7u);
    EXPECT_EQ(r.history[0].outcome, history::Outcome::unknown);
    EXPECT_LT(r.history[3].invoked, r.history[2].ended.value());
    EXPECT_NE(std::get<kv::CasResult>(r.history[2].result.value()).exchanged,
              std::get<kv::CasResult>(r.history[3].result.value()).exchanged);
    EXPECT_EQ(r.history[1].request, r.history[5].request);
    EXPECT_LT(r.history[4].ended.value(), r.history[5].invoked);
    EXPECT_EQ(std::get<kv::GetResult>(r.history[6].result.value()).value, "later");
    EXPECT_EQ(history::check(r.history), history::Verdict::valid);
    auto bad = r.history;
    bad.back().result = kv::GetResult{"first"};
    EXPECT_EQ(history::check(bad), history::Verdict::invalid);
    EXPECT_GT(r.coverage.at("truncate"), 0u);
  }
}

TEST(RaftSimulation, CompactAndRestoreAcrossPartition) {
  Plan plan;
  plan.compact = true;
  auto result = run(plan);
  ASSERT_EQ(result.stop, "complete");
  for (auto key : {"compact", "install", "restore", "truncate"})
    EXPECT_GT(result.coverage.at(key), 0u);
  auto trace = sim::parse_trace(sim::serialize(result.trace));
  EXPECT_EQ(replay(trace).stop, "complete");
  for (auto& d : trace.decisions) {
    if (d.kind == sim::DecisionKind::sent && d.fields.at(4) == Message{InstallSnapshot{}}.index()) {
      ASSERT_FALSE(d.detail.empty());
      d.detail.back() ^= 1;
      EXPECT_THROW((void)replay(trace), sim::ReplayDivergence);
      return;
    }
  }
  FAIL() << "missing snapshot transmission";
}

TEST(RaftSimulation, StrictReplay) {
  auto trace = sim::parse_trace(sim::serialize(run({5, 43}).trace));
  EXPECT_EQ(replay(trace).stop, "complete");
  const auto original = trace;
  trace.decisions.back().detail = "altered";
  EXPECT_THROW((void)replay(trace), sim::ReplayDivergence);
  trace = original;
  trace.seed = 9876;  // Playback uses recorded draws.
  EXPECT_EQ(replay(trace).stop, "complete");
  trace.decisions.push_back({sim::DecisionKind::protocol, {}, "extra"});
  EXPECT_THROW((void)replay(trace), sim::ReplayDivergence);
  trace.decisions.pop_back();
  trace.decisions.pop_back();
  EXPECT_THROW((void)replay(trace), sim::ReplayDivergence);
}

TEST(RaftSimulation, BudgetsFailClosed) {
  EXPECT_EQ(run({3, 1, 5}).stop, "event-limit");
  EXPECT_EQ(run({5, 1, 5000, 3}).stop, "time-limit");
}

TEST(RaftSimulation, ReplayFile) {
  auto path = std::getenv("RAFT_REPLAY");
  std::ifstream file(path ? path : RAFT_FIXTURE);
  ASSERT_TRUE(file);
  auto trace = sim::parse_trace(std::string{std::istreambuf_iterator<char>(file), {}});
  auto result = replay(trace);
  std::cout << result.stop << " after " << result.events << " events\n";
  EXPECT_EQ(result.stop, path ? trace.decisions.back().detail : "election-safety/term1");
}

TEST(RaftSimulation, MinimizedFailure) {
  Plan plan{3, 0, 5000, 300, true, "ndx"};
  const auto small = minimize(plan);
  EXPECT_EQ(small.faults, "d");
  EXPECT_EQ(run(small).stop, "election-safety/term1");
  std::ifstream file(RAFT_FIXTURE);
  ASSERT_TRUE(file);
  auto fixture = sim::parse_trace(std::string{std::istreambuf_iterator<char>(file), {}});
  for (int i = 0; i < 2; ++i)
    EXPECT_EQ(replay(fixture).stop, "election-safety/term1");
  auto restored = small;
  restored.mutant = false;
  EXPECT_EQ(run(restored).stop, "complete");
  plan.mutant = false;
  EXPECT_EQ(run(plan).stop, "complete");
}

TEST(RaftSimulation, DelayedDecision) {
  const std::vector<Entry> prefix{{Term{1}, {1, 1, kv::Put{"k", "v"}}},
                                  {Term{3}, {2, 1, kv::Get{"k"}}}};
  Certificates early;
  EXPECT_TRUE(early.election(Term{4}, {}));
  EXPECT_FALSE(early.decision(Term{3}, prefix));
  Certificates late;
  EXPECT_TRUE(late.decision(Term{3}, prefix));
  EXPECT_FALSE(late.election(Term{4}, {prefix.front()}));
  Certificates valid;
  EXPECT_TRUE(valid.election(Term{2}, {}));
  EXPECT_TRUE(valid.election(Term{4}, prefix));
  EXPECT_TRUE(valid.decision(Term{3}, prefix));
  EXPECT_TRUE(valid.election(Term{5}, prefix));
}

TEST(RaftSimulation, Explore) {
  std::map<std::string, unsigned> totals;
  std::uint64_t events = 0;
  auto check = [&](const Plan& plan) {
    auto r = run(plan);
    std::cout << plan.nodes << " voters seed " << plan.seed << " overrides " << plan.faults
              << " events " << r.events << " stop " << r.stop << '\n';
    for (auto& [key, n] : r.coverage) totals[key] += n;
    events += r.events;
    if (r.stop != "complete") {
      std::ofstream file;
      file.exceptions(std::ios::badbit | std::ios::failbit);
      file.open("first-failure.trace");
      file << sim::serialize(r.trace);
      file.close();
      ADD_FAILURE() << r.stop;
      return false;
    }
    return true;
  };
  for (auto n : {3u, 5u})
    for (char a : std::string("nldx"))
      for (char b : std::string("nldx"))
        ASSERT_TRUE(check({n, 0, 5000, 300, false, {a, b}}));
  for (unsigned seed = 1; seed <= 32; ++seed)
    ASSERT_TRUE(check({seed % 2 ? 3u : 5u, seed}));
  std::cout << "events " << events << '\n';
  for (auto& [key, n] : totals) std::cout << key << " " << n << '\n';
  EXPECT_EQ(totals["client-append-fault"], 64u);
  for (auto key : {"client-append-d", "client-append-l", "client-append-x", "drop", "delay", "duplicate", "partition", "truncate", "elected"})
    EXPECT_GT(totals[key], 0u);
}
}  // namespace
}  // namespace egalis::raft::simulation
