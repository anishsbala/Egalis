#include "egalis/raft/segment.hpp"
#include <fstream>
#include <gtest/gtest.h>

namespace egalis::raft::segment {
namespace {
const Binding owner{42, {Group{1}, Node{2}, {Node{1}, Node{2}, Node{3}}}};

Persistent empty_image() {
  Persistent p;
  p.profile = Profile::sessions;
  return p;
}

std::string hex(const std::string& bytes) {
  std::string result;
  for (unsigned char byte : bytes) {
    result.push_back("0123456789abcdef"[byte >> 4]);
    result.push_back("0123456789abcdef"[byte & 15]);
  }
  return result;
}

TEST(Segment, IndependentGenesisAndElectionFixtures) {
  std::ifstream fixture(EGALIS_PUBLICATION_FIXTURE);
  std::string genesis, election, published;
  ASSERT_TRUE(fixture >> genesis >> election >> published);
  auto initial = empty_image();
  auto voted = initial;
  voted.term = Term{1};
  voted.vote = Node{2};
  Cursor base{};
  auto record = encode_record(owner, base, initial, voted);
  EXPECT_EQ(hex(encode_manifest(owner, base)), genesis);
  EXPECT_EQ(hex(record.bytes), election);
  EXPECT_EQ(hex(encode_manifest(owner, record.next)), published);
  EXPECT_EQ(record_size(record.bytes.substr(0, 16)), record.bytes.size());
  EXPECT_EQ(decode_manifest(owner, encode_manifest(owner, record.next)), record.next);
  EXPECT_EQ(replay(owner, base, initial, record.bytes).image, voted);
}

TEST(Segment, ReplacementPreservesCommittedPrefixAndVote) {
  auto zero = empty_image();
  auto old = zero;
  old.term = Term{1};
  old.vote = Node{2};
  old.commit = Index{1};
  old.log = {{Term{1}, session_entry({1, 1, OpenSession{}})},
             {Term{1}, session_entry({1, 1, Operation{1, kv::Put{"k", "stale"}}})}};
  auto first = encode_record(owner, {}, zero, old);
  auto next = old;
  next.log.back().request.command = kv::Put{"k", "fresh"};
  EXPECT_THROW(encode_record(owner, first.next, old, next), std::invalid_argument);
  next.term = Term{2};
  next.vote.reset();
  next.log.back().term = Term{2};
  next.commit = Index{2};
  auto replacement = encode_record(owner, first.next, old, next);
  auto restored = replay(owner, first.next, old, replacement.bytes);
  EXPECT_EQ(restored.image, next);
  EXPECT_EQ(restored.cursor, replacement.next);
  EXPECT_THROW(replay(owner, {}, zero, replacement.bytes), std::invalid_argument);
  EXPECT_THROW(replay(owner, first.next, old, first.bytes), std::invalid_argument);
  next.log.front().term = Term{2};
  EXPECT_THROW(encode_record(owner, first.next, old, next), std::invalid_argument);
  next = old;
  next.vote.reset();
  EXPECT_THROW(encode_record(owner, first.next, old, next), std::invalid_argument);
  next.vote = Node{1};
  EXPECT_THROW(encode_record(owner, first.next, old, next), std::invalid_argument);
  next = old;
  next.commit = Index{0};
  EXPECT_THROW(encode_record(owner, first.next, old, next), std::invalid_argument);
}

TEST(Segment, RejectLaterSameTermOverlapEvenWithValidChecksum) {
  auto zero = empty_image();
  auto old = zero;
  old.term = Term{4};
  old.log = {{Term{1}, session_entry({1, 1, OpenSession{}})},
             {Term{3}, session_entry({1, 1, Operation{1, kv::Put{"k", "old"}}})}};
  auto cursor = encode_record(owner, {}, zero, old).next;
  auto conflict = old;
  conflict.log.front().term = Term{2};
  conflict.log.back().request.command = kv::Put{"k", "bad"};
  EXPECT_THROW(encode_record(owner, cursor, old, conflict), std::invalid_argument);
  // Construct otherwise well-framed bytes for the invalid replacement.
  auto shorter = old;
  shorter.log.pop_back();
  auto forged = encode_record(owner, cursor, shorter, conflict);
  EXPECT_THROW(replay(owner, cursor, old, forged.bytes), std::invalid_argument);
}

TEST(Segment, ExactSegmentBoundaryChecksumAndSequenceExhaustion) {
  auto before = empty_image();
  before.term = Term{2};
  auto after = before;
  after.term = Term{3};
  const Cursor near{10000, 1, segment_limit - 144, 101};
  auto past = near;
  ++past.offset;
  EXPECT_EQ(encode_record(owner, past, before, after).next.segment, 2u);
  EXPECT_THROW(encode_manifest(owner, Cursor{2, 1, 144, 0}), std::invalid_argument);
  auto exact = encode_record(owner, near, before, after);
  EXPECT_EQ(exact.next.segment, 1u);
  EXPECT_EQ(exact.next.offset, segment_limit);
  auto next = after;
  next.vote = Node{2};
  auto rotated = encode_record(owner, exact.next, after, next);
  EXPECT_EQ(rotated.next.segment, 2u);
  EXPECT_EQ(rotated.next.offset, 144u);
  EXPECT_EQ(replay(owner, exact.next, after, rotated.bytes).cursor, rotated.next);
  auto wrong = exact.next;
  wrong.checksum ^= 1;
  EXPECT_THROW(replay(owner, wrong, after, rotated.bytes), std::invalid_argument);
  wrong.segment = 2;
  wrong.number = UINT64_MAX;
  EXPECT_NO_THROW(encode_manifest(owner, wrong));
  EXPECT_THROW(encode_record(owner, wrong, after, next), std::invalid_argument);
  wrong.segment = 0;
  EXPECT_THROW(encode_manifest(owner, wrong), std::invalid_argument);
}

TEST(Segment, CommitOnlyDeltaDoesNotRepeatRetainedCommands) {
  auto initial = empty_image();
  auto p = initial;
  p.term = Term{1};
  p.log = {{p.term, session_entry({1, 1, OpenSession{}})},
           {p.term, session_entry({1, 1, Operation{1, kv::Put{"k", std::string(4096, 'v')}}})}};
  auto full = encode_record(owner, {}, initial, p);
  auto committed = p;
  committed.commit = Index{2};
  auto delta = encode_record(owner, full.next, p, committed);
  EXPECT_EQ(delta.bytes.size(), 144u);
  EXPECT_EQ(replay(owner, full.next, p, delta.bytes).image, committed);
  auto five = owner;
  five.member.voters = {Node{1}, Node{2}, Node{3}, Node{4}, Node{5}};
  EXPECT_THROW(encode_manifest(five, Cursor{1, 1, 144, 0}), std::invalid_argument);
  auto big = encode_record(five, {}, initial, p);
  EXPECT_EQ(decode_manifest(five, encode_manifest(five, big.next)), big.next);
  EXPECT_EQ(replay(five, {}, initial, big.bytes).image, p);
}

TEST(Segment, RejectDamageTruncationAndForeignIdentity) {
  auto empty = empty_image();
  auto vote = empty;
  vote.term = Term{1};
  vote.vote = Node{1};
  auto frame = encode_record(owner, {}, empty, vote);
  auto manifest = encode_manifest(owner, frame.next);
  for (std::size_t i = 0; i < frame.bytes.size(); ++i) {
    auto bad = frame.bytes;
    bad[i] ^= 1;
    EXPECT_THROW(replay(owner, {}, empty, bad), std::invalid_argument);
    EXPECT_THROW(replay(owner, {}, empty, frame.bytes.substr(0, i)), std::invalid_argument);
  }
  for (std::size_t i = 0; i < manifest.size(); ++i) {
    auto bad = manifest;
    bad[i] ^= 1;
    EXPECT_THROW(decode_manifest(owner, bad), std::invalid_argument);
  }
  for (unsigned change = 0; change < 5; ++change) {
    auto id = owner;
    if (change == 0) ++id.cluster;
    if (change == 1) id.member.group = Group{2};
    if (change == 2) id.member.self = Node{1};
    if (change == 3) id.member.voters.back() = Node{4};
    if (change == 4) id.member.layout = Layout::split;
    EXPECT_THROW(replay(id, {}, empty, frame.bytes), std::invalid_argument);
    EXPECT_THROW(decode_manifest(id, manifest), std::invalid_argument);
  }
  EXPECT_THROW(replay(owner, {}, empty, frame.bytes + "x"), std::invalid_argument);
  EXPECT_THROW(decode_manifest(owner, manifest + "x"), std::invalid_argument);
}
}  // namespace
}  // namespace egalis::raft::segment
