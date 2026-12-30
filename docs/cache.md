# The ahead-of-time cache

Isoline's compiled engine can keep the code it compiles. `isoline aot` writes it into an *object*, and `isoline
run` keeps it in a per-user cache, so that the next load of the same module takes the code from a file instead
of compiling it again. This page is the contract of that mechanism: what an object is made of, what an
attacker who can write one can and cannot do, how the key that vouches for it is kept, how a load decides to
trust it, and what the cache costs and saves. [cli.md](cli.md) is the tool's side; [embedding.md](embedding.md)
is the API's. (The compiler cache that speeds up *building* Isoline is a different thing, in
[compile-cache.md](compile-cache.md).)

Everything here is binding on an embedder that wants the same guarantees, and tables that code also reads are
generated from that code: the lint `cache-doc-current` (label `lint`) regenerates each table between
`<!-- <name>:begin -->` and `<!-- <name>:end -->` markers from the rows the code holds and fails on any difference, so a row added to the code is a lint
failure until this page says it.

## Contents

- [Threat model](#threat-model)
- [Key custody](#key-custody)
- [The object](#the-object)
- [The payload](#the-payload)
- [What a load re-checks](#what-a-load-re-checks)
- [The build identity](#the-build-identity)
- [The cache key](#the-cache-key)
- [The cache directory](#the-cache-directory)
- [Engine-free, and the hand-off contract](#engine-free-and-the-hand-off-contract)
- [Measured](#measured)

## Threat model

Compiled code is native code: whatever the cache returns is executed. The cache is therefore a trust boundary
and is built as one. The rules it keeps (specification section 14, rules 0 to 10) reduce to three claims:

1. **Nothing a writer of the cache can store runs unless the key holder sealed it.** Every object is
   authenticated by an HMAC-SHA256 under a per-user key; a file that does not verify is a miss, never code.
2. **Nothing a compiler reports is trusted for what the object claims to be.** The key holder computes the
   engine identity, the module hash and the cache key from its own inputs; the compiler returns code and
   nothing else.
3. **Nothing of variable length is decoded before the MAC verifies.** What a reader looks at before then is a
   handful of fixed-offset reads.

Two adversaries are in scope.

**Adversary (a): a writer of the cache directory or of an `.isoline` file who cannot read the key.** Examples:
a sandboxed application with access to the cache directory but not to the key directory (a Flatpak with
`xdg-cache` but not `xdg-config`), a guest handed a directory grant, a shared `--cache-dir`, a synced or
NFS-mounted home. *Defeated:* tampering, truncation, swapping one entry for another (the cache key lies inside
the authenticated header, so an entry renamed to another key's name does not verify under it), an object made
with another key (`ForeignKey`), and a planted FIFO, device, directory or symbolic link in place of an entry
(every file is decided on its open handle, below). **Out of scope:** an unsandboxed process of the same user.
It can read the key, and so can do anything the user can.

**Adversary (b): a compromised compiler.** The damage depends on who holds the key.

- *In a split embedder*, where the process that compiles never holds the key (Contour: a compile helper
  returns code to the main process, which seals from its own bytes and identity): a compromised helper can
  poison exactly one entry, the one for that module, that build and that identity. It persists for every
  later load of that module until it is evicted or the build changes, and it runs only in that module's
  sandboxed helper. This is the residual risk of rules 1, 2 and 7 of the specification.
- *In the command-line tool*, which is one process holding the key in memory before it compiles: a compromised
  compiler owns the user's whole cache and can mint any `.isoline` the user will later run. Rule 8 limits the
  tool's guarantee accordingly: it authenticates objects against *other writers*, not against the compiler
  that runs inside the process that signs them. The tool compiles one module per process, before any guest
  code runs, so a guest cannot reach the compiler.

Replaying an older valid entry for the same key is harmless: the same key means the same module, build,
configuration and key holder, and code generation is deterministic.

Not claimed: confidentiality (an object holds the module's bytes and its code), protection of a key that
another process of the same user can read, or protection against a compiler bug that makes wrong code from
right input (that is the conformance suite's business, which also runs through objects).

## Key custody

The tool's key is `cache.key`: 32 raw random bytes drawn from the operating system's random source. Two
subkeys are derived from it and the raw key is never used directly: the MAC key,
`HMAC(key, "isoline-object-mac-v1")`, and the key id, the first eight bytes of
`HMAC(key, "isoline-key-id-v1")`. The MAC is compared in constant time, and the key's bytes are wiped when the
key goes out of scope.

| OS | Key directory | Cache directory |
| --- | --- | --- |
| Linux, FreeBSD | `$XDG_CONFIG_HOME/isoline`, else `~/.config/isoline` | `$XDG_CACHE_HOME/isoline`, else `~/.cache/isoline` |
| macOS | as Linux | `~/Library/Caches/isoline` (`$XDG_CACHE_HOME/isoline` if set) |
| Windows | `%LOCALAPPDATA%\isoline\key` | `%LOCALAPPDATA%\isoline\cache` |

On Windows the two are siblings, never one inside the other, and never below the roaming `%APPDATA%`. An unset or empty
`$XDG_*` variable falls through to the default below home; one set to a relative path is refused rather than
skipped, as a key below the working directory is no key custody at all. Missing parents (a fresh account without
`~/.config`) are created owner-only.

- **Creation is race-free.** The key is written to a random-named owner-only temporary file, linked to
  `cache.key` (an atomic link that never replaces), and the temporary is removed; where another process won,
  its key is read. The link needs a file system with hard links: on one without (exFAT or FAT homes, some
  SMB, NFS or FUSE mounts) the key cannot be created, and every run warns and runs uncached until the
  configuration directory moves. Temporaries `cache.key.*.partial` older than an hour are swept on every load. Only a verb
  that has something to seal creates a key: `aot` of a module that fails to compile leaves none behind.
- **Every open is decided on the handle**, never on the name: opened without following links, `stat()` of the
  open handle, a regular file of exactly 32 bytes, and its access scope, for the key file *and* its
  directory. A refused key is never repaired, because repairing it would legitimise a key others may already
  have read. The refusals are rows: wrong size, not a regular file, **exposed** ("readable or writable by
  others"), **foreign owner** ("owned by another user", e.g. a root-owned key after `sudo isoline aot`) and
  **access unknown** (the file system cannot say; it fails closed).
- **Rotation is deleting the key file.** The next use creates a new key. The key id is part of every cache key,
  so a new key holder never looks up the old entries' names: they are neither refused as `ForeignKey` nor
  replaced, but orphaned, still counted toward the size limit, until LRU eviction reclaims them. Old `.isoline` files are refused with the message "made
  with another key" and exit status 126, and must be made again from the `.wasm`.
- An embedder keeps its own key and passes it to `cache::MacKey::fromBytes()`. The key should live where only
  the key holder can read it, and the key holder must not hand it to a process that runs a compiler (rule 2).

## The object

One format serves cache entries and standalone `.isoline` files: a fixed envelope, the module's own bytes,
and the payload the compiler produced. Numbers are little-endian; nothing requires alignment, because the
loader decodes field by field and copies code into its own pages (it never maps the file as code).

The envelope's fixed fields are `cache::EnvelopeFields`; the table below is generated from it.

<!-- envelope:begin -->
| Offset | Bytes | Field | Holds |
| --- | --- | --- | --- |
| 0 | 8 | magic | a value |
| 8 | 4 | format version | a value |
| 12 | 4 | reserved | zero |
| 16 | 8 | key id | a value |
| 24 | 32 | cache key | a value |
| 56 | 1 | source kind | a value |
| 57 | 3 | reserved | zero |
| 60 | 4 | ordinal | a value |
| 64 | 32 | source hash | a value |
| 96 | 32 | build identity | a value |
| 128 | 4 | identity length I | a value |
| 132 | 4 | context slot imports length S | a value |
| 136 | 8 | module length M | a value |
| 144 | 8 | payload length P | a value |
<!-- envelope:end -->

After the fixed fields come five variable-length parts, whose sizes the fixed fields give:

| Offset | Bytes | Part |
| --- | --- | --- |
| 152 | *I* | the encoded engine identity |
| 152 + *I* | *S* | a core module's context slot imports, 8 bytes each (*S* = 0 for a module loaded alone, and for a component's embedded core module) |
| 152 + *I* + *S* | *M* | the module's bytes (a core module; *M* = 0 for a component's embedded core module) |
| 152 + *I* + *S* + *M* | *P* | the payload, opaque to `isoline::cache` |
| 152 + *I* + *S* + *M* + *P* | 32 | HMAC-SHA256 over every byte before it |

The object's size is exactly 184 + *I* + *S* + *M* + *P*, and every reserved byte is zero; either failing refuses
the object.

**The context slot imports** (`runtime::ContextSlotImport`) are the function imports that the code takes for reads and
writes of a component thread's context slots, since the component the module is wired in always binds them so. Each is
its function index (4 bytes), then one byte each for the direction (0 a get, 1 a set), the width (0 i32, 1 i64) and the
slot (0 or 1), and a zero. They ascend strictly by function index; any other list refuses the object (`BadSource`, or
`LengthMismatch` where *S* is no multiple of 8).

**The module's bytes are inside the authenticated envelope**, written by the key holder from bytes it holds;
the compiler returns code only. Sealing and verifying both check, for a core module, that *M* > 0 and that
`SHA-256(module bytes)` equals the source hash; for an embedded core module, that *M* = 0, and the caller
supplies the bytes at load (checked against the hash the payload carries).

**Verification order** (`cache::verifyObject()`), which is the order the checks are made in, so that nothing
of variable length is decoded before the MAC:

1. the size, against the largest an object may have and the least it can;
2. the magic;
3. the format version;
4. the key id (a different one is `ForeignKey`);
5. the MAC over bytes [0, size - 32), in constant time (`MacMismatch`);
6. only then: the reserved bytes, the lengths (each within its cap, their sum equal to the size, no
   overflow), the source kind and its context slot imports, the identity (`decodeIdentity`, which refuses a non-canonical one) and the
   module hash.

**Versioning.** There is no migration and no forward compatibility: any change to the envelope, or to the
payload's sections, bumps the format version (now `10`: `4` for the exception records' loader checks, `5` for
P5b-a's `ContextReload` section, `6` for P5b-c's `ConstantPool` section, `7` for arm64's `TailCodeOffsets`
section, `8` for `TypedEntryOffsets`, `9` for `HostAdapterOffsets`, `10` for the envelope's context slot imports and the
`ContextSlots` section; P5b Decision D19), the build identity already separates builds, and an object
of an unknown version is a miss.

## The payload

The payload is a strict section table: a LEB128 section count, then for each section its id (one byte), a
LEB128 length and that many bytes. Ids ascend; every section of the table below is present exactly once (an
empty one is allowed); an unknown id, a missing section, a section whose decoder does not consume exactly its
length, or any byte after the last section refuses the payload. Integers inside are LEB128, every count is
checked against the bytes that remain *before* anything is reserved (so a lying count cannot make an
allocation), every enumerator is range-checked, and there is no recursion.

<!-- payload-sections:begin -->
| Id | Section |
| --- | --- |
| 1 | ModuleHash |
| 2 | Code |
| 3 | FunctionOffsets |
| 4 | AdapterOffsets |
| 5 | Trampoline |
| 6 | FrameCosts |
| 7 | HostScratchValues |
| 8 | FaultSites |
| 9 | Frames |
| 10 | UnwindRecords |
| 11 | UnwindTable |
| 12 | CallTargets |
| 13 | AdapterAreaBytes |
| 14 | DataRanges |
| 15 | BranchTargets |
| 16 | ExceptionSites |
| 17 | Handlers |
| 18 | Catches |
| 19 | LandingPads |
| 20 | StackMaps |
| 21 | StackMapSlots |
| 22 | WideValues |
| 23 | ContextReload |
| 24 | ConstantPool |
| 25 | TailCodeOffsets |
| 26 | TypedEntryOffsets |
| 27 | HostAdapterOffsets |
| 28 | ContextSlots |
<!-- payload-sections:end -->

Each section is one member (or a pair of members) of the compiler's `CompiledCode`, named as the section is;
`ModuleHash` is the SHA-256 of the core module the code was compiled from. The code is position-independent
(module-internal branches are relative, jump tables are PC-relative, runtime addresses come through pinned
context registers, and the Windows unwind table holds offsets from the code's start), so **an object has no
relocations**: one object loads at any address, and `PrecompiledPlacement.runsAtTwoAddresses`
runs a table of programs from objects loaded at two different addresses (the spec suite runs through objects
both ways the engine takes them, verified and over the trusted channel). Adding relocations would be a format-version bump.

The payload does not carry the module's validated form. The loader decodes and validates the module bytes
again at load (linear and bounded); serializing the validated form is a later version bump, if a measurement
asks for it (see [Measured](#measured)).

After decoding, the *structure* of the code is checked against itself, the module and the target before any
byte is sealed executable: function and frame ranges and their agreement, record ranges, fault-site registers
against the register file, `RUNTIME_FUNCTION` entries sorted and in range with their unwind data inside the
table, and, on a Windows target, the table ending exactly where the code does (no byte follows it). A payload that decodes but lies about itself is `StructureInvalid`.

The exception sections (`ExceptionSites` to `StackMapSlots`, and each frame's spill range: P5b D15, D16)
carry what the unwinder and the exception sweep read of the code when it is loaded from an object: every call
site an exception may unwind through, by its return address, with its `SiteKind`, its function, its open
labels, its innermost `try_table`, its landing pads and its stack map; every `try_table` (its label depth, its
parent and its run of clauses); every clause (its kind and tag); the landing pads; the stack maps (each
safepoint's run of root-cell slots and its opaque count); and the slots. Version 4 added a site's landing-pad
count. The structure checks hold them to what the unwinder and the sweep read (D19), so that a MAC-valid
object's records make them read and write nothing outside the code, its frames and the module. Records and
code share one MAC, so a forger of records could forge code too: the checks keep a load memory-safe on what
the records claim, as the rest of the structure checks do, and do not vouch for the instructions.

- where the code has sites, each function's prologue records describe a frame body the unwinder may resume
  a landing pad in (it sets the stack pointer from `frameBodyBytes()`): exactly one record sets the frame
  pointer, the stack pointer moves no further than the frame rule lets the function's frame cost span, and
  every save lies inside the frame (`FrameBodyInvalid`);
- a non-empty spill range lies on a function's own frame, inside its body below the frame pointer, and over
  none of its saves, the context slot among them on x86-64 (`SlotOutOfFrame`);
- every handler's parent is an index below its own, so that every chain is acyclic and walks iteratively
  (`ParentNotBeforeIndex`); its clauses lie inside the clause table, its label depth is past its parent's
  (at least 1 for a root), and a clause that catches by tag names a tag of the module (`IndexOutOfRange`);
  handlers appear only in code that keeps its context slot (`ValueMismatch`);
- the stack maps ascend strictly; every safepoint lies inside its function's own frame or a range the
  function opens past it (`SafepointOutsideFrame`); each map's slots are the run after the previous map's
  (`CountMismatch`); its slots and opaque items are no more than its function's frame cost
  (`IndexOutOfRange`); every slot is a whole word inside the spill range of the function's own frame, and
  its safepoint in that frame or in a range whose prologue records describe the same body, as the code
  arm64 emits past a tail call's branch does (`SlotOutsideSpillRange`);
- the sites ascend strictly and each lies inside its function's own frame (`SafepointOutsideFrame`); its
  function, innermost handler, stack map and landing pads are in range, its label depth is within what its
  function's body can open, and its innermost handler's within its own (`IndexOutOfRange`); its stack map is
  at its return address, and a site whose kind keeps no records (`Discarded`: `SiteKindTable`'s `records`
  column) has no label, handler, landing pad, slot or opaque item (`ValueMismatch`); its landing pads are the
  run after the previous site's, one per clause along its handler chain (`CountMismatch`), each inside the
  body of its function past the prologue (`LandingPadOutsideFunction`), and each starting with the
  instruction its target row begins every pad with: `endbr64` on x86-64, and on arm64, word-aligned, `bti j`
  where the row pads and `ldr x27, [x29, #16]` where it does not (`LandingPadEntryMismatch`).

`ConstantPool` (P5b D11) is where the module's vector constants lie in its code: the offset and the bytes of
the one pool its functions reach (`ldr q` after `adrp` of its page on arm64, RIP-relative on x86-64), or two
zeros for none. The structure checks hold it 16-byte aligned, a whole number of 16-byte constants, and inside
one of the code's data ranges, so that no byte of it is decoded as an instruction (`PoolOutsideDataRange`).
The CPU features the code was selected for are not a section: they are the identity's `target.features`,
which the cache key hashes and a load holds within the host's (`PrecompiledRefused{MissingCpuFeatures}`).

`ContextSlots` is the list of context slot imports the code was compiled for: the function index, the direction, the
width and the slot of each. The structure checks hold it to the module: it ascends strictly (`NotAscending`), and each
is a function import whose type is the access's (`ValueMismatch`). Direct calls of these imports are loads and stores in
the code, so instantiation refuses to bind one to anything else.

The checks take O(n log n) in the records: a binary search per site and map, no chain walked per site, no pad
or slot read twice.

**Unchecked by design.** What only the instructions could tell is left unchecked, since the loader does not
disassemble: a site row deleted for a genuine call (the unwinder's invariant then ends the process at the next
throw through it); every site row removed (the code then reads as compiled without exception handling, its
frames unwound without handlers and its roots not swept); and a kind flipped between `Call` and `Throw`, or to
`Discarded` on a site with nothing to drop, which changes what is counted, not what is read.

## What a load re-checks

`Engine::loadPrecompiled()` refuses, as values and never by crashing, unless all of these hold (rule 5). They
are checked in this order, cheapest first, and only after the last is the code sealed. A refusal is a
`LoadError`: a `PrecompiledRefused` (its `PrecompiledRefusal` is named below), or one of the errors a fresh
`load()` has too (`EngineUnavailable`, `ModuleTooLarge`, the validator's error, `CompileRefused`).

1. the engine is the compiled one (`PrecompiledRefused{NotCompiledEngine}`);
2. the object's build identity equals this build's (`PrecompiledRefused{WrongBuild}`). The **format version
   is not checked here**: `verifyObject()` and `acceptFromTrustedChannel()` check it before an object can
   reach the engine, and `PrecompiledRefusal::WrongFormat` is never the result of a load;
3. the object's engine identity equals the engine's `identity()` exactly (`PrecompiledRefused{IdentityMismatch}`):
   features, mode, Spectre clamping, compile limits, guard layout, architecture, operating-system ABI (and so
   the branch-target and pointer-authentication rows of an arm64 target) and the CPU features a lowering reads
   (`machine::readByLowering()`: a feature that changes no generated code, AVX-512 say, is left out of the identity,
   so hosts that differ only in it share an object, isoline#108; an object written before that change whose
   identity names such a feature reads as `BadIdentity` and is compiled again);
4. the host and CPU can run it (`EngineUnavailable`, as a fresh load: the engine's CPU features must be a
   subset of the running CPU's);
5. the module's bytes: a core-module object brings its own and the caller passes none
   (`PrecompiledRefused{UnexpectedModuleBytes}`); and they are within the engine's size limit
   (`ModuleTooLarge`);
6. the payload decodes (`PrecompiledRefused{PayloadMalformed}`);
7. the module's hash equals the one the payload carries (`PrecompiledRefused{ModuleBytesMismatch}`): for a
   core module the envelope's hash, which verification already checked against the bytes, for an embedded
   core module the hash of the caller's bytes. This comes after the decode, because the hash it compares
   against is in the payload. The payload's list of context slot imports must equal the one the caller asks for too
   (`PrecompiledRefused{ContextSlotsMismatch}`): code compiled for one wiring never runs under another, and the caller
   compiles the module again;
8. the module validates (the validator's error). A load given the proof that this process's engine validated
   the module moments earlier (`loadPrecompiled(object, proof, caller)`, below) uses the proof's module
   instead of decoding and validating the bytes again, and refuses a proof of another module, identity or
   load limits (`PrecompiledRefused{ValidationProofMismatch}`) here;
9. the structure of the code holds (`PrecompiledRefused{StructureInvalid}`). Among its rules (`object::structureRules()`),
   P5b-a's (Decision D19): the per-module `WideValues` and `ContextReload` equal what the module derives, and the
   frames a function opens past its own are bounded by its body, one for its entry poll's slow path and two per
   tail call it holds (arm64's restored and resumed ranges, x86-64's link-only one); and arm64's
   `TailCodeOffsets` name one Dispatched tail entry per function, past its entry and inside it, at a frame's
   start, which a dispatch row's `tailCode` is then bound to (none for a backend without tail entries); and
   `TypedEntryOffsets` name one typed entry per type that has one, past the adapters, at a frame's start, each a
   call target the host reaches through a pointer ([typed-host-calls.md](design/typed-host-calls.md));
10. the artifact caps on the functions' code still hold (`CompileRefused{ArtifactTooLarge}`; they rely on the
    offsets the structure check has placed);
11. guard-page code has a fault handler to go with it (`PrecompiledRefused{FaultHandlerMissing}`), the last
    check, made as the code is about to be sealed. It is a refusal of its own and not an
    `EngineUnavailable`.

Imports and exports therefore always come from bytes the key holder or the caller holds, never from the
compiler.

**An object this process just made.** The process that compiles a module, seals the payload and loads the
object back (`isoline run`'s cache miss, the spec suite's `--via-object` route) would decode and validate the
module twice: once to compile it, once in check 8. `Engine::precompileWithProof(bytes)` returns, beside the
payload, an `api::ValidationProof`: the validated module, the hash of its bytes, and the engine identity and
load limits it was validated under. Only an `Engine` makes one, so no caller forges it from bytes, and it
never leaves the process. `loadPrecompiled(VerifiedObject, ValidationProof, CallerModuleBytes)` runs every
check above in the same order, and at check 8 takes the proof's module if the proof's hash is the module's
(the one check 7 matched against the payload), its identity the engine's and its limits the engine's;
otherwise it refuses with `ValidationProofMismatch`. Only the process that just compiled and sealed the module
holds a proof, for that object's first load; an object read back from the cache later, or received over a
trusted channel, has none and validates in full: there is no proof overload for a `TrustedChannelObject`, whose
bytes crossed a process boundary (isoline#58).

**Before an engine exists.** An `.isoline` names its own identity, and a home directory shared between
machines makes another machine's object a real input. `api::checkIdentityRunnableHere(identity, hostFacts)`
refuses, as values, what constructing an engine for that identity would otherwise abort on: an identity of an
interpreter (`NotCompiledEngine`), another architecture or ABI (`WrongTarget`), features the compiled engine
does not compile (`UnsupportedFeatures`), a guard layout that is malformed or not a whole number of this
host's pages (`UnalignedGuard`), and CPU features the host lacks (`MissingCpuFeatures`, naming them). The
tool calls it before constructing the engine, so a foreign object ends the run with exit status 126 and a
reason, never a crash. `HostFacts` is read by the embedder from its own probes
(`execution::ICpuFeatureProbe`, `execution::IPageSizeProbe`).

## The build identity

An object is valid for the build of Isoline that compiled it and no other. The **build identity** is a
SHA-256, computed at build time over everything the engine is made of: each file of every `isoline_*` target
in `isoline_core`'s link closure (sources and every header of the targets' header sets, `.def` and `.inc`
files included), each by its path and content in sorted order; generated files by a `binary:`-prefixed path
relative to the build tree; core-cpp, as one input, through its manifest of per-file digests; the compiler's
id and version; the build configuration; and the value of every `ISOLINE_*` option. It does not depend on
where the tree lies, needs no network, and is reproducible. A tree with uncommitted edits has a new identity
on every edit, as rule 4 requires.

Two things are deliberately **not** in it: the compiler *flags* and link-time optimization (the compiler's
output is a function of its input and its tables, not of how the compiler itself was optimized), and the files
in the rows below. The exclusions are data, `ISOLINE_BUILD_IDENTITY_EXCLUSIONS` in
`cmake/BuildIdentityExclusions.cmake`; the hashing script and the completeness lint read the same rows, so
they cannot disagree, and a row that matches no file is itself a lint failure. A file that another target
owns (the text format, the tool, the C API, the test binaries) needs no row.

<!-- build-identity-exclusions:begin -->
| Name | Why it is left out | Pattern |
| --- | --- | --- |
| tests | a test exercises the engine, and is never linked into it | `_test[.](cpp\|cmake)$` |
| test-support | test helpers are linked into test binaries alone | `(^\|/)testing/` |
| build-description | the build's flags are excluded on purpose (I9), and what a CMakeLists.txt or a Sources.cmake lists is hashed through its targets | `(^\|/)(CMakeLists[.]txt\|Sources[.]cmake)$` |
| configure-template | a template is hashed through what it generates, which the identity lists with its target | `[.]in$` |
| module-interface | a module interface unit re-exports a header set whose files are hashed, and compiles none of the engine's code | `[.]cppm$` |
| reflection-checks | the reflection checks, built where reflection is native, read the libraries' headers and are linked into nothing | `^src/isoline/meta/reflection/` |
| configure-probe | a configure-time probe is compiled by try_compile alone, and decides which of the engine's files compile, each hashed where it does | `^src/isoline/interpreter/ThreadedProbe[.]cpp$` |
| enum-tables | the table of enum-first tables is read by the reflection checks alone | `^src/isoline/meta/EnumTables[.]def$` |
| beside-the-engine | a library that neither links the engine nor is linked by it, and the hash refuses this row should the engine ever link it | `^src/isoline/(dwarf\|json)/` |
<!-- build-identity-exclusions:end -->

The lint `build-identity-complete` checks that every file under `src/isoline/` is hashed, owned by a target
outside the engine, or covered by one of those rows, and that every header a hashed file includes is hashed
too. A header the engine includes that resolves in none of its include directories must be one of the
toolchain's own, which the compiler settings stand for; these are rows as well:

<!-- build-identity-headers:begin -->
| Name | Why it is left out | Pattern |
| --- | --- | --- |
| standard-library | the C++ standard library's headers, which the standard-library setting names | `^[a-z_]+$` |
| c-library | the C library's headers, part of the toolchain the compiler settings name | `^(assert\|errno\|fenv\|float\|limits\|math\|signal\|stddef\|stdint\|stdio\|stdlib\|string\|time)[.]h$` |
| intrinsics | the compiler's intrinsics headers, which the compiler settings name | `^([a-z0-9]*intrin\|arm_[a-z0-9_]+\|cpuid)[.]h$` |
| sanitizer | the compiler's sanitizer interface headers, part of the runtime the sanitizer setting names | `^sanitizer/[a-z_]+[.]h$` |
| posix | the POSIX system's headers, outside every tree the identity hashes | `^(unistd\|fcntl\|poll\|pthread\|dlfcn\|spawn\|ucontext\|sys/[a-z_/]+)[.]h$` |
| linux | the Linux kernel's and C library's own headers, outside every tree the identity hashes | `^(elf\|link\|asm/[a-z_/]+\|linux/[a-z_/]+)[.]h$` |
| apple | macOS's own headers (Mach, libkern, the C runtime's crt_externs), outside every tree the identity hashes | `^(crt_externs\|mach/[a-z_/]+\|libkern/[A-Za-z_]+)[.]h$` |
| freebsd | FreeBSD's own headers, outside every tree the identity hashes | `^(pthread_np\|machine/[a-z_/]+)[.]h$` |
| windows | the Windows SDK's headers, outside every tree the identity hashes | `^(windows\|winnt\|io\|process\|memoryapi\|processthreadsapi\|sysinfoapi)[.]h$` |
<!-- build-identity-headers:end -->

## The cache key

The key is `SHA-256("isoline-cache-key-v2" || key id || source || build identity || encoded engine identity)`.

`source` is `0x00 || module hash || number of context slot imports (u32, little-endian) || the imports` for a core module
(each import the 8 bytes an envelope holds), or `0x01 || component hash || ordinal (u32, little-endian)`
for the core module embedded in a component. The module hash is `cache::hashModule()` of the module's bytes,
computed by the embedder. The same module bytes compiled for other context slot imports are other code, so the list is
in the key: a module loaded alone and one whose component binds no context built-in have the empty list and share an
entry. An embedded core module needs none, as the component's hash and the build decide its list. The key id is in the key so that two key holders who share a directory never
collide on a name and never delete each other's entries as foreign. The key names the entry; it is an index,
not an integrity mechanism (the MAC is).

## The cache directory

The directory lies where the table under [Key custody](#key-custody) says, or where `--cache-dir` names. It
holds two directories, both created owner-only:

- `objects/<64 lowercase hex digits of the key>.isoline`, the entries;
- `tmp/<32 hex random digits>.partial`, entries being written.

**Atomicity.** A store writes the entry to a new temporary (created exclusively, owner-only), writes it, sets
its times from the injected clock, flushes it to the disk, and renames it onto the final name. A reader never
sees a part of an entry. Two processes that compile the same module both compile and both rename; the last
rename wins and both entries are identical, because code generation is deterministic. There are **no lock
files**: a lock needs stale-lock recovery and a per-OS meaning, and a hung process would block the others. On
file systems without POSIX rename semantics (FAT, exFAT, SMB on Windows), a rename over a file a reader holds
fails; that is a failed store, which the tool turns into one warning, not into a failed run.

A lookup that refuses an entry removes it by name. Another process may have renamed a good entry onto that
name between the read and the removal, and the removal then deletes it: the cost is one more compile on the
next run, never an accepted bad object. The cache directory must also not be, or contain, the key directory
(`XDG_CACHE_HOME` equal to `XDG_CONFIG_HOME`, or `--cache-dir` naming the key directory), or a grant of the
cache directory to a sandbox would include the key. The tool refuses such a directory, before the storage
creates anything in it. It decides on the open handles of both directories, so a link or a `..` changes
nothing, and where the file system cannot say how they relate it refuses too (it fails closed). `run` then
warns "running without the cache: ... the cache directory is the key directory" (or "contains the key
directory") and runs uncached. A cache directory *below* the key directory is allowed. An embedder that opens
its own `DirectoryCacheStorage` keeps the two apart itself: `cache::Cache` knows no path.

**Reads decide on the handle.** An entry is opened without following links, `stat()`ed on that handle, and
read only if it is a regular file no larger than the cap, so a planted FIFO, device or directory is a miss and
never a hang. Every operation goes through the one directory descriptor the cache holds open; no path is
resolved twice.

**Eviction.** After each store, one scan counts every entry's name and size and keeps the least recently used
in a bounded heap; entries are removed oldest first until the total is at most 90 % of the limit (256 MiB by
default, `--cache-max-bytes`), with at most eight scans per store; ties go by name. A hit sets the entry's
time from the injected clock. Temporaries older than an hour are removed. Removing an entry that is already
gone is success.

**Corruption** (torn, truncated, tampered with, another key's, another build's, the wrong key) is a miss with
a reason, and the entry is removed so that the next store replaces it; nothing crashes. An entry larger than
the entry cap (64 MiB by default) is not stored and the module still runs.

## Engine-free, and the hand-off contract

`isoline_identity` and `isoline_cache` link nothing but core-cpp and each other, and their include closure
reaches no header of the compiler, the execution, platform, reference, interpreter or runtime layers (a lint
checks the closure of the headers and of `isoline_identity`'s sources alike, and another a statically linked
probe's symbols). The host's architecture and ABI come from the generated, standard-library-only
`isoline/HostArchitecture.hpp`, which is in `isoline_identity`'s header set. A process that only *holds the key* can
therefore hash modules, derive keys, look entries up, verify and seal objects without containing a compiler
(rule 0): the embedder computes the engine identity itself, from its own settings and its own probes, with the
one function both sides call, `api::identityOf()`, and the two host facts `isoline_identity` holds for it,
`api::hostTarget()` and `api::hostLayoutRow()`. That a process holds no compiler is the point: it is what
makes adversary (b)'s damage in a split embedder one entry.

An embedder that **splits the key holder from the process that runs the guest** (Contour's main process and
its helpers) must hand verified bytes across as follows (rule 7):

1. **Read the entry into private memory** (a buffer no one else can write), and **verify that buffer**
   (`cache::verifyObject()`), never the file.
2. **Send that same buffer**: copy it into the message, or pass it as a sealed memfd
   (`F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW`). **Never send a path or a file descriptor of the cache
   entry**: adversary (a) can rewrite the file between the verification and the receiver's read.
3. **The receiver copies the bytes into its own vector before parsing**, so no byte is fetched twice from
   memory the sender can still write.
4. The receiver, which holds no key, wraps them with `cache::acceptFromTrustedChannel()`, which checks the
   structure only (the MAC was the sender's), and loads them with the `TrustedChannelObject` overload of
   `Engine::loadPrecompiled()`.

The types enforce the split: only `verifyObject()` and `sealObject()` make a `cache::VerifiedObject`, only
`acceptFromTrustedChannel()` makes a `cache::TrustedChannelObject`, both are move-only, and no API takes
unverified file bytes to code memory. The object parser and the sealing and verifying seams
(`cache/detail/ParseObject.hpp`, `cache/detail/EnvelopeSeams.hpp`) are not installed, and the lint
`parse-object-roots` checks, over `src/` and `tests/`, that `parseObject()`, `detail::sealObject()`,
`detail::verifyObject()` and `acceptFromTrustedChannel()` are called only by the functions that decide what
crosses the boundary (the in-tree callers of `acceptFromTrustedChannel()` are the spec runner and the object
fuzzer).

On a miss the embedder starts a fresh compile helper, which returns `Engine::precompile()`'s payload. The key
holder builds the `ObjectContents` from **its own** key, source, module bytes and identity, seals it and
stores it before any guest code runs.

## Measured

`isoline_cache_benchmark` (`benchmarks/CacheBenchmark.cpp`, built with the tests; the perf-labelled CTest entry of
a release build is a smoke run that proves it works and asserts no time) measures three things, each as the median
and the 90th percentile of 30 samples.

*Throughput* of `cache::hashModule()` and `cache::verifyObject()` at 64 KiB, 1 MiB and 16 MiB.

*The cache's own operations*, at the same three module sizes (each entry's payload is 4 KiB), on both storages:
`InMemoryCacheStorage`, the cache's cost without a file system, and the directory storage, opened as the tool opens
its own. Each row's cache holds 16 entries before every timed operation. Each operation is a row
(`CacheOperationTable`):

- **seal**: `Cache::seal()`, the object's encoding and its MAC;
- **store**: `Cache::store()` below the cap: the write, the sweep of temporaries and the scan;
- **hit**: `lookup()` of a stored entry: the read, the MAC, the parse, the source check and the touch;
- **miss**: `lookup()` of a key without an entry;
- **evicting store**: `store()` into a cache whose cap the new entry passes, with the eviction round it starts
  (the report says how many entries each such store evicted, on average).

Only the operation is timed: the inputs, the module's hash and the clean-up after it are not. Every sample leaves
both caches as it found them (the stored entry is removed, and the evicting cache is refilled to its 16 entries
without passing its cap), and the benchmark exits 1 where an operation does not do what its row says. Seal and hit
also report the object's MB/s, as each passes over the whole object. Every row is measured in two passes, A and B,
each after one untimed warm-up iteration; the row reports pass A, and the *A/A spread*, the distance of B's median
from A's relative to A's, says how much of a difference between two rows is noise (`n/a` where A's median is zero,
an operation shorter than the clock's tick). The cost of an eviction round alone is not reported: it would only be
derived, the difference between the evicting store's and the store's medians, each with its own A/A spread.

And, per module, the time from nothing to a module that has run:

- **fresh compile**: `Engine::load()`, then instantiation and the first call;
- **from the cache**: every step of one `isoline run app.wasm` start that hits, in the tool's order, all inside
  the timed region of each sample: open the key and the cache (`openToolCache()`), `hashModule()` of the input
  and the cache key derived from it (`ModuleRun.cpp`'s `loadThroughCache()` does both on every start),
  `lookup()` (read the entry, `verifyObject()`), `loadPrecompiled()`, instantiation and the first call.

Take the real numbers on a quiet machine, pinned:

<!-- command: examples/website/commands/cache.sh#benchmark -->
```sh
cmake --preset clang-release && cmake --build --preset clang-release --target isoline_cache_benchmark
python3 -I scripts/make-compile-time-module.py        # the pinned 16 MiB smith module, out/corpus/compile-time/
taskset -c <cores> out/clang-release/benchmarks/isoline_cache_benchmark --samples 30 \
    --module richards=benchmarks/guests/js-richards.wasm \
    --load-only smith16=out/corpus/compile-time/smith-16mib.wasm
```

The 16 MiB operation rows are the heavy ones: a pass on the in-memory storage holds about 544 MiB in memory (two
caches of 16 entries of 16 MiB, and the entry each timed store adds), and a pass on the directory storage writes
its two caches' 32 entries, about 512 MiB, to the temporary directory (`std::filesystem::temp_directory_path()`,
`TMPDIR` on POSIX) before its first sample, and keeps them there until it ends. `--smoke` leaves them out.

Taken 2026-12-05 at commit `6e3f28a46` (the commit of the benchmark as it is now: the cache start includes the
tool's per-start hash), clang 22 release build, AMD Ryzen 9 9950X3D (16 cores), Linux, pinned with
`taskset -c 0-5,7-21,23-31` (30 of the machine's 32 hardware threads), 30 samples each. The machine's one-minute
load average was 2.42 when the run began and 2.52 when it ended (an earlier run at 3.7, rising to about 7 during it, was
discarded for that reason).

| Throughput (MB/s, median / p90) | `hashModule` | `verifyObject` |
| --- | --- | --- |
| 64 KiB | 441.9 / 437.9 | 211.8 / 211.3 |
| 1 MiB | 438.8 / 437.9 | 217.2 / 215.9 |
| 16 MiB | 438.6 / 435.8 | 216.1 / 215.1 |

`verifyObject` runs at half the rate of the hash because it hashes the module's bytes twice: once inside the
MAC, once for the check of the module against the source hash. Both are software SHA-256: about 0.44 GB/s on a
CPU that has SHA extensions. A start from the cache by `isoline run` therefore hashes the module three times:
the tool's own `hashModule()` (which the cache key needs) and the two inside `verifyObject()`.

| Start (ms, median / p90) | Module | Object | Fresh compile | From the cache | Speed-up |
| --- | --- | --- | --- | --- | --- |
| `js-richards.wasm`, to its first call | 1.01 MiB | 4.98 MiB | 535.9 / 540.8 | 34.1 / 34.4 | 15.7x |
| pinned 16 MiB smith module, to the loaded module | 16.30 MiB | 29.74 MiB | 1271.9 / 1291.4 | 424.0 / 426.3 | 3.0x |

The stages of a start from the cache (medians): for `richards`, opening 0.17, hashing the input and deriving the
key 2.50, lookup 15.4, `loadPrecompiled()` 14.9, instantiation and first call 0.9; for the smith module, opening
0.18, hashing and the key 39.7, lookup 121.7, `loadPrecompiled()` 258.3. The lookup is the file read and
`verifyObject()`: alone, `verifyObject()` takes 14.3 ms for `richards` (42 % of the start) and 111.5 ms for the
smith module (26 %). `loadPrecompiled()` is dominated by decoding and validating the module bytes again (the
payload does not carry the validated form, see [The payload](#the-payload)).

Two notes on the modules: the smith module is the one `scripts/make-compile-time-module.py` generates (P5's pinned
generator: wasm-tools 1.263.0, seed 1, the digest checked); and the largest module the compiled engine takes in
the spec suites is a SIMD script it does not compile, so the "largest" row is the largest checked-in module the compiled engine runs, a 1 MiB QuickJS guest. The smith module
is loaded and not run: it exports thousands of functions and no `run`.
