#include "egalis/raft/loopback.hpp"
#ifdef EGALIS_ER10
#include "timing.hpp"
#include "correlation.hpp"
extern "C" void er10_loopback() {}
#endif
#ifdef EGALIS_ER10_PROBE
#include "probe.hpp"
extern "C" void er10_probe() {}
#endif
#include "egalis/raft/client.hpp"

#ifdef EGALIS_PROFILE_LOOPBACK
#include "profile.hpp"
#endif
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <list>
#include <random>
#include <thread>

namespace egalis::raft::loopback {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
volatile std::sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }

sockaddr_in address(const Cluster& c, Node node) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(c.base + node.value() - 1);
  return a;
}

int tcp() { return socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); }

struct Socket {
#ifdef EGALIS_ER10_PROBE
  const std::uint64_t generation = ++er10::next_socket;
#endif
#ifdef EGALIS_ER10
  std::optional<er10::Interval> lifetime;
#endif
  int fd;
  explicit Socket(int f) : fd(f) {
#ifdef EGALIS_ER10
    if (f >= 0) lifetime.emplace(er10::Kind::lifetime, er10::current).event.requested = f;
#endif
  }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  ~Socket() { if (fd >= 0) close(fd); }

  bool dial(sockaddr_in a) const {
#ifdef EGALIS_ER10
    if (fd < 0) return false;
    return er10::transfer(er10::Kind::connect, er10::current, fd,
        [&]{ return connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)); }) == 0 ||
        errno == EINPROGRESS;
#else
    return fd >= 0 && (connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == 0 ||
                       errno == EINPROGRESS);
#endif
  }
};

bool retry() { return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK; }

// A socket carries one request and at most one response. Never allocate
// from an unchecked size or attempt an unbounded drain in one poll turn.
struct Packet {
  std::string bytes;
  std::size_t cursor = 0;

  bool write_to(int fd) {
#ifdef EGALIS_ER10
    auto n = er10::transfer(er10::Kind::send, er10::current, fd,
        [&]{ return send(fd, bytes.data() + cursor, bytes.size() - cursor, MSG_NOSIGNAL); });
#else
    auto n = send(fd, bytes.data() + cursor, bytes.size() - cursor, MSG_NOSIGNAL);
#endif
    if (n < 0) return retry();
    cursor += n;
    return n > 0;
  }

  bool read_from(int fd) {
    std::array<char, 16384> chunk;
#ifdef EGALIS_ER10
    auto n = er10::transfer(er10::Kind::read, er10::current, fd,
        [&]{ return recv(fd, chunk.data(), chunk.size(), 0); });
#else
    auto n = recv(fd, chunk.data(), chunk.size(), 0);
#endif
    if (n < 0) return retry();
    if (!n) return false;
    bytes.append(chunk.data(), n);
    if (bytes.size() >= 8) {
      cursor = 8 + wire::length(std::string_view(bytes).substr(0, 8));
      if (bytes.size() > cursor) return false;
    }
    return true;
  }

  bool done() const { return cursor && bytes.size() == cursor; }
};

std::optional<wire::Response> exchange_frame(const Cluster& cluster, Node node,
                                             const wire::Frame& input, Clock::time_point until) {
  const auto id = cluster.identity(node);
#ifdef EGALIS_ER10
  er10::Context context({id.group.value()});
  er10::Interval attempt(er10::Kind::attempt, er10::current);
  attempt.event.reference = input.index();
  attempt.event.requested = static_cast<int>(node.value());
#endif
  Packet out{wire::encode(input, id)}, in;
  Socket socket(tcp());
#ifdef EGALIS_ER10
  if (socket.lifetime) socket.lifetime->event.result = 1;
#endif
  if (!socket.dial(address(cluster, node))) return {};
  while (Clock::now() < until) {
    pollfd p{socket.fd, static_cast<short>(out.done() ? POLLIN : POLLOUT), 0};
#ifdef EGALIS_ER10
    int rc = er10::measure_poll(er10::Kind::client_poll, {id.group.value()}, 10,
                                [&]{ return poll(&p, 1, 10); }).result;
#else
    int rc = poll(&p, 1, 10);
#endif
    if (rc < 0 && errno != EINTR) return {};
    if (rc <= 0) continue;
    if (!out.done()) {
      if (!out.write_to(p.fd)) return {};
      continue;
    }
    try {
      if (!in.read_from(p.fd)) return {};
      if (in.done()) {
        auto frame = wire::decode(in.bytes, id);
#ifdef EGALIS_ER10
        if (auto response = std::get_if<wire::Response>(&frame)) {
          attempt.event.result = response->completed ? 1 : (response->leader ? 2 : 3);
          return *response;
        }
#else
        if (auto response = std::get_if<wire::Response>(&frame)) return *response;
#endif
        return {};
      }
    } catch (const std::invalid_argument&) { return {}; }
  }
#ifdef EGALIS_ER10
  attempt.event.result = 4;
#endif
  return {};
}

