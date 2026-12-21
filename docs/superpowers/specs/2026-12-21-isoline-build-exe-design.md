# Isoline `build-exe`: standalone native executables — Design

**Issue:** isoline#19. **Status:** design, for the owner's approval; the plan follows it. **Date:** 2026-12-21.

**Owner's decisions (binding):** approach **B**, a prebuilt launcher stub per target into which `build-exe`
injects the payload, with no external tool at build time; phase 1 targets **Linux and macOS, each on x86-64 and
arm64**; Windows is phase 2; approach A (`--link`) later; C and D are out. Answers of 2026-12-21: each
release archive carries its own host's stub and the other targets' stubs come in a separate per-release
stubs archive (D13); a separate release-pipeline ticket comes first and #19 depends on it (D13, Phasing);
every stub embeds the licence notices, shown by `--isoline:licenses` (D16). Requirement of 2026-12-21:
`build-exe` works for anyone who **builds Isoline from master**, not only from a release; a source build
makes the host's stub and `build-exe` finds it in the build tree (D13, "Source builds").

**Read with:** [cache.md](../../cache.md) (the object, its checks, the build identity),
[cli.md](../../cli.md), [wasi.md](../../wasi.md) and, for the network rows and `serve`, the same pages on
`feat/p14b-wasi-network`, [platform.md](../../platform.md) (code memory, BTI, the fault handler) and
[embedding.md](../../embedding.md) (`ICoreModuleLoader`).

Where this document decides something the owner did not, the decision is marked **(our call)**. Facts
that the code could not settle are marked **(unknown)**, each with what settles it.

## Intent

`isoline build-exe app.wasm -o app` writes **one native executable** that runs on a machine with no Isoline
installed. The guest stays exactly as sandboxed as under `isoline run`: the same compiled code, the same
bounds checks or guard pages, interrupts and limits, and the same WASI 0.3 grants. Nothing is compiled or
generated at run time.

**Why:** a WebAssembly application is distributed today as a `.wasm` file plus "install a runtime". Deno,
Bun and Node SEA have shown that one file is what users want. Isoline's AOT compiler (P5/P6), its W^X code
memory (P7), its object format (P8) and its WASI host (P14) already hold almost every part this needs.
Three gaps remain: the trust model, components, and compiling for another target.

## Goals

- G1. `build-exe` takes a core module or a `wasi:cli/command` component (binary or text) and writes an executable
  for `--target` ∈ {`linux-x86_64`, `linux-arm64`, `macos-x86_64`, `macos-arm64`}, from any of those four hosts.
- G2. The executable runs on a clean machine of its target: no Isoline, no compiler, no libraries beyond
  the OS's own (`libSystem` on macOS; nothing at all on Linux). This holds for **release stubs**. A Linux
  **development stub**, made by an ordinary source build, links the build host's glibc and C++ library
  dynamically, so its output runs on the same machine or distribution only (D13).
- G3. Its behaviour (output, exit status, refusals) equals `isoline run`'s with the same options.
- G4. The author's launch policy is baked in. The end user cannot widen it unless the author allowed that.
- G5. The output is reproducible: the same inputs, options and Isoline release give byte-identical output
  on every build host, signature included (an ad-hoc signature is a function of the bytes it covers).
- G6. On macOS arm64 the executable carries a valid ad-hoc signature that `codesign --verify --strict` accepts,
  and the user can re-sign it with a Developer ID.

## Non-goals

- Windows (PE, Authenticode): phase 2. FreeBSD: later, on demand.
- `--link` (approach A), C emission (D), a built-in linker (C).
- Developer ID signing, notarisation and Linux package signing: these stay the user's job. We document
  how to do them.
- Targets without an Isoline code generator. Interpreter-only executables.
- Bundling several components, or extra data files, into one executable.
- Universal (fat) Mach-O output. Each executable has one architecture; `lipo` stays the user's tool.
- Confidentiality of the guest's code. The module's bytes are in the executable, readable by anyone.

## Anti-goals

- **No implicit network access at build time.** `build-exe` downloads nothing unless asked to with
  `--fetch-stubs`, and then only the release's stubs archive, checked against a digest pinned in the tool
  (D13).
- **No external tools at build time:** no `codesign`, `ld`, `cc` or `objcopy`.
- **No per-user key in a shipped binary.** Its trust does not depend on the HMAC key of the machine that
  built it.
- **No code generation, and no compiler reachable, at run time** (phase 2 removes the compiler from the stub
  entirely; phase 1 ships it but never calls it, see D14).
- **No ambient authority in the stub.** It reads no environment variable, path or option of its own unless
  the policy says so.

## Constraints (facts from the code)

- **C1. Objects are relocation-free.** Code is position-independent and loads at any address
  (`PrecompiledPlacement.runsAtTwoAddresses`). Nothing needs to be patched at load.
- **C2. The loader re-decodes and re-validates the module bytes** (cache.md, check 8). The payload does not
  carry the validated form, so a stub that loads an object needs the binary decoder and the validator. A stub
  without them needs a format version that serializes the validated form. That is not planned (D14).
- **C3. The build identity is per platform build.** It hashes the files of `isoline_core`'s link closure on
  *this* platform, plus the compiler id and version, the configuration and every `ISOLINE_*` option
  (`cmake/IsolineBuildIdentity.cmake`). A macOS tool and a Linux stub therefore never share one. So do two
  builds of the same commit with different options. Check 2 of `loadPrecompiled()` requires equality.
- **C4. An engine compiles for its host only.** `EngineConfig::identityInputs()` takes `hostTarget()`. Both
  backends, x86-64 and arm64, are compiled into every build (`TargetTable.cpp`), so a foreign target is an
  API gate, not a missing backend.
- **C5. `aot` refuses components.** The envelope already has an embedded-module source (component hash
  and ordinal, *M* = 0). `Component::load()` loads core modules only through the `ICoreModuleLoader` seam.
- **C6. macOS maps code with MAP_JIT** (both architectures). Under the hardened runtime this needs exactly
  `com.apple.security.cs.allow-jit`. CI's `macos-hardened-jit` job proves that this one entitlement is enough.
- **C7. Linux and macOS register no unwind tables with the OS.** `RegisterUnwindTable` is Windows only. The
  engine unwinds from its own records. BTI on Linux arm64 is `PROT_BTI` through the existing rows. PAC
  signing is recorded as data only on POSIX (platform.md).
