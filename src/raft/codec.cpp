#include "egalis/raft/session_wire.hpp"
#include <algorithm>

namespace egalis::raft::codec {
namespace {
void require(bool ok) {
  if (!ok) throw std::invalid_argument("invalid or oversized Raft record");
}

constexpr std::uint64_t version = 0x4547414c57414c01ULL;  // EGALWAL + v1
std::uint32_t crc(std::string_view bytes) {
  std::uint32_t value = 0xffffffffU;
  for (unsigned char byte : bytes) {
    value ^= byte;
    for (int i = 0; i < 8; ++i)
      value = (value >> 1) ^ ((value & 1) ? 0xedb88320U : 0U);
  }
  return ~value;
}
}  // namespace

bool Identity::split() const {
  if (layout == Layout::single) return false;
  require(layout == Layout::split && group.value() <= 2 &&
          (voters.size() == 3 || voters.size() == 5) && self.value() <= voters.size());
  for (std::size_t i = 0; i < voters.size(); ++i) require(voters[i].value() == i + 1);
  return true;
}

void Identity::validate(const kv::Command& command) const {
  if (split()) std::visit([&](const auto& op) { require(partition(op.key) == group); }, command);
}

void Identity::validate(const Snapshot& s) const {
  if (!split()) return;
  for (const auto& item : s.values) require(partition(item.first) == group);
  for (const auto& item : s.cache) validate(item.second.first);
}

void Identity::validate(const std::vector<Entry>& entries) const {
  if (split()) for (const auto& entry : entries) validate(entry.request.command);
}

void Writer::number(std::uint64_t n) {
  require(data_.size() <= max_bytes - 8);
  for (int shift = 56; shift >= 0; shift -= 8)
    data_.push_back(static_cast<char>((n >> shift) & 255));
}

void Writer::string(std::string_view s) {
  number(s.size());
  require(s.size() <= max_bytes - data_.size());
  data_.append(s);
}

void Writer::optional(const std::optional<std::string>& s) {
  number(s.has_value());
  if (s) string(*s);
}

void Writer::command(const kv::Command& c) {
  if (auto get = std::get_if<kv::Get>(&c)) {
    number(1);
    string(get->key);
  } else if (auto put = std::get_if<kv::Put>(&c)) {
    number(2);
    string(put->key);
    string(put->value);
  } else {
    const auto& cas = std::get<kv::CompareAndSwap>(c);
    number(3);
    string(cas.key);
    optional(cas.expected);
    string(cas.desired);
  }
}

void Writer::result(const kv::Result& r) {
  if (auto get = std::get_if<kv::GetResult>(&r)) {
    number(1);
    optional(get->value);
  } else if (std::holds_alternative<kv::PutResult>(r)) {
    number(2);
  } else {
    const auto& cas = std::get<kv::CasResult>(r);
    number(3);
    number(cas.exchanged);
    optional(cas.observed);
  }
}

void Writer::entries(const std::vector<Entry>& log) {
  require(log.size() <= max_entries);
  number(log.size());
  for (const auto& [term, request] : log) {
    number(term.value());
    require(!request.session);
    number(request.client);
    number(request.sequence);
    command(request.command);
  }
}

void Writer::snapshot(const Snapshot& s) {
  require(valid_snapshot(s));
  number(s.index.value());
  number(s.term.value());
  number(s.values.size());
  for (const auto& [key, value] : s.values) {
    string(key);
    string(value);
  }
  number(s.cache.size());
  for (const auto& [id, pair] : s.cache) {
    number(id.first);
    number(id.second);
    command(pair.first);
    result(pair.second);
  }
}

Reader::Reader(std::string_view bytes, std::size_t field_limit)
    : data_(bytes), field_limit_(field_limit) { require(bytes.size() <= max_bytes); }
void Reader::finish() const { require(data_.empty()); }

std::uint64_t Reader::number() {
  require(data_.size() >= 8);
  std::uint64_t n = 0;
  for (unsigned char byte : data_.substr(0, 8)) n = (n << 8) | byte;
  data_.remove_prefix(8);
  return n;
}

bool Reader::boolean() {
  auto n = number();
  require(n <= 1);
  return n == 1;
}

std::string Reader::string() {
  auto size = number();
  require(size <= field_limit_ && size <= data_.size());
  std::string s(data_.substr(0, size));
  data_.remove_prefix(size);
  return s;
}

std::optional<std::string> Reader::optional() {
  if (boolean()) return string();
  return {};
}

kv::Command Reader::command() {
  switch (number()) {
    case 1: return kv::Get{string()};
    case 2: return kv::Put{string(), string()};
    case 3: return kv::CompareAndSwap{string(), optional(), string()};
    default: throw std::invalid_argument("invalid command");
  }
}

kv::Result Reader::result() {
  switch (number()) {
    case 1: return kv::GetResult{optional()};
    case 2: return kv::PutResult{};
    case 3: return kv::CasResult{boolean(), optional()};
    default: throw std::invalid_argument("invalid result");
  }
}

std::vector<Entry> Reader::entries() {
  auto n = number();
  require(n <= max_entries);
  std::vector<Entry> log;
  for (; n; --n)
    log.push_back({Term{number()}, {number(), number(), command()}});
  return log;
}

Snapshot Reader::snapshot() {
  Snapshot s{Index{number()}, Term{number()}, {}, {}};
  auto n = number();
  require(n <= max_snapshot_records);
  for (; n; --n) {
    auto key = string();
    require(s.values.emplace(std::move(key), string()).second);
  }
  n = number();
  require(n <= max_snapshot_records);
  for (; n; --n) {
    Id id{number(), number()};
    auto op = command();
    require(s.cache.try_emplace(id, std::move(op), result()).second);
  }
  require(valid_snapshot(s));
  return s;
}

std::string encode(const Identity& id, const Persistent& p) {
  Writer w;
  require(p.profile == Profile::reference);
  id.validate(p.snapshot);
  id.validate(p.log);
  w.number(version + id.split());
  w.number(id.group.value());
  w.number(id.self.value());
  w.number(id.voters.size());
  for (Node node : id.voters) w.number(node.value());
  w.number(p.term.value());
  w.number(p.vote ? p.vote->value() : 0);
  w.number(p.commit.value());
  w.snapshot(p.snapshot);
  w.entries(p.log);
  w.number(w.bytes().size());
  w.number(crc(w.bytes()));
  return w.bytes();
}

Persistent decode(const Identity& id, std::string_view bytes) {
  require(bytes.size() >= 16 && bytes.size() <= max_bytes);
  auto body = bytes.substr(0, bytes.size() - 16);
  Reader footer(bytes.substr(body.size()));
  require(footer.number() == body.size() &&
          footer.number() == crc(bytes.substr(0, bytes.size() - 8)));
  Reader r(body);
  require(r.number() == version + id.split() && r.number() == id.group.value() &&
          r.number() == id.self.value() && r.number() == id.voters.size());
  for (Node node : id.voters) require(r.number() == node.value());
  Persistent p;
  p.term = Term{r.number()};
  if (auto vote = r.number()) p.vote = Node{vote};
  p.commit = Index{r.number()};
  p.snapshot = r.snapshot();
  p.log = r.entries();
  r.finish();
  id.validate(p.snapshot);
  id.validate(p.log);
  return p;  // Core validates term, vote, commit and suffix before Start.
}
// Session records have their own tag. The reference readers never infer a
// profile from payload bytes. Single and split both bind the full voter list.
namespace {
void session_identity(const Identity& id) {
  (void)id.split();
  require((id.voters.size() == 3 || id.voters.size() == 5) &&
          std::is_sorted(id.voters.begin(), id.voters.end()) &&
          std::adjacent_find(id.voters.begin(), id.voters.end()) == id.voters.end() &&
          std::binary_search(id.voters.begin(), id.voters.end(), id.self));
}

void identity_header(Writer& w, const Identity& id, std::uint64_t magic) {
  session_identity(id);
  w.number(magic + id.split());
  w.number(id.group.value());
  w.number(id.self.value());
  w.number(id.voters.size());
  for (auto voter : id.voters) w.number(voter.value());
}

void verify_header(Reader& r, const Identity& id, std::uint64_t magic) {
  session_identity(id);
  require(r.number() == magic + id.split() && r.number() == id.group.value() &&
          r.number() == id.self.value() && r.number() == id.voters.size());
  for (auto voter : id.voters) require(r.number() == voter.value());
}

void check_session(const Identity& id, const Request& request) {
  require(matches_profile(Profile::sessions, request));
  if (request.session->kind == SessionKind::operation) id.validate(request.command);
}

void write_session(Writer& w, const Identity& id, const Request& req) {
  check_session(id, req);
  w.number(req.client);
  w.number(req.session->generation);
  w.number(static_cast<unsigned>(req.session->kind));
  w.number(req.sequence);
  if (req.session->kind == SessionKind::operation) w.command(req.command);
}

Request read_session(Reader& r, const Identity& id) {
  auto slot = r.number();
  auto generation = r.number();
  auto tag = r.number();
  require(tag <= static_cast<unsigned>(SessionKind::operation));
  SessionTag session{generation, static_cast<SessionKind>(tag)};
  Request req{slot, r.number(), kv::Get{""}, session};
  if (session.kind == SessionKind::operation) req.command = r.command();
  check_session(id, req);
  return req;
}

void write_log(Writer& w, const Identity& id, const std::vector<Entry>& entries,
               Term previous, Term current) {
  require(entries.size() <= wire::capacity);
  w.number(entries.size());
  for (const auto& e : entries) {
    require(e.term.value() && previous <= e.term && e.term <= current);
    w.number(e.term.value());
    write_session(w, id, e.request);
    previous = e.term;
  }
}

std::vector<Entry> read_log(Reader& r, const Identity& id, Term previous, Term current) {
  auto count = r.number();
  require(count <= wire::capacity);
  std::vector<Entry> log;
  while (count) {
    Term term{r.number()};
    require(term.value() && previous <= term && term <= current);
    log.push_back({term, read_session(r, id)});
    previous = term;
    --count;
  }
  return log;
}

void check_image(const Identity& id, const Persistent& p) {
  require(p.profile == Profile::sessions && p.snapshot == Snapshot{} &&
          p.commit.value() <= p.log.size() && p.term.value() != UINT64_MAX &&
          (!p.vote || (p.term.value() && std::binary_search(id.voters.begin(), id.voters.end(), *p.vote))));
}
}  // namespace

std::string encode_sessions(const Identity& id, const Persistent& p) {
  Writer w;
  identity_header(w, id, version + 2);
  check_image(id, p);
  w.number(p.term.value());
  w.number(p.vote ? p.vote->value() : 0);
  w.number(p.commit.value());
  write_log(w, id, p.log, Term{0}, p.term);
  w.number(w.bytes().size());
  w.number(crc(w.bytes()));
  return w.bytes();
}

Persistent decode_sessions(const Identity& id, std::string_view bytes) {
  require(bytes.size() >= 16 && bytes.size() <= max_bytes);
  auto body = bytes.substr(0, bytes.size() - 16);
  Reader footer(bytes.substr(body.size()));
  require(footer.number() == body.size() && footer.number() == crc(bytes.substr(0, bytes.size() - 8)));
  Reader r(body, session_field_limit);
  verify_header(r, id, version + 2);
  Persistent p;
  p.profile = Profile::sessions;
  p.term = Term{r.number()};
  if (auto vote = r.number()) p.vote = Node{vote};
  p.commit = Index{r.number()};
  p.log = read_log(r, id, Term{0}, p.term);
  r.finish();
  check_image(id, p);
  return p;
}
}  // namespace egalis::raft::codec

