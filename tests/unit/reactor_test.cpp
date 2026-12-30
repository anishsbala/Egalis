// The production split loop is compiled directly for private boundary tests.
#include "../../src/raft/loopback.cpp"
#include <gtest/gtest.h>
#include <cstdlib>

extern "C" int __real_bind(int, const sockaddr*, socklen_t);
extern "C" int __wrap_bind(int fd, const sockaddr* addr, socklen_t len) {
  auto local = *reinterpret_cast<const sockaddr_in*>(addr);
  local.sin_port = 0;
  return __real_bind(fd, reinterpret_cast<sockaddr*>(&local), len);
}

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
    a.reset();
    b.reset();
    if (!root.empty()) std::filesystem::remove_all(root);
  }
  static auto priority(const Reactor& r) { return r.first; }
  static auto& list(Server& s) { return s.channels; }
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
