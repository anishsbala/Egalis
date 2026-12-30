#pragma once
#include "egalis/raft/core.hpp"
#include <chrono>

namespace er07 {
using Clock = std::chrono::steady_clock;
void observe(const egalis::raft::Core&, const egalis::raft::Event&,
             const egalis::raft::Effects&, Clock::time_point);
}