namespace egalis::raft::session_wire {
namespace {
using namespace codec;
constexpr std::uint64_t tcp = 0x4547414c54435003ULL;
constexpr std::size_t max_frame = 8 * 1024 * 1024;
enum Tag : std::uint64_t { vote = 1, grant, append, ack, propose, response };

void check_response(const Identity& id, const Response& reply) {
  check_session(id, reply.request);
  require(reply.applied.value() && reply.applied.value() <= wire::capacity);
  const auto& [status, result] = reply.outcome;
  using S = SessionStatus;
  auto kind = reply.request.session->kind;
  const auto& cmd = reply.request.command;
  require(static_cast<unsigned>(status) <= static_cast<unsigned>(S::invalid));
  require(result.has_value() == (status == S::ok && kind == SessionKind::operation));
  if (status == S::window) require(reply.request.sequence > session_window);
  if (status == S::gap) require(kind == SessionKind::ack);
  if (status == S::window || status == S::conflict || status == S::capacity)
    require(kind == SessionKind::operation);
  if (status == S::capacity) {
    auto cas = std::get_if<kv::CompareAndSwap>(&cmd);
    require(std::holds_alternative<kv::Put>(cmd) || (cas && !cas->expected));
  }
  if (!result) return;
  require(cmd.index() == result->index());
  if (auto get = std::get_if<kv::GetResult>(&*result))
    require(!get->value || get->value->size() <= session_field_limit);
  if (auto cas = std::get_if<kv::CasResult>(&*result))
    require((!cas->observed || cas->observed->size() <= session_field_limit) &&
            cas->exchanged == (std::get<kv::CompareAndSwap>(cmd).expected == cas->observed));
}

void check_rpc(const Identity& id, const Envelope& e) {
  require(e.profile == Profile::sessions && e.from != id.self &&
          std::binary_search(id.voters.begin(), id.voters.end(), e.from) &&
          e.term.value() && e.term.value() != UINT64_MAX);
  if (auto v = std::get_if<Vote>(&e.body)) {
    require(v->last_term <= e.term && v->last_index.value() <= wire::capacity &&
            (!v->last_term.value() == !v->last_index.value()));
  } else if (auto a = std::get_if<Append>(&e.body)) {
    require(a->probe && a->prev.value() <= wire::capacity &&
            a->entries.size() <= wire::capacity - a->prev.value() &&
            a->commit.value() <= wire::capacity && a->prev_term <= e.term &&
            (!a->prev.value() == !a->prev_term.value()));
  } else if (auto reply = std::get_if<AppendReply>(&e.body)) {
    require(reply->probe != 0);
  } else require(std::holds_alternative<VoteReply>(e.body));
}
}  // namespace

std::string encode_session(const Frame& frame, const codec::Identity& id) {
  codec::Writer w;
  codec::identity_header(w, id, tcp);
  std::visit([&](const auto& f) { codec::require(f.group == id.group); }, frame);
  if (auto rpc = std::get_if<Envelope>(&frame)) {
    codec::require(rpc->to == id.self);
    check_rpc(id, *rpc);
    w.number(rpc->body.index() + 1);
    w.number(rpc->from.value());
    w.number(rpc->term.value());
    if (auto v = std::get_if<Vote>(&rpc->body)) {
      w.number(v->last_term.value());
      w.number(v->last_index.value());
    } else if (auto g = std::get_if<VoteReply>(&rpc->body)) {
      w.number(g->granted);
    } else if (auto a = std::get_if<Append>(&rpc->body)) {
      w.number(a->probe);
      w.number(a->prev.value());
      w.number(a->prev_term.value());
      codec::write_log(w, id, a->entries, a->prev_term, rpc->term);
      w.number(a->commit.value());
    } else {
      const auto& ar = std::get<AppendReply>(rpc->body);
      w.number(ar.probe);
      w.number(ar.success);
    }
  } else if (auto p = std::get_if<Propose>(&frame)) {
    codec::require(p->to == id.self);
    w.number(propose);
    codec::write_session(w, id, p->request);
  } else {
    const auto& reply = std::get<Response>(frame);
    codec::require(reply.from == id.self);
    check_response(id, reply);
    w.number(response);
    w.number(reply.applied.value());
    codec::write_session(w, id, reply.request);
    w.number(static_cast<unsigned>(reply.outcome.status));
    w.number(reply.outcome.result.has_value());
    if (reply.outcome.result) w.result(*reply.outcome.result);
  }
  codec::require(w.bytes().size() <= max_frame);
  codec::Writer header;
  header.number(w.bytes().size());
  return header.bytes() + w.bytes();
}

Frame decode_session(std::string_view bytes, const codec::Identity& id) {
  codec::require(bytes.size() >= 8 && bytes.size() - 8 <= max_frame);
  codec::Reader r(bytes, session_field_limit);
  codec::require(r.number() == bytes.size() - 8);
  codec::verify_header(r, id, tcp);
  auto tag = r.number();
  if (tag == propose) {
    Propose p{id.group, id.self, codec::read_session(r, id)};
    r.finish();
    return p;
  }
  if (tag == response) {
    Index applied{r.number()};
    auto request = codec::read_session(r, id);
    auto status = r.number();
    codec::require(status <= static_cast<unsigned>(SessionStatus::invalid));
    Response reply{id.group, id.self, applied, std::move(request), {static_cast<SessionStatus>(status)}};
    if (r.boolean()) reply.outcome.result = r.result();
    r.finish();
    check_response(id, reply);
    return reply;
  }
  Node from{r.number()};
  Term term{r.number()};
  Message body = VoteReply{false};
  if (tag == vote) body = Vote{Term{r.number()}, Index{r.number()}};
  else if (tag == grant) body = VoteReply{r.boolean()};
  else if (tag == ack) body = AppendReply{r.number(), r.boolean()};
  else {
    codec::require(tag == append);
    auto probe = r.number();
    Index prev{r.number()};
    Term prior{r.number()};
    body = Append{probe, prev, prior, codec::read_log(r, id, prior, term), Index{r.number()}};
  }
  r.finish();
  Envelope rpc{id.group, from, id.self, term, std::move(body), Profile::sessions};
  check_rpc(id, rpc);
  return rpc;
}
}  // namespace egalis::raft::session_wire
