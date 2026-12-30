#include "egalis/raft/loopback.hpp"
#include "history.hpp"

#include <arpa/inet.h>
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

struct Fixture {
  const char* exe;
  Cluster c;
  std::vector<pid_t> children;
  std::filesystem::path dir;
  std::vector<history::Attempt> attempts;
  std::uint64_t tick = 0;

  Fixture(const char* program, unsigned n)
      : exe(program), c(Group{900 + n}, n, 12000 + 10 * (getpid() % 1500) + n),
        children(n + 1, 0) {
    char pattern[] = "/tmp/egalis-raft-XXXXXX";
    require(mkdtemp(pattern) != nullptr, "mkdtemp");
    dir = pattern;
    std::cerr << "cluster " << n << " ports from " << c.base << " in " << dir << '\n';
  }

  ~Fixture() {
    for (auto pid : children) {
      if (pid <= 0) continue;
      kill(pid, SIGKILL);
      while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    }
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }

  pid_t spawn(const std::vector<std::string>& args) const {
    auto parent = getpid();
    auto pid = fork();
    require(pid >= 0, "fork");
    if (pid == 0) {
      if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(126);
      std::vector<std::string> words{exe, std::to_string(c.group.value()),
                                     std::to_string(c.count), std::to_string(c.base)};
      words.insert(words.end(), args.begin(), args.end());
      std::vector<char*> argv;
      for (auto& arg : words) argv.push_back(arg.data());
      argv.push_back(nullptr);
      execv(exe, argv.data());
      _exit(127);
    }
    return pid;
  }

  void start(unsigned i, std::string mode = "recover") {
    auto node = std::to_string(i);
    children.at(i) = spawn({mode, node, (dir / node).string()});
    eventually([&] { return status(c, Node{i}).has_value(); }, "server did not start");
  }

  void stop(unsigned i, int signal = SIGKILL) {
    auto& pid = children.at(i);
    require(pid > 0 && kill(pid, signal) == 0, "signal");
    int code = 0;
    eventually([&] { return waitpid(pid, &code, WNOHANG) == pid; }, "shutdown");
    pid = 0;
    require(signal == SIGKILL ? WIFSIGNALED(code) && WTERMSIG(code) == SIGKILL
                              : WIFEXITED(code) && WEXITSTATUS(code) == 0, "unexpected process exit");
  }

  wire::Response expect(const Request& request, const kv::Result& expected) {
    auto begin = ++tick;
    auto reply = call(c, request, 6s);
    require(reply && reply->result == expected, "operation failed");
    attempts.push_back({c.group, request, begin, ++tick, history::Outcome::completed, reply->result});
    std::cerr << "request " << request.sequence << " applied " << reply->applied.value()
              << " on " << reply->from.value() << '\n';
    return *reply;
  }

  void caught_up(Index index) const {
    eventually([&] {
      for (unsigned i = 1; i <= c.count; ++i) {
        auto s = status(c, Node{i});
        if (!s || s->applied < index) return false;
      }
      return true;
    }, "followers failed to apply");
  }

  void malformed(std::string data) const {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    require(fd >= 0, "socket");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(c.base);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool sent = connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
                send(fd, data.data(), data.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(data.size());
    shutdown(fd, SHUT_WR);
    pollfd p{fd, POLLIN, 0};
    char byte{};
    bool closed = poll(&p, 1, 1500) > 0 && recv(fd, &byte, 1, MSG_DONTWAIT) == 0;
    close(fd);
    require(sent && closed && status(c, Node{1}).has_value(), "bad frame not discarded");
  }

  void run() {
    for (unsigned i = 1; i <= c.count; ++i) start(i, "create");
    malformed(std::string(8, 'x'));
    malformed("cut");
    auto bad = wire::encode(wire::Status{c.group, Node{1}});
    bad[15] ^= 1;
    malformed(bad);
    malformed(wire::encode(wire::Status{Group{1}, Node{1}}));

    expect({1, 1, kv::Put{"k","a"}}, kv::PutResult{});
    const Request cas{1, 2, kv::CompareAndSwap{"k","a","b"}};
    auto first = expect(cas, kv::CasResult{true,"a"});
    unsigned old = first.from.value();
    require(first.leader, "expected a leader");
    stop(old);
    // Commit past the compaction threshold without the old leader.
    for (unsigned i = 3; i <= 19; ++i)
      expect({1, i, kv::Get{"k"}}, kv::GetResult{"b"});
    auto after = expect({1, 20, kv::Put{"k","c"}}, kv::PutResult{});
    start(old);
    caught_up(after.applied);

    auto leader = expect({1, 21, kv::Get{"k"}}, kv::GetResult{"c"});
    caught_up(leader.applied);
    unsigned live = c.count;
    for (unsigned i = 1; i <= c.count && live > c.count / 2; ++i) {
      if (i == leader.from.value()) continue;
      stop(i);
      --live;
    }
    const Request isolated{1, 22, kv::Put{"k","d"}};
    auto begin = ++tick;
    require(!call(c, isolated, 1600ms), "minority acknowledged");
    attempts.push_back({c.group, isolated, begin, ++tick, history::Outcome::unknown, {}});
    auto minority = status(c, leader.from);
    require(minority && minority->leader && minority->applied == leader.applied, "minority progressed");
    for (unsigned i = 1; i <= c.count; ++i)
      if (!children[i]) start(i);
    auto recovered = expect(isolated, kv::PutResult{});
    caught_up(recovered.applied);
    for (unsigned i = 1; i <= c.count; ++i) stop(i, SIGTERM);
    {
      Wal image(dir / std::to_string(old), c.identity(Node{old}), Open::recover, [] { return 1; });
      require(image.core().state().snapshot.index.value() >= 16, "missing durable snapshot");
    }
    for (unsigned i = 1; i <= c.count; ++i) start(i);
    expect(cas, kv::CasResult{true,"a"});
    expect({1, 23, kv::Get{"k"}}, kv::GetResult{"d"});
    require(history::check(attempts) == history::Verdict::valid, "history failed");
    std::cerr << "history valid for " << attempts.size() << " attempts\n";
    for (const auto& args : std::vector<std::vector<std::string>>{
          {"call","3","1","PUT","cli","v"}, {"call","3","2","CAS","cli","v","w"},
          {"call","3","3","GET","cli"}, {"call","3","4","CAS-ABSENT","dash","-"},
          {"call","3","5","CAS","dash","-","literal"}}) {
      int code = 0;
      auto pid = spawn(args);
      require(waitpid(pid, &code, 0) == pid && WIFEXITED(code) && WEXITSTATUS(code) == 0,
              "CLI smoke failed");
      if (args[2] == "5") {
        auto observed = call(c, {3,6,kv::Get{"dash"}}, 5s);
        require(observed && observed->result == kv::Result{kv::GetResult{"literal"}},
                "CLI confused absent and literal dash");
      }
    }
    for (unsigned i = 1; i <= c.count; ++i) stop(i, SIGTERM);
  }
};
}

int main(int argc, char** argv) {
  try {
    require(argc == 2, "need server binary");
    for (unsigned n : {3U, 5U}) Fixture(argv[1], n).run();
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
