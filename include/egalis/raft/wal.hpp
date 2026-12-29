#pragma once

#include "egalis/raft/codec.hpp"
#include <filesystem>
#include <memory>

namespace egalis::raft {
enum class Open { create, recover };
enum class Cut { before, partial, written, flushed, renamed, durable };

// Linux. One synchronous owner per private directory. On any exception
// discard the owner and application. Always issue Start on construction.
class Wal {
 public:
  using Hook = std::function<void(Cut)>;
  Wal(const std::filesystem::path&, codec::Identity, Open, Core::Jitter, Hook = {});
  ~Wal();
  Core& core();

 private:
  struct Owner;
  std::unique_ptr<Owner> owner_;
};
}  // namespace egalis::raft
