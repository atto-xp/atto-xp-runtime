------------------------- MODULE SceneLifecycleMutant -------------------------
EXTENDS Naturals
CONSTANT MaxPins
ASSUME MaxPins \in Nat \ {0}
VARIABLES live, closed, pins, granted, actor, token
vars == <<live, closed, pins, granted, actor, token>>
Actors == {1, 2}
Tokens == {0, 1, 2}
Init ==
  /\ live = TRUE
  /\ closed = FALSE
  /\ pins = 0
  /\ granted = FALSE
  /\ actor = 1
  /\ token = 0

Attempt(a, g) ==
  /\ a \in Actors
  /\ g \in Tokens
  /\ actor' = a
  /\ token' = g
  /\ granted' = (live /\ ~closed /\ a = 1 /\ g = 1)
  /\ UNCHANGED <<live, closed, pins>>

Pin(a, g) ==
  /\ live /\ ~closed
  /\ a = 1 /\ g = 1
  /\ pins < MaxPins
  /\ pins' = pins + 1
  /\ granted' = FALSE
  /\ UNCHANGED <<live, closed, actor, token>>

Unpin ==
  /\ pins > 0
  /\ pins' = pins - 1
  /\ granted' = FALSE
  /\ UNCHANGED <<live, closed, actor, token>>

Revoke ==
  /\ live /\ ~closed
  /\ live' = FALSE
  /\ granted' = FALSE
  /\ UNCHANGED <<closed, pins, actor, token>>

Close ==
  /\ ~closed
  /\ closed' = TRUE
  /\ live' = TRUE
  /\ granted' = FALSE
  /\ UNCHANGED <<pins, actor, token>>

Next ==
  \/ \E a \in Actors, g \in Tokens: Attempt(a, g)
  \/ \E a \in Actors, g \in Tokens: Pin(a, g)
  \/ Unpin
  \/ Revoke
  \/ Close

TypeOK ==
  /\ live \in BOOLEAN
  /\ closed \in BOOLEAN
  /\ pins \in 0..MaxPins
  /\ granted \in BOOLEAN
  /\ actor \in Actors
  /\ token \in Tokens

NoClosedGrant == closed => ~granted
NoZombie == closed => ~live
NoUnauthorizedGrant ==
  granted => (live /\ ~closed /\ actor = 1 /\ token = 1)
Spec == Init /\ [][Next]_vars
=============================================================================
