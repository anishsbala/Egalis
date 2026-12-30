// The production split loop is compiled directly for private boundary tests.
#include "../../src/raft/loopback.cpp"
#include <gtest/gtest.h>
#include <cstdlib>
#include <functional>

static std::function<void()> during_sync;
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd) {
  if (during_sync) during_sync();
  return __real_fsync(fd);
}

extern "C" int __real_bind(int, const sockaddr*, socklen_t);
extern "C" int __wrap_bind(int fd, const sockaddr* addr, socklen_t len) {
  auto local = *reinterpret_cast<const sockaddr_in*>(addr);
  local.sin_port = 0;
  return __real_bind(fd, reinterpret_cast<sockaddr*>(&local), len);
}

extern "C" int __real_connect(int, const sockaddr*, socklen_t);
extern "C" int __wrap_connect(int, const sockaddr*, socklen_t) {
  errno = ECONNREFUSED;
  return -1;
}

static int first_read = -1;
extern "C" ssize_t __real_recv(int, void*, size_t, int);
extern "C" ssize_t __wrap_recv(int fd, void* bytes, size_t length, int flags) {
  if (first_read < 0) first_read = fd;
  return __real_recv(fd, bytes, length, flags);
}

namespace egalis::raft::loopback {
namespace {
struct SplitWait : testing::Test {
  std::filesystem::path root;
  std::unique_ptr<Server> a, b;

