# ER-09B segmented WAL crash matrix

Run the Linux CMake build, then
`ctest --test-dir build -R '^(SegmentCrash|SegmentedWal|Segment)\.' --output-on-failure --no-tests=error`.
The process fixture forks a single-threaded child per cut. Exit 71 is the
only accepted hook outcome. A missed hook, exception or signal fails the
test. Each owner is discarded before reopening. The local Linux run used
GCC 14 in an offline container with a temporary Docker volume.

| Scenario | Injected exit | Required recovery |
| --- | --- | --- |
| Empty and populated directory | Half record, complete record, data sync, directory sync, half manifest, complete manifest, staged manifest sync | Old cursor and exact old log. Retry then reaches the new cursor. |
| Same two starting states | Rename, final directory sync | New cursor. Apply through commit only. Keep the uncommitted operation unchanged. |
| Interrupted repair | After selecting the manifest, truncating the tail or syncing repairs | Old state survives a second exit. No staging manifest after recovery. |
| Rotation | Partial new file, synced name or synced staged manifest | Segment one, original term, no uncommitted application. |
| Rotation after rename | Manifest visible | Segment two and replacement term, no uncommitted application. |
| Bootstrap | Before rename | Refuse recovery and refuse reinitialization. |
| Bootstrap | Rename or final sync | Recover the empty sessions image. |

A negative control expecting a new cursor at staged manifest sync failed
with zero instead of one. The syscall tests separately inject EINTR,
short writes, ENOSPC in both halves of each write, data and directory
sync failures, published corruption and private-path violations.

These are process exits with a live kernel. They do not simulate power
loss or storage that misreports sync completion. The old-or-new choice at
rename under power loss is a bounded model assumption in
[ADR 0006](adr/0006-segment-publication.md). No log reclamation is enabled.