- **C8. There is no release pipeline.** No workflow builds or publishes release artefacts today. Nothing in
  CI builds against musl.
- **C9. Size today:** the macOS arm64 release `isoline` is 9.3 MB. `libisoline_core.a` is 27.6 MB,
  `libisoline_component.a` 9.1 MB and `libisoline_text.a` 1.4 MB (local `mac-master` Release build,
  2026-12-20).

## Approaches

The four approaches in #19 share the compile step and the runtime library. They differ in how the
executable comes into being.

| | How | Build-time tools | Cost |
| --- | --- | --- | --- |
| **A** `--link` | emit a relocatable object, generate `main`, link against a static runtime archive | a linker and a target sysroot | small; debuggable output |
| **B** stub + injection | copy a prebuilt stub per target, inject the payload | none | stubs per target in the release; format surgery; our own Mach-O signer |
| C built-in linker | Isoline writes the final ELF or Mach-O from the runtime archive | none | a static linker per format, the largest of the four |
| D C emission | a C backend, then any C compiler | a C compiler | a second code generator under the full contract |

**The owner chose B.** It is the only approach with no tool at build time and a cross-target story that is
just picking a stub, the model Deno, Bun and Node SEA proved. Its costs are bounded:

- The stubs are built by the release pipeline, which we need anyway (C8).
- The format surgery touches only our own stubs, whose layout we control at link time. We never edit
  arbitrary binaries.

A remains a later opt-in for users who want a debuggable, relinkable output. C and D are out.

## Prior art: how payloads are placed

| Tool | ELF | Mach-O | Signing |
| --- | --- | --- | --- |
| Node `postject` | a note (`PT_NOTE`) | a section in a new segment; found with `getsectdata` | none; Node's docs have the user run `codesign` |
| Deno `libsui` | ELF notes (`SHT_NOTE` + `PT_NOTE`), read with `dl_iterate_phdr` | arm64: a section in a new segment; x86-64: appended after `codesign --remove-signature` | ad-hoc re-sign "similar to `codesign -s -`". Whether it shells out to `codesign` is **(unknown)**; its x86-64 path does |
| Bun | **(unknown)** | the template carries a `__BUN,__bun` section; `--compile` grows it, shifts `__LINKEDIT` and its load commands, and writes the signature with its own `MachoSigner` (`src/exe_format/macho.rs`); compiled code can go in a `__BUN_CODE` executable segment | its own ad-hoc signer, no `codesign` |

Bun's design is the closest to ours. The stub reserves the segment at link time, the injector only ever grows
it, and a built-in signer re-signs the result.

## The design

### D1. The bundle: one payload per executable

The payload, called the **bundle**, is one byte range in the executable, in this order:

1. **Stub descriptor.** Fixed size, written by the stub's own build. It holds:
   - magic and descriptor version;
   - target (architecture and OS ABI);
   - the Isoline version string;
   - the **source identity** (D3);
   - the stub's build identity;
   - the bundle format version;
   - the stub's **kind**, `enum class StubKind : uint8_t { Development = 0, Release = 1 }` (D13): zero is
     the one that promises less, so a zeroed field never claims portability;
   - the bundle length and the bundle digest, both zero in an empty stub.
2. **Bundle header.** It holds:
   - the input's kind (core module or component);
   - the SHA-256 of the input bytes;
   - the object count;
   - the offset and length of each part.
3. **Launch policy** (D9).
4. **Input bytes:** the module or the component, exactly as given (text is compiled to binary first).
5. **Objects:** one per core module (D5), each in the existing cache envelope (cache.md, "The object"). The
   **key id is all zeros** and the **32-byte MAC slot is all zeros**.

**The bundle digest** is SHA-256 over parts 2 to 5, kept in the descriptor. The stub checks it before it
decodes anything of variable length, which keeps the cache's rule 3. A file that `build-exe` did not finish,
a truncated download or a flipped byte is refused, with exit 126 and "the executable is damaged".

**The envelope is reused (our call)** because `loadPrecompiled()` already checks everything a stub needs:
- the build identity;
- the engine identity;
- the source hash;
- the payload structure.

An object reaches the engine through the existing `cache::acceptFromTrustedChannel()`, which checks
structure only. The stub's bundle loader becomes one more permitted caller in the `parse-object-roots` lint.

**Bundle objects stay out of the cache.** With a zero key id, `verifyObject()` refuses them as `ForeignKey`,
so an object cut out of an executable can never enter a cache or be run by `isoline run`.

**Caps.** Each object keeps the 256 MiB object cap. The bundle as a whole is capped at 1 GiB **(our call)**,
and `build-exe` refuses past either cap with exit 126.

### D2. Trust model: the executable is the trust root

What runs is what the executable holds. Anyone who can rewrite the bundle can rewrite the stub's own code,
so a MAC in the bundle would protect nothing, and the per-user key stays out of it. Three things cover
integrity and authenticity:

- **Integrity** comes from the bundle digest (D1): truncation, corruption and a payload that `build-exe`
  never finished are refused. It is not authenticity.
- **Authenticity is the OS's code signature.**
  - On macOS the bundle lives inside a segment, so the code directory's page hashes cover it. The kernel
    checks each page as it is mapped, ad-hoc or Developer ID alike.
  - On Linux there is no OS signature. Authenticity is the user's distribution channel (package signature,
    checksum, fs-verity). That is the same as for any other Linux binary.
- **The stub never writes the bundle and never reads it through a path.**
  - Linux: the bundle is in a read-only `PT_LOAD` mapping, and the kernel refuses writes to a running
    executable (`ETXTBSY`).
  - macOS: the bundle is in a read-only segment that the code signature covers.

  Before parsing, the stub copies each object into its own memory. That mirrors the hand-off contract's
  step 3, although the mapped bytes cannot change.

**What the guest may not reach:** the per-user key of an Isoline the end user may have installed (D10).

### D3. Matching the stub and the payload

Two questions must both be answered "yes" for a payload to run on a stub. Is the code the payload's compiler
made valid for this runtime? And can this machine run it?