  void SetUp() override {
    char tmp[] = "/tmp/egalis-split-XXXXXX";
    ASSERT_NE(mkdtemp(tmp), nullptr);
    root = tmp;
    const Split split{3, 24000};
    a = std::make_unique<Server>(split.cluster(Group{1}), Node{1}, root/"a", Open::create);
    b = std::make_unique<Server>(split.cluster(Group{2}), Node{1}, root/"b", Open::create);
  }
  void TearDown() override {
    stopping = 0;
    during_sync = {};
    a.reset();
    b.reset();
    if (!root.empty()) std::filesystem::remove_all(root);
  }
  static auto endpoint(Server& s) {
    sockaddr_in address{};
    socklen_t length = sizeof(address);
    if (getsockname(s.listener.fd, reinterpret_cast<sockaddr*>(&address), &length))
      throw std::runtime_error("missing test listener");
    return address;
  }
  static auto priority(const Reactor& r) { return r.first; }
  static auto& list(Server& s) { return s.channels; }
  static void schedule(Server& s, Clock::time_point when) { s.deadline = when; }
  static void expire(Server& s) { s.deadline = Clock::now(); }
  static auto generation(Server& s) { return s.timer->generation; }
};

TEST_F(SplitWait, RejectsDifferentGroupChangedPhaseAndReusedDescriptor) {
  int pair[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
  Socket peer(pair[1]);
  auto& channels = list(*a);
  auto& ch = channels.emplace_back(pair[0]);
  const auto key = Reactor::identify(*a, ch);
  EXPECT_TRUE(Reactor::resolve(*a, key));
  EXPECT_FALSE(Reactor::resolve(*b, key));
  ch.phase = Phase::waiting;
  EXPECT_FALSE(Reactor::resolve(*a, key));
  const int fd = ch.socket.fd;
  channels.clear();
  ASSERT_EQ(dup2(peer.fd, fd), fd);
  channels.emplace_back(fd);
  EXPECT_FALSE(Reactor::resolve(*a, key));
}

TEST_F(SplitWait, BothTimersRunOnInterruptAndExpiredChannelsRetire) {
  const auto left = generation(*a), right = generation(*b);
  expire(*a);
  expire(*b);
  for (auto* s : {a.get(), b.get()}) {
    auto& expired = list(*s).emplace_back(tcp());
    expired.expires = Clock::now();
  }
  Reactor scheduler(*a, *b);
  int calls{};
  scheduler.once([&](pollfd*, nfds_t n, int ms) {
    ++calls;
    EXPECT_EQ(n, 4u);
    EXPECT_EQ(ms, 0);
    errno = EINTR;
    return -1;
  });
  EXPECT_EQ(calls, 1);
  EXPECT_GT(generation(*a), left);
  EXPECT_GT(generation(*b), right);
  for (auto* s : {a.get(), b.get()})
    for (auto& ch : list(*s)) EXPECT_GT(ch.expires, Clock::now());
}

TEST_F(SplitWait, SurvivorsRotateBehindUnservedChannelsUnderChurn) {
  Reactor scheduler(*a, *b);
  std::list<Socket> peers;
  auto add = [&] {
    int pair[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair), 0);
    peers.emplace_back(pair[1]);
    list(*a).emplace_back(pair[0]);
  };
  for (int i=0; i<12; ++i) add();
  const auto oldest = list(*a).front().generation;
  const auto ninth = std::next(list(*a).begin(), 8)->generation;
  const auto ready = [](pollfd* fds, nfds_t count, int) {
    for (nfds_t i=1; i+1<count; ++i) fds[i].revents = POLLIN;
    return static_cast<int>(count)-2;
  };
  EXPECT_EQ(priority(scheduler), 0u);
  scheduler.once(ready);  // EAGAIN keeps every channel alive.
  EXPECT_EQ(priority(scheduler), 1u);
  ASSERT_EQ(list(*a).size(), 12u);
  EXPECT_EQ(list(*a).front().generation, ninth);
  auto& due = *std::next(list(*a).begin(), 4);
  ASSERT_EQ(due.generation, oldest);
  due.expires = Clock::now();
  for (int i=0; i<8; ++i) add();
  scheduler.once(ready);
  EXPECT_EQ(priority(scheduler), 0u);
  for (const auto& ch : list(*a)) EXPECT_NE(ch.generation, oldest);
}

TEST_F(SplitWait, ServiceOrderRotatesBetweenGroups) {
  Reactor scheduler(*a, *b);
  std::list<Socket> peers;
  for (auto* s : {a.get(), b.get()}) {
    int pair[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair), 0);
    peers.emplace_back(pair[1]);
    list(*s).emplace_back(pair[0]);
  }
  for (auto* expected : {a.get(), b.get(), a.get()}) {
    first_read = -1;
    scheduler.once([](pollfd* fds, nfds_t n, int) {
      if (n != 4) return 0;
      fds[1].revents = fds[3].revents = POLLIN;
      return 2;
    });
    ASSERT_FALSE(list(*expected).empty());
    EXPECT_EQ(first_read, list(*expected).front().socket.fd);
  }
}

TEST_F(SplitWait, DueTimersSurviveReconnectionsAndContinuousReadiness) {
  Reactor scheduler(*a, *b);
  const auto left = generation(*a), right = generation(*b);
  int polls{};
  for (int round=0; round<12; ++round) {
    std::list<Socket> peers;
    for (auto* s : {a.get(), b.get()}) {
      int pair[2];
      ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair), 0);
      peers.emplace_back(pair[1]);
      list(*s).emplace_back(pair[0], Phase::waiting);
      expire(*s);
    }
    scheduler.once([&](pollfd* fds, nfds_t n, int ms) {
      ++polls;
      EXPECT_EQ(ms, 0);
      for (nfds_t i=0; i<n; ++i) fds[i].revents = POLLHUP;
      return static_cast<int>(n);
    });
    EXPECT_TRUE(list(*a).empty());
    EXPECT_TRUE(list(*b).empty());
  }
  EXPECT_EQ(polls, 12);
  EXPECT_EQ(generation(*a), left+12);
  EXPECT_EQ(generation(*b), right+12);
}

TEST_F(SplitWait, ExpiryStormRemainsBoundedAndRebuildsAfterInterrupt) {
  Reactor scheduler(*a, *b);
  for (auto* s : {a.get(), b.get()}) {
    for (unsigned n=0; n<48; ++n) {
      auto& ch = list(*s).emplace_back(tcp());
      ASSERT_GE(ch.socket.fd, 0);
      ch.expires = Clock::now();
    }
  }
  unsigned rounds{};
  while ((!list(*a).empty() || !list(*b).empty()) && rounds<48) {
    const auto left = list(*a).size(), right = list(*b).size();
    scheduler.once([&](pollfd* fds, nfds_t n, int ms) {
      EXPECT_EQ(ms, 0);
      EXPECT_EQ(n, 2+left+right);
      for (nfds_t i=0; i<n; ++i) fds[i].revents = POLLIN;
      errno = EINTR;
      return -1;
    });
    for (auto [before, after] : {std::pair{left,list(*a).size()}, std::pair{right,list(*b).size()}}) {
      EXPECT_LE(before-after, 8u);
      if (before) EXPECT_LT(after, before);
    }
    ++rounds;
  }
  EXPECT_GE(rounds, 6u);
  EXPECT_TRUE(list(*a).empty());
  EXPECT_TRUE(list(*b).empty());
}