enum class Phase { receiving, waiting, replying, peer, closed };
struct Connection {
  Socket socket;
  Phase phase;
  Packet packet;
  Clock::time_point expires = Clock::now() + 2s;
  std::optional<Request> request;
#ifdef EGALIS_ER10
  std::optional<er10::Correlation> trace;
#endif
  explicit Connection(int fd, Phase p = Phase::receiving) : socket(fd), phase(p) {
#ifdef EGALIS_ER10
    if (socket.lifetime) socket.lifetime->event.result = p == Phase::peer ? 2 : 3;
#endif
  }
};

class Server {
#ifdef EGALIS_ER10_FIXTURE
  friend struct TurnFixture;
#endif
  const Cluster cluster;
  const codec::Identity id;
  Socket listener{tcp()};
  Wal wal;
  Core& core;
  Application app;
  std::optional<Timer> timer;
  Clock::time_point deadline;
  std::list<Connection> channels;
#ifdef EGALIS_ER10
  er10::Site site() const { return {id.group.value(), static_cast<int>(core.role())}; }
  er10::Ns last_turn{};
#endif
  static constexpr std::size_t incoming = 32, outgoing = 16;

  void send_peer(const Envelope& envelope) {
#ifdef EGALIS_ER10
    if (channels.size() >= incoming + outgoing) {
      er10::Interval drop(er10::Kind::peer_drop, site(), 0, 1);
      return;
    }
#else
    if (channels.size() >= incoming + outgoing) return; // Raft retries via its own timers.
#endif
    auto& ch = channels.emplace_back(tcp(), Phase::peer);
    if (!ch.socket.dial(address(cluster, envelope.to))) {
#ifdef EGALIS_ER10
      er10::Interval drop(er10::Kind::peer_drop, site(), 0, 2);
#endif
      channels.pop_back();
      return;
    }
    ch.packet.bytes = wire::encode(envelope, id);
#ifdef EGALIS_ER10
    ch.trace = er10::identify(envelope);
    if (ch.trace) {
      const auto t = er10::now();
      er10::emit({.begin=t, .end=t, .kind=er10::Kind::queued, .site=site(), .key=*ch.trace});
    }
#endif
  }

  void answer(Connection& ch, const Reply* reply = nullptr) {
#ifdef EGALIS_ER10
    er10::Interval reply_time(er10::Kind::reply, site());
#endif
    wire::Response response{id.group, id.self, app.applied(), core.role() == Role::leader, {}, {}};
    if (reply) {
      response.completed = reply->request;
      response.result = reply->result;
    }
    ch.packet = Packet{wire::encode(response, id)};
    ch.phase = Phase::replying;
  }

