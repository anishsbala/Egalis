#pragma once
#include "egalis/raft/core.hpp"
#include <string_view>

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
  explicit Reader(std::string_view bytes);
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
};

struct Identity { Group group; Node self; std::vector<Node> voters; };
std::string encode(const Identity&, const Persistent&);
Persistent decode(const Identity&, std::string_view);
}  // namespace egalis::raft::codec
