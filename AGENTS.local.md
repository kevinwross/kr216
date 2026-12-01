# AGENTS.local.md

Loaded immediately after `AGENTS.md`, and never overwritten by `DevTemplate` sync. This file is the repository's own layer: everything that is true of *this* project and not of every project.

Add entries here rather than editing the managed blocks in `AGENTS.md`; an edit inside a managed block is replaced on the next `--update` and will be lost.

**Keep this file current.** When a condition named here changes — a plan leaves DRAFT, a missing directory is created, a trap stops reproducing — update or delete the entry in the same change. A stale instruction is worse than a missing one: it is believed.

**This file holds standing rules, not status.** Progress, milestone state, counts, and completion notes belong in the project's tracker, wherever it keeps one. A recorded project had its agent append milestone state here in 117 of 135 commits: the file grew by half, and the rules governing the work changed almost every commit with nothing reviewing them.

## Family build guide

`../KRCompiler/docs/kr-build-instructions.md` is the family build and gate guide
(`../krcompiler/docs/kr-build-instructions.md` in a WSL mirror): how the six trees
are configured and built, the preset names that exist, the gate flags, the
prefixes they install into, which test images the build generates rather than
tracks, and the clean-build procedure. Read it before configuring a build or
running the family gate; it is the entry point for a session that starts one, and
this file carries only what is specific to this repository.

## Plan

<!-- The plan owns the detail; this section owns the gate, because an agent that never opens
     the plan still has to obey it. Name the sections worth reading instead of the whole
     document, and delete this section when the plan retires — a pointer to a file that no
     longer exists is a dangling instruction, and a pointer to a changed status is worse. -->
**Status.** Approved (2026-11-21), against `kr216-plan.md` v0.11.

**Authoritative for.** `kr216-plan.md` — ISA shape, data model, ABI, milestones and acceptance
criteria. Read §1, §12, §14 and §16 before implementing; `kr216-isa.md` (this repo, M1) and
`docs/abi-kr216.md` (in `..\krcompiler`) are the normative documents those sections define.

**Standing constraints.**

- D1–D34 and Q1–Q29 are settled. Changing one takes a new plan revision and, when it touches the
  ABI, an object format or an encoding, an ADR in the repository that owns that contract.
- The encoding baseline is D26's classes and D34's `F0`: a short form exists only as a
  compression of the canonical form, and a new operation claims space in the escape class.
- Compiler-side work lives in `..\krcompiler` (D32); this repository owns the ISA, emulator,
  disassembler, image loader and the integration tests. `krdbg` changes stay upstream in
  `..\krdbg`, where the kr216 adapter is the only kr216 code.

**Tracker.** `kr216-impl.md` owns the milestone checklists, gate records and the running log.
Update it in the same change as the work it describes, and take each log entry's timestamp from
`local-datetime`.

## Definition of done

The repository has the emulator, disassembler, image loader and the conformance suites, so a
change is complete when:

- [ ] Every section, file and decision the changed text cites exists, and the counts the header
      states match the tables (`D1–D34`, `Q1–Q29`).
- [ ] A changed encoding, behaviour or contract is stated in one place and linked from the
      others that need it.
- [ ] Documentation is updated for any change to behaviour, configuration or a public interface.
- [ ] A change that alters the plan carries the next revision row and its date.
- [ ] A review of the change is reported with `BLOCKS` / `FIX-BEFORE` / `ERRATA` labels and
      evidence, in the shape of `.agents/templates/review-report.md`.
- [ ] No secrets, debug output, or unrelated edits in the diff.

The commands are `build.cmd` (Windows, and a wrapper over the preset only), and the Linux
preset trio (`cmake --preset linux-gcc-debug`, `cmake --build --preset linux-gcc-debug`,
`ctest --preset linux-gcc-debug`). The guest rows are off by default: add
`-DKR216_BUILD_GUEST_TESTS=ON` to the configure when the change reaches `src216/`, the runtime
or the guest tests; without it the suite is 27 host tests, not 85. The presenter-backed display is
on by default (`KR216_DISPLAY=ON`, the shared `krc-presenter` package). A run with no `--display`
presents the platform window and the instruction budget defaults to no limit, so a scripted row
passes `--display=null` and an explicit `--max-steps`; `--screenshot` without `--display` is the
other headless form. `-DKR216_DISPLAY=OFF` links no presenter, registers none of the display rows
and is the headless build path for a host that cannot provision the Linux package's SDL2; its
callers pass `--display=null` as well. The emulator's CLI is the family's
`krvm surface 1` surface, parsed through the installed header-only `krc-vmcli` package, and its
`--dump-schema` row needs the golden and JSON schema in `../krcompiler` plus Node for the
validation row; configure with `-DCMAKE_PREFIX_PATH=<prefix>` so `krc-display`, `krc-presenter`
and `krc-vmcli` all come from one install.

## Platform targets

<!-- Generated by `sync.mjs --targets=...`; regenerated on `--update`. The Notes column is
     yours and is preserved. The universal portability rules in AGENTS.md apply whether or
     not anything is listed here. -->
