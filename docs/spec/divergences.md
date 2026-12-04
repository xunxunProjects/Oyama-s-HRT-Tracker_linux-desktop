# PK model divergences

## Status

After the PK modularization work (plan
`docs/superpowers/plans/2026-11-07-pk-modularization.md`), the C99 core has **no
intentional numerical deviations** from the upstream TypeScript model for the
models it implements. Bicalutamide is explicitly unsupported (item 6). The
`tools/compare` harness is the authoritative check and currently reports:

- 594,936 field comparisons across 62 scenarios
- 0 fields above `1e-6`
- worst relative error `~1.6e-15`
- 50,000,000-point curve cross-validation: max absolute error
  `1.09e-10 pg/mL`, zero points above `1.5 pg/mL`, zero above `5 pg/mL`
  (`tools/pk-crossval/`)

## Empirical / uncertain parameters

The following are not divergences from upstream, but are places where the shared
model relies on empirical choices or on sparse literature. They are recorded here
so future work can revisit them without changing the parity contract silently.

1. **E2 gel absorption rate.** `k1_fast = 0.0193 h^-1` (about 36 h) is between
   conflicting label values (EstroGel ~36 h vs. Divigel ~10 h). Product-specific
   absorption is not modelled.
2. **Oral testosterone undecanoate.** Uses the upstream one-compartment
   approximation: `F = 0.05 * to-T`, `frac_fast = 1`, `k1_fast = 0.4 h^-1`.
   Other oral testosterone esters stay at zero, matching upstream.
3. **E2 injection depot parameters.** `ff_EB/EV/EC/EN/EU`, `k1_fast`, `k1_slow`,
   and `k2` are empirical and have no per-ester PK validation in the literature
   search performed for this review.
4. **Sublingual estradiol.** The theta/tier model (quick/casual/standard/strict)
   is empirical.
5. **Testosterone pellet.** The default release rate is `0.65%` of the implanted
   dose per day (`dose_mg * 0.0065 / 24 * to-T mg/h`) and the default wear time
   is `1 / 0.0065` days, matching the current upstream model. An explicit
   `releaseRateUGPerDay` or `patchWearH` still wins.
6. **Bicalutamide.** The optional bicalutamide submodel exists upstream but is
   **not implemented** in the C result struct. The C core treats BICA as an
   unmodelled drug and does not produce a BICA curve; `tools/compare` skips the
   `bica_enabled` scenario through an explicit allowlist and fails if that
   upstream BICA curve disappears. Implementing it would change the public C
   request/result ABI and is deferred.
7. **Nasal / SC / pellet reachability.** The C core implements and compares the
   nasal, subcutaneous, and pellet testosterone routes, but the Qt app and
   vault codec do not expose them yet. They are C-core-only until the page
   batch adds the routes and their extras to the UI/storage whitelist.

## Policy

Any future change to one of the above must update both implementations and keep
`tools/compare` at 0 fields above `1e-6`, or be recorded here as an intentional
deviation before merging.
