#include "egalis/raft/loopback.hpp"
#include "history.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {
using namespace egalis;
using namespace egalis::raft;
using namespace egalis::raft::loopback;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void require(bool ok, const char* reason) {
  if (!ok) throw std::runtime_error(reason);
}

template<class Predicate>
void eventually(Predicate predicate, const char* reason) {
  auto until = Clock::now() + 8s;
  do {
    if (predicate()) return;
    std::this_thread::sleep_for(50ms);
  } while (Clock::now() < until);
  throw std::runtime_error(reason);
}

// These variables change only in forked server children. The test linker
// wraps their outgoing peer connects. Client traffic stays live throughout.
int controls = -1, observed = -1;
unsigned base_port;
bool blocked = false;
}

extern "C" int __real_connect(int, const sockaddr*, socklen_t);
extern "C" int __wrap_connect(int fd, const sockaddr* address, socklen_t size) {
  if (controls >= 0 && address->sa_family == AF_INET && size >= sizeof(sockaddr_in)) {
    auto port = ntohs(reinterpret_cast<const sockaddr_in*>(address)->sin_port);
    if (port >= base_port && port < base_port + 3) {
      char action;
      if (read(controls, &action, 1) == 1) {
        blocked = action == 'x';
        if (write(observed, &action, 1) != 1) _exit(125);
      }
      if (blocked) {
        errno = ECONNREFUSED;
        return -1;
      }
    }
  }
  return __real_connect(fd, address, size);
}

namespace {
struct Member {
  pid_t pid = 0;
  int control = -1, ack = -1;
  void release() {
    close(control);
    close(ack);
    pid = 0;
    control = ack = -1;
  }
  void reap() {
    if (pid <= 0) return;
    kill(pid, SIGKILL);
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    release();
  }
};

struct Fixture {
  const char* exe;
  const unsigned base = 27000 + 6 * (getpid() % 800);
  const Split pair{3, base};
  const Cluster left = pair.cluster(Group{1}), right = pair.cluster(Group{2});
  Member members[4];
  std::filesystem::path dir;
  std::vector<history::Attempt> attempts;
  std::uint64_t tick = 0;

  explicit Fixture(const char* path) : exe(path) {
    char pattern[] = "/tmp/egalis-split-XXXXXX";
    require(mkdtemp(pattern) != nullptr, "mkdtemp");
    dir = pattern;
    std::cerr << "split ports from " << base << " in " << dir << '\n';
  }

  ~Fixture() {
    for (auto& member : members) member.reap();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  pid_t spawn() const {
    auto parent = getpid();
    auto pid = fork();
    require(pid >= 0, "fork");
    if (!pid && (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent)) _exit(126);
    return pid;
  }

  void start(unsigned i, Open mode) {
    auto& m = members[i];
    int command[2], receipt[2];
    require(!pipe2(command, O_NONBLOCK | O_CLOEXEC) &&
            !pipe2(receipt, O_NONBLOCK | O_CLOEXEC), "pipes");
    m.pid = spawn();
    if (!m.pid) {
      close(command[1]);
      close(receipt[0]);
      controls = command[0];
      observed = receipt[1];
      base_port = base;
      try {
        serve(pair, Node{i}, dir / std::to_string(i), mode);
        _exit(0);
      } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        _exit(124);
      }
    }
    close(command[0]);
    close(receipt[1]);
    m.control = command[1];
    m.ack = receipt[0];
  }

  void stop(unsigned i, int signal) {
    auto& m = members[i];
    require(m.pid > 0 && kill(m.pid, signal) == 0, "signal");
    int code = 0;
    eventually([&] { return waitpid(m.pid, &code, WNOHANG) == m.pid; }, "shutdown");
    m.release();
    require(signal == SIGKILL ? WIFSIGNALED(code) && WTERMSIG(code) == SIGKILL
                              : WIFEXITED(code) && WEXITSTATUS(code) == 0, "bad child exit");
  }

  void cut(unsigned i, char action) {
    auto& m = members[i];
    require(write(m.control, &action, 1) == 1, "fault command");
    pollfd p{m.ack, POLLIN, 0};
    char receipt{};
    require(poll(&p, 1, 4000) == 1 && read(m.ack, &receipt, 1) == 1 && receipt == action,
            "fault not observed by group 1 transport");
  }

  unsigned leader(const Cluster& c) const {
    unsigned elected = 0;
    for (unsigned i = 1; i <= 3; ++i) {
      auto s = status(c, Node{i});
      if (!s) return 0;
      if (s->leader) {
        if (elected) return 0;
        elected = i;
      }
    }
    return elected;
  }

  wire::Response expect(Group group, const Request& request, const kv::Result& expected) {
    auto begin = ++tick;
    auto reply = call(pair, request, 6s);
    require(reply && reply->group == group && reply->result == expected, "wrong group or result");
    attempts.push_back({reply->group, request, begin, ++tick, history::Outcome::completed, reply->result});
    std::cerr << "group " << group.value() << " sequence " << request.sequence << " on "
              << reply->from.value() << " applied " << reply->applied.value() << '\n';
    return *reply;
  }

  void caught_up(const Cluster& c, Index applied) const {
    eventually([&] {
      for (unsigned i = 1; i <= 3; ++i) {
        auto s = status(c, Node{i});
        if (!s || s->applied < applied) return false;
      }
      return true;
    }, ("followers behind in group " + std::to_string(c.group.value()) +
        " at target " + std::to_string(applied.value())).c_str());
  }

