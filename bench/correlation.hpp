#pragma once
#include "observe.hpp"
#include "egalis/raft/core.hpp"

namespace er10 {
inline std::optional<Correlation> identify(const egalis::raft::Envelope& packet) {
  using namespace egalis::raft;
  if (auto append = std::get_if<Append>(&packet.body)) {
    const auto prev = append->prev.value();
    return Correlation{packet.from.value(), packet.to.value(), packet.term.value(),
                       append->probe, prev+1, prev+append->entries.size()};
  }
  if (auto reply = std::get_if<AppendReply>(&packet.body); reply && reply->success)
    return Correlation{.leader=packet.to.value(), .peer=packet.from.value(),
                       .term=packet.term.value(), .probe=reply->probe, .ack=true};
  return {};
}

inline void decisions(const egalis::raft::Envelope& packet,
                      const egalis::raft::Effects& effects, Site site, Ns begin, Ns end) {
  const auto key = identify(packet);
  if (!key || !key->ack || site.role != static_cast<int>(egalis::raft::Role::leader)) return;
  for (const auto& applied : effects.apply) {
    auto tag = *key;
    tag.index = applied.index.value();
    tag.client = applied.entry.request.client;
    tag.sequence = applied.entry.request.sequence;
    emit({.begin=begin, .end=end, .kind=Kind::decision, .site=site, .key=tag});
  }
}
}  // namespace er10
