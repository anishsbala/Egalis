--------------------------- MODULE Publication ---------------------------
EXTENDS Naturals
CONSTANT Limit
VARIABLES phase, data, names, cursor, visible, released, recovered, staged
vars == <<phase, data, names, cursor, visible, released, recovered, staged>>

\* One generation number per transition. Every other record starts a
\* new segment. data and names are durable high-water marks. visible
\* is the candidate manifest, cursor the last directory-synced boundary.
Init ==
    /\ phase = "ready"
    /\ data = 0 /\ names = 0 /\ cursor = 0 /\ visible = 0
    /\ released = 0 /\ recovered = FALSE /\ staged = FALSE

Write ==
    /\ phase = "ready" /\ cursor < Limit
    /\ phase' = "dirty"
    /\ UNCHANGED <<data, names, cursor, visible, released, recovered, staged>>

Flush ==
    /\ phase = "dirty"
    /\ data' = cursor + 1 /\ phase' = "flushed"
    /\ UNCHANGED <<names, cursor, visible, released, recovered, staged>>

SyncSegment ==
    /\ phase = "flushed"
    /\ names' = IF cursor % 2 = 0 THEN cursor + 2 ELSE names
    /\ phase' = "named"
    /\ UNCHANGED <<data, cursor, visible, released, recovered, staged>>

Stage ==
    /\ phase = "named"
    /\ phase' = "staging" /\ staged' = FALSE
    /\ UNCHANGED <<data, names, cursor, visible, released, recovered>>

SyncStage ==
    /\ phase = "staging"
    /\ phase' = "synced" /\ staged' = TRUE
    /\ UNCHANGED <<data, names, cursor, visible, released, recovered>>

Publish ==
    /\ phase = "synced"
    /\ visible' = cursor + 1 /\ phase' = "renamed"
    /\ UNCHANGED <<data, names, cursor, released, recovered, staged>>

SyncManifest ==
    /\ phase = "renamed"
    /\ cursor' = visible /\ phase' = "durable"
    /\ UNCHANGED <<data, names, visible, released, recovered, staged>>

Release ==
    /\ phase = "durable"
    /\ released' = visible /\ phase' = "ready"
    /\ UNCHANGED <<data, names, cursor, visible, recovered, staged>>

Crash ==
    \E keep \in {cursor, visible} :
        /\ phase' = "ready" /\ visible' = keep /\ cursor' = keep
        /\ data' = IF data > keep THEN keep ELSE data
        /\ recovered' = TRUE
        /\ names' = 2 * ((keep + 1) \div 2)
        /\ staged' = FALSE
        /\ UNCHANGED released

Next == Write \/ Flush \/ SyncSegment \/ Stage \/ SyncStage \/ Publish \/ SyncManifest \/ Release \/ Crash
SyncedManifest == phase = "renamed" => staged
Backed == visible <= data /\ visible <= names
DurableRelease == released <= cursor
NoRotatedRecovery == ~(phase = "ready" /\ recovered /\ cursor = Limit /\ released < cursor)
=========================================================================