  void cli(std::vector<std::string> args, int expected) const {
    auto pid = spawn();
    if (!pid) {
      std::vector<std::string> words{exe, "split", "3", std::to_string(base)};
      words.insert(words.end(), args.begin(), args.end());
      std::vector<char*> argv;
      for (auto& arg : words) argv.push_back(arg.data());
      argv.push_back(nullptr);
      execv(exe, argv.data());
      _exit(127);
    }
    int code = 0;
    require(waitpid(pid, &code, 0) == pid && WIFEXITED(code) && WEXITSTATUS(code) == expected,
            "CLI failed");
  }

  void run() {
    for (unsigned i = 1; i <= 3; ++i) start(i, Open::create);
    eventually([&] { return leader(left) && leader(right); }, "initial elections");
    auto b = leader(right);
    require(b != 0, "right leader");
    // If both elections chose b, deny just its left outgoing traffic.
    // The other two elect a leader and deliver their higher term to b.
    if (leader(left) == b) {
      cut(b, 'x');
      eventually([&] { auto a = leader(left); return a && a != b; }, "left re-election");
      cut(b, 'o');
    }
    const Request first{9,1,kv::CompareAndSwap{"l", {}, "L"}};
    const Request second{9,1,kv::CompareAndSwap{"m", {}, "R"}};
    auto l = expect(left.group, first, kv::CasResult{true, {}});
    auto r = expect(right.group, second, kv::CasResult{true, {}});
    require(l.from != r.from && leader(left) == l.from.value() && leader(right) == r.from.value(),
            "expected distinct active leaders");
    caught_up(left, l.applied);
    caught_up(right, r.applied);
    std::cerr << "distinct leaders " << l.from.value() << " and " << r.from.value() << '\n';
    // Cut the leader first. Followers then attempt elections even without
    // heartbeats, so every cut and heal is observed at a real connect.
    unsigned a = l.from.value();
    cut(a, 'x');
    for (unsigned i = 1; i <= 3; ++i) if (i != a) cut(i, 'x');
    const Request stalled{9,2,kv::CompareAndSwap{"l","L","next"}};
    auto begin = ++tick;
    require(!call(pair, stalled, 900ms), "isolated group acknowledged");
    attempts.push_back({left.group, stalled, begin, ++tick, history::Outcome::unknown, {}});
    auto progress = expect(right.group, {9,2,kv::Put{"m","done"}}, kv::PutResult{});
    require(progress.applied > r.applied, "no progress");
    for (unsigned i = 1; i <= 3; ++i) {
      auto s = status(left, Node{i});
      require(s && s->applied == l.applied, "isolated group advanced or unresponsive");
    }
    std::cerr << "group 1 stalled while group 2 committed\n";
    for (unsigned i = 1; i <= 3; ++i) cut(i, 'o');
    auto recovered = expect(left.group, stalled, kv::CasResult{true,"L"});
    caught_up(left, recovered.applied);
    // Leadership can change after the write reply but before commit
    // propagation. Heartbeats alone cannot commit inherited entries.
    auto barrier = expect(right.group, {10,1,kv::Get{"m"}}, kv::GetResult{"done"});
    require(barrier.applied > progress.applied, "right read did not advance commit");
    caught_up(right, barrier.applied);
    stop(a, SIGKILL);
    for (auto c : {left, right}) {
      Wal disk(dir / (std::to_string(a) + ".g" + std::to_string(c.group.value())),
               c.identity(Node{a}), Open::recover, [] { return 0; });
      require(disk.core().commit() >= (c.group == left.group ? recovered : barrier).applied,
              "missing durable commit");
    }
    expect(left.group, {9,3,kv::Get{"l"}}, kv::GetResult{"next"});
    expect(right.group, {9,3,kv::Get{"m"}}, kv::GetResult{"done"});
    start(a, Open::recover);
    caught_up(left, expect(left.group, first, kv::CasResult{true,{}}).applied);
    caught_up(right, expect(right.group, second, kv::CasResult{true,{}}).applied);
    for (unsigned i = 1; i <= 3; ++i) stop(i, SIGTERM);
    for (unsigned i = 1; i <= 3; ++i) start(i, Open::recover);
    expect(left.group, first, kv::CasResult{true,{}});
    expect(right.group, second, kv::CasResult{true,{}});
    expect(left.group, {9,4,kv::Get{"l"}}, kv::GetResult{"next"});
    expect(right.group, {9,4,kv::Get{"m"}}, kv::GetResult{"done"});
    require(history::check(attempts) == history::Verdict::valid, "split history failed");
    std::cerr << "split history valid for " << attempts.size() << " attempts\n";
    cli({"call","7","1","PUT","alpha","v"}, 0);
    cli({"call","7","1","PUT","zulu","w"}, 0);
    cli({"status","1","2"}, 0);
    cli({"status","1","3"}, 1);
    cli({"call","7","2","TXN","alpha","zulu"}, 1);
    cli({"migrate","1"}, 1);
    cli({"add-member","4"}, 1);
    for (unsigned i = 1; i <= 3; ++i) stop(i, SIGTERM);
  }
};
}

int main(int argc, char** argv) {
  try {
    std::signal(SIGPIPE, SIG_IGN);
    require(argc == 2, "need server binary");
    Fixture(argv[1]).run();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
