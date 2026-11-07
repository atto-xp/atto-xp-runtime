# Version 2 native dispatch tickets: close/destroy safety

This change adds an opt-in adapter v2, preserving v1's original struct
layout and callback behavior. The v1 callback passes a raw native app pointer
to the adapter and **still requires external cancellation and joining of all
pending scheduler callbacks and press producers before destroy**.

For v2, set base.struct_size to sizeof(axp_adapter_v2), and provide
post_drain_ticket(ctx, owned_ticket). The v1 post_drain pointer is not used.
Each successfully admitted press creates exactly one heap-owned ticket and
increments a strong dispatch claim while holding the queue mutex, *before*
the scheduler callback is invoked. The queue has bounded capacity, and at
most 128 unconsumed scheduler claims may be outstanding.

The adapter owns each ticket until exactly one terminal action:
- axp_dispatch_settle(ticket) on the UI thread: if the scene is live,
  run the normal guest/adapter drain and drop the claim. If closed, destroyed
  or quarantined, do not run a guest update; drop the claim and return the
  corresponding closed/quarantined result.
- axp_dispatch_cancel(ticket) on any thread: simply drop the claim without
  running the guest or adapter.

Wrong-thread settle returns WRONG_THREAD **without consuming** the ticket.
On close the runtime revokes all press tokens and clears pending events.
Calling axp_app_destroy after close marks the owner reference released. If
v2 tickets are still queued, reclamation is delayed until the last ticket
settles or is cancelled; it never blocks a UI thread awaiting its own
scheduler. Once destroy is invoked, no other operation using the raw app
pointer is legal. The adapter's context must remain valid until its tickets
have all settled or been cancelled.

**Essential limitation:** An adapter must own each ticket exclusively and
settle/cancel it exactly once. A second operation on a consumed ticket is
undefined. Native press producer threads must be stopped and joined before
destroy, so they do not concurrently dereference an already released app.
This is a lifetime safety contract, not general automatic memory safety of
arbitrary untrusted native code, a sandbox, or a global raw-pointer registry.
For v1 adapters we preserve the existing caller-quiescence contract; no
unsafe unannounced ABI migration.

## Executable proof

The new production-C test uses the actual `native/attoxp_app.c`, the real
handle table and real wire validation, with a synthetic scalar C guest and
recording adapter. Test cases cover:
- v1 layout and callback backward compatibility
- rejection of a v2 adapter without its owned-ticket callback
- wrong-thread settlement preserving the ticket for later correct use
- close + owner destroy + delayed UI settlement (no freed app access)
- 40 concurrent successful presses, then close/destroy and four independent
  background threads cancelling all tickets, with ASan/UBSan
- exact revision, view, cancellation and ownership counts

Two CI mutations of **production C code**, not test-only reference models:
one disables dispatch strong-claim accounting, the other incorrectly allows
a closed scene to settle a previously queued UI callback. Each must fail a
real native assertion. The workflow binds the immutable PR source head and
tree, the vendored ABI hashes, runner attempt, executed steps and toolchain.

This still does NOT run a genuine compiled .atto guest, Android/UIKit/desktop
UI toolkit, or physical device; those are separate acceptance gates. The v2
API also needs toolkit-level scheduler/cancellation tests before release.
