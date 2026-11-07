# Native guest-turn reentrancy admission

The production C runtime previously blocked close during native adapter
commits but allowed nested close from guest init, initial node enumeration
and update callbacks between commits. Nested close could revoke a live
scene mid-transaction and poison the render or drain lifecycle.

A starting flag now spans guest init through first render, while close
rejects reentry whenever starting, draining or committing. Drain also
rejects reentry during initial start. A hostile guest callback test runs
against the real runtime source, proves the scene/revision remain live,
and a CI-mutated production close guard produces a named counterexample.

Evidence is production C runtime and adversarial host fake guest, not
official compiler-produced AttoLang code, mobile UI, or sandbox isolation.
Only independent review and executed exact-head CI can qualify merging.
Runtime PR 10 separately changes generation exhaustion, not this gate.

## Failure-atomic native app creation

The app factory previously used one short-circuit condition to initialize
the queue mutex, handle table and cryptographically random scene identity.
When entropy generation or table setup failed, it freed the app without
destroying successfully initialized native mutexes. It also left a
caller-supplied `axp_app **out` unchanged on some failure paths.

The factory now clears `*out` immediately after shape admission and
tracks successfully initialized resources. Failure cleanup destroys table
state first, then queue mutex, then frees the allocation. The new native
Linux fault-injection test links the real `attoxp_app.c` and table/wire
implementations with linker-wrapped `calloc`, `getentropy` and pthread
mutex operations. It checks an injected allocation failure, 32 entropy
failures, matching successful mutex initialize/destroy counts, and
successful scene initialization/closure after these failures. A real
source mutation deletes table cleanup; the test must emit a named
mutex-leak witness and fail.

This test is Linux C/host execution, **not** an official compiler-produced
AttoLang guest, nor a guarantee of native platform allocator behavior on
Android, iOS or Windows. It also does not substitute for production
shutdown/lifetime ownership discipline or independent review.

The output pointer is now cleared on **all** denied creations where a
valid output slot was supplied—including null guest/adapter, invalid ABI
shape, allocation failure and later randomness failure—not only on
failures after descriptor validation. Host fault-injection additionally
checks those invalid descriptor combinations and that they initialize no
mutexes.

The native fixture also injects the first and second pthread mutex
initialization failures, proving that a failed queue lock creates no
resources, and a failed table lock correctly releases the queue lock.
The workflow mutates **both** table and queue cleanup paths and requires
each mutation to leave an observable native mutex leak. These are
actual executable failures, not source-string-only checks.

The 32 injected entropy failures are distributed across all **four**
CSPRNG calls involved in app identity/scene-token creation (eight trials
per stage), rather than only failing the first call. The fixture also
checks ABI major mismatch and missing mandatory adapter callbacks while
verifying the caller's output pointer remains cleared.
