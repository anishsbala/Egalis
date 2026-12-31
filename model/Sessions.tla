--------------------------- MODULE Sessions ---------------------------
EXTENDS Naturals, FiniteSets
CONSTANTS Generations, Last, Window
VARIABLES epoch, active, floor, cache, executed, replayed, recovered
vars == <<epoch, active, floor, cache, executed, replayed, recovered>>

\* One reusable slot in one group. executed and replayed are ghost history.
Gen == 1..Generations
Seq == 1..Last
Init ==
    /\ epoch = 0 /\ active = FALSE /\ floor = 0 /\ cache = {}
    /\ executed = {} /\ replayed = FALSE /\ recovered = FALSE

Open(g) ==
    /\ ~active /\ g = epoch + 1
    /\ epoch' = g /\ active' = TRUE /\ floor' = 0 /\ cache' = {}
    /\ UNCHANGED <<executed, replayed, recovered>>

Apply(g, q) ==
    /\ active /\ epoch = g
    /\ q > floor /\ q <= floor + Window
    /\ q \notin cache
    /\ cache' = cache \cup {q}
    /\ replayed' = (replayed \/ <<g,q>> \in executed)
    /\ executed' = executed \cup {<<g,q>>}
    /\ UNCHANGED <<epoch, active, floor, recovered>>

Ack(g, q) ==
    /\ active /\ g = epoch /\ q > floor
    /\ (floor+1)..q \subseteq cache
    /\ floor' = q /\ cache' = cache \ (1..q)
    /\ UNCHANGED <<epoch, active, executed, replayed, recovered>>

Expire(g) ==
    /\ active /\ g = epoch
    /\ active' = FALSE /\ cache' = {} /\ floor' = 0
    /\ UNCHANGED <<epoch, executed, replayed, recovered>>

Recover ==
    /\ recovered' = (recovered \/ (active /\ epoch = Generations /\ cache # {} /\ floor < Last))
    /\ floor' = floor
    /\ UNCHANGED <<epoch, active, cache, executed, replayed>>

Next ==
    \/ Recover
    \/ \E g \in Gen :
        \/ Open(g)
        \/ Expire(g)
        \/ \E q \in Seq : Apply(g,q) \/ Ack(g,q)

NoReplay == ~replayed
Bounded == /\ Cardinality(cache) <= Window
           /\ cache \subseteq ((floor+1)..(floor+Window))
           /\ (~active => cache = {})
NoHoles == \A q \in 1..floor : <<epoch,q>> \in executed
Current == \A q \in cache : <<epoch,q>> \in executed
NoRollover == ~(epoch = Generations /\ active /\ floor = Last /\ recovered)
=======================================================================
