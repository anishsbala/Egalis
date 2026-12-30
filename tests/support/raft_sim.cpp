#include "raft_sim.hpp"

#include "egalis/raft/client.hpp"
#include "egalis/sim/scheduler.hpp"

#include <algorithm>
#include <set>
#include <utility>

namespace egalis::raft::simulation {
namespace {
bool extends(const std::vector<Entry>& log, const std::vector<Entry>& prefix) {
  return log.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), log.begin());
}
}  // namespace

bool Certificates::election(Term term, const std::vector<Entry>& log) {
  for (auto& [decision, prefix] : decisions_)
    if (decision < term && !extends(log, prefix)) return false;
  return elections_.emplace(term, log).first->second == log;
}

bool Certificates::decision(Term term, const std::vector<Entry>& prefix) {
  for (auto& [election, log] : elections_)
    if (term < election && !extends(log, prefix)) return false;
  decisions_.emplace_back(term, prefix);
  return true;
}

namespace {
using U = std::uint64_t;
using Kind = sim::DecisionKind;
using Log = std::vector<Entry>;
constexpr Group group{1};
const Request stranded{7, 1, kv::Put{"orphan", "lost"}};
const Request first{1, 1, kv::Put{"x", "first"}};
const Request left{2, 1, kv::CompareAndSwap{"y", {}, "L"}};
const Request right{3, 1, kv::CompareAndSwap{"y", {}, "R"}};
const Request later{1, 2, kv::Put{"x", "later"}};
const Request read{4, 1, kv::Get{"x"}};

std::string describe(const Request& r) {
  auto s = std::to_string(r.client) + "." + std::to_string(r.sequence) + ":";
  if (auto put = std::get_if<kv::Put>(&r.command)) return s + "put " + put->key + " " + put->value;
  if (auto cas = std::get_if<kv::CompareAndSwap>(&r.command))
    return s + "cas " + cas->key + " " + cas->expected.value_or("-") + " " + cas->desired;
  return s + "get " + std::get<kv::Get>(r.command).key;
}

std::string describe(const Log& log) {
  std::string s;
  for (auto& e : log) s += " [" + std::to_string(e.term.value()) + " " + describe(e.request) + "]";
  return s;
}

std::string describe(const kv::Result& result) {
  if (auto get = std::get_if<kv::GetResult>(&result)) return "get " + get->value.value_or("-");
  if (auto cas = std::get_if<kv::CasResult>(&result))
    return std::string(cas->exchanged ? "yes " : "no ") + cas->observed.value_or("-");
  return "put";
}

sim::Decision message(const Envelope& e) {
  sim::Decision d{Kind::sent, {e.group.value(), e.from.value(), e.to.value(), e.term.value(),
                               e.body.index()}, {}};
  if (auto v = std::get_if<Vote>(&e.body))
    d.fields.insert(d.fields.end(), {v->last_term.value(), v->last_index.value()});
  if (auto r = std::get_if<VoteReply>(&e.body)) d.fields.push_back(r->granted);
  if (auto a = std::get_if<Append>(&e.body)) {
    d.fields.insert(d.fields.end(), {a->probe, a->prev.value(), a->prev_term.value(), a->commit.value()});
    d.detail = describe(a->entries);
  }
  if (auto r = std::get_if<AppendReply>(&e.body))
    d.fields.insert(d.fields.end(), {r->probe, r->success});
  if (auto install = std::get_if<InstallSnapshot>(&e.body)) {
    const auto& s = install->snapshot;
    d.fields.insert(d.fields.end(), {install->probe, s.index.value(), s.term.value()});
    // Trace decisions allow 16 scalar fields. Length-prefix variable data
    // in the binary detail so absent, empty and arbitrary bytes stay distinct.
    auto number = [&](U value) { d.detail += std::to_string(value) + ":"; };
    auto bytes = [&](const std::string& value) {
      number(value.size());
      d.detail += value;
    };
    auto optional = [&](const std::optional<std::string>& value) {
      number(value.has_value());
      if (value) bytes(*value);
    };
    number(s.values.size());
    for (const auto& [key, value] : s.values) { bytes(key); bytes(value); }
    number(s.cache.size());
    for (const auto& [id, pair] : s.cache) {
      const auto& [cmd, result] = pair;
      number(id.first);
      number(id.second);
      number(cmd.index());
      number(result.index());
      std::visit([&](const auto& op) { bytes(op.key); }, cmd);
      if (auto put = std::get_if<kv::Put>(&cmd)) bytes(put->value);
      if (auto cas = std::get_if<kv::CompareAndSwap>(&cmd)) {
        optional(cas->expected);
        bytes(cas->desired);
      }
      if (auto get = std::get_if<kv::GetResult>(&result)) optional(get->value);
      if (auto cas = std::get_if<kv::CasResult>(&result)) {
        number(cas->exchanged);
        optional(cas->observed);
      }
    }
  }
  return d;
}

struct Failure { std::string signature; };
void require(bool ok, const std::string& reason) {
  if (!ok) throw Failure{reason};
}

struct Replica {
  Persistent image;
  Core core;
  Application app;
  Replica(Node n, const std::vector<Node>& voters, Core::Jitter jitter)
      : core(group, n, voters, std::move(jitter), [this, n](Group g, Node to, const Persistent& p) {
          if (g != group || to != n) return false;
          image = p;
          return true;
        }), app(group, n) {}
};

// Keep historical witnesses even after a voter steps down or loses a suffix.
struct Observer {
  std::map<Term, Node> winners;
  std::map<std::pair<Term, Node>, Node> votes;
  std::map<std::pair<Term, Node>, std::set<Node>> grants;
  std::map<std::pair<Term, U>, Log> prefixes;
  std::map<Index, Application> snapshots;
  Log committed;
  Certificates certificates;

