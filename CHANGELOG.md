# Changelog

The changes an embedder notices, newest first. Isoline has not made a release yet: everything below is on
`master`, under "Unreleased", until the first one. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## Unreleased

### Changed

- **A component store's lockdown destroys the host resources it holds, and a store's end destroys the guests' owns
  before the host's.** A host type's destructor (`HostResourceType`) now runs when the store locks down, as it
  did at the store's end, and `drop` of a host type's own that an unwinding thread runs destroys it too. At the
  end of a store that never locked down, the owns the guests hold are destroyed first, then the host's.
- **`api::GrowthRecord` is a class, no longer a struct of public fields (source-incompatible).** It is also
  `runtime::GrowthRecord`, and module `isoline` exports it. It is now one trivially copyable 32-bit word, so
  that every checked call copies it with one load and one store (issue #44, PR #148).
  - Reading: `record.memory`, `record.table` and `record.sharedMaximum` become `record.memory()`,
    `record.table()` and `record.sharedMaximum()`. They return the same `std::optional<Refusal>`,
    `std::optional<Refusal>` and `std::optional<MaximumClamp>` as before, so code that tests or compares the
    values needs only the parentheses: `error.refusedGrowth.memory() == Refusal::Limit`.
  - Building one: designated initializers now go through `GrowthRecord::Fields`, as in
    `GrowthRecord { { .memory = Refusal::Limit, .table = {}, .sharedMaximum = {} } }`. `GrowthRecord {}` is
    still the empty record.
  - Writing: `recordMemory()`, `recordTable()` and `recordSharedMaximum()` record a refusal or clamp unless
    one of its kind is recorded already. An embedder that assigned the fields directly calls these instead.
  - `MaximumClamp::None` now means "no clamp". `GrowthRecord { { .sharedMaximum = MaximumClamp::None } }` is
    the empty record: its `sharedMaximum()` is `std::nullopt`, and it compares equal to `GrowthRecord {}`.
    Before, such a record held an engaged `MaximumClamp::None` and compared unequal to an empty one. The store
    never records `None`, so this shows only in records an embedder builds itself.
