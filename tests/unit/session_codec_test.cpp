#include "egalis/raft/wal.hpp"
#include "egalis/raft/session_wire.hpp"
#include <gtest/gtest.h>

namespace egalis::raft {
namespace {
constexpr Group group{2};
constexpr Node a{1}, b{2}, c{3};
const codec::Identity id{group, a, {a, b, c}, Layout::split};
const Request write = session_entry({1, 1, Operation{1, kv::Put{"z", "old"}}});
const Request open = session_entry({1, 1, OpenSession{}});
Persistent image() {
  Persistent p;
  p.profile = Profile::sessions;
  p.term = Term{2};
  p.vote = b;
  p.log = {{Term{1}, open}, {Term{1}, write}, {Term{1}, session_entry({1, 1, Ack{1}})},
           {Term{2}, session_entry({1, 1, Expire{}})}, {Term{2}, session_entry({1, 2, OpenSession{}})},
           {Term{2}, session_entry({1, 2, Operation{1, kv::Put{"z", "new"}}})},
           {Term{2}, write}};
  p.commit = Index{7};
  return p;
}

TEST(SessionCodec, RebuildAndFenceDelayedRequestFromChecksummedLog) {
  auto p = image();
  auto bytes = codec::encode_sessions(id, p);
  EXPECT_EQ(bytes.at(7), 4);
  auto saved = codec::decode_sessions(id, bytes);
  EXPECT_EQ(saved, p);
  Core core(group, a, id.voters, [] { return 0; },
            [](Group, Node, const Persistent&) { return true; }, saved);
  SessionApplication app(group, a);
  auto effects = core.step(Start{group, a});
  ASSERT_EQ(effects.apply.size(), 7u);
  for (const auto& effect : effects.apply) {
    auto outcome = app.consume(effect);
    if (effect.index == Index{7}) EXPECT_EQ(outcome.status, SessionStatus::uncertain);
    else EXPECT_EQ(outcome.status, SessionStatus::ok);
  }
  EXPECT_EQ(app.read("z"), "new");
  EXPECT_THROW(codec::decode(id, bytes), std::invalid_argument);
  EXPECT_THROW(codec::decode_sessions(id, codec::encode(id, {})), std::invalid_argument);
  EXPECT_THROW(codec::decode_sessions({group, b, id.voters, Layout::split}, bytes),
               std::invalid_argument);
  bytes.at(bytes.size() / 2) ^= 1;
  EXPECT_THROW(codec::decode_sessions(id, bytes), std::invalid_argument);
}

TEST(SessionCodec, RejectForeignRoutesOversizeAndInvalidMetadata) {
  auto p = image();
  p.log.back().request.command = kv::Get{"a"};
  EXPECT_THROW(codec::encode_sessions(id, p), std::invalid_argument);
  p.log.back().request.command = kv::Get{std::string(4097, 'z')};
  EXPECT_THROW(codec::encode_sessions(id, p), std::invalid_argument);
  p = image();
  p.commit = Index{8};
  EXPECT_THROW(codec::encode_sessions(id, p), std::invalid_argument);
  p = image();
  p.log.front().request.command = kv::Get{"z"};
  EXPECT_THROW(codec::encode_sessions(id, p), std::invalid_argument);
  auto single = id;
  single.layout = Layout::single;
  auto bytes = codec::encode_sessions(single, image());
  EXPECT_EQ(bytes.at(7), 3);
  EXPECT_THROW(codec::decode_sessions(id, bytes), std::invalid_argument);
}

TEST(SessionWire, BoundPayloadBeforeAllocationAndFitFullPrefix) {
  using namespace session_wire;
  std::string field(session_field_limit, 'z');
  auto request = session_entry({1, 1, Operation{1, kv::CompareAndSwap{field, field, field}}});
  std::vector<Entry> entries(wire::capacity, Entry{Term{1}, request});
  Envelope rpc{group, b, a, Term{1},
               Append{1, Index{0}, Term{0}, std::move(entries), Index{512}}, Profile::sessions};
  auto frame = encode_session(rpc, id);
  EXPECT_LE(frame.size(), 8 * 1024 * 1024u + 8);
  auto decoded = decode_session(frame, id);
  EXPECT_EQ(std::get<Append>(std::get<Envelope>(decoded).body).entries,
            std::get<Append>(rpc.body).entries);
  std::get<Append>(rpc.body).entries.push_back({Term{1}, request});
  EXPECT_THROW(encode_session(rpc, id), std::invalid_argument);
  auto proposal = encode_session(Propose{group, a, request}, id);
  auto key = proposal.find(field);
  ASSERT_NE(key, std::string::npos);
  // Borrow one byte from the following field. The full frame still fits.
  proposal.at(key - 1) = 1;
  EXPECT_THROW(decode_session(proposal, id), std::invalid_argument);
  codec::Writer w;
  w.string(std::string(session_field_limit + 1, 'a'));
  codec::Reader reader(w.bytes(), session_field_limit);
  EXPECT_THROW(reader.string(), std::invalid_argument);
}

TEST(SessionWire, DistinguishControlsResultsAndUncertainWrites) {
  using namespace session_wire;
  auto frame = encode_session(Propose{group, a, open}, id);
  EXPECT_EQ(std::get<Propose>(decode_session(frame, id)).request, open);
  auto invalid = frame;
  invalid.at(invalid.size() - 9) = 99;  // Unknown kind, valid frame length.
  EXPECT_THROW(decode_session(invalid, id), std::invalid_argument);
  invalid = frame;
  invalid.back() = 1;  // OpenSession has no sequence.
  EXPECT_THROW(decode_session(invalid, id), std::invalid_argument);
  EXPECT_THROW(wire::decode(frame, id), std::invalid_argument);
  EXPECT_THROW(decode_session(wire::encode(wire::Status{group, a}, id), id), std::invalid_argument);
  Response reply{group, a, Index{7}, write, {SessionStatus::uncertain}};
  frame = encode_session(reply, id);
  EXPECT_EQ(std::get<Response>(decode_session(frame, id)), reply);
  invalid = frame;
  invalid.at(invalid.size() - 9) = 99;  // Unknown outcome.
  EXPECT_THROW(decode_session(invalid, id), std::invalid_argument);
  auto early = reply;
  early.outcome.status = SessionStatus::window;
  EXPECT_THROW(encode_session(early, id), std::invalid_argument);
  invalid = frame;
  invalid.at(invalid.size() - 9) = static_cast<char>(SessionStatus::window);
  EXPECT_THROW(decode_session(invalid, id), std::invalid_argument);
  early.request.sequence = 17;
  EXPECT_EQ(std::get<Response>(decode_session(encode_session(early, id), id)), early);
  frame.back() = 2;
  EXPECT_THROW(decode_session(frame, id), std::invalid_argument);
  reply.outcome.result = kv::PutResult{};
  EXPECT_THROW(encode_session(reply, id), std::invalid_argument);
  reply.outcome.status = SessionStatus::ok;
  EXPECT_EQ(std::get<Response>(decode_session(encode_session(reply, id), id)), reply);
  reply.request = session_entry({1, 2, Operation{3, kv::CompareAndSwap{"z", "a", "x"}}});
  reply.outcome.result = kv::CasResult{false, "before"};
  EXPECT_EQ(std::get<Response>(decode_session(encode_session(reply, id), id)), reply);
  reply.outcome.result = kv::CasResult{true, "before"};
  EXPECT_THROW(encode_session(reply, id), std::invalid_argument);
}

TEST(SessionWire, RoundTripConsensusAndRejectMisroutedOrTruncatedFrames) {
  using namespace session_wire;
  for (Message body : std::vector<Message>{Vote{Term{1}, Index{1}}, VoteReply{true},
           Append{1, Index{0}, Term{0}, image().log, Index{7}}, AppendReply{1, true}}) {
    Envelope rpc{group, b, a, Term{2}, body, Profile::sessions};
    auto bytes = encode_session(rpc, id);
    auto copy = std::get<Envelope>(decode_session(bytes, id));
    EXPECT_EQ(copy.from, b);
    EXPECT_EQ(copy.to, a);
    EXPECT_EQ(copy.term, Term{2});
    EXPECT_EQ(copy.body.index(), body.index());
    if (auto append = std::get_if<Append>(&copy.body)) {
      EXPECT_EQ(append->probe, 1u);
      EXPECT_EQ(append->commit, Index{7});
      EXPECT_EQ(append->entries, image().log);
    }
    EXPECT_EQ(copy.profile, Profile::sessions);
    EXPECT_EQ(encode_session(copy, id), bytes);
    EXPECT_THROW(decode_session(bytes.substr(1), id), std::invalid_argument);
    EXPECT_THROW(decode_session(bytes, {group, c, id.voters, Layout::split}), std::invalid_argument);
    rpc.profile = Profile::reference;
    EXPECT_THROW(encode_session(rpc, id), std::invalid_argument);
  }
}
}  // namespace
}  // namespace egalis::raft