  void step(const Event& event) {
    const auto prior = core.role();
#ifdef EGALIS_PROFILE_LOOPBACK
    auto start = Clock::now();
#endif
#ifdef EGALIS_ER10
    const auto before = site();
    const auto begin = er10::now();
    auto effects = core.step(event);
    const auto end = er10::now();
    er10::emit({.begin=begin, .end=end, .kind=er10::Kind::core, .site=before,
                .result=static_cast<int>(event.index())});
    if (auto packet = std::get_if<Envelope>(&event)) {
      if (auto tag = er10::identify(*packet)) {
        er10::emit({.begin=begin, .end=end, .kind=er10::Kind::received, .site=before, .key=*tag});
        er10::decisions(*packet, effects, site(), begin, end);
      }
    } else if (auto p = std::get_if<Propose>(&event); p && prior == Role::leader && !core.stopped()) {
      const auto& state = core.state();
      er10::Correlation tag{.leader=id.self.value(), .term=state.term.value(),
           .index=state.snapshot.index.value()+state.log.size(),
           .client=p->request.client, .sequence=p->request.sequence};
      er10::emit({.begin=begin, .end=end, .kind=er10::Kind::proposal, .site=before, .key=tag});
    }
#else
    auto effects = core.step(event);
#endif
#ifdef EGALIS_PROFILE_LOOPBACK
    er07::observe(core, event, effects, start);
#endif
    if (core.stopped()) throw std::runtime_error("Raft storage stopped");
    if (effects.arm) {
      timer = effects.arm;
      deadline = Clock::now() + 40ms * timer->delay;
    }
#ifdef EGALIS_ER10
    er10::current = site();
    if (prior != core.role()) {
      er10::Interval change(er10::Kind::role, site(), 0, static_cast<int>(prior));
      change.event.reference = core.state().term.value();
    }
    if (effects.restore)
      er10::measured(er10::Kind::restore, site(), 0, [&]{ app.restore(*effects.restore); });
    for (const auto& reply : er10::measured(er10::Kind::apply, site(),
          static_cast<int>(effects.apply.size()), [&]{ return app.consume(effects.apply); })) {
#else
    if (effects.restore) app.restore(*effects.restore);
    for (const auto& reply : app.consume(effects.apply)) {
#endif
      for (auto& ch : channels)
        if (ch.phase == Phase::waiting && ch.request == reply.request) answer(ch, &reply);
    }
    if (prior != core.role())
      std::cerr << "group " << id.group.value() << " member " << id.self.value() << " term " << core.state().term.value()
                << " role " << static_cast<int>(core.role()) << '\n';
    for (const auto& msg : effects.send) send_peer(msg);
    if (app.applied().value() - core.state().snapshot.index.value() >= 16)
#ifdef EGALIS_ER10
      er10::measured(er10::Kind::compact, site(), 0, [&]{ step(Compact{id.group, id.self}); });
#else
      step(Compact{id.group, id.self});
#endif
  }

  void dispatch(Connection& ch, const wire::Frame& frame) {
#ifdef EGALIS_ER10
    er10::Interval dispatch_time(er10::Kind::dispatch, site(), 0, static_cast<int>(frame.index()));
#endif
    ch.phase = Phase::closed;
    if (auto e = std::get_if<Envelope>(&frame)) {
      step(*e);
    } else if (auto p = std::get_if<Propose>(&frame)) {
      if (core.role() != Role::leader || core.state().snapshot.index.value() + core.state().log.size() >= wire::capacity) {
        answer(ch);
      } else {
        ch.phase = Phase::waiting;
        ch.request = p->request;
        step(*p);
      }
    } else if (std::holds_alternative<wire::Status>(frame)) {
      answer(ch);
    }
  }

#ifdef EGALIS_ER10
  void service(Connection& ch, short events, er10::Interval& turn) {
    const bool expired = er10::check_expiry(Clock::now(), ch.expires, turn);
#ifdef EGALIS_ER10_PROBE
    const bool writing = ch.phase == Phase::replying || ch.phase == Phase::peer;
    if (sampled) mark(ch.socket, *sampled, !expired && sampled->fd == ch.socket.fd &&
                      sampled->events == (writing ? POLLOUT : POLLIN));
#endif
    if (expired) {
      if (ch.phase == Phase::peer) {
        er10::Interval dropped(er10::Kind::peer_drop, site(), 0, 3);
      }
#else
  void service(Connection& ch, short events) {
    if (Clock::now() >= ch.expires) {
#endif
      ch.phase = Phase::closed;
      return;
    }
    if (!events) return;
    if (ch.phase == Phase::waiting) {
      ch.phase = Phase::closed; // disconnect or unexpected pipelining
    } else if (ch.phase == Phase::receiving) {
      std::optional<wire::Frame> frame;
      try {
        if (!ch.packet.read_from(ch.socket.fd)) ch.phase = Phase::closed;
        else if (ch.packet.done()) frame = wire::decode(ch.packet.bytes, id);
      } catch (const std::invalid_argument&) {
        ch.phase = Phase::closed;
      }
      // Never catch storage or application errors as malformed packets.
      if (frame) dispatch(ch, *frame);
#ifdef EGALIS_ER10
    } else {
      const bool ok = ch.packet.write_to(ch.socket.fd);
      if (!ok && ch.phase == Phase::peer) {
        er10::Interval dropped(er10::Kind::peer_drop, site(), 0, 4);
      }
      if (ok && !ch.packet.done()) return;
      if (ok && ch.trace) {
        const auto t = er10::now();
        er10::emit({.begin=t, .end=t, .kind=er10::Kind::sent, .site=site(), .key=*ch.trace});
      }
#else
    } else if (!ch.packet.write_to(ch.socket.fd) || ch.packet.done()) {
#endif
      ch.phase = Phase::closed;
    }
  }

 public:
  Server(Cluster c, Node node, const std::filesystem::path& dir, Open mode)
      : cluster(c), id(c.identity(node)),
        wal(dir, id, mode, [rng = std::mt19937(std::random_device{}())]() mutable { return rng(); }),
        core(wal.core()), app(c.group, node) {
    wire::validate(core.state());
#ifdef EGALIS_ER10
    er10::Context context(site());
    if (listener.lifetime) {
      listener.lifetime->event.kind = er10::Kind::listener;
      listener.lifetime->event.site = site();
    }
#endif
    step(Start{id.group, node});
    auto a = address(c, node);
    int yes = 1;
    if (setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) ||
        bind(listener.fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) || listen(listener.fd, 32))
      throw std::runtime_error("cannot listen on configured loopback port");
  }

#ifdef EGALIS_ER10_PROBE
  Server* opposite{};
  std::optional<pollfd> sampled;
  er10::Ns pending_ref{};

  void observe_opposite(er10::Kind kind, er10::Ns ref) {
    const int saved = errno;
    er10::Interval cost(er10::Kind::observer, site(), ref);
    er10::Scratch scratch;
    scratch.add(listener.fd, POLLIN, listener.generation);
    for (const auto& ch : channels) {
      const bool write = ch.phase == Phase::replying || ch.phase == Phase::peer;
      if (write && ch.packet.cursor >= ch.packet.bytes.size()) continue;
      scratch.add(ch.socket.fd, write ? POLLOUT : POLLIN, ch.socket.generation);
    }
    scratch.sample(kind, site(), ref);
    pending_ref = ref;
    errno = saved;
  }

  void mark(const Socket& socket, const pollfd& p, bool valid) const {
    const auto t = er10::now();
    er10::emit({.begin=t, .end=t, .kind=er10::Kind::ready, .site=site(),
                .result=p.revents, .error=valid ? 0 : -1, .reference=pending_ref,
                .generation=socket.generation, .fd=p.fd, .interest=p.events});
  }
#endif

  void turn(int wait_ms) {
#ifdef EGALIS_ER10
    er10::Context context(site());
    er10::Interval turn_time(er10::Kind::turn, site(), last_turn);
    last_turn = turn_time.event.begin;
    if (Clock::now() >= deadline) {
      er10::Interval fired(er10::Kind::timer, site(), er10::stamp(deadline));
      turn_time.event.result |= 1;
      step(*timer);
    }
#else
    if (Clock::now() >= deadline) step(*timer);
#endif
    std::vector<pollfd> polls{{listener.fd, POLLIN, 0}};
    for (auto& ch : channels) {
      const bool write = ch.phase == Phase::replying || ch.phase == Phase::peer;
      polls.push_back({ch.socket.fd, static_cast<short>(write ? POLLOUT : POLLIN), 0});
    }
#ifdef EGALIS_ER10
    er10::Ns ref{};
#ifdef EGALIS_ER10_PROBE
    ref = ++er10::next_wait;
    if (opposite) opposite->observe_opposite(er10::Kind::before, ref);
#endif
    const auto wait = er10::measure_poll(er10::Kind::poll, site(), wait_ms,
        [&]{ return poll(polls.data(), polls.size(), wait_ms); }, ref);
#ifdef EGALIS_ER10_PROBE
    if (opposite) opposite->observe_opposite(er10::Kind::after, ref);
#endif
    if (wait.result > 0) turn_time.event.result |= 2;
    if (wait.result < 0) {
#else
    if (poll(polls.data(), polls.size(), wait_ms) < 0) {
#endif
      if (errno == EINTR) return;
      throw std::runtime_error("poll failed");
    }
    auto it = channels.begin();
    for (std::size_t i = 1; i < polls.size(); ++i) {
      auto& ch = *it++;
#ifdef EGALIS_ER10
      er10::Interval serviced(er10::Kind::service, site(),
                              polls[i].revents ? wait.end : 0, static_cast<int>(ch.phase));
      serviced.event.requested = polls[i].revents;
#ifdef EGALIS_ER10_PROBE
      sampled = polls[i];
#endif
      service(ch, polls[i].revents, turn_time);
#ifdef EGALIS_ER10_PROBE
      sampled.reset();
#endif
#else
      service(ch, polls[i].revents);
#endif
    }
    channels.remove_if([](const auto& ch) { return ch.phase == Phase::closed; });
#ifdef EGALIS_ER10_PROBE
    mark(listener, polls.front(), true);
#endif
    if (polls.front().revents & POLLIN) {
#ifdef EGALIS_ER10
      er10::Interval accepted(er10::Kind::accept, site(), wait.end);
#endif
      int fd = accept4(listener.fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
#ifdef EGALIS_ER10
      accepted.event.result = fd;
      if (fd < 0) accepted.event.error = errno;
#endif
      if (fd >= 0) {
        if (channels.size() < incoming) channels.emplace_back(fd);
#ifdef EGALIS_ER10
        else {
          er10::Interval dropped(er10::Kind::admission_drop, site());
          close(fd);
        }
#else
        else close(fd);
#endif
      } else if (!retry() && errno != ECONNABORTED) {
        throw std::runtime_error("accept failed");
      }
    }
  }
};
}  // namespace

void serve(const Cluster& c, Node self, const std::filesystem::path& path, Open mode) {
  std::signal(SIGTERM, stop);
  std::signal(SIGINT, stop);
  if (c.layout != Layout::single) throw std::invalid_argument("use Split for a split host");
  Server server(c, self, path, mode);
  while (!stopping) server.turn(10);
}

void serve(const Split& pair, Node self, const std::filesystem::path& path, Open mode) {
  std::signal(SIGTERM, stop);
  std::signal(SIGINT, stop);
  if (!path.has_filename() || path.filename() == "." || path.filename() == "..")
    throw std::invalid_argument("expected a storage path prefix");
  Server left(pair.cluster(Group{1}), self, path.string() + ".g1", mode);
  Server right(pair.cluster(Group{2}), self, path.string() + ".g2", mode);
#ifdef EGALIS_ER10_PROBE
  left.opposite = &right;
  right.opposite = &left;
#endif
  while (!stopping) {
    left.turn(5);
    right.turn(5);
  }
}

std::optional<wire::Response> call(const Split& pair, const Request& req,
                                   std::chrono::milliseconds timeout) {
  return call(pair.cluster(route(req)), req, timeout);
}

std::optional<wire::Response> status(const Cluster& c, Node node) {
  return exchange_frame(c, node, wire::Status{c.group, node}, Clock::now() + 250ms);
}

std::optional<wire::Response> call(const Cluster& c, const Request& req,
                                   std::chrono::milliseconds timeout) {
  c.identity(Node{1}).validate(req.command);
#ifdef EGALIS_ER10
  er10::Interval logical(er10::Kind::call, {c.group.value()}, req.sequence);
#endif
  auto deadline = Clock::now() + timeout;
  while (Clock::now() < deadline) {
    for (unsigned i = 1; i <= c.count && Clock::now() < deadline; ++i) {
      Node node{i};
      auto reply = exchange_frame(c, node, Propose{c.group, node, req},
                                  std::min(deadline, Clock::now() + 600ms));
#ifdef EGALIS_ER10
      if (reply && reply->completed == req && Clock::now() < deadline) {
        logical.event.result = 1;
        if (reply->result) {
          if (auto cas = std::get_if<kv::CasResult>(&*reply->result))
            logical.event.requested = cas->exchanged ? 1 : -1;
        }
        return reply;
      }
#else
      if (reply && reply->completed == req && Clock::now() < deadline) return reply;
#endif
    }
    std::this_thread::sleep_for(30ms);
  }
#ifdef EGALIS_ER10
  er10::Interval timeout_event(er10::Kind::timeout, {c.group.value()});
#endif
  return {};
}
}  // namespace egalis::raft::loopback
