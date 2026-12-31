#pragma once
#include "egalis/raft/core.hpp"
#include <string_view>

namespace egalis::raft {
enum class Layout { single, split };
inline Group partition(std::string_view key) {
  return key.empty() || static_cast<unsigned char>(key.front()) < 0x6d ? Group{1} : Group{2};
}
inline Group route(const Request& req) {
  return std::visit([](const auto& op) { return partition(op.key); }, req.command);
}
}  // namespace egalis::raft

namespace egalis::raft::codec {
inline constexpr std::size_t max_bytes = 32 * 1024 * 1024;
inline constexpr std::size_t max_entries = 65536;

class Writer {
 public:
  void number(std::uint64_t);
  void string(std::string_view);
  void command(const kv::Command&);
  void result(const kv::Result&);
  void entries(const std::vector<Entry>&);
  void snapshot(const Snapshot&);
  const std::string& bytes() const { return data_; }
 private:
  void optional(const std::optional<std::string>&);
  std::string data_;
};

class Reader {
 public:
  explicit Reader(std::string_view bytes, std::size_t field_limit = max_bytes);
  std::uint64_t number();
  bool boolean();
  std::string string();
  kv::Command command();
  kv::Result result();
  std::vector<Entry> entries();
  Snapshot snapshot();
  void finish() const;
 private:
  std::optional<std::string> optional();
  std::string_view data_;
  std::size_t field_limit_;
};

struct Identity {
  Group group;
  Node self;
  std::vector<Node> voters;
  Layout layout = Layout::single;
  bool split() const;
  void validate(const kv::Command&) const;
  void validate(const Snapshot&) const;
  void validate(const std::vector<Entry>&) const;
};
std::string encode(const Identity&, const Persistent&);
Persistent decode(const Identity&, std::string_view);
}  // namespace egalis::raft::codec