<!-- project:targets:start — generated from .dev-template.json targets; edit the Notes column, not the rows -->
| Target | Architecture | Verified by | Notes (yours — preserved on update) |
|---|---|---|---|
| Windows | x64 | this dev machine, MSVC 19.52.37025 | `scripts/gate-windows.ps1` at `9062f61` + working tree: `windows-msvc-debug` **85/85** with the guest rows and **79/79** with `-DKR216_DISPLAY=OFF`; the host-only configure registers 27. See `kr216-impl.md` §7/§9 |
| Linux | x64 | WSL 2 on this dev machine, GCC 15.2.0 | `linux-gcc-debug` at `9062f61` + working tree: **85/85** from the ext4 mirror, SDL2-backed presenter linked |
| Linux (Raspberry Pi) | ARM64 | BitWhiz (Raspberry Pi 5, Debian 13) over SSH, GCC 14.2.0 | Not re-run since the 2026-12-01 suspension; the last verified row (`92a8716`, 58/58) is stale |

Target-specific notes:

- **Windows:**
  - Long paths beyond 260 characters fail unless long-path support is enabled.
  - Use the language path API even though Windows accepts `/`; the tool that rejects a slash is usually native, not the runtime.
- **Linux:**
  - Filename case is significant here. An import that mismatches on-disk case resolves on Windows and fails here.
- **Linux (Raspberry Pi):**
  - Confirm every native dependency has a prebuilt artifact for ARM64, or document the build-from-source requirement.
  - Do not assume word size, byte order, or the presence of SIMD.
  - No hosted runner here by default: record the machine and the last verified revision, and keep it current.
<!-- project:targets:end -->

## Architecture boundaries

Two source trees, and **the compiler that builds each is the boundary**:

- `src/` — **host** code: the emulator, FPU, memory system, decoder, disassembler, image
  loader, machine-level debug interface and the CLI tools. Built by the host toolchain
  (MSVC on Windows, GCC/Clang in WSL and on BitWhiz) through CMake. It MUST NOT include a
  header from `src216/` and MUST NOT link object code compiled for kr216.
- `src216/` — **guest** code: programs, fixtures and guest-side test scaffolding compiled by
  `krc` with `--target=kr216` and the installed sysroot. It MUST NOT include a host header,
  and it is never added to the CMake host build.
- `tests/` — host-side CTest harness. It reads guest images produced from `src216/`, but it
  is host code.
- The kr216 runtime (`crt0`, libc, exception runtime) is not in either tree: it lives in
  `..\krcompiler\targets\kr216\` (D32). `src216/` is this repository's guest programs only.

The host build excludes `src216/` explicitly and a boundary check rejects a cross-tree
include, so a mistake fails at configure or build rather than becoming a link error or a
guest binary that quietly contains host code.

## Environment

**Readiness.** `.agents/doctor.msvc.ps1` reports `msvc 14.52.37025`, the Windows SDK and
`cmake 4.3.1-msvc1 (developer environment)`; run it before the first build and when a build
cannot find its compiler. It is read-only and exits 2 naming a component that is genuinely absent.

**Build entry point.** `build.cmd [preset]` — resolves the toolchain through `vswhere` and
`vcvars64.bat`, then configures, builds and runs `ctest` for the preset. That resolution is the
readiness check the entry point performs; the doctor is the diagnostic when it fails. It takes no
`arm64` argument; ARM64 is the family gate (`../kr232/scripts/check-family.ps1 -Arm64`). On Linux
the presets are the entry point directly.

**Toolchain.** MSVC 19.52.37029.0 (toolset 14.52.37025, Visual Studio 18 Community) at
`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.52.37025\bin\Hostx64\x64\cl.exe`;
CMake 4.3.1-msvc1 and ctest from that Visual Studio's `Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\`.
Neither is on `PATH` in an ordinary PowerShell or `cmd`. Developer PowerShell for Visual Studio 18
puts `cl.exe`, `cmake` and `ctest` on `PATH` and is the preferred shell; `build.cmd` resolves the
same tools for a plain shell. Found with `vswhere -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64`.

**Verified at** `9062f61` + working tree on Windows and on WSL: `windows-msvc-debug` and
`linux-gcc-debug` are both **85 of 85** with the guest rows enabled, the Windows row is also
**79 of 79** with `-DKR216_DISPLAY=OFF`, and the host-only configure registers 27. ARM64 has not
been re-run since `92a8716`, so that row is stale under the suspension. The gate record and
counts are in `kr216-impl.md` §7/§9; the compiler and krdbg suites are recorded in their own
trackers.

**Install (requires approval).** Nothing beyond the doctor on Windows. WSL has no clang, so
`linux-clang-debug` and `linux-sanitize` are blocked there until it is installed (owner
decision); the GCC row needs no provisioning. BitWhiz needs none either: CMake 3.31.6,
Ninja 1.12.1, GCC 14.2.0.

## Known traps

<!-- Failures that have actually happened here, and the rule that prevents a repeat. -->
- `<trap>` — do `<this>` instead, because `<reason>`.



## WSL builds

A WSL build runs on an ext4 mirror, never on `/mnt/c`. A build under the mount carries
mount paths in its debug data and its file timestamps are too coarse for incremental
work, so the mirror is refreshed with the family tool and the gate runs from there:

    sh ../krcompiler/scripts/kr-mirror.sh kr216
    cd ~/mirrors/kr216 && cmake --preset linux-gcc-debug -DKR216_BUILD_GUEST_TESTS=ON
    cmake --build --preset linux-gcc-debug && ctest --preset linux-gcc-debug

A gate that supports it does this itself when it is started from a `/mnt/c` path: it
prints the mirror it used and re-executes there, and `--in-place` opts out for the
rare case where a mount build is intended. Editing happens on Windows; the mirror is
disposable and is never committed.