- **The source identity (new).** This is a SHA-256 over Isoline's source, independent of platform and
  configuration:
  - every file under `src/isoline/` by path and content, with the build identity's exclusion rows applied
    (tests, test support and the rest);
  - core-cpp's `MANIFEST`;
  - the object format version and the bundle format version.

  It deliberately leaves out the compiler, the configuration and the options. The claim is that code
  generation is a function of Isoline's source alone. cache.md already makes that claim for compiler flags;
  this extends it to the compiler that built Isoline **(our call)**. The claim is *tested*, not assumed:
  T2's cross-equals-native check compares payloads byte for byte across build hosts on every release. The
  same script computes the source identity for the tool and for each stub. The tool records it, and so does
  each stub, in its descriptor.

  The options are left out on one condition: no `ISOLINE_*` option may change generated code without
  appearing in the engine identity. The builder audits today's options against that rule, with
  `ISOLINE_SHADOW_STACK` and `ISOLINE_CONTROL_FLOW_MARKING` first. The stub presets also take the release
  tool's value for every option, so the audit is a second line of defence, not the only one.
- **At build time.** `build-exe` refuses a stub whose source identity differs from its own, with exit 125:
  "stub `<path>` is Isoline `<version>`, this is `<version>`: use the stubs of this release". It then writes
  the **stub's** build identity into each object's envelope, so `loadPrecompiled()`'s check 2 runs unchanged
  in the stub.
- **At run time.** The stub refuses, with exit 126, before it builds an engine, if:
  - the descriptor's source identity or bundle format version are not its own (a bundle grafted onto
    another stub);
  - `api::checkIdentityRunnableHere()` refuses the objects' engine identity: wrong architecture or ABI,
    `MissingCpuFeatures` (naming them), or `UnalignedGuard` for a guard layout this host's page size does
    not divide.

  It then constructs the engine from that identity, as `run` of an `.isoline` does today. P8 D1 holds: the objects' engine identity must equal
  the stub engine's `identity()`.
- **In a source build** (checked against `cmake/IsolineBuildIdentity.cmake` and
  `cmake/IsolineCpuFeatureCap.cmake`, 2026-12-21):
  - *One tree, one configuration: equal.* The tool and `isoline_stub` read the same files, and the source
    identity is computed once, at build time, into one generated file that both link. Their build
    identities are equal too, since both link the same `isoline_core`; that does not matter, because
    `build-exe` writes the stub's build identity from the descriptor either way.
  - *A dirty tree: equal only within one build.* The identity hashes content, so every edit changes it. If
    the tool were rebuilt without the stub, the next `build-exe` would refuse a stale stub with exit 125.
    To prevent that, `isoline` depends on `isoline_stub` (`add_dependencies`) **(our call)**, so building
    the tool rebuilds the stub.
  - *`ISOLINE_TESTING`, and any other `ISOLINE_*` option: no change, as intended.* The source identity
    hashes every file under `src/isoline/` minus the exclusion rows, whether this configuration compiles
    it or not. `CpuFeatureCapNone.cpp` and `CpuFeatureCapPosix.cpp` are hashed in both settings of
    `ISOLINE_TEST_CPU_FEATURE_CAP`, and the test files are excluded rows. Options change the build
    identity, not the source identity. That is the claim this section already makes for releases: code
    generation is a function of the source. A source build only exposes the claim more, because a tool
    from `clang-asan` and a stub from another tree of the same commit are accepted together. Within one
    tree the stub always takes the tree's own configuration, sanitizers included, so the claim is only
    tested when `--stub` or `--stubs` pairs two trees. The option audit above and T2 stay its guard.
  - *One option does change the stub's behaviour: the test CPU-feature cap.* `ISOLINE_TEST_CPU_FEATURE_CAP`
    is on wherever `ISOLINE_TESTING` is, which is the default for a top-level source build. It compiles a
    read of the environment variable `ISOLINE_CPU_FEATURE_CAP` into `isoline_core`. A stub linking that
    library would read an environment variable, against the anti-goal "no ambient authority in the stub".
    **(Our call:)** the cap's sources move out of `isoline_core` into a small object library that each
    executable chooses. `isoline` and the tests take the configured row, and `isoline_stub` always takes
    `CpuFeatureCapNone.cpp`; both files stay in the build identity through
    `isoline_build_identity_alternatives()`. T4 then tests the stub's `MissingCpuFeatures` refusal through
    an injected CPU-feature probe in `isoline_cli_test`, not through the environment.

### D4. Compiling for another target

- **`api::Precompiler` (new).** An engine that precompiles but never runs: it has `precompile()` and
  `identity()`, and no `load()`, instantiation or store. It is constructed with an `EngineConfig` *and* a
  `TargetDescription` (configuration at construction).
  - Its identity is `identityOf()` with that target. The guard layout comes from the target's own page row
    (16 KiB on macOS arm64, 4 KiB elsewhere).
  - `Engine` keeps compiling for the host only, and its precompile path forwards to a host `Precompiler`, so
    there is one compile path.
  - Nothing host-dependent may leak into code generation. An `ISOLINE_INVARIANT` that compares against host
    registers belongs on the load side, not the compile side; the builder sweeps `Compiler.cpp` and the
    targets for `HostArchitecture` and `hostTarget` reads.
- **CPU features.** The default is `--cpu-features baseline` **(our call)**: a shipped binary must run on
  every CPU of its architecture. `native` is accepted only when the target is the host, and an explicit
  feature list (`--cpu-features sse4.1,popcnt,…`) is accepted for any target. A machine without a listed
  feature is refused at start with exit 126, naming the missing features.
- **Bounds.** The default is `--bounds explicit`. `guard-pages` is allowed. The layout is the target row's,
  and a Linux arm64 kernel with 64 KiB pages refuses it at start (`UnalignedGuard`), which `build-exe`
  documents.
- **The acceptance test (T2)** compiles one corpus for all four targets on each of the four hosts. The
  payloads must be byte-identical per target. This is what proves C4's gate is only a gate.
- **`isoline aot --target`** follows from this with no extra work. `aot` stays host-only in this issue,
  because its objects are sealed per user and a foreign-target object is useless to that user.

### D5. Components

- **Precompiling a component.** `component::precompileComponent(Precompiler const&, bytes, config)` (new):
  1. Decode and validate the component once.
  2. Precompile each embedded core module, in ordinal order.
  3. Return one `ObjectContents` per ordinal, with source `0x01 || component hash || ordinal` and *M* = 0.

  This is the prerequisite #19 names. Later, `aot` of a component and the component cache of `isoline run`
  reuse it. Both are follow-ups and not part of this issue.
