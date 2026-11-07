# Press token exhaustion hardening

**Threat:** the old `++next_press_generation` silently wrapped a `uint64_t`
to zero. Generation zero is invalid and, following further issuance, generations
would repeat. Token nonces are random but the authority contract must not rely
on collision probability to compensate for generation reuse.

**Fix:** refuse issuance at `UINT64_MAX` while holding the queue mutex. The
caller quarantines an attempted render that runs out of token generations.
Already-issued tokens remain valid until the scene is closed/quarantined.

**Evidence:** `tests/generation_exhaustion_test.c` imports the *actual* C
implementation to access the internal issuer and drives the
`UINT64_MAX - 1 -> UINT64_MAX -> QUOTA` boundary. The independent CI workflow
compiles and executes it under ASan/UBSan and then mutates the actual copied C
source guard, recompiles, and requires a specific failing counterexample
(`GENERATION_WRAP_VIOLATION`, exit 99).

This is host-native C source execution, **not** compiler-generated AttoLang or
a physical-device/simulator proof. A passing workflow requires exact head/tree
and nonzero executed steps for the specific run attempt. Existing runtime PRs
#7, #8 and #9 are untouched; vendored consumers need a reviewed sync later.
