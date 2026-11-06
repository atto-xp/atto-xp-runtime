; AttoXP handle authority: bounded, abstract one-handle transition relation.
; Native implementation refinement is tested separately by formal_handle_traces.c.
; Not a proof of C memory safety, thread scheduling, UI rendering, or Atto guest.
(set-logic QF_BV)
(declare-fun ownerMatches () Bool)
(declare-fun sceneClosed () Bool)
(declare-fun tokenLive () Bool)
(declare-fun tokenGenerationMatches () Bool)
(declare-fun kindMatches () Bool)
(declare-fun revoked () Bool)
(declare-fun pinCount () (_ BitVec 4))
(declare-fun presentedPinTicketLive () Bool)
(define-fun grantAllowed () Bool
 (and ownerMatches (not sceneClosed) tokenLive
      tokenGenerationMatches kindMatches (not revoked)))
(define-fun pinAllowed () Bool
 (and grantAllowed (bvult pinCount #x3)))
(define-fun nextPins () (_ BitVec 4)
 (ite pinAllowed (bvadd pinCount #x1) pinCount))
(define-fun unpinAllowed () Bool
 (and presentedPinTicketLive (bvugt pinCount #x0)))
(define-fun settledPins () (_ BitVec 4)
 (ite unpinAllowed (bvsub pinCount #x1) pinCount))
; Restrict the bounded model to legitimate pre-state counter range.
(assert (bvule pinCount #x3))

; No foreign owner can authorize a pin.
(push 1)
(assert (not ownerMatches))
(assert pinAllowed)
(check-sat)
(pop 1)
; A scene closure and revoked handle both fence new pins.
(push 1)
(assert (or sceneClosed revoked))
(assert pinAllowed)
(check-sat)
(pop 1)
; No old generation or mismatched kind acquires a pin.
(push 1)
(assert (or (not tokenGenerationMatches) (not kindMatches)))
(assert pinAllowed)
(check-sat)
(pop 1)
; Quota and exact pin increment cannot overflow.
(push 1)
(assert (bvugt nextPins #x3))
(check-sat)
(pop 1)
; Unpin with a previously settled/unknown ticket cannot decrement.
(push 1)
(assert (not presentedPinTicketLive))
(assert (distinct settledPins pinCount))
(check-sat)
(pop 1)
; A live pin ticket can settle even if the handle was revoked meanwhile.
(push 1)
(assert presentedPinTicketLive)
(assert (bvugt pinCount #x0))
(assert revoked)
(assert unpinAllowed)
(check-sat)
(pop 1)
; Positive nonvacuous authorized, bounded pin.
(push 1)
(assert ownerMatches)
(assert (not sceneClosed))
(assert tokenLive)
(assert tokenGenerationMatches)
(assert kindMatches)
(assert (not revoked))
(assert (= pinCount #x1))
(assert pinAllowed)
(check-sat)
(pop 1)
; Mutation witness: omitting the owner check admits a foreign actor.
(define-fun brokenOwnerGate () Bool
 (and (not sceneClosed) tokenLive tokenGenerationMatches kindMatches
      (not revoked) (bvult pinCount #x3)))
(push 1)
(assert (not ownerMatches))
(assert (not sceneClosed))
(assert tokenLive)
(assert tokenGenerationMatches)
(assert kindMatches)
(assert (not revoked))
(assert (= pinCount #x0))
(assert brokenOwnerGate)
(check-sat)
(pop 1)
