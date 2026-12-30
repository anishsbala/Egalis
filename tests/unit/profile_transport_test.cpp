// Isolated Linux fixture for private turn boundaries. Never link regular loopback here.
#include "../../src/raft/loopback.cpp"
#include <gtest/gtest.h>
#include <cstdlib>

// Use an ephemeral local listener and inject a failed peer write without
// connecting to another service on the machine.
extern "C" int __real_bind(int, const sockaddr*, socklen_t);
extern "C" int __wrap_bind(int fd, const sockaddr* addr, socklen_t len) {
  auto local = *reinterpret_cast<const sockaddr_in*>(addr);
  local.sin_port = 0;
  return __real_bind(fd, reinterpret_cast<sockaddr*>(&local), len);
}
extern "C" int __wrap_connect(int, const sockaddr*, socklen_t) {
  errno = EINPROGRESS;
  return -1;
}
extern "C" ssize_t __wrap_send(int, const void*, size_t, int) {
  errno = EPIPE;
  return -1;
}

namespace egalis::raft::loopback {
namespace {
struct TurnFixture {
  static void append(Server& server, const Envelope& rpc) {
    er10::Context context(server.site());
    server.step(rpc);
    ASSERT_FALSE(server.channels.empty());
    er10::Interval turn(er10::Kind::turn, server.site());
    server.service(server.channels.front(), POLLOUT, turn);
  }
};

TEST(ProfileTransport, CompactionFailureOfPeerSendAndDurableRestore) {
  char name[] = "/tmp/egalis-turn-XXXXXX";
  ASSERT_NE(mkdtemp(name), nullptr);
  struct Temp {
    std::filesystem::path root;
    ~Temp() { std::filesystem::remove_all(root); }
  } tmp{name};
  const auto path = tmp.root / "node";
  Cluster cluster{Group{1}, 3, 24000};
  er10::Buffer buffer(256);
  er10::Binding active(buffer);
  {
    Server server(cluster, Node{1}, path, Open::create);
    Append append{1, Index{0}, Term{0}, {}, Index{16}};
    for (unsigned i=1; i<=16; ++i)
      append.entries.push_back({Term{1}, Request{1, i, kv::Put{"k", "v"}}});
    TurnFixture::append(server, {Group{1}, Node{2}, Node{1}, Term{1}, append});
  }
  const auto boundary = buffer.events().size();
  { Server reopened(cluster, Node{1}, path, Open::recover); }
  using er10::Kind;
  auto events = buffer.events();
  auto find = [&](Kind k, std::size_t start) {
    for (auto i=start; i<events.size(); ++i) if (events[i].kind == k) return i;
    return events.size();
  };
  auto compact = find(Kind::compact, 0);
  ASSERT_LT(compact, boundary);
  auto append_publish = find(Kind::publish, 0);
  ASSERT_LT(append_publish, compact);
  auto applied = find(Kind::apply, append_publish+1);
  ASSERT_LT(applied, compact);
  ASSERT_EQ(events[applied].result, 16);
  auto publish = find(Kind::publish, applied+1);
  ASSERT_LT(publish, compact);
  auto core = find(Kind::core, publish+1);
  ASSERT_LT(core, compact);
  EXPECT_LE(events[compact].begin, events[core].begin);
  EXPECT_LE(events[core].begin, events[publish].begin);
  EXPECT_LE(events[publish].end, events[core].end);
  EXPECT_LE(events[core].end, events[compact].end);
  auto drop = find(Kind::peer_drop, 0);
  ASSERT_LT(drop, boundary);
  EXPECT_EQ(events[drop].result, 4);
  auto restore = find(Kind::restore, boundary);
  auto apply = find(Kind::apply, boundary);
  ASSERT_LT(apply, events.size());
  ASSERT_LT(restore, apply);
  EXPECT_LE(events[restore].end, events[apply].begin);
  EXPECT_EQ(buffer.lost(), 0u);
}
}
}
