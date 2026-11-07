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
