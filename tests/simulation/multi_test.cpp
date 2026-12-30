#include "egalis/raft/client.hpp"
#include "egalis/raft/loopback.hpp"
#include "history.hpp"

#include <deque>
#include <gtest/gtest.h>

namespace egalis::raft {
namespace {
struct Cell {
  std::optional<Core> core;
  std::optional<Application> app;
  std::optional<Timer> timer;
  std::string disk;
  std::optional<Reply> last;
};

struct Host {
  std::map<Group, Cell> groups;
};

struct Schedule {
  const loopback::Split split{3, 2000};
  std::map<Node, Host> hosts;
  std::deque<Envelope> queue;
  std::vector<history::Attempt> attempts;
  std::uint64_t clock = 0;
  bool isolate_left = false;

  Cell& at(Group group, Node node) { return hosts[node].groups[group]; }

  void step(Group group, Node node, const Event& event) {
    auto& cell = at(group, node);
    auto effects = cell.core->step(event);
    ASSERT_FALSE(cell.core->stopped());
    if (effects.arm) cell.timer = effects.arm;
    if (effects.restore) cell.app->restore(*effects.restore);
    for (const auto& reply : cell.app->consume(effects.apply)) cell.last = reply;
    for (const auto& msg : effects.send) {
      ASSERT_EQ(msg.group, group);
      if (!isolate_left || group != Group{1}) queue.push_back(msg);
    }
  }

  void boot(Node node) {
    for (Group group : {Group{1}, Group{2}}) {
      auto id = split.cluster(group).identity(node);
      auto& cell = at(group, node);
      cell.core.reset();
      cell.timer.reset();
      cell.last.reset();
      cell.app.emplace(group, node);
      auto recovered = cell.disk.empty() ? Persistent{} : codec::decode(id, cell.disk);
      cell.core.emplace(group, node, id.voters, [] { return 0; },
          [id, &cell](Group g, Node n, const Persistent& image) {
            if (g != id.group || n != id.self) return false;
            cell.disk = codec::encode(id, image);
            return true;
          }, recovered);
      step(group, node, Start{group, node});
    }
  }

  void drain() {
    unsigned budget = 100;
    while (!queue.empty()) {
      ASSERT_GT(budget--, 0u);
      auto msg = queue.front();
      queue.pop_front();
      auto cluster = split.cluster(msg.group);
      auto bytes = wire::encode(msg, cluster.identity(msg.from));
      auto frame = wire::decode(bytes, cluster.identity(msg.to));
      step(msg.group, msg.to, std::get<Envelope>(frame));
    }
  }

  void fire(Group group, Node node) {
    auto timer = at(group, node).timer.value();
    step(group, node, timer);
    drain();
  }

  void invoke(Node node, const Request& req, std::optional<kv::Result> expected) {
    auto group = route(req);
    auto& cell = at(group, node);
    auto begin = ++clock;
    cell.last.reset();
    step(group, node, Propose{group, node, req});
    drain();
    fire(group, node);
    if (expected) {
      ASSERT_TRUE(cell.last);
      EXPECT_EQ(cell.last->group, group);
      EXPECT_EQ(cell.last->request, req);
      EXPECT_EQ(cell.last->result, expected);
      attempts.push_back({group, req, begin, ++clock, history::Outcome::completed, cell.last->result});
    } else {
      EXPECT_FALSE(cell.last);
      attempts.push_back({group, req, begin, ++clock, history::Outcome::unknown, {}});
    }
  }
};

TEST(MultiRaft, DeterministicIsolationAndHostRecovery) {
  Schedule sim;
  Node a{1}, b{2}, c{3};
  Group left{1}, right{2};
  for (Node n : {a,b,c}) sim.boot(n);
  sim.fire(left,a);
  sim.fire(right,b);
  ASSERT_EQ(sim.at(left,a).core->role(), Role::leader);
  ASSERT_EQ(sim.at(right,b).core->role(), Role::leader);
  const Request l{1,1,kv::CompareAndSwap{"l",{},"one"}};
  const Request r{1,1,kv::CompareAndSwap{"m",{},"two"}};
  sim.invoke(a,l,kv::CasResult{true,{}});
  sim.invoke(b,r,kv::CasResult{true,{}});
  sim.isolate_left = true;
  const Request stalled{1,2,kv::Put{"l","three"}};
  sim.invoke(a,stalled,{});
  sim.fire(left,c);
  sim.fire(left,c);
  sim.invoke(b,{1,2,kv::Put{"m","four"}},kv::PutResult{});
  EXPECT_EQ(sim.at(left,a).core->commit(), Index{1});
  EXPECT_EQ(sim.at(right,b).core->commit(), Index{2});
  EXPECT_GT(sim.at(left,c).core->state().term, sim.at(right,c).core->state().term);
  sim.isolate_left = false;
  sim.boot(a);
  sim.fire(left,c);
  ASSERT_EQ(sim.at(left,c).core->role(), Role::leader);
  EXPECT_EQ(sim.at(right,b).core->role(), Role::leader);
  sim.invoke(c,stalled,kv::PutResult{});
  sim.invoke(c,l,kv::CasResult{true,{}});
  sim.invoke(b,r,kv::CasResult{true,{}});
  sim.invoke(c,{1,3,kv::Get{"l"}},kv::GetResult{"three"});
  sim.invoke(b,{1,3,kv::Get{"m"}},kv::GetResult{"four"});
  for (Node n : {a,b,c}) {
    EXPECT_TRUE(sim.at(left,n).app->equivalent(*sim.at(left,c).app));
    EXPECT_TRUE(sim.at(right,n).app->equivalent(*sim.at(right,b).app));
  }
  EXPECT_EQ(history::check(sim.attempts), history::Verdict::valid);
}
}
}  // namespace egalis::raft
