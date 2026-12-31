#include "egalis/raft/codec.hpp"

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

Reader::Reader(std::string_view bytes) : data_(bytes) { require(bytes.size() <= max_bytes); }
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
  require(size <= data_.size());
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
}  // namespace egalis::raft::codec