  void elected(Term t, Node n) {
    require(winners.emplace(t, n).first->second == n,
            "election-safety/term" + std::to_string(t.value()));
  }

  Log expanded(const Persistent& p) const {
    const auto index = p.snapshot.index;
    require(index <= p.commit && index.value() <= committed.size(), "snapshot-boundary");
    Log result(committed.begin(), committed.begin() + index.value());
    if (index.value())
      require(snapshots.contains(index) &&
              snapshots.at(index).snapshot(result.back().term) == p.snapshot, "snapshot-state");
    result.insert(result.end(), p.log.begin(), p.log.end());
    return result;
  }

  void check(Node n, const std::map<Node, Replica>& replicas, const Persistent& before,
             Index old_commit, Role old_role, const Event& input, const Effects& out) {
    auto& r = replicas.at(n);
    auto& c = r.core;
    auto& state = c.state();
    auto log = expanded(state);
    auto previous = expanded(before);
    auto t = state.term;
    require(!c.stopped() && state == r.image, "persistence");
    require(t >= before.term && (t != before.term || !before.vote || state.vote == before.vote),
            "monotone-term-vote");
    if (state.vote)
      require(votes.emplace(std::pair{t, n}, *state.vote).first->second == *state.vote, "vote-twice");
    if (state.vote == n) grants[{t, n}].insert(n);
    if (auto e = std::get_if<Envelope>(&input)) {
      if (auto v = std::get_if<VoteReply>(&e->body); v && v->granted) {
        auto vote = votes.find({e->term, e->from});
        require(vote != votes.end() && vote->second == n, "unsupported-grant");
        grants[{e->term, n}].insert(e->from);
      }
    }
    require(c.commit() >= old_commit && c.commit().value() <= log.size(), "commit-index");
    require(std::equal(previous.begin(), previous.begin() + old_commit.value(), log.begin()),
            "committed-overwrite");
    Log prefix;
    for (auto& entry : log) {
      require(entry.term <= t && entry.term.value() &&
              (prefix.empty() || entry.term >= prefix.back().term), "log-order");
      prefix.push_back(entry);
      require(prefixes.emplace(std::pair{entry.term, prefix.size()}, prefix).first->second == prefix,
              "log-matching");
    }
    if (c.role() == Role::leader) {
      elected(t, n);
      require(grants[{t, n}].size() > replicas.size() / 2, "election-quorum");
      if (old_role != Role::leader)
        require(certificates.election(t, log), "leader-completeness");
      else
        require(log.size() >= previous.size() &&
                std::equal(previous.begin(), previous.end(), log.begin()), "leader-append-only");
      if (c.commit() > old_commit) {
        auto k = c.commit().value();
        require(log.at(k - 1).term == t, "old-term-decision");
        U copies = 0;
        for (auto& [peer, other] : replicas) {
          auto entries = expanded(other.image);
          if ((peer == n || c.progress(peer).match >= c.commit()) && entries.size() >= k &&
              std::equal(log.begin(), log.begin() + k, entries.begin())) ++copies;
        }
        require(copies > replicas.size() / 2, "commit-quorum");
        require(certificates.decision(t, {log.begin(), log.begin() + k}), "delayed-decision");
        if (k > committed.size()) {
          require(std::equal(committed.begin(), committed.end(), log.begin()), "decision-overwrite");
          committed.assign(log.begin(), log.begin() + k);
        }
      }
    }
    auto k = c.commit().value();
    require(k <= committed.size() && std::equal(log.begin(), log.begin() + k, committed.begin()),
            "committed-prefix");
    auto applied = old_commit;
    if (out.restore) {
      require(*out.restore == state.snapshot && out.restore->index > applied, "snapshot-order");
      applied = out.restore->index;
    }
    for (auto& a : out.apply) {
      applied = applied.next();
      require(a.group == group && a.to == n && a.index == applied && applied <= c.commit() &&
              a.entry == committed.at(applied.value() - 1), "apply-order");
    }
    require(applied == c.commit() && c.applied() == applied, "apply-index");
  }

