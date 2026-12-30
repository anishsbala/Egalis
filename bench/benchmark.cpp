#include "profile.hpp"
#ifdef EGALIS_ER10
#include "capture.hpp"
#include <cstdlib>
#include <memory>
#include <unistd.h>
#endif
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

#ifndef EGALIS_RAW_TRIAL
// Each server is a single-threaded process. No profile I/O during the trial.
Duration core_time{}, sync_time{};
unsigned sync_count{};
struct Phase {
  Time start, appended, quorum, committed;
  bool duplicate{};
};
std::map<std::uint64_t, Phase> phases;
#endif

void host(unsigned n, unsigned base, unsigned groups, unsigned node, std::string path) {
#ifdef EGALIS_ER10
  er10::Capture trace(131072);
  er10::Binding active(trace.buffer);
#endif
  if (groups == 1)
    loopback::serve(loopback::Cluster{Group{1}, n, base}, Node{node}, path, Open::create);
  else
    loopback::serve(loopback::Split{n, base}, Node{node}, path, Open::create);
#ifdef EGALIS_ER10
  trace.stop();
  std::ofstream events(path + ".events.tmp");
  events << "P " << getpid() << '\n';
  trace.write(events, node, 0);
  events.close();
  if (!events) throw std::runtime_error("host trace write failed");
  std::filesystem::rename(path + ".events.tmp", path + ".events");
#endif
#ifndef EGALIS_RAW_TRIAL
  std::ofstream out(path + ".profile");
  out << sync_count << ' ' << us(sync_time) << ' ' << us(core_time) << '\n';
  for (auto& [seq, p] : phases) {
    if (p.committed == Time{} || p.duplicate) continue;
    out << seq << ' ' << node << ' ' << us(p.quorum-p.appended) << ' '
        << us(p.committed-p.start) << '\n';
  }
  out.close();
  if (!out) throw std::runtime_error("cannot save profile");
#endif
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
#ifdef EGALIS_ER10
  const char* destination = std::getenv("EGALIS_TRACE_CLIENT");
  if (!destination) throw std::invalid_argument("missing client trace destination");
  std::vector<std::unique_ptr<er10::Capture>> traces;
  for (unsigned i = 0; i <= workers; ++i)
    traces.push_back(std::make_unique<er10::Capture>(32768));
  er10::Binding active(traces[0]->buffer);
#endif
  struct Sample { bool ok; long long latency; };
  std::vector<Sample> samples(work.size());
  auto invoke = [&](std::size_t i) {
    auto start = Clock::now();
    auto reply = groups == 1 ? loopback::call(single, work[i], 3s)
                             : loopback::call(split, work[i], 3s);
    samples[i] = {reply && reply->result.has_value(), us(Clock::now()-start)};
  };
#ifdef EGALIS_ER10
  const auto warm_start = er10::now();
#endif
  for (unsigned i = 0; i < warmup; ++i) {
    invoke(i);
    if (!samples[i].ok) throw std::runtime_error("warmup failed");
  }
#ifdef EGALIS_ER10
  const auto warm_end = er10::now();
#endif
  std::vector<std::future<void>> tasks;
#ifdef EGALIS_ER10
  tasks.reserve(workers);
#endif
  std::promise<void> gate;
  auto ready = gate.get_future().share();
  for (unsigned w = 0; w < workers; ++w) {
    tasks.push_back(std::async(std::launch::async, [&, w, ready] {
#ifdef EGALIS_ER10
      er10::Binding own(traces[w+1]->buffer);
#endif
      ready.wait();
      for (auto i = warmup+w; i < work.size(); i += workers) invoke(i);
    }));
  }
#ifdef EGALIS_ER10
  const auto cpu_begin = er10::process_cpu();
#endif
  auto begin = Clock::now();
  gate.set_value();
  for (auto& task : tasks) task.get();
#ifdef EGALIS_ER10
  const auto finish = Clock::now();
  const auto cpu_end = er10::process_cpu();
  for (auto& trace : traces) trace->stop();
  const auto temporary = std::string(destination) + ".tmp";
  std::ofstream events(temporary);
  events << "P " << getpid() << '\n' << "W " << warm_start << ' ' << warm_end
         << ' ' << er10::stamp(begin) << ' ' << er10::stamp(finish) << ' ' << cpu_end-cpu_begin << '\n';
  for (unsigned i=0; i<traces.size(); ++i) traces[i]->write(events, 0, i);
  events.close();
  if (!events) throw std::runtime_error("client trace write failed");
  std::filesystem::rename(temporary, destination);
  std::cout << us(finish-begin) << '\n';
#else
  std::cout << us(Clock::now()-begin) << '\n';
#endif
  for (auto i = warmup; i < work.size(); ++i)
    std::cout << samples[i].ok << ' ' << samples[i].latency << '\n';
}
}  // namespace

#ifndef EGALIS_RAW_TRIAL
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

#endif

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
