# Cross-compiling

A Linux host builds Isoline for Windows x64, for Linux aarch64 and for big-endian Linux s390x and runs the
test suite there, under wine and qemu-user, so a portability failure shows up locally instead of on CI.
Both are ordinary presets; `ctest` runs each test binary through the toolchain's
`CMAKE_CROSSCOMPILING_EMULATOR`. The Python tests (label `lint`) name the host interpreter by its path
and run on the host in every tree.

| Preset | Target | Toolchain file | Tests run under |
|---|---|---|---|
| `clangcl-cross-debug` | Windows x64, Debug | `cmake/toolchains/windows-clangcl-cross.cmake` | wine |
| `clangcl-cross-release` | Windows x64, Release | the same | wine |
| `msvc-wine-debug` | Windows x64, Debug, real MSVC | `cmake/toolchains/windows-msvc-wine-cross.cmake` | wine |
| `msvc-wine-modules` | Windows x64, Debug, real MSVC, C++ modules | the same | wine |
| `clang-aarch64-cross` | Linux aarch64, Debug | `cmake/toolchains/aarch64-linux-gnu-clang.cmake` | `qemu-aarch64-static` |
| `clang-aarch64-cross-release` | Linux aarch64, Release | the same | `qemu-aarch64-static` |
| `gcc-s390x` | Linux s390x (big-endian), Release | `cmake/toolchains/s390x-linux-gnu.cmake` | `qemu-s390x` |
| none (the command below) | FreeBSD aarch64, Release | `cmake/toolchains/aarch64-freebsd-clang.cmake` | a FreeBSD VM |

## Windows x64: clang-cl and wine

