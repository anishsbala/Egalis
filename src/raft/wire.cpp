#include "egalis/raft/wire.hpp"
#include <algorithm>

namespace egalis::raft::wire {
namespace {
constexpr std::uint64_t version = 0x4547414c54435001ULL;
enum Tag : std::uint64_t { vote = 1, grant, append, ack, install, propose, status, response };

void require(bool ok) {
  if (!ok) throw std::invalid_argument("invalid loopback frame or capacity exceeded");
}

void check(const Request& request) {
  require(!request.session && request.client && request.sequence);
  std::visit([](const auto& op) { require(op.key.size() <= 128); }, request.command);
  if (auto p = std::get_if<kv::Put>(&request.command)) require(p->value.size() <= 128);
  if (auto c = std::get_if<kv::CompareAndSwap>(&request.command))
    require(c->desired.size() <= 128 && (!c->expected || c->expected->size() <= 128));
}

void write(codec::Writer& w, const Request& req) {
  check(req);
  w.number(req.client);
  w.number(req.sequence);
  w.command(req.command);
}

Request read(codec::Reader& r) {
  Request req{r.number(), r.number(), r.command()};
  check(req);
  return req;
}

void check_entries(const std::vector<Entry>& entries, Term previous, Term term) {
  require(entries.size() <= capacity);
  for (const auto& entry : entries) {
    check(entry.request);
    require(entry.term.value() && entry.term >= previous && entry.term <= term);
    previous = entry.term;
  }
}

void check_reply(const Response& reply) {
  require(reply.applied.value() <= capacity);
  if (reply.completed) {
    check(*reply.completed);
    require(reply.applied.value());
  }
  if (reply.result) {
    require(reply.completed && reply.completed->command.index() == reply.result->index());
    if (auto get = std::get_if<kv::GetResult>(&*reply.result))
      require(!get->value || get->value->size() <= 128);
    if (auto cas = std::get_if<kv::CasResult>(&*reply.result))
      require(!cas->observed || cas->observed->size() <= 128);
  }
}

void check_snapshot(const Snapshot& s, Term term) {
  require(s.index.value() <= capacity && s.term <= term && valid_snapshot(s));
  for (const auto& [key, value] : s.values)
    require(key.size() <= 128 && value.size() <= 128);
  for (const auto& [id, item] : s.cache)
    check_reply({Group{1}, Node{1}, s.index, false,
                 Request{id.first, id.second, item.first}, item.second});
}

Message message(codec::Reader& r, std::uint64_t tag, Term term) {
  require(term.value() && term.value() != UINT64_MAX);
  if (tag == vote) {
    Vote v{Term{r.number()}, Index{r.number()}};
    require(v.last_term <= term && v.last_index.value() <= capacity &&
            (!v.last_term.value() == !v.last_index.value()));
    return v;
  }
  if (tag == grant) return VoteReply{r.boolean()};
  auto probe = r.number();
  require(probe);
  if (tag == ack) return AppendReply{probe, r.boolean()};
  if (tag == install) {
    auto s = r.snapshot();
    require(s.index.value());
    check_snapshot(s, term);
    return InstallSnapshot{probe, std::move(s)};
  }
  require(tag == append);
  Append a{probe, Index{r.number()}, Term{r.number()}, r.entries(), Index{r.number()}};
  require(a.prev.value() <= capacity && a.entries.size() <= capacity - a.prev.value() &&
          a.commit.value() <= capacity && a.prev_term <= term &&
          (!a.prev.value() == !a.prev_term.value()));
  check_entries(a.entries, a.prev_term, term);
  return a;
}
}  // namespace

void validate(const Persistent& p) {
  require(p.profile == Profile::reference);
  check_snapshot(p.snapshot, p.term);
  require(p.log.size() <= capacity - p.snapshot.index.value());
  check_entries(p.log, p.snapshot.term, p.term);
}

std::size_t length(std::string_view header) {
  codec::Reader r(header);
  auto size = r.number();
  r.finish();
  require(size && size <= max_body);
  return size;
}

namespace {
void validate_route(const Frame& frame, const codec::Identity& id) {
  std::visit([&](const auto& f) { require(f.group == id.group); }, frame);
  if (auto rpc = std::get_if<Envelope>(&frame)) {
    require(rpc->profile == Profile::reference);
    if (auto a = std::get_if<Append>(&rpc->body)) id.validate(a->entries);
    if (auto s = std::get_if<InstallSnapshot>(&rpc->body)) id.validate(s->snapshot);
  } else if (auto p = std::get_if<Propose>(&frame)) {
    id.validate(p->request.command);
  } else if (auto reply = std::get_if<Response>(&frame); reply && reply->completed) {
    id.validate(reply->completed->command);
  }
}
}  // namespace

std::string encode(const Frame& frame) {
  return encode(frame, {std::visit([](const auto& f) { return f.group; }, frame), Node{1}, {}});
}

std::string encode(const Frame& frame, const codec::Identity& id) {
  validate_route(frame, id);
  codec::Writer w;
  w.number(version + id.split());
  if (id.split()) w.number(id.voters.size());
  std::visit([&](const auto& f) { w.number(f.group.value()); }, frame);
  if (auto rpc = std::get_if<Envelope>(&frame)) {
    w.number(rpc->to.value());
    w.number(rpc->body.index() + 1);
    w.number(rpc->from.value());
    w.number(rpc->term.value());
    if (auto v = std::get_if<Vote>(&rpc->body)) {
      w.number(v->last_term.value());
      w.number(v->last_index.value());
    } else if (auto g = std::get_if<VoteReply>(&rpc->body)) {
      w.number(g->granted);
    } else if (auto a = std::get_if<Append>(&rpc->body)) {
      check_entries(a->entries, a->prev_term, rpc->term);
      w.number(a->probe);
      w.number(a->prev.value());
      w.number(a->prev_term.value());
      w.entries(a->entries);
      w.number(a->commit.value());
    } else if (auto s = std::get_if<InstallSnapshot>(&rpc->body)) {
      check_snapshot(s->snapshot, rpc->term);
      w.number(s->probe);
      w.snapshot(s->snapshot);
    } else {
      auto reply = std::get_if<AppendReply>(&rpc->body);
      require(reply != nullptr);
      w.number(reply->probe);
      w.number(reply->success);
    }
  } else if (auto p = std::get_if<Propose>(&frame)) {
    w.number(p->to.value());
    w.number(propose);
    write(w, p->request);
  } else if (auto s = std::get_if<Status>(&frame)) {
    w.number(s->to.value());
    w.number(status);
  } else {
    const auto& reply = std::get<Response>(frame);
    check_reply(reply);
    w.number(reply.from.value());
    w.number(response);
    w.number(reply.applied.value());
    w.number(reply.leader);
    w.number(reply.completed.has_value());
    if (reply.completed) write(w, *reply.completed);
    w.number(reply.result.has_value());
    if (reply.result) w.result(*reply.result);
  }
  require(w.bytes().size() <= max_body);
  codec::Writer header;
  header.number(w.bytes().size());
  return header.bytes() + w.bytes();
}

Frame decode(std::string_view bytes, const codec::Identity& id) {
  require(length(bytes.substr(0, 8)) == bytes.size() - 8);
  codec::Reader r(bytes.substr(8));
  require(r.number() == version + id.split());
  if (id.split()) require(r.number() == id.voters.size());
  require(Group{r.number()} == id.group && Node{r.number()} == id.self);
  auto tag = r.number();
  Frame frame = Status{id.group, id.self};
  if (tag == response) {
    Response reply{id.group, id.self, Index{r.number()}, r.boolean(), {}, {}};
    if (r.boolean()) reply.completed = read(r);
    if (r.boolean()) reply.result = r.result();
    check_reply(reply);
    frame = std::move(reply);
  } else if (tag == propose) {
    frame = Propose{id.group, id.self, read(r)};
  } else if (tag != status) {
    Node from{r.number()};
    require(from != id.self && std::find(id.voters.begin(), id.voters.end(), from) != id.voters.end());
    Term term{r.number()};
    frame = Envelope{id.group, from, id.self, term, message(r, tag, term)};
  }
  r.finish();
  validate_route(frame, id);
  return frame;
}
}  // namespace egalis::raft::wire
