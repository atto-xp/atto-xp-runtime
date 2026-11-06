------------------------- MODULE HandleLifecycle -------------------------
EXTENDS Naturals, TLC

\* A finite abstract HOST handle, not an implementation proof.
\* Capacity is deliberately 2; lifecycle transitions are monotonic.
VARIABLES lifecycle, pins, lastGrant, completed, issued

vars == <<lifecycle, pins, lastGrant, completed, issued>>

Init ==
  /\ lifecycle = "live"
  /\ pins = 0
  /\ lastGrant = FALSE
  /\ completed = 0
  /\ issued = 0

Check ==
  /\ lastGrant' = (lifecycle = "live")
  /\ UNCHANGED <<lifecycle, pins, completed, issued>>

Pin ==
  /\ lifecycle = "live"
  /\ issued < 2
  /\ pins' = pins + 1
  /\ issued' = issued + 1
  /\ lastGrant' = TRUE
  /\ UNCHANGED <<lifecycle, completed>>

Unpin ==
  /\ pins > 0
  /\ pins' = pins - 1
  /\ completed' = completed + 1
  /\ lastGrant' = FALSE
  /\ UNCHANGED <<lifecycle, issued>>

Revoke ==
  /\ lifecycle = "live"
  /\ lifecycle' = "revoked"
  /\ lastGrant' = FALSE
  /\ UNCHANGED <<pins, completed, issued>>

Close ==
  /\ lifecycle # "closed"
  /\ lifecycle' = "closed"
  /\ lastGrant' = FALSE
  /\ UNCHANGED <<pins, completed, issued>>

Next == Check \/ Pin \/ Unpin \/ Revoke \/ Close
Spec == Init /\ [][Next]_vars

TypeOK ==
  /\ lifecycle \in {"live", "revoked", "closed"}
  /\ pins \in 0..2
  /\ completed \in 0..2
  /\ issued \in 0..2
  /\ lastGrant \in BOOLEAN

NoPostRevocationGrant == (lifecycle # "live") => ~lastGrant
NoOverRelease == completed + pins = issued
=============================================================================
