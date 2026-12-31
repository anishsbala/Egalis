#pragma once
#include "egalis/raft/session.hpp"
#include "egalis/raft/wire.hpp"

namespace egalis::raft::codec {
std::string encode_sessions(const Identity&, const Persistent&);
Persistent decode_sessions(const Identity&, std::string_view);
}  // namespace egalis::raft::codec

namespace egalis::raft::session_wire {
struct Response {
  Group group;
  Node from;
  Index applied;
  Request request;
  SessionOutcome outcome;
  bool operator==(const Response&) const = default;
};
using Frame = std::variant<Envelope, Propose, Response>;
std::string encode_session(const Frame&, const codec::Identity&);
Frame decode_session(std::string_view, const codec::Identity&);
}  // namespace egalis::raft::session_wire
