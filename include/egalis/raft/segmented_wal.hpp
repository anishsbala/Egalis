#pragma once
#include "egalis/raft/segment.hpp"
#include "egalis/raft/wal.hpp"

namespace egalis::raft::segment {
enum class Boundary {
  record_started, record_written, record_synced, segment_named,
  manifest_started, manifest_written, manifest_synced, renamed, published,
  selected, truncated, repaired
};

class SegmentedWal {
 public:
  using Hook = std::function<void(Boundary)>;
  SegmentedWal(const std::filesystem::path&, Binding, Open, Core::Jitter, Hook = {});
  ~SegmentedWal();
  Core& core();
  Cursor cursor() const;

 private:
  struct Owner;
  std::unique_ptr<Owner> owner_;
};
}  // namespace egalis::raft::segment