  void compare(const Application& app, Index index) {
    require(app.applied() == index && snapshots.emplace(index, app).first->second.equivalent(app),
            "application-divergence");
  }
};

class Runner {
  Plan plan;
  sim::Trace trace;
  sim::Random rng;
  Report result;
  Observer observer;
  std::vector<Node> voters;
  std::map<Node, Replica> nodes;
  std::optional<Node> isolated;
  std::map<std::size_t, Node> waiting;
  U sequence = 0, sends = 0;
  sim::Scheduler queue{[this](sim::EventAction action, const sim::EventInfo& info) {
    auto kind = action == sim::EventAction::scheduled ? Kind::scheduled : Kind::executed;
    trace.record({kind, {info.id.value, info.sequence.value, info.time.ticks}, info.label});
  }};

  U now() const { return queue.now().ticks; }
  bool blocked(const Envelope& e) const { return e.from == isolated || e.to == isolated; }

  void transmit(Envelope e) {
    if (std::holds_alternative<InstallSnapshot>(e.body)) ++result.coverage["install"];
    auto d = message(e);
    d.fields.push_back(++sends);
    trace.record(d);
    char fault = 'n';
    if (blocked(e)) fault = 'p';
    else if (sends <= plan.faults.size()) fault = plan.faults[sends - 1];
    else if (auto a = std::get_if<Append>(&e.body); a && !a->entries.empty() &&
             !result.coverage.contains("client-append-fault")) {
      fault = std::string_view("ldx")[trace.choose(rng, 0, 2, "client-append")];
      ++result.coverage["client-append-fault"];
      ++result.coverage[std::string("client-append-") + fault];
    } else if (plan.seed && now() < 35)
      fault = std::string_view("nnnnnldx")[trace.choose(rng, 0, 7, "network")];
    trace.record({Kind::plan, {sends}, std::string(1, fault)});
    if (fault == 'p' || fault == 'x') {
      ++result.coverage[fault == 'p' ? "partition" : "drop"];
      return;
    }
    if (fault == 'l') ++result.coverage["delay"];
    if (fault == 'd') ++result.coverage["duplicate"];
    auto deliver = [this, e, id = sends] {
      if (blocked(e)) {
        trace.record({Kind::discarded, {id}, "partition"});
        ++result.coverage["partition"];
      } else {
        trace.record({Kind::delivered, {id}, {}});
        step(e.to, e);
      }
    };
    queue.schedule_after({fault == 'l' ? 9u : 1u}, "rpc " + std::to_string(sends), deliver);
    if (fault == 'd') queue.schedule_after({3}, "copy " + std::to_string(sends), deliver);
  }

  void reply(const Reply& reply) {
    require(reply.result.has_value(), "identity-mismatch");
    for (auto it = waiting.begin(); it != waiting.end(); ++it) {
      auto& a = result.history[it->first];
      if (reply.to == it->second && reply.group == a.group && reply.request == a.request) {
        a.ended = ++sequence;
        a.outcome = history::Outcome::completed;
        a.result = reply.result;
        trace.record({Kind::protocol, {sequence, now(), it->first, reply.to.value(), reply.index.value()},
                      "reply " + describe(*a.result)});
        waiting.erase(it);
        break;
      }
    }
  }