- **Loading in the stub.** `BundleCoreModuleLoader : ICoreModuleLoader` serves `load(key, bytes)` from the
  bundle's object for `key.ordinal`. It first checks `key.componentHash` against the bundle header's hash,
  then calls `loadPrecompiled(TrustedChannelObject, CallerModuleBytes)`. A missing ordinal, or one more
  module than the bundle holds, is a refusal, not a compile: the stub never compiles.
- **Cost.** Each embedded module is validated twice, once by `Component::load()`'s validator and once by
  check 8. The proof path cannot help, because the proof never crosses a process boundary. We accept the
  double validation in phase 1 and measure it (T7).
- **Core modules.** These are supported exactly as `isoline run` supports them: no imports. The policy
  names the export to call. It takes no parameters and gives no results (`_start` by default).

### D6. ELF placement (Linux)

**Decision (our call): a reserved, read-only, last `PT_LOAD` segment in the stub, holding one section,
`.isoline`. `build-exe` grows it.** We do not append data after the end of the file, and we do not add a
note.

- **The stub's link.** A linker-script fragment places `.isoline` (`SHF_ALLOC`, not writable, not
  executable) in its own `PT_LOAD`, the last one, after `.bss`'s address range. Its `p_filesz` equals its
  `p_memsz`, and it holds only the stub descriptor. Defining the section in an assembly file keeps the
  compiler from assuming its size or contents. The stub reaches it by a symbol at its start and reads the
  length from the descriptor.
- **Injection.** In this order:
  1. Read the ELF header, the program headers and the section headers.
  2. Check that the file *is a stub*: the descriptor is there, `.isoline` is the last loadable range, and
     nothing loadable follows it.
  3. Write the bytes before the segment, then the descriptor and the bundle.
  4. Rewrite the non-loadable tail: `.shstrtab` and the section header table. A stripped stub has no
     `.symtab`; an unstripped one has its `.symtab` and `.strtab` moved too.
  5. Grow the segment's `p_filesz`/`p_memsz` and the section's `sh_size`, and patch `e_shoff`.

  Anything unexpected is a refusal ("not an Isoline stub"), never a best effort.
- **Why not append?** An appended payload is simpler to write, but:
  - it needs `/proc/self/exe` at run time, which a chroot or a minimal container may lack;
  - `strip` and `objcopy` silently drop it;
  - it leaves no path to mapping code directly (D8).

  A segment the kernel maps needs no file access at all, survives `strip` and is symmetric with Mach-O.
- **Why not a note?** A note needs a free program-header slot or a rewrite of the program headers. A note
  segment is the right shape for metadata, not for 100 MiB of code.

### D7. Mach-O placement and the signature (macOS)

**Decision: a reserved `__ISOLINE` segment (`r--`) holding the section `__ISOLINE,__bundle`, placed just
before `__LINKEDIT`. `build-exe` grows it, shifts `__LINKEDIT`, and writes a fresh ad-hoc signature itself
(our call).** No `codesign`.

- **The stub's link.** It is linked with `-sectcreate __ISOLINE __bundle <descriptor>` and the segment's
  protections pinned to read-only. The linker's own ad-hoc signature (`LC_CODE_SIGNATURE`) is present on
  both architectures (`-adhoc_codesign`).
- **Injection.**
  1. Grow `__ISOLINE` to the page-rounded bundle size.
  2. Move `__LINKEDIT` by the difference, in both file offset and VM address.
  3. Shift every load command that points into `__LINKEDIT` by the same amount.

  The commands that point into `__LINKEDIT` are a **table of rows** (data, our call):
  - `LC_SYMTAB`
  - `LC_DYSYMTAB`
  - `LC_DYLD_CHAINED_FIXUPS`
  - `LC_DYLD_EXPORTS_TRIE`
  - `LC_FUNCTION_STARTS`
  - `LC_DATA_IN_CODE`
  - `LC_CODE_SIGNATURE`

  A command that points into `__LINKEDIT` and has no row is a refusal: the injector never guesses. The page
  size used for segment alignment is the stub's own (16 KiB on arm64, 4 KiB on x86-64), read from its
  segments.
- **The signature (our call: write it ourselves).** `build-exe` must sign macOS executables on Linux build
  hosts too (G1), so relying on `codesign` would break cross-target. The format is a SuperBlob holding three
  blobs:
  - **A CodeDirectory.** Version, hash type SHA-256, one hash per page up to the signature's offset,
    identifier, `CS_ADHOC` flag, and the exec-segment base, limit and `CS_EXECSEG_MAIN_BINARY`. The page
    size is copied from the stub's linker-made CodeDirectory, not assumed **(unknown whether ld64 uses
    4 KiB on arm64; reading it removes the question)**.
  - An empty Requirements blob.
  - No entitlements.

  The signature goes at the end of the shifted `__LINKEDIT`. Its size is recomputed for the new page count,
  and `LC_CODE_SIGNATURE` and `__LINKEDIT`'s sizes follow it. Bun shows the size of the job: one signer of a
  few hundred lines. The identifier is `--identifier`, by
  default the output's base name, so the signature is a pure function of the inputs (G5).
- **Developer ID.** `codesign --force --options runtime --entitlements app.entitlements --sign "Developer ID …" app`
  replaces our signature. The segment is an ordinary one, so `codesign` handles it. Under the hardened
  runtime the stub needs exactly `com.apple.security.cs.allow-jit` (C6). `build-exe --print-entitlements`
  writes that plist, and the docs show the notarisation steps.
- **Reading.** `getsectiondata(&_mh_execute_header, "__ISOLINE", "__bundle", &size)`: the bundle is already
  mapped, and its pages are verified against the signature as they fault in.

### D8. Loading the code

- **Phase 1: copy into P7's code memory and seal**, as every object load does today:
  - Linux: `ReserveWriteThenExecute`, with `PROT_BTI` on arm64 where the kernel has it.
  - macOS: MAP_JIT, with page protection on x86-64 and the per-thread toggle on arm64.

  This adds no new loader path, and the W^X and BTI guarantees and the fault-probe tests carry over unchanged.
- **Guard pages and faults.** The stub installs the same fault handler the tool installs
  (`FaultHandlerProvider`), before the first load, so guard-page objects pass check 11.
