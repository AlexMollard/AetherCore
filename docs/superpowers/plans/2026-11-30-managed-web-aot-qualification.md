# Managed Web AOT qualification

Goal: preserve the complete Oathmere game, weighted-contact accuracy and current
WebGPU renderer while reducing measured managed simulation cost. Ordinary
1280 x 720 hardware pacing thresholds remain unchanged.

Evidence: engine `79282287` timing recorded 10.77 ms simulation per fixed tick;
isolated SDK measurements locate most grounding cost in solver math. Stock
Mono/LLVM19 AOT passes interop checks. Engine Emscripten6/LLVM24 reproduces a
bitcode DataLayout mismatch. An isolated split pipeline passes the same checks:
stock tools compile managed bitcode, then engine tools compile/link native code.
No IR rewriting, validation bypass, renderer downgrade or package installation.

- [x] Preserve failed attempts, exact compiler/environment audits and successful
  interop artifact/source hashes under `logs/oathmere/2026-11-30/foot-ik/aot-isolation/`.
- [x] Add an internal candidate mode, retaining interpreter default. Resolve
  host-appropriate installed matching workload tools and fail clearly when
  missing. Restore the complete engine environment before native compile/link.
  Test selection, environment restoration and truthful execution-mode reporting.
- [ ] Publish the actual game candidate with source/artifact binding. Run real
  hardware startup/join and independent weighted-sole/affine/motion fixtures.
  Preserve all existing vertices, solver passes, assets, render settings and
  authoritative gameplay. Monitor disk headroom; preserve prior evidence.
- [ ] Run ordinary diagnostics-disabled pacing at the original village/forest
  intervals, plus body/boots replacement, equipment preview, hill walk/run/turn,
  reconnect and exact QA economy restoration. Compare with retained interpreter
  results; profiling runs do not substitute for the pacing gate.
- [ ] Enable AOT by default only after those checks pass. Update supported-mode
  documentation and distribution metadata from actual results, commit/push the
  engine milestone, then update/push the game pin with matching publications.
- [ ] Complete matching native cadence and three graceful lifecycle cycles;
  update the qualification report without claiming broad product completion.

The damaged main-host save remains stopped and untouched. Use only owned QA
worlds. Existing installed toolchains and qualification archives remain intact.