  void step(Node n, const Event& input) {
    auto& r = nodes.at(n);
    auto& c = r.core;
    auto before = c.state();
    auto old_commit = c.commit();
    auto role = c.role();
    auto out = c.step(input);
    if (out.arm) {
      auto timer = *out.arm;
      trace.record({Kind::timer, {n.value(), timer.generation, timer.delay}, {}});
      queue.schedule_after({timer.delay}, "timer " + std::to_string(n.value()) + "/" +
                           std::to_string(timer.generation), [this, n, timer] { step(n, timer); });
    }
    observer.check(n, nodes, before, old_commit, role, input, out);
    if (role != Role::leader && c.role() == Role::leader) {
      ++result.coverage["elected"];
      if (plan.mutant && result.coverage.contains("duplicate")) {
        auto fake = n == voters.front() ? voters.back() : voters.front();
        trace.record({Kind::protocol, {fake.value(), c.state().term.value()}, "injected second winner"});
        observer.elected(c.state().term, fake);
      }
    }
    if (c.state().term > before.term && c.role() == Role::candidate) ++result.coverage["campaign"];
    auto log = observer.expanded(c.state());
    auto previous = observer.expanded(before);
    if (out.restore) {
      ++result.coverage["restore"];
      r.app.restore(*out.restore);
      observer.compare(r.app, out.restore->index);
    }
    if (log.size() < previous.size() || !std::equal(previous.begin(), previous.end(), log.begin()))
      ++result.coverage["truncate"];
    for (auto& a : out.apply) {
      auto replies = r.app.consume({a});
      require(replies.size() == 1 && replies.front().request == a.entry.request &&
              replies.front().index == a.index && replies.front().to == n &&
              replies.front().group == group, "reply-routing");
      observer.compare(r.app, a.index);
      reply(replies.front());
    }
    observer.compare(r.app, c.applied());
    for (auto& e : out.send) transmit(e);
  }

  void until(auto done) {
    while (!done()) {
      require(result.events < plan.budget, "event-limit");
      ++result.events;
      require(queue.step(), "queue-empty");
    }
  }

  std::optional<Node> stable() const {
    std::optional<Node> leader;
    for (auto& [n, r] : nodes) {
      if (n != isolated && r.core.role() == Role::leader) {
        if (leader) return {};
        leader = n;
      }
    }
    if (leader)
      for (auto& [n, r] : nodes)
        if (n != isolated && r.core.state().term != nodes.at(*leader).core.state().term) return {};
    return leader;
  }

  void propose(Node n, Request request) {
    auto id = result.history.size();
    result.history.push_back({group, request, ++sequence, {}, history::Outcome::pending, {}});
    waiting.emplace(id, n);
    trace.record({Kind::protocol, {sequence, now(), id, n.value()}, "invoke " + describe(request)});
    queue.schedule_after({0}, "client " + std::to_string(id),
                         [this, n, request] { step(n, Propose{group, n, request}); });
  }

  void scenario() {
    queue.schedule_at({plan.ticks}, "deadline", [] { throw Failure{"time-limit"}; });
    for (auto n : voters) {
      nodes.try_emplace(n, n, voters, [this, n] {
        auto offset = (n.value() - 1) * 2;
        return trace.choose(rng, plan.seed ? 0 : offset, plan.seed ? 9 : offset,
                            "jitter " + std::to_string(n.value()));
      });
      queue.schedule_at({0}, "start " + std::to_string(n.value()),
                        [this, n] { step(n, Start{group, n}); });
    }
    until([&] { return now() >= 60 && stable(); });
    isolated = stable();
    trace.record({Kind::link, {now(), isolated->value()}, "isolate"});
    propose(*isolated, stranded);
    queue.schedule_after({5}, "timeout", [this] {
      require(waiting.erase(0) == 1, "isolated-success");
      auto& a = result.history.front();
      a.ended = ++sequence;
      a.outcome = history::Outcome::unknown;
      trace.record({Kind::protocol, {sequence, now(), 0}, "unknown"});
    });
    until([&] { return waiting.empty() && stable(); });
    auto leader = *stable();
    auto drain = [&] { until([&] { return waiting.empty(); }); };
    propose(leader, first);
    drain();
    if (plan.compact) {
      queue.schedule_after({0}, "compact " + std::to_string(leader.value()), [this, leader] {
        step(leader, Compact{group, leader});
        require(nodes.at(leader).image.snapshot.index == Index{1}, "compact-boundary");
        ++result.coverage["compact"];
      });
      until([&] { return result.coverage.contains("compact"); });
    }
    trace.record({Kind::link, {now(), isolated->value()}, "heal"});
    isolated.reset();
    propose(leader, left);
    propose(leader, right);
    drain();
    for (auto& request : {later, first, read}) {
      propose(leader, request);
      drain();
    }
    until([&] {
      return stable() && std::all_of(nodes.begin(), nodes.end(), [](const auto& item) {
        return item.second.app.applied() == Index{6};
      });
    });
    require(result.coverage.contains("truncate"), "missing-repair");
    for (auto& item : nodes) {
      auto& r = item.second;
      require(observer.expanded(r.core.state()) == observer.committed && !r.app.state().read("orphan") &&
              r.app.state().read("x") == "later", "final-state");
    }
    auto verdict = history::check(result.history);
    require(verdict != history::Verdict::unknown, "history-unknown");
    require(verdict == history::Verdict::valid, "history-invalid");
  }

