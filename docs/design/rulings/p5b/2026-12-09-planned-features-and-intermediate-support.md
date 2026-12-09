# The Compiler's planned-feature bound and `CompilerSupport::Intermediate`

*Ruled 2026-12-09 on #77 (Task 5), confirmed in #118's review; applied by #118.*

**Ruling:** a `Compiler` may be configured with any feature of `plannedFeatures()`, the `CompilerFeatureTable`
rows planned for P5 or P5b, rather than only `compiledFeatures()`; and a feature whose instructions are
translated before any target lowers them is `CompilerSupport::Intermediate`, between `Deferred` and `Staged`:
`translate()` admits it, `checkModule()` refuses its modules `UnsupportedFeature`, `compiledFeatures()` and
`moduleFeatures()` leave it out, and its terminators' selection rows are `Unlowered` — **why:** Task 5 lands tail
calls' translation, verifier rule, conventions and context slot before Tasks 6 and 7 lower them, so they are
tested where they are built while no module that uses them compiles; a `Compiler` configured with every planned
feature then compiles P5's corpus to P5's bytes (`Compiler.p5CorpusIsByteIdenticalAtAll`), which proves the new
parts change nothing until a module uses them. The bound stays safe because a module is refused by use
(`checkModule()`), not by its configuration, and an engine narrows its features to `compiledFeatures()` before
it makes a `Compiler` — **cost if wrong:** a use that slips past `checkModule()` reaches selection instead of
being refused up front. The `Unlowered` rows refuse it there `UnsupportedFeature`, never compiled
(`Compiler.selectionRefusesTailCallsOnEveryTarget`), so it shows as a refusal from selection rather than as
wrong code; and a table walker that treats `Intermediate` as `Staged` expects code no target produces, which
shows as its walk failing (`StagedFeatures.noCompiledEngineAdmitsThem` and
`StagedFeatures.noIdentityOrCacheKeyNamesThem` walk every row that is not `Compiled`).

- One helper classifies a refusal: `refusesModules()` (support before `Staged`), used by `moduleFeatures()`,
  `checkModule()` and the differential runner's `refusalOf()`.
- `TailCall` is the only `Intermediate` row. It turns `Staged` once Tasks 6 and 7 lower it, and the gate task,
  Task 9, flips it to `Compiled` (D2 as amended). At that point the `CompileWeightOpcodes` check, which walks
  `moduleFeatures()`, asks for the weight rows of `return_call`, `return_call_indirect` and `return_call_ref`.
- A feature another plan owns stays out of the bound: threads are P21b's, so no `Compiler` is configured with
  them (`Contract.Compiler.requiresPlannedFeatures`).
- Amends D6's last sentence, which bounded the `Compiler` by `compiledFeatures()`.
