#include "egalis/raft/codec.hpp"
#include <gtest/gtest.h>

namespace egalis::raft {
namespace {
const codec::Identity id{Group{9}, Node{2}, {Node{1}, Node{2}, Node{3}}};

TEST(RaftCodec, ExactBinaryImageAndIdentity) {
  const std::string key("x\0", 2);
  Snapshot snap{Index{3}, Term{1}, {{key, ""}}, {
    {{4, 1}, {kv::Put{key, ""}, kv::PutResult{}}},
    {{4, 2}, {kv::CompareAndSwap{key, "bad", "x"}, kv::CasResult{false, ""}}},
    {{4, 3}, {kv::Get{"missing"}, kv::GetResult{}}}}};
  Persistent p{Term{2}, Node{3}, {{Term{2}, {5, 1, kv::Get{key}}}}, Index{3}, snap};
  auto bytes = codec::encode(id, p);
  EXPECT_EQ(codec::decode(id, bytes), p);
  for (auto other : {codec::Identity{Group{1}, id.self, id.voters},
                     codec::Identity{id.group, Node{1}, id.voters},
                     codec::Identity{id.group, id.self, {Node{1}, Node{2}, Node{5}}}}) {
    EXPECT_ANY_THROW(codec::decode(other, bytes));
  }
  EXPECT_ANY_THROW(codec::decode(id, bytes + "x"));
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    EXPECT_ANY_THROW(codec::decode(id, bytes.substr(0, i)));
    bytes[i] ^= 1;
    EXPECT_ANY_THROW(codec::decode(id, bytes));
    bytes[i] ^= 1;
  }
}
TEST(RaftCodec, BoundsTagsAndByteOrder) {
  codec::Writer writer;
  writer.number(0x0102030405060708ULL);
  EXPECT_EQ(writer.bytes(), std::string("\1\2\3\4\5\6\7\10"));
  writer.number(0);
  EXPECT_ANY_THROW(codec::Reader(writer.bytes()).string());
  EXPECT_ANY_THROW(codec::Reader(writer.bytes()).entries());
  EXPECT_ANY_THROW(codec::Reader(writer.bytes()).command());
  EXPECT_ANY_THROW(codec::Reader(writer.bytes()).result());
  EXPECT_ANY_THROW(codec::Reader(writer.bytes()).boolean());
  EXPECT_ANY_THROW(codec::Reader(writer.bytes()).finish());
  std::string large(codec::max_bytes + 1, 'x');
  EXPECT_ANY_THROW((void)codec::Reader{large});
  EXPECT_ANY_THROW(writer.string(large));
  codec::Writer fields;
  fields.command(kv::CompareAndSwap{"", {}, ""});
  fields.result(kv::CasResult{true, {}});
  fields.result(kv::GetResult{"value"});
  codec::Reader reader(fields.bytes());
  EXPECT_EQ(reader.command(), (kv::Command{kv::CompareAndSwap{"", {}, ""}}));
  EXPECT_EQ(reader.result(), (kv::Result{kv::CasResult{true, {}}}));
  EXPECT_EQ(reader.result(), (kv::Result{kv::GetResult{"value"}}));
  reader.finish();
}
}  // namespace
}  // namespace egalis::raft
