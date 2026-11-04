# M1 host handle-table audit

This adds a real C11/POSIX mutex-protected **host reference** handle table, not
the platform UI adapter. It holds 64 entries, pins in-flight references,
prohibits scene-ID reactivation, detects duplicate currently allocated nonces,
increments slot generations on reuse, refuses generation overflow, and seals
new admissions if scene tombstones exhaust. Scene close invalidates lookups
before references can be released, while trusted in-flight unpins still work.

**Trust boundary:** `axp_table_open` can only be called by a trusted native
runtime using a CSPRNG-generated 128-bit nonce and independently authenticated
principal. A caller-controlled nonce, app/scene/actor tuple or claim is NOT a
capability. This host reference does not authenticate guests or OS permissions,
does not operate native views and is not connected to the ABI repo yet.
The mutex may not be held over actor suspension or used to block carriers.

Run `make test` (host-only). Run `make asan` when supported. Add native UI
dispatcher, scoped permission checks, producer/consumer FIFO and cancellation
fences before any real platform promotion. Exact-head, stepful CI and
independent review are mandatory.

## M1 claim-token hardening follow-up

Each host pin now receives a single-use serial ticket bound to the full handle
identity+generation. Duplicate, forged or stale serial acknowledgments are
rejected even while another native operation remains pinned. All pins and
live records must be retired before registry destruction. These claim tickets
must NEVER be exposed to guest source or actor messages.

### Source-local hardening follow-up

Issued 128-bit nonces are now retained in a 256-entry bounded retirement
ledger, so even deliberately reused nonce inputs cannot resurrect a stale
identity after its original slot is freed. Ledger exhaustion denies new opens
rather than forgetting old identities. The production integration must feed
fresh CSPRNG output into the trusted host entrypoint. Tests cover retired
nonce collisions, all 16 concurrent pin tickets, over-capacity denial and
double settlement; these are native C executed reference cases.