Needs the host's clang-cl, lld-link, llvm-lib, llvm-rc and llvm-mt (Fedora: `clang lld llvm`), wine,
and the MSVC toolset plus Windows SDK as [msvc-wine](https://github.com/mstorsjo/msvc-wine) installs
them:

```sh
scripts/install-msvc-wine.sh                 # CI's MSVC 14.52 and SDK 10.0.26100, into ~/.local/share/msvc-wine
export MSVC_WINE_ROOT=~/.local/share/msvc-wine
```

The script pins msvc-wine's commit and the versions CI's Windows MSVC job compiles with, needs no root, and accepts
Microsoft's Visual Studio license for you (read it first). By hand, the same is:

```sh
git clone https://github.com/mstorsjo/msvc-wine && cd msvc-wine
./vsdownload.py --accept-license --major 18 --msvc-version 14.52 --sdk-version 10.0.26100 \
    --architecture x64 --host-arch x64 --dest ~/.local/share/msvc-wine
./install.sh ~/.local/share/msvc-wine
```

The install is found at `MSVC_WINE_ROOT` (cache or environment variable, default `/opt/msvc`); the
newest toolset and SDK in it are used unless `MSVC_WINE_TOOLSET_VERSION` / `MSVC_WINE_SDK_VERSION` name
one. The system headers are passed as `/imsvc`, so the warning set and `/WX` apply to Isoline's code only.

```sh
cmake --preset clangcl-cross-debug
cmake --build --preset clangcl-cross-debug
ctest --preset clangcl-cross-debug -L unit
```

`clangcl-cross-release` builds the same with the release STL. MSVC's debug STL allocates inside
`noexcept` container constructors, so the Debug tree leaves the memory suite's `[host-memory]` cases out
(a refusal there terminates); the release tree runs them, the only Windows build that does.

The emulator is `out/clangcl-cross-debug/wine-run.sh`, which the toolchain file writes. It runs with the
MSVC C++ runtime (release and debug) and the UCRT on `WINEPATH`, and in a **wine prefix of the build's
own**, `out/clangcl-cross-debug/wineprefix` (cache variable `MSVC_WINE_PREFIX`), never the user's
`~/.wine`. The first test initializes it. `WINEDEBUG` defaults to `-all`. Run a binary by hand the same
way, e.g. `out/clangcl-cross-debug/wine-run.sh out/clangcl-cross-debug/src/isoline/isoline_test.exe`. The
prefix's wineserver lingers a few seconds after the last test; stop it at once with
`WINEPREFIX=$PWD/out/clangcl-cross-debug/wineprefix wineserver -k`.

## Windows x64: MSVC under wine

clang-cl does not raise every warning MSVC does, and the two differ on where a calling convention may
stand (`__cdecl` in `WASM_API_EXTERN`'s position is C2143 on MSVC and accepted by clang-cl). Nor does
clang-cl build C++ modules: CMake has no module dependency scanning for it, so
`cmake --preset clangcl-cross-debug -DISOLINE_MODULES=ON` fails at configure time, naming clang-cl
(`cmake/IsolineModuleSupport.cmake`). The clang-cl trees instead run `module-scanning-tripwire` (label
`lint`), which configures a probe project of one module (`tests/cmake/module-scanning-probe/`) with the
same toolchain and passes while CMake refuses it. Once CMake scans modules for clang-cl it fails, and its
refused row should become a lane.

So two presets build with Microsoft's own compiler: msvc-wine's `cl.exe`, `link.exe` and `lib.exe`, run
under wine with Ninja. `msvc-wine-debug` is the plain build; `msvc-wine-modules` inherits it and turns on
`ISOLINE_MODULES`, the module lane. Both need the same msvc-wine install as clang-cl, including the
wrappers its `install.sh` writes into `<MSVC_WINE_ROOT>/bin/x64/`:

```sh
cmake --preset msvc-wine-debug      # or msvc-wine-modules
cmake --build --preset msvc-wine-debug
ctest --preset msvc-wine-debug
```

- **The compiler runs in the build's own prefix.** msvc-wine's wrappers would run in the user's
  `~/.wine`. The toolchain file calls each one through a runner written into the build,
  `out/<preset>/msvc-wine-bin/<tool>`, which runs it in `out/<preset>/wineprefix`, the prefix the tests
  run in.
- **The static CRT.** The presets set `CMAKE_MSVC_RUNTIME_LIBRARY` to
  `MultiThreaded$<$<CONFIG:Debug>:Debug>`, so a test binary needs no MSVC runtime DLL under wine.
- **Debug information in the objects (`/Z7`).** In a new prefix, the first `/Zi` compile fails with C1902
  ("Program database manager mismatch") because `mspdbsrv.exe` is not up yet. `/Z7` needs no PDB server,
  so the toolchain file sets `CMAKE_MSVC_DEBUG_INFORMATION_FORMAT` to `Embedded`.

The two Windows toolchain files share `cmake/toolchains/msvc-wine-common.cmake`: the install and its
versions, the prefix, and the `wine-run.sh` emulator.

`msvc-wine-debug` is also the local Windows gate's build (`scripts/windows-gate.sh`), which a change that affects
Windows passes before it merges, now that Windows MSVC is no required check: [docs/windows-gate.md](windows-gate.md).

## Linux aarch64: clang and qemu-user

Needs the host's clang and lld, `qemu-user-static-aarch64` (it also registers the binfmt handler that
running an arm64 container needs), and podman to create the sysroot once:

```sh
scripts/make-aarch64-sysroot.sh            # a no-op when the sysroot is complete; --refresh recreates it
cmake --preset clang-aarch64-cross
cmake --build --preset clang-aarch64-cross
QEMU_CPU=max ctest --preset clang-aarch64-cross -L unit
QEMU_CPU=cortex-a53 ctest --preset clang-aarch64-cross -L unit
```

The sysroot is the C and C++ development files (`libc6-dev libstdc++-14-dev libgcc-14-dev
linux-libc-dev`) of a Debian trixie arm64 container. The image is pinned by digest, so the base system
is reproducible; `apt-get` still installs the packages current in the trixie archive, so a `--refresh`
can bring newer point releases. The sysroot lives at `ISOLINE_AARCH64_SYSROOT` (cache or environment
variable, default `~/.cache/isoline/sysroot-aarch64-trixie`). The Debug preset keeps assertions on;
`clang-aarch64-cross-release` shows what the optimizer does with the same code. `QEMU_CPU` picks the emulated CPU: `max`
enables every extension qemu implements, `cortex-a53` is a baseline ARMv8.0 core without them, so the
two runs cover both sides of any feature detection.

`scripts/arm64-cross.sh` does all of that in one step, for one CPU at a time:

```sh
scripts/arm64-cross.sh --cpu max -- -L unit          # QEMU_CPU=max,pauth-impdef=on
scripts/arm64-cross.sh --cpu cortex-a53 -- -L unit   # QEMU_CPU=cortex-a53
```

It refuses to run without the `qemu-aarch64` binfmt registration (programs a test starts itself, such as
ProcessRunner's child, run through it, honouring the exported `QEMU_CPU` and `QEMU_LD_PREFIX`) or without
a complete sysroot (`scripts/make-aarch64-sysroot.sh --check` names what is missing). It prints the qemu
version, `QEMU_CPU` and the guest's `AT_HWCAP`/`AT_HWCAP2`, configures `out/clang-aarch64-cross-release`
once (with `ISOLINE_CONFIGURE_ARGS`; `--preset` picks another tree), builds it, and runs ctest under a
6 GiB data cap per test process (`prlimit --data`: guard-page reservations are address space, never data),
with no more tests at once than `MemAvailable` holds such caps (fewer when `ISOLINE_BUILD_JOBS` says so; a
`-j` among the arguments overrides both), with the arguments after `--`, exiting with its status.
`pauth-impdef` keeps PAC's semantics but replaces QARMA5, which costs hundreds of host instructions per
`paciasp`. Under `max`, qemu
10.2 reports PAC, BTI and CSSC (`HWCAP2_CSSC`, bit 34), so `max` is the one place CSSC code executes:
none of the CI hardware has it. It reports FEAT_LSE too (`HWCAP_ATOMICS`, bit 8 of `AT_HWCAP`), which
`cortex-a53` lacks: the threads proposal's atomics select LSE's single instructions under `max` and the
LL/SC loops of ldaxr and stlxr under `cortex-a53`, and the `Arm64Atomics` cases run those loops on both.

To see what an emulated CPU reports without configuring or building anything, `--probe` prints the same
lines (qemu version, `QEMU_CPU`, `AT_HWCAP`, `AT_HWCAP2`) and exits. It needs qemu and the sysroot, not the
binfmt registration:

```sh
scripts/arm64-cross.sh --cpu max --probe
```

Each CPU also exports `ISOLINE_EXPECT_ARM64_HARDENING`: `pac-bti` under `max`, `none` under `cortex-a53`
(`scripts/arm64-podman.sh` passes the same). The `Arm64Hardening` cases then require what it promises, so a
lane whose PAC or BTI went missing fails instead of skipping. Unset, as in a native run, they adapt to what
the CPU reports. The native arm64 CI row (GitHub's Cobalt 100 runners) exports `pac`: its VM's kernel reports
PAC but not BTI, so PAC is proven on silicon there and BTI under `max` only.

How each system reports CSSC (`execution/CpuFeatureProbe.hpp`'s `Arm64FeatureTable`) is proven unevenly;
LSE, the table's other row, is checked against each system's own report on every arm64 CI row
(`CpuFeatureProbe.lseAgreesWithTheKernel`), and Windows reads it through `IsProcessorFeaturePresent`
(`PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE`, 34), its one reader.
Linux's `HWCAP2_CSSC` bit is checked against the auxiliary vector under qemu `max` and `cortex-a53`. macOS's
`hw.optional.arm.FEAT_CSSC` follows Apple's `FEAT_` naming convention: the macos-15 job proves the reader through
the `FEAT_LSE` control, but no CI Mac has CSSC, so the name itself is confirmed by convention only. FreeBSD's
`elf_aux_info(AT_HWCAP2)` with Linux's bit runs in the FreeBSD arm64 VM job (`build.yml`'s `freebsd` row, both
architectures), which proves the reader; that FreeBSD sets Linux's bit for CSSC is proven only by a VM whose CPU
has it.

**Label filters.** A test preset excludes the labels `perf|differential`, and a `-LE` on the command line
**replaces** that exclusion rather than adding to it: `ctest --preset clang-aarch64-cross -LE oracle` runs the
corpus shards and the perf tests again. Repeated `-L` or `-LE` options are **AND-combined**: `-L unit -L lint`
selects the tests carrying both labels, none, and `-LE perf -LE differential` excludes only the tests carrying
both, none either. One regular expression per option says what is meant (`-LE 'perf|differential|oracle'`).
So every gate names its labels explicitly, with `-L unit` for the unit suites (`-L lint` runs the script and
Python checks).

`scripts/arm64-podman.sh [--cpu max|cortex-a53] [-- <ctest arguments>]` is the fallback when the host's
cross toolchain is unavailable or suspected: it builds natively with GCC 14 inside the sysroot's pinned
Debian trixie arm64 image (the tree mounted read-only, the build in `out/gcc-arm64-podman`) and runs
ctest there. Every compile runs emulated, so a cold build takes about half an hour where the cross build takes minutes.

## Linux s390x: GCC 14 and qemu-user, big-endian

The one big-endian target: Wasm memory stays little-endian, so every load, store and slot access of the
interpreter byte-swaps there, as do the component runtime's native-order shortcuts (a list of scalars
copied whole, a typed binding's core values), since the canonical ABI's lists and records stay
little-endian too; a read that only works in the host's order fails. It needs the
Debian/Ubuntu cross compiler `g++-14-s390x-linux-gnu` (its target libraries in `/usr/s390x-linux-gnu`,
`ISOLINE_S390X_PREFIX`) and `qemu-user`, as CI's `linux-gcc-s390x-qemu` job installs them:

```sh
cmake --preset gcc-s390x
cmake --build --preset gcc-s390x
ctest --preset gcc-s390x
```

A host without those packages (Fedora has no s390x cross g++) runs the same three steps in an Ubuntu 24.04
container with `scripts/s390x-podman.sh`; arguments after the options go to `ctest`, e.g.
`scripts/s390x-podman.sh --jobs 4 -R 'LittleEndian|SlotCodec'`. The test preset runs what CI runs, the
`unit`, `interpreter`, `component-spec`, `memory` and `c-api` labels without `perf`, `wallclock` and
`benchmark`. The preset is Release with neither
sanitizers nor clang-tidy, and multiplies every area's timeout by 10 (`ISOLINE_TEST_TIMEOUT_FACTOR`): s390x
emulation is slower than aarch64's.

## FreeBSD aarch64: clang, tested in a FreeBSD VM

The FreeBSD aarch64 CI job's build (`build.yml`'s `freebsd-arm64`, through `.github/actions/freebsd` with
`build: host`). Its VM is emulated, too slow to compile in: built there, the job outgrew a 300-minute cap
(#153). So the runner cross-compiles the tree, and the VM only runs the tests. Needs the host's clang and lld,
CI's being LLVM 19, the major of FreeBSD 14.3's own base clang:

```sh
scripts/make-freebsd-aarch64-sysroot.sh    # a no-op when the sysroot is complete; --refresh recreates it
cmake -S . -B out/freebsd-aarch64-cross -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64-freebsd-clang.cmake \
    -DCMAKE_BUILD_TYPE=Release -DISOLINE_TESTING=ON -DISOLINE_FETCH_DEPS=ON
cmake --build out/freebsd-aarch64-cross --target isoline_test isoline_fault_probe
```

The sysroot is the headers and libraries (`usr/include`, `usr/lib`, `lib`) of the official FreeBSD 14.3-RELEASE
`base.txz` for arm64/aarch64, pinned by release and SHA-256 in the script: FreeBSD's own libc++, libcxxrt and C
library, the ones the VM's base system loads, so the binaries need nothing installed beside them. The release is
the one the VM boots (`.github/actions/freebsd`); moving one moves both. An end-of-life release's archive lives
on `archive.freebsd.org`, which the script falls back to. The sysroot lives at `ISOLINE_FREEBSD_AARCH64_SYSROOT`
(cache or environment variable, default `~/.cache/isoline/sysroot-freebsd-aarch64-14.3`). No preset: a change to
`CMakePresets.json` has every pull request's clang-tidy check every unit, and this tree is CI's alone.

Nothing on Linux runs the result: there is no `CMAKE_CROSSCOMPILING_EMULATOR`. CI synchronizes the tree into
the FreeBSD VM at the same absolute path, so the paths CTest recorded resolve there, and the VM makes the host's
Python path (`Python3_EXECUTABLE`, which the fault tests start) resolve to its own. Object files are deleted
first: the VM reads only the binaries and the CTest files.

## What an emulator cannot show

- **wine is not Windows.** It reimplements the Win32 API: a pass under wine is strong evidence about the
  compiler, the MSVC STL and the ABI, but not proof about kernel32 or ntdll behaviour (virtual memory,
  exceptions, file and console I/O, timing). Windows CI stays the authority there.
- **qemu-user does not reorder memory.** It runs arm64 code on x86's strong memory model, so a missing
  acquire/release that real arm64 hardware would expose passes under qemu. Threading bugs of that kind
  need real arm64 hardware (or the TSan preset, which checks the C++ memory model rather than a CPU).
- **No performance numbers.** Both run translated or emulated code; timings and benchmarks from these
  trees mean nothing.
