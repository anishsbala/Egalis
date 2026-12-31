#pragma once
#include "egalis/raft/session_wire.hpp"

namespace egalis::raft::segment {
inline constexpr std::uint64_t segment_limit = 8 * 1024 * 1024;
struct Binding {
  std::uint64_t cluster;
  codec::Identity member;
};
struct Cursor {
  std::uint64_t number = 0, segment = 0, offset = 0, checksum = 0;
  bool operator==(const Cursor&) const = default;
};
struct Record {
  std::string bytes;
  Cursor next;
};
struct Recovery {
  Persistent image;
  Cursor cursor;
};

std::string encode_manifest(const Binding&, Cursor);
Cursor decode_manifest(const Binding&, std::string_view);
std::size_t record_size(std::string_view header);
Record encode_record(const Binding&, Cursor, const Persistent& previous, const Persistent& next);
Recovery replay(const Binding&, Cursor, const Persistent& previous, std::string_view);
}  // namespace egalis::raft::segment
