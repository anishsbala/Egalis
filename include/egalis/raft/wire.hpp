#pragma once
#include "egalis/raft/codec.hpp"

namespace egalis::raft::wire {
inline constexpr std::size_t capacity = 512;
inline constexpr std::size_t max_body = 512 * 1024;
struct Status { Group group; Node to; };
struct Response {
  Group group;
  Node from;
  Index applied;
  bool leader;
  std::optional<Request> completed;
  std::optional<kv::Result> result;
};
using Frame = std::variant<Envelope, Propose, Status, Response>;

void validate(const Persistent&);
std::size_t length(std::string_view header);
std::string encode(const Frame&);
std::string encode(const Frame&, const codec::Identity&);
// For responses the identity names the expected server.
Frame decode(std::string_view, const codec::Identity&);
}  // namespace egalis::raft::wire
