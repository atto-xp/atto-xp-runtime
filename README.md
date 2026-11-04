# AttoXP Runtime

Actor-to-UI coordination and native resource lifetime.

**Status:** the app runtime that drives a compiled `.atto` guest through a native adapter. `make test`, `make asan` and `make tsan` run it against hostile guests. See `include/attoxp_app.h`.


## Scope

Handle tables with app/scene/owner/generation fences; bounded asynchronous event queues; cancellation, scene teardown and quarantine.

## First AttoLang source

`src/handle_fence.atto` — Pure reference predicates for handle ownership, stale generations, outstanding pins and scene commits.

## First acceptance milestone

Implement a native handle table with ASan/UBSan/TSan, adversarial ABA and callback-after-dispose tests. Actors must never send native pointers or callable payloads.

## Project conventions

- Language: **AttoLang**, source extension `.atto`. Legacy `.ores` and older repository naming remain compatibility concerns outside this seed.
- Status per target, and what is not done: [STATUS.md](https://github.com/atto-xp/atto-xp-docs/blob/main/docs/STATUS.md). `.atto` files under `src/` are still pure policy references unless stated otherwise.
- Every native mutation must execute on the platform UI thread, after fresh lifecycle/ownership and relevant permission checks. Messages carry serializable values only, never native views or functions.
- Evidence classes are separate: source/host reference, ABI link, compiler-produced guest, simulator/emulator, and physical device. Zero-step CI is `NOT_EXECUTED`.

## Tracking and dependencies

See [M0 security and evidence gates](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/issues/329) and its [draft conformance contract](https://github.com/ores-truffle-oreslang/oreslang-platform-conformance/pull/330). Native and compiler work depends on existing AttoLang LLVM, Java/GraalVM, Wasm, .NET and Forge repositories; this repository does not fork a compiler. Cross-organization copying of private code is not authorized merely by linking these resources.
