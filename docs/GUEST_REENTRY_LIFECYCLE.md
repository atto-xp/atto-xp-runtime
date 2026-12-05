# Production runtime initializer, reducer and adapter callback reentry

The existing AttoXP native \`axp_app\` v1 driver executes user-authored
functions exposed via a scalar guest table. The guest currently used in this
test is deliberately a hostile **C guest test double**, NOT official
compiler-generated AttoLang execution.

## Security fix

Previously a callback from \`guest.init\` or \`guest.update\` could invoke
\`axp_app_close\` or \`axp_app_submit\` while the outer guest call was in
progress; \`axp_app_drain\` only rejected nested drains. A callback from
\`adapter.committed\` could also reenter native application APIs after the
\`committing\` flag had already been cleared. A native caller could submit a
valid wire batch before the initial guest view was committed.

Production changes in \`native/attoxp_app.c\` make these conditions
fail closed:
- \`starting\` fences the entire init + initial render.
- \`draining\` fences the entire guest reducer + queued render.
- \`committing\` remains active across the \`adapter.committed\` callback.
- Public \`submit\` and \`close\` reject operations while those lifecycles
  are in progress, while internal \`render\` uses a private commit method.
- Public \`submit\` denies pre-start batches; external batch ownership and
  capability validation remain unchanged.

The host C regression \`tests/reentrant_guest_lifecycle_test.c\` executes
the production native source with a hostile scalar guest and a recording
adapter under ASan/UBSan. It proves initializer/reducer/committed callback
reentrancy cannot close a scene, drain the queue, or mutate a provisional
view. It verifies pre-start wire injection is rejected. It also performs a
two-press counter transition to 2, cross-scene press-token denial, closing
with a pending event, queue revocation, and rejection of a late callback.

The dedicated workflow mutates **real C production source** three ways:
removes the close reentry guard, clears the commit guard before callback,
and bypasses the pre-start submit fence. All three must produce failing
executable regression tests. Exact PR head/tree, run attempt, executed
steps, vendored ABI hashes and sanitizer behavior are recorded.

## Evidence ceiling

This is a production C runtime test with C-host guest doubles. It is NOT
a genuine compiled \`.atto\` guest, an Android Views or UIKit actual device
execution, a certified race proof, nor cross-backend parity. Those are
separate obligations tracked in the [AttoXP assurance ledger](
https://github.com/atto-xp/.github/issues/2) and [official LLVM guest
admission PR #13](https://github.com/atto-xp/atto-xp-abi/pull/13).

Existing PRs that touch nearby app code or make targets require semantic
integration after independent approval; do not silently overwrite other
agents' changes or count \`steps=[]\` as execution evidence.