- **Unwinding.** There is nothing to register on POSIX (C7). The engine's records travel inside the objects.
- **CFI marking of the stub.**
  - The Linux stubs are built with `ISOLINE_CONTROL_FLOW_MARKING` wherever the musl toolchain can mark them.
    Whether musl's static start files are BTI/IBT-marked is **(unknown: decided by the stub's first build;
    an unmarked stub still runs, as platform.md's "Unenforced" row describes)**.
  - CET shadow stacks under musl: **(unknown)**. The stub is not shadow-stack marked until shown to work.
  - macOS stubs are plain `arm64` (not `arm64e`) and `x86_64`, as the tool is.
- **Later: map without a writable stage.** The code could run straight from an `r-x` segment of the signed
  executable, as Bun's `__BUN_CODE` does. That would remove the writable stage and, on macOS, the allow-jit
  entitlement. It needs:
  - an object layout that page-aligns the code part (a format-version bump, C1 makes it possible);
  - a `CodeMemoryKind` that only maps and verifies.

  We defer it until a measurement or a notarisation requirement asks for it (phase 1c in Phasing). The
  bundle already aligns each object's start to 16 KiB, so the later layout needs no new bundle version.

### D9. Launch policy

The policy is a strict section of the bundle (D1). It is encoded the way payload sections are: LEB128 fields,
range-checked enumerators, no recursion. Every field is a **row**: adding one means adding a row and a
`build-exe` option, never new logic in the stub. It holds:

| Field | Content | `build-exe` option |
| --- | --- | --- |
| entry | `command` (`wasi:cli/run`); `service` (`wasi:http/handler`, once P14b's `serve` is merged); for a core module, the export to call | `--invoke EXPORT` (core modules), `--serve` |
| arguments | fixed leading arguments, then the end user's arguments passed through (default) or not | `--arg VALUE` (repeatable), `--no-pass-arguments` |
| program name | the guest's `argv[0]` | `--argv0 NAME` (default: the executable's base name at run time) |
| directories | grants, as `run`'s `--dir`/`--read-only-dir`, each host path with an **anchor** (below) | `--dir`, `--read-only-dir` |
| environment | `NAME=VALUE` fixed, or `NAME` passed through from the end user's environment | `--env NAME[=VALUE]` |
| working directory | the initial guest cwd | `--cwd GUEST` |
| network | the `NetworkPolicy` rows: connect, bind, listen, lookup, inherit; the TLS trust | `--allow-connect`, `--allow-bind`, `--allow-listen`, `--allow-lookup`, `--inherit-network`, `--tls-trust` (all once P14b is merged) |
| limits | `StoreLimits` (`maxCallDepth`, `maxStackValues`, `maxSteps`, memory), `ComponentLimits`, and a wall-clock deadline enforced through the store's `Interrupter` from a stub thread | `--max-memory`, `--max-steps`, `--deadline`, … (one per row); `run` gains the same options, so G3 can be tested option for option |
| `serve`'s settings | listen address and `serve`'s limits (P14b) | `serve`'s options |
| overrides | the override rows (D11) | `--allow-overrides` |

Clocks and randomness are always granted, as under `run`, so there is no field for them.