 public:
  Runner(Plan p, sim::Trace t) : plan(std::move(p)), trace(std::move(t)), rng(plan.seed) {}

  Report execute(std::string revision) {
    if ((plan.nodes != 3 && plan.nodes != 5) || plan.faults.find_first_not_of("nldx") != std::string::npos)
      throw std::invalid_argument("invalid schedule");
    trace.record({Kind::configured, {plan.compact ? 2u : 1u, plan.nodes, plan.budget,
                                      plan.ticks, plan.mutant}, plan.faults});
    trace.record({Kind::configured, {}, revision});
    trace.record({Kind::configured, {}, "RAFT_REPLAY=first-failure.trace egalis_raft_sim_tests --gtest_filter=RaftSimulation.ReplayFile"});
    sim::Decision roster{Kind::configured, {group.value()}, "empty term0 vote-none log0 applied0 kv-empty"};
    for (U i = 1; i <= plan.nodes; ++i) {
      voters.emplace_back(i);
      roster.fields.push_back(i);
    }
    trace.record(roster);
    for (auto& r : {stranded, first, left, right, later, first, read})
      trace.record({Kind::configured, {}, describe(r)});
    try {
      scenario();
      result.stop = "complete";
    } catch (const Failure& failure) {
      result.stop = failure.signature;
    }
    for (auto& [n, r] : nodes) {
      auto& c = r.core;
      auto& s = c.state();
      trace.record({Kind::protocol, {n.value(), s.term.value(), s.vote ? s.vote->value() : 0,
                    static_cast<U>(c.role()), c.commit().value(), c.applied().value(), r.app.applied().value()},
                    describe(s.log) + " x=" + r.app.state().read("x").value_or("-") +
                    " y=" + r.app.state().read("y").value_or("-") +
                    " orphan=" + r.app.state().read("orphan").value_or("-")});
    }
    trace.record({Kind::protocol, {result.events, now(), queue.pending()}, result.stop});
    trace.verify_complete();
    result.trace = trace.data();
    return std::move(result);
  }
};
}  // namespace

Report run(Plan plan) {
  return Runner(plan, sim::Trace(plan.seed)).execute(RAFT_REVISION);
}

Report replay(const sim::TraceData& trace) {
  if (trace.version != 2 || trace.decisions.size() < 2)
    throw sim::ReplayDivergence("missing manifest");
  auto& header = trace.decisions.front();
  auto& f = header.fields;
  if (f.size() != 5 || (f[0] != 1 && f[0] != 2)) throw sim::ReplayDivergence("unsupported manifest");
  Plan plan{f[1], trace.seed, f[2], f[3], f[4] != 0, header.detail, f[0] == 2};
  return Runner(plan, sim::Trace(trace)).execute(trace.decisions[1].detail);
}

Plan minimize(Plan plan) {
  auto signature = run(plan).stop;
  if (signature == "complete") return plan;
  for (std::size_t i = 0; i < plan.faults.size();) {
    auto test = plan;
    test.faults.erase(i, 1);
    if (run(test).stop == signature) {
      plan = std::move(test);
      i = 0;
    } else ++i;
  }
  return plan;
}
}  // namespace egalis::raft::simulation
