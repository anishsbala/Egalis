#include "profile.hpp"
#include "egalis/raft/loopback.hpp"
#include <cerrno>
#include <fstream>
#include <future>
#include <iostream>
#include <string>
#include <thread>

using namespace egalis::raft;
using namespace std::chrono_literals;
using er07::Clock;
namespace {
using Time = Clock::time_point;
using Duration = Clock::duration;
long long us(Duration d) { return std::chrono::duration_cast<std::chrono::microseconds>(d).count(); }

// Each server is a single-threaded process. No profile I/O during the trial.
Duration core_time{}, sync_time{};
unsigned sync_count{};
struct Phase {
  Time start, appended, quorum, committed;
  bool duplicate{};
};
std::map<std::uint64_t, Phase> phases;

void host(unsigned n, unsigned base, unsigned groups, unsigned node, std::string path) {
  if (groups == 1)
    loopback::serve(loopback::Cluster{Group{1}, n, base}, Node{node}, path, Open::create);
  else
    loopback::serve(loopback::Split{n, base}, Node{node}, path, Open::create);
  std::ofstream out(path + ".profile");
  out << sync_count << ' ' << us(sync_time) << ' ' << us(core_time) << '\n';
  for (auto& [seq, p] : phases) {
    if (p.committed == Time{} || p.duplicate) continue;
    out << seq << ' ' << node << ' ' << us(p.quorum-p.appended) << ' '
        << us(p.committed-p.start) << '\n';
  }
  out.close();
  if (!out) throw std::runtime_error("cannot save profile");
}

void client(unsigned n, unsigned base, unsigned groups, unsigned workers,
            unsigned payload, unsigned warmup) {
  const loopback::Cluster single{Group{1}, n, base};
  const loopback::Split split{n, base};
  std::vector<Request> work;
  std::string value(payload, 'v'), desired(payload, 'w');
  char op;
  std::string key;
  while (std::cin >> op >> key) {
    egalis::kv::Command cmd = egalis::kv::Get{key};
    if (op == 'P') cmd = egalis::kv::Put{key, value};
    else if (op == 'C') cmd = egalis::kv::CompareAndSwap{key, value, desired};
    else if (op != 'G') throw std::invalid_argument("unknown operation");
    work.push_back({1, work.size()+1, cmd});
  }
  if (workers < 1 || workers > 4 || work.size() <= warmup || work.size() > 200)
    throw std::invalid_argument("invalid load");
  struct Sample { bool ok; long long latency; };
  std::vector<Sample> samples(work.size());
  auto invoke = [&](std::size_t i) {
    auto start = Clock::now();
    auto reply = groups == 1 ? loopback::call(single, work[i], 3s)
                             : loopback::call(split, work[i], 3s);
    samples[i] = {reply && reply->result.has_value(), us(Clock::now()-start)};
  };
  for (unsigned i = 0; i < warmup; ++i) {
    invoke(i);
    if (!samples[i].ok) throw std::runtime_error("warmup failed");
  }
  std::vector<std::future<void>> tasks;
  std::promise<void> gate;
  auto ready = gate.get_future().share();
  for (unsigned w = 0; w < workers; ++w) {
    tasks.push_back(std::async(std::launch::async, [&, w, ready] {
      ready.wait();
      for (auto i = warmup+w; i < work.size(); i += workers) invoke(i);
    }));
  }
  auto begin = Clock::now();
  gate.set_value();
  for (auto& task : tasks) task.get();
  std::cout << us(Clock::now()-begin) << '\n';
  for (auto i = warmup; i < work.size(); ++i)
    std::cout << samples[i].ok << ' ' << samples[i].latency << '\n';
}
}  // namespace

extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
  auto begin = Clock::now();
  int rc = __real_fsync(fd);
  int saved = errno;
  sync_time += Clock::now()-begin;
  ++sync_count;
  errno = saved;
  return rc;
}

void er07::observe(const Core& core, const Event& event, const Effects& effects, Time start) {
  auto end = Clock::now();
  core_time += end-start;
  if (core.role() != Role::leader) return;
  if (auto p = std::get_if<Propose>(&event)) {
    auto& phase = phases[p->request.sequence];
    phase.duplicate = phase.start != Time{};
    phase.start = start;
    phase.appended = end;
  }
  auto envelope = std::get_if<Envelope>(&event);
  if (!envelope || !std::holds_alternative<AppendReply>(envelope->body)) return;
  for (auto& apply : effects.apply) {
    auto it = phases.find(apply.entry.request.sequence);
    if (it != phases.end()) {
      it->second.quorum = start;
      it->second.committed = end;
    }
  }
}

int main(int argc, char** argv) try {
  if (argc < 7) throw std::invalid_argument("run through bench/er07.py");
  unsigned base = std::stoul(argv[1]), n = std::stoul(argv[2]), groups = std::stoul(argv[3]);
  if (groups != 1 && groups != 2) throw std::invalid_argument("invalid groups");
  if (std::string(argv[4]) == "host" && argc == 7)
    host(n, base, groups, std::stoul(argv[5]), argv[6]);
  else if (std::string(argv[4]) == "client" && argc == 8)
    client(n, base, groups, std::stoul(argv[5]), std::stoul(argv[6]), std::stoul(argv[7]));
  else throw std::invalid_argument("invalid mode");
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