**Path anchors (our call).** A host path in a shipped binary must mean the same thing on every machine, so
a grant names its base explicitly:
- `@exe/…`: relative to the executable's directory, resolved once at start from the kernel's answer
  (`/proc/self/exe`'s directory on Linux, `_NSGetExecutablePath` and `realpath` on macOS). Without `/proc`,
  a policy that uses `@exe` is refused at start with exit 125, and the other anchors still work;
- `@cwd/…`: relative to the end user's working directory at start;
- `@home/…`: relative to the end user's home directory;
- an absolute path, used as it is.

A bare relative path is refused at build time with exit 125, because it is ambiguous. The anchor is a
row too, so adding one is adding a row.

**Defaults** are `run`'s: nothing but arguments, standard streams, clocks and randomness.

### D10. The key-directory guard in the stub

`isoline run` refuses grants that are, contain or lie under the per-user key directory, because a guest that
reads the key can forge objects the tool trusts. A shipped binary's guest must not be able to do that to an
Isoline the end user may have installed. **The stub applies the same `KeyDirectoryGuard` (our call), but
creates nothing.**

- If the key directory exists, it is the guard's directory.
- If it does not, the guard uses the nearest existing ancestor of where it would be. A grant that *is or
  contains* that ancestor is refused, because the guest could create the key there before the tool does.

The rule fails closed. It refuses a grant of the whole home directory, as `run` already does.

### D11. Overrides: a shipped binary takes no more than its author allowed

- **Without `--allow-overrides` (the default), the stub parses no argument but one.** Every argument after
  `argv[0]` goes to the guest verbatim, `--dir` and `--isoline:…` included, except `--isoline:licenses`
  (D16). That one only prints and exits, so it grants nothing. There is no stub option to abuse.
- **`--allow-overrides CLASS[=narrow|widen]`** (repeatable; `all` stands for every class, with `widen`).
  - The classes are rows: `directories`, `environment`, `network`, `limits`, `cwd`. Argument
    pass-through is the policy's own field, not an override.
  - `narrow` lets the end user remove grants, make a grant read-only, lower a limit and drop network rows.
  - `widen` additionally lets the end user add anything `isoline run` accepts.
- **The end user's spelling:** `app --isoline:dir @cwd/x::/x --isoline:max-memory 64MiB -- guest args`.
  - Override options are namespaced `--isoline:<run option>` so that they never collide with the guest's
    options.
  - They must come first. The first argument that is not an override ends them, and so does
    `--isoline:--`.
  - An override of a class the policy does not allow, or one that widens a `narrow` class, is refused with
    exit 125. The message names the class and says "the author of this executable fixed it".
- `--isoline:policy` prints the effective policy and exits 0. Like every stub option, it exists only when some
  class is overridable. Without overrides, `isoline inspect` (D12) shows the policy from outside.

### D12. Command-line surface

**`isoline build-exe <input> -o <output> [options]`**

| Option | Meaning |
| --- | --- |
| `-o`, `--output FILE` | required; written atomically with mode `0755` (cli.md's output rules) |
| `--target TARGET` | `linux-x86_64`, `linux-arm64`, `macos-x86_64`, `macos-arm64`; default: the host |
| `--stub FILE` | use this stub for `--target` (tests, custom builds) |
| `--stubs DIR` | look for the stubs of other targets in DIR, an unpacked stubs archive (D13) |
| `--fetch-stubs` | download this release's stubs archive if a target's stub is missing, verified against the pinned digest (D13) |
| `--cpu-features baseline\|native\|LIST`, `--bounds`, `--mode`, `--features` | the engine (D4), as `aot`'s |
| policy options | D9's table |
| `--allow-overrides CLASS[=narrow\|widen]` | D11 |
| `--identifier NAME` | the macOS signature's identifier (default: the output's base name) |
| `--print-entitlements` | write the hardened-runtime entitlements plist to standard output and exit |
| `--list-targets` | the targets whose stubs are found (D13's order, without fetching), with their versions and kinds (`release`, `development`), and exit |
| `--print-licenses` | the licence notices of `--target`'s stub (D16), and exit |

`build-exe` decides everything a runtime could refuse at build time:
- the component is a `wasi:cli/command` (or a service, with `--serve`);
- its imports are all provided by this release's WASI host;
- each grant's syntax and anchor are valid.

It refuses with `run`'s exit codes and words. New `cli::Refusals` rows:
- the stub is missing (the message names `--stubs` and `--fetch-stubs`);
- the fetched stubs archive does not match its pinned digest, or this build pins none;
- the stub is not an Isoline stub;
- the stub belongs to another Isoline;
- the bundle is too large.

One new warning, not a refusal: embedding a development stub (D13, "Source builds").

**`isoline inspect <executable>`** (new, phase 1) prints the descriptor, the source identity and whether the
stub matches this tool, the engine identity, the policy, and the digest's verdict. It runs no guest code.
The tests and the end users use it to answer "what will this binary be allowed?".

**What the stub's `main` does.** It is generic and identical for every bundle:

1. Find the bundle (D6/D7), check its digest and the identities (D3).
2. Install the fault handler and build the engine from the objects' identity.
3. Load: the component (D5), or the core module.
4. Parse overrides, only if allowed (D11). `--isoline:licenses` as the first argument is handled before
   step 1: it prints and exits 0 even when the bundle is damaged (D16).
5. Open grants through the guard (D10), using the WASI native services over core-cpp's loop, as
   `ComponentRun` does.
6. Run, and pass the guest's exit status through.

Its exit codes are `run`'s:
- the guest's own status;
- 134 for a trap;
- 125 for a host failure or a refused override;
- 126 for a damaged bundle, an identity mismatch or a missing CPU feature.

A stub with no bundle (run as shipped) exits 125 with "an Isoline stub without a payload: make one with
`isoline build-exe`". Its diagnostics start with the executable's name, never "isoline:". The stub ignores `SIGPIPE`, as the tool
does. **(Our call:)** the stub is a new `cli` entry, `StubMain.cpp`, that reuses `ComponentRun`'s pieces
behind interfaces rather than forking them, so `run` and the stub cannot drift. G3 is tested by T1.

### D13. Stubs: build, naming, versioning, discovery, release

- **Build.** The stub is one CMake executable target, `isoline_stub`, with output name
  `isoline-stub-<target>`, built from the same tree and configuration as the tool. There are two kinds,
  recorded in the descriptor (D1):
  - **Release stubs** are built by one preset per target (`stub-linux-x86_64`, …): Release,
    `ISOLINE_TESTING` off, `-ffunction-sections`/`--gc-sections` (`-dead_strip` on macOS), and stripped.
    - **Linux:** clang with a musl sysroot, `-static-pie`, libc++ and core-cpp static, no dynamic section
      beyond what static-pie needs. Whether Isoline and core-cpp build against musl is **(unknown: no lane
      does it today; the first task of the plan builds it)**. A glibc-static fallback is rejected, because
      glibc's static `getaddrinfo` loads NSS modules at run time.
    - **macOS:** Apple clang, `libSystem` dynamic (Apple's rule) and everything else static, with the same
      deployment target as the tool.
    - Cross-built on the Linux CI hosts where they can be (linux-arm64 through the existing aarch64
      toolchain, then run under qemu-user); macOS stubs on the macOS runners (`macos-15` for arm64,
      `macos-15-intel` for x86-64).
  - **Development stubs** are what an ordinary source build makes (see "Source builds" below).
- **Source builds (owner's requirement, 2026-12-21).** Anyone who builds Isoline from master gets the
  latest `build-exe` for the host target, with no musl sysroot and no release.
  - **Built by default (our call).** `isoline_stub` is part of the default build wherever the host has a
    stub target (Linux and macOS), behind `ISOLINE_STUB` (default `ON` on those hosts, `OFF` elsewhere). It
    is not tied to `ISOLINE_TESTING`: a packager's `-DISOLINE_TESTING=OFF` build must still give a working
    `build-exe`. The cost is one more link of libraries the tool already built.
  - **Linux: a development stub (our call).** It is built with the host's normal toolchain, linked
    dynamically against glibc and against libstdc++ or libc++, whichever the build uses. Its output runs on
    the same machine or distribution. Its kind is `Development`.
  - **Static musl stays opt-in: `ISOLINE_STUB_STATIC_MUSL`** (BOOL, default `OFF`). With it on, the stub is
    linked `-static-pie` and its kind is `Release`. The configure refuses it unless the toolchain targets
    musl (a probe that `__GLIBC__` is undefined and the sysroot's libc is musl), because the whole tree must
    be built against musl, not just the stub. The release presets set it. Anyone with a musl sysroot can
    configure with it.
  - **macOS: unaffected.** The stub links only `libSystem` dynamically, as a release's does, so a source
    build's stub is a `Release` stub.
  - **What makes a stub a development stub is a row table (our call),** read at configure time: Linux
    without `ISOLINE_STUB_STATIC_MUSL`, and any target built with `ISOLINE_SANITIZE` or `ISOLINE_COVERAGE`.
    Sanitizer and coverage runtimes are extra libraries the output would depend on. Any other build is a
    `Release` stub.
  - **The warning.** When `build-exe` embeds a `Development` stub, it prints exactly one line to standard
    error and still succeeds: "isoline: warning: `<stub>` is a development stub, linked against this
    system's libraries: `<output>` may not run on other distributions". `--list-targets` and
    `isoline inspect` show the kind too.
  - **Other targets from a source build.** `--fetch-stubs` is refused, since a source build pins no digest
    (below), and a release's stubs carry another source identity. A source build reaches another target
    by building that target's stub from the same commit, for example through `clang-aarch64-cross`, and
    passing it with `--stub` or `--stubs`.
- **Naming.** Stubs are named `isoline-stub-<target>`.
- **Distribution (owner, 2026-12-21).** There are two kinds:
  - **The host's stub** is inside each release archive, so `build-exe` for the host target works offline
    with nothing else installed. It is installed in `<prefix>/lib/isoline/stubs/`.
  - **The other targets' stubs** come in one separate per-release archive, `isoline-stubs-<version>.tar.xz`
    (all four targets, so that one archive serves every host). Each stub has a SHA-256 in the archive's
    `SHA256SUMS`, and the archive's own SHA-256 is published with the release.
- **Discovery.** `build-exe` looks for the stub of `--target` in this order, and the first hit wins:
  1. `--stub FILE`;
  2. `--stubs DIR` (an unpacked stubs archive);
  3. `../lib/isoline/stubs/`, relative to the directory of the running `isoline` executable, as the kernel
     reports it (`/proc/self/exe`, or `_NSGetExecutablePath` with `realpath`): the host's stub, plus any
     stubs the user unpacked there. This one rule serves an installed tool and a build tree alike (below);
  4. with `--fetch-stubs` only, the stubs cache `<cache dir>/stubs/<version>/` (the tool's cache directory,
     cli.md). On a miss, the tool downloads the release's stubs archive into it.

  There is no search path and no environment variable **(our call)**. Every stub found by any route still
  passes D3's source-identity check, so a stub of another release is refused whichever way it came.
- **Discovery in a build tree (our call: CMake places the stub, nothing is baked in).** The tool runs
  straight from `out/<preset>/src/isoline/cli/isoline`, where no `lib/` exists before `cmake --install`.
  The stub's `RUNTIME_OUTPUT_DIRECTORY` is therefore derived from the tool's own output directory,
  `$<TARGET_FILE_DIR:isoline>/../lib/isoline/stubs`, which gives
  `out/<preset>/src/isoline/lib/isoline/stubs/isoline-stub-<host>`. Rule 3 then finds it unchanged, with a
  per-configuration directory for multi-config generators. `cmake --install` puts the same file at
  `<prefix>/lib/isoline/stubs/`. A configure-time path baked into the tool is rejected, because:
  - the installed tool would carry a second, absolute location into the build tree, where a later build
    of another commit may leave a stub, and would publish the builder's paths in a shipped binary;
  - a moved or copied build tree would lose its stub;
  - two discovery rules mean two code paths. With one, the build-tree round trip in CI (T11) tests the same
    path an installed tool takes.

  Nothing about the tool's own location moves, so README.md, cli.md and `scripts/benchmark.py` keep
  their paths.
- **The fetch.** It happens only with `--fetch-stubs`, never implicitly.
  - The archive's URL and SHA-256 are **pinned into the tool at release time** as generated constants. The
    release therefore builds the stubs archive before it links the tool.
  - The download goes over core-cpp's HTTP client. The digest is checked before anything is unpacked, and
    the archive is unpacked into a fresh temporary directory, which is renamed into the cache.
  - A tool built outside a release pins no digest, and its `--fetch-stubs` is refused with exit 125 ("this
    build has no release stubs to fetch: use `--stubs`").
  - An `https` fetch needs a TLS build (`ISOLINE_WITH_TLS`, off by default). Release tools must be built with
    it, which the release ticket records.
- **Versioning.** A stub is valid for exactly the Isoline whose source identity it carries (D3). There is no
  version range and no compatibility matrix: each release ships its own stubs.
- **Release (owner, 2026-12-21): a separate ticket comes first.** That ticket creates `release.yml`, which
  builds the release archives (tool plus host stub per host), the stubs archive and the checksums, and
  publishes them. #19 **depends on it** and only adds its part:
  - the `isoline_stub` targets and their presets;
  - the order "stubs archive before the tool's link", for the pinned digest;
  - T1 and T2 as release gates.

  Until that ticket lands, CI builds the stubs and runs T1/T2 without publishing anything.

### D14. The runtime-only library and size

- **Phase 1 stub:** the runtime library as it is today. The text format and the WIT/component text are
  never referenced, so dead-stripping drops them, which the plan verifies with a symbol check. The compiler
  stays linked, because `Engine` reaches it, but it is **never called**. A stub test asserts that no
  compile happens: a counting `Precompiler` seam, or `ISOLINE_INVARIANT` in the stub's engine construction.
- **Phase 2 stub: no compiler.** The engine reaches the compiler through an injected factory (DI, AGENT.md).
  The stub's engine is built without one, and any compile becomes `EngineUnavailable{NoCompiler}`. A link
  probe holds the stub's symbol table free of `isoline::compiler::` code, the way `isoline_cache`'s engine-free
  probe works today. What the load path still reaches of the compiler (for example
  `TargetDescription`/`checkStructure` and the target's register roles) is moved below the cut, not linked
  across it; that list is measured, not guessed.
- **The decoder and validator stay**, both phases (C2). Removing them needs a serialized validated form (a
  format bump) and buys little. The bundle's code is trusted by construction, and validation is a
  correctness step, not a sandbox boundary, in the stub. The `--with-validator` switch that #19 floats
  therefore does not exist **(our call)**.
- **Size targets (our call, to be confirmed by the first measurement):**

  | | Target | Reference |
  | --- | --- | --- |
  | Phase 1 stub, macOS arm64 | ≤ the release `isoline` (9.3 MB today, C9) | |
  | Phase 2 stub | ≤ 60 % of the phase 1 stub | |
  | hello-world component executable | stub + less than 1 MB | Wasmer `create-exe`'s output for the same component, measured in the same job and reported, not gated |

  The release job records each stub's size, and a regression of more than 10 % between releases fails it.

### D15. Testing

| | What | Where |
| --- | --- | --- |
| T1 | **Clean-machine matrix.** Hello-world, a WASI filesystem app, an argument and environment echo, an exit-code app, a trapping app, and (after P14b) a socket client and a `serve` app. Each is built for each target and run where no Isoline is installed: a `scratch`/distroless container for Linux (x86-64 natively, arm64 natively or under qemu-user), and a macOS runner with no Isoline on `PATH`. Standard output, standard error and the exit status must equal `isoline run`'s with the same options. | release + a `build-exe` CI group |
| T2 | **Cross equals native.** Each of the four hosts builds each target; the bundles (macOS: the whole file, the signature included) must be byte-identical. | release; one reduced row per PR |
| T3 | **Hostile bundles.** Each must be refused with its exit code and words, never crash: truncation at every part boundary; a flipped byte in each part; a lying length or count; an object of another source identity, build identity or engine identity; an object whose ordinal or component hash differs; extra objects; a bundle grafted onto another target's stub. | unit (`isoline_cli_test`) + integration |
| T4 | **Identity mismatches.** A stub of another release is refused by `build-exe`; the host lacks a CPU feature (via `ISOLINE_CPU_FEATURE_CAP` in test builds); a guard layout on an unaligned page size. | unit |
| T5 | **Override refusals.** Without `--allow-overrides`, a guest receives `--isoline:dir …` as a plain argument and no grant changes. With `narrow`, widening is refused with 125. Each class row has a test. | unit + integration |
| T6 | **Signatures.** `codesign --verify --strict --verbose=4` accepts the ad-hoc signature, and the binary runs on arm64. Re-signing with the hardened runtime plus `allow-jit` runs too (as `macos-hardened-jit` already does). Our signer's output equals `codesign -s -`'s CodeDirectory for the same input. | macOS lanes |
| T7 | **Start cost.** Time from `exec` to the guest's first instruction, against `isoline run` on a cache hit. Reported, not gated. | benchmark |
| T8 | **Fuzzing.** Fuzzers for the bundle parser (descriptor, header, policy) and for the ELF and Mach-O injectors on mutated stubs. The injectors must refuse or produce a file that the reader accepts. | `tests/fuzz/` (`isoline_bundle_fuzzer`, `isoline_inject_fuzzer`) |
| T9 | **Key-directory guard.** D10's cases, including a key directory that does not exist yet. | unit |
| T10 | **Stubs and notices.** D13's discovery order, including rule 3 resolved against a symlinked `isoline`. `build-exe` prints the development-stub warning once for a `Development` stub and never for a `Release` one. `isoline_stub` takes `CpuFeatureCapNone` in a build with `ISOLINE_TESTING` on (a link probe). A fetched archive with a wrong digest is refused before it is unpacked, against a local test server. A build without a pinned digest refuses `--fetch-stubs`. `--isoline:licenses` prints and exits 0 under every policy and with a damaged bundle, while any other first argument still reaches the guest. The notice build fails for a linked dependency without a row. | unit + integration |
| T11 | **Build-tree round trip.** In an ordinary source build, with no install, no `--stub` and no musl: `out/<preset>/src/isoline/cli/isoline build-exe hello.wasm -o hello` finds the build-tree stub by rule 3, and `./hello` runs and matches `isoline run`. It runs in the regular CI lanes on Linux (a development stub: the warning line is asserted) and on macOS (a `Release` stub: no warning). | CTest (label `unit`), Linux and macOS lanes |

The ELF and Mach-O writers sit behind an injected file interface, so the format surgery is unit-tested on
in-memory stubs without a real toolchain. Small checked-in fixture stubs (a minimal static ELF and a minimal
signed Mach-O per architecture) serve as seeds.

### D16. Licence notices (owner, 2026-12-21)

- **Every stub embeds the combined licence notices** of Isoline and every dependency linked into it:
  core-cpp and its own dependencies, libc++/libc++abi, musl on Linux, and OpenSSL where TLS is linked.
  A development stub's rows are what it links statically. The libraries it links dynamically (glibc,
  libstdc++ or a shared libc++) are the system's and are not copied into the output, so they need no row
  **(our call)**.
- **The notices are data.** A row table names, for each linkable dependency, its notice file in the source
  tree. The stub's build concatenates the rows of what it actually links into one text, and the build
  fails if a dependency is linked with no row. The text sits in the stub's read-only data, outside the
  bundle, so `build-exe` neither copies nor changes it.
- **`app --isoline:licenses`** prints the text to standard output and exits 0.
  - It is recognised only as the first argument, spelled exactly so.
  - It works in every policy, `--allow-overrides` or not, and before the bundle is checked, because it only
    prints.
  - The one cost to the guest: an application cannot receive `--isoline:licenses` as its first argument.
    The user documentation says so.
- `isoline inspect` prints the same text for a built executable, and `build-exe --print-licenses` prints it
  for a target's stub before building.

### Phasing

0. **Dependency: the release-pipeline ticket** (`release.yml`: archives, checksums, the stubs archive), to
   be filed by the owner. Phase 1b's release gates need it. Everything else can proceed in CI first.
1. **Phase 1a, prerequisites:** the source identity (D3); `Precompiler` and cross-target compiling with
   T2's core (D4); `precompileComponent` and `BundleCoreModuleLoader` (D5); the musl build of the runtime
   and `ISOLINE_STUB_STATIC_MUSL` (D13). The musl build gates release stubs only, not source builds.
2. **Phase 1b, Linux and macOS executables:** the bundle and policy formats; the ELF and Mach-O injectors
   and the signer; the stub, built by default as a development stub (D13), with the CPU-feature cap moved
   out of `isoline_core` (D3); `build-exe`; `inspect`; overrides; T1, T3–T9 and T11; the stub
   discovery and `--fetch-stubs`; the licence notices (D16); the stubs plugged into `release.yml`. The network and `serve` rows land as soon as P14b is on master.
3. **Phase 1c (optional):** code mapped from an `r-x` segment (D8), if a measurement or notarisation asks
   for it.
4. **Phase 2:** the stub without the compiler (D14).
5. **Phase 3:** Windows: a PE section or resource, a stub with a static CRT, and Authenticode documented
   for the user.
6. **Phase 4:** `--link` (approach A).

## Open questions for the owner

None remain. The owner answered all three on 2026-12-21, as stub distribution (D13), the release pipeline
(D13, Phasing) and licence notices (D16).

## Left to the builder

- The exact byte layout of the descriptor, the bundle header and the policy section, following cache.md's
  conventions: little-endian fixed fields, strict LEB128 section tables, and generated doc tables with a lint.
- The source identity's script and its lint, which reuse the build identity's exclusion rows.
- Which existing `cli` pieces become interfaces so that `StubMain` and `ComponentRun` share them.
- The injectors' internal structure, and the full row table of Mach-O `__LINKEDIT` commands, completed from
  the stubs as built.
- The name of the stub-side refusal rows, and the user documentation: a new `docs/build-exe.md` page, plus
  cli.md's verb.
- The exact musl probe behind `ISOLINE_STUB_STATIC_MUSL`, and where the CPU-feature cap's object library
  lives.
- Whether the musl stub needs core-cpp changes. Any such change is made in core-cpp, released and
  re-vendored, never edited in `vendor/`.
