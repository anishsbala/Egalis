#pragma once
#include "egalis/raft/session_wire.hpp"

namespace egalis::raft::codec {
std::uint32_t crc(std::string_view);
void session_identity(const Identity&);
void write_log(Writer&, const Identity&, const std::vector<Entry>&, Term, Term);
std::vector<Entry> read_log(Reader&, const Identity&, Term, Term);
void check_image(const Identity&, const Persistent&);
}  // namespace egalis::raft::codec
