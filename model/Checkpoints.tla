--------------------------- MODULE Checkpoints ---------------------------
EXTENDS Naturals
CONSTANT Last
VARIABLES commit, stable, visible, phase, stage, files, trimmed, high, restarted
vars == <<commit, stable, visible, phase, stage, files, trimmed, high, restarted>>

\* Tags identify the exact logical prefix of each captured component.
Image(i) == [pos |-> i, kv |-> i, retries |-> i, members |-> i]
Init ==
    /\ commit = 0 /\ stable = Image(0) /\ visible = stable
    /\ phase = "idle" /\ stage = Image(0) /\ files = {0}
    /\ trimmed = 0 /\ high = 0 /\ restarted = FALSE

\* Committed appends may overtake a captured image before final validation.
Advance ==
    /\ phase \in {"idle","staging","ready"} /\ commit < Last
    /\ commit' = commit + 1 /\ high' = commit + 1
    /\ UNCHANGED <<stable, visible, phase, stage, files, trimmed, restarted>>

Begin(i) ==
    /\ phase = "idle" /\ i >= commit /\ i > stable.pos
    /\ stage' = Image(i) /\ phase' = "staging"
    /\ UNCHANGED <<commit, stable, visible, files, trimmed, high, restarted>>

Flush ==
    /\ phase = "staging"
    /\ files' = files \cup {stage.pos} /\ phase' = "ready"
    /\ UNCHANGED <<commit, stable, visible, stage, trimmed, high, restarted>>

Rename ==
    /\ phase = "ready" /\ stage.pos >= commit
    /\ visible' = stage /\ phase' = "renamed"
    /\ UNCHANGED <<commit, stable, stage, files, trimmed, high, restarted>>

Publish ==
    /\ phase = "renamed"
    /\ stable' = visible /\ commit' = visible.pos
    /\ high' = IF visible.pos > high THEN visible.pos ELSE high
    /\ phase' = "durable"
    /\ UNCHANGED <<visible, stage, files, trimmed, restarted>>

Collect ==
    /\ phase = "durable"
    /\ files' = {visible.pos} /\ trimmed' = visible.pos
    /\ phase' = "idle"
    /\ UNCHANGED <<commit, stable, visible, stage, high, restarted>>

Cancel ==
    /\ phase \in {"staging","ready"} /\ stage.pos < commit
    /\ stage' = Image(0) /\ phase' = "idle" /\ files' = {stable.pos}
    /\ UNCHANGED <<commit, stable, visible, trimmed, high, restarted>>

Crash ==
    \E chosen \in {stable, visible} :
        /\ stable' = chosen /\ visible' = chosen /\ phase' = "idle"
        /\ commit' = IF chosen.pos > commit THEN chosen.pos ELSE commit
        /\ high' = IF commit' > high THEN commit' ELSE high
        /\ restarted' = TRUE
        /\ stage' = Image(0) /\ files' = {chosen.pos}
        /\ UNCHANGED trimmed

Next == Advance \/ (\E i \in 1..Last : Begin(i)) \/ Flush \/ Rename \/ Publish \/ Collect \/ Cancel \/ Crash
Aligned == visible = Image(visible.pos)
Recoverable == /\ stable.pos \in files /\ visible.pos \in files
               /\ trimmed <= stable.pos
Monotone == commit >= high
NoRestart == ~(restarted /\ trimmed = Last /\ stage.pos = 0 /\ commit = Last)
=========================================================================
