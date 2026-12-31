#include "egalis/raft/segment.hpp"
#include "session_format.hpp"
#include <algorithm>

namespace egalis::raft::segment {
namespace {
constexpr std::uint64_t record_magic = 0x4547414c52454301ULL;
constexpr std::uint64_t manifest_magic = 0x4547414c4d414e01ULL;
constexpr std::size_t minimum_record = 144;

void require(bool ok) {
  if (!ok) throw std::invalid_argument("invalid Raft segment or manifest");
}

void binding(codec::Writer& w, const Binding& id) {
  codec::session_identity(id.member);
  require(id.cluster != 0);
  w.number(id.cluster);
  w.number(id.member.group.value());
  w.number(id.member.self.value());
  w.number(id.member.split());
  w.number(id.member.voters.size());
  for (Node voter : id.member.voters) w.number(voter.value());
}

void verify_binding(codec::Reader& r, const Binding& id) {
  codec::session_identity(id.member);
  require(id.cluster && r.number() == id.cluster &&
          r.number() == id.member.group.value() && r.number() == id.member.self.value() &&
          r.boolean() == id.member.split() && r.number() == id.member.voters.size());
  for (Node voter : id.member.voters) require(r.number() == voter.value());
}

void validate(const Binding& id, Cursor c) {
  const auto minimum = id.member.voters.size() == 5 ? 160u : minimum_record;
  if (!c.number) require(c == Cursor{});
  else require(c.segment && c.segment <= c.number && c.offset >= minimum &&
               (c.segment != 1 || c.number <= c.offset / minimum) &&
               c.offset <= segment_limit && c.checksum <= UINT32_MAX);
}

Cursor advance(const Binding& id, Cursor c, std::size_t size, std::uint32_t checksum) {
  validate(id, c);
  require(c.number < UINT64_MAX && size >= minimum_record && size <= segment_limit);
  if (!c.segment || size > segment_limit - c.offset) {
    ++c.segment;
    c.offset = 0;
  }
  return {c.number + 1, c.segment, c.offset + size, checksum};
}

std::uint32_t verified_crc(std::string_view bytes) {
  require(bytes.size() >= 8 && bytes.size() <= segment_limit);
  auto check = codec::crc(bytes.substr(0, bytes.size() - 8));
  require(codec::Reader(bytes.substr(bytes.size() - 8)).number() == check);
  return check;
}

void validate_image(const Binding& id, const Persistent& p) {
  codec::check_image(id.member, p);
  require(p.log.size() <= wire::capacity);
  Term previous{0};
  for (const auto& entry : p.log) {
    require(entry.term.value() && previous <= entry.term && entry.term <= p.term &&
            matches_profile(Profile::sessions, entry.request));
    if (entry.request.session->kind == SessionKind::operation)
      id.member.validate(entry.request.command);
    previous = entry.term;
  }
}

void transition(const Binding& id, Cursor cursor, const Persistent& old,
                const Persistent& next, std::size_t keep) {
  validate(id, cursor);
  validate_image(id, old);
  validate_image(id, next);
  if (!cursor.number) require(!old.term.value() && old.log.empty());
  require(old.term <= next.term && old.commit <= next.commit &&
          (old.term != next.term || !old.vote || old.vote == next.vote));
  require(old.commit.value() <= keep && keep <= old.log.size() && keep <= next.log.size());
  if (keep < old.log.size()) {
    // Raft removes a suffix only on a conflicting incoming entry.
    require(keep < next.log.size());
    // By log matching, a later common index and term would imply an
    // identical prefix, contradicting the earlier conflict.
    for (auto i = keep; i < std::min(old.log.size(), next.log.size()); ++i)
      require(old.log[i].term != next.log[i].term);
  }
}
}  // namespace

std::string encode_manifest(const Binding& id, Cursor c) {
  validate(id, c);
  codec::Writer w;
  w.number(manifest_magic);
  binding(w, id);
  w.number(c.number);
  w.number(c.segment);
  w.number(c.offset);
  w.number(c.checksum);
  w.number(codec::crc(w.bytes()));
  return w.bytes();
}

Cursor decode_manifest(const Binding& id, std::string_view bytes) {
  require(bytes.size() == 112 || bytes.size() == 128);
  verified_crc(bytes);
  codec::Reader r(bytes.substr(0, bytes.size() - 8));
  require(r.number() == manifest_magic);
  verify_binding(r, id);
  Cursor c{r.number(), r.number(), r.number(), r.number()};
  r.finish();
  validate(id, c);
  return c;
}

std::size_t record_size(std::string_view header) {
  codec::Reader r(header);
  require(r.number() == record_magic);
  auto size = r.number();
  r.finish();
  require(size >= minimum_record && size <= segment_limit);
  return static_cast<std::size_t>(size);
}

Record encode_record(const Binding& id, Cursor cursor, const Persistent& old,
                     const Persistent& next) {
  codec::Writer body;
  binding(body, id);
  auto common = std::mismatch(old.log.begin(), old.log.end(), next.log.begin(), next.log.end());
  auto keep = static_cast<std::size_t>(common.first - old.log.begin());
  transition(id, cursor, old, next, keep);
  require(cursor.number < UINT64_MAX);
  body.number(cursor.number + 1);
  body.number(cursor.checksum);
  body.number(next.term.value());
  body.number(next.vote ? next.vote->value() : 0);
  body.number(next.commit.value());
  body.number(keep);
  codec::write_log(body, id.member, {common.second, next.log.end()},
                   keep ? next.log[keep - 1].term : Term{0}, next.term);
  codec::Writer header;
  header.number(record_magic);
  header.number(24 + body.bytes().size());
  auto bytes = header.bytes() + body.bytes();
  auto checksum = codec::crc(bytes);
  codec::Writer trailer;
  trailer.number(checksum);
  bytes += trailer.bytes();
  auto after = advance(id, cursor, bytes.size(), checksum);
  return {std::move(bytes), after};
}

Recovery replay(const Binding& id, Cursor cursor, const Persistent& old,
                std::string_view bytes) {
  require(record_size(bytes.substr(0, 16)) == bytes.size());
  auto after = advance(id, cursor, bytes.size(), verified_crc(bytes));
  codec::Reader r(bytes.substr(16, bytes.size() - 24), session_field_limit);
  verify_binding(r, id);
  require(r.number() == after.number && r.number() == cursor.checksum);
  Persistent next;
  next.profile = Profile::sessions;
  next.term = Term{r.number()};
  if (auto vote = r.number()) next.vote = Node{vote};
  next.commit = Index{r.number()};
  auto keep = r.number();
  require(keep <= old.log.size() && keep <= wire::capacity);
  next.log.assign(old.log.begin(), old.log.begin() + keep);
  auto suffix = codec::read_log(r, id.member, keep ? next.log.back().term : Term{0}, next.term);
  r.finish();
  require(suffix.size() <= wire::capacity - keep);
  next.log.insert(next.log.end(), suffix.begin(), suffix.end());
  transition(id, cursor, old, next, keep);
  return {std::move(next), after};
}
}  // namespace egalis::raft::segment