TEST_F(SplitWait, SyncCrossingPeerDeadlineFiresBeforeAnotherWait) {
  Reactor scheduler(*a, *b);
  expire(*a);
  const auto right = generation(*b);
  int hits{};
  during_sync = [&] {
    if (++hits == 1) {
      schedule(*b, Clock::now()+1ms);
      std::this_thread::sleep_for(3ms);
    }
  };
  scheduler.once([](pollfd*, nfds_t, int ms) {
    EXPECT_EQ(ms, 0);
    return 0;
  });
  during_sync = {};
  EXPECT_GE(hits, 2);
  EXPECT_GT(generation(*b), right);
}

TEST_F(SplitWait, StopDuringWaitDiscardsReadinessAndDueWork) {
  Reactor scheduler(*a, *b);
  const auto before = generation(*a);
  int pair[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair), 0);
  Socket peer(pair[1]);
  list(*a).emplace_back(pair[0], Phase::waiting);
  expire(*a);
  scheduler.once([](pollfd* fds, nfds_t, int ms) {
    EXPECT_EQ(ms, 0);
    fds[1].revents = POLLHUP;
    stop(SIGTERM);
    return 1;
  });
  EXPECT_EQ(generation(*a), before);
  EXPECT_EQ(list(*a).size(), 1u);
  bool called{};
  scheduler.once([&](pollfd*, nfds_t, int) { called = true; return 0; });
  EXPECT_FALSE(called);
}

TEST_F(SplitWait, RepeatedLoopbackAcceptAndReconnect) {
  Reactor scheduler(*a, *b);
  const auto where = endpoint(*a);
  std::uint64_t prior{};
  for (int i=0; i<12; ++i) {
    {
      Socket client(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
      ASSERT_GE(client.fd, 0);
      ASSERT_EQ(__real_connect(client.fd, reinterpret_cast<const sockaddr*>(&where), sizeof(where)), 0);
      for (unsigned k=0; k<5 && list(*a).empty(); ++k) scheduler.once(::poll);
      ASSERT_EQ(list(*a).size(), 1u);
      EXPECT_GT(list(*a).front().generation, prior);
      prior = list(*a).front().generation;
    }
    for (unsigned k=0; k<5 && !list(*a).empty(); ++k) scheduler.once(::poll);
    ASSERT_TRUE(list(*a).empty());
  }
}

TEST_F(SplitWait, InterruptedReadinessIsDiscarded) {
  Reactor scheduler(*a, *b);
  int pair[2];
  ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair), 0);
  Socket peer(pair[1]);
  list(*a).emplace_back(pair[0], Phase::waiting);
  scheduler.once([](pollfd* fds, nfds_t, int) {
    fds[1].revents = POLLHUP;
    errno = EINTR;
    return -1;
  });
  EXPECT_EQ(list(*a).size(), 1u);
}

TEST_F(SplitWait, OneWaitAndFairBoundedProgress) {
  Reactor scheduler(*a, *b);
  std::list<Socket> peers;
  for (auto* s : {a.get(), b.get()}) {
    for (unsigned i=0; i<16; ++i) {
      int pair[2];
      ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair), 0);
      peers.emplace_back(pair[1]);
      list(*s).emplace_back(pair[0], Phase::waiting);
    }
  }
  auto ready = [](pollfd* fds, nfds_t count, int) {
    for (nfds_t i=0; i<count; ++i) fds[i].revents = POLLHUP;
    return static_cast<int>(count);
  };
  scheduler.once(ready);
  EXPECT_EQ(list(*a).size(), 8u);
  EXPECT_EQ(list(*b).size(), 8u);
  scheduler.once(ready);
  EXPECT_TRUE(list(*a).empty());
  EXPECT_TRUE(list(*b).empty());
}
}
}
