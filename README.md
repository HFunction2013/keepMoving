# keepMoving

A watchdog that actually makes you move the mouse: if the keyboard and mouse
stay idle for the number of seconds you specify, it raises a bugcheck with the
stop code fixed at **0xABCDEF12**.

v2.1.0 ships two x64 release variants. Both load the same minimal kernel driver
that calls `KeBugCheckEx(0xABCDEF12, ...)` in kernel mode; they differ only in
how that driver gets loaded:

| Variant | How the driver is loaded | Third-party vulnerable driver | User-mode fallback |
| --- | --- | --- | --- |
| **BYOVD** | Vendored [GDRVLoader](https://github.com/zer0condition/gdrvloader) bypass clears DSE briefly, loads our driver, restores DSE | Yes (Gigabyte GIO target) | Yes: falls back to `NtRaiseHardError` if the bypass fails |
| **testsigning** | Our own driver, signed with an HFunction2013 self-signed cert, loaded directly via `NtLoadDriver` | No | No: a load failure is reported and the watchdog disarms |

MSVC-built CLI, `start` returns immediately without blocking your terminal,
logs go to a file instead of flooding the console. The watchdog itself does
not touch the screensaver, power policy, or display settings; the loader writes
only temporary service keys that it cleans up itself.

```
keepMoving start 300         # bugcheck after 5 minutes of no mouse/keyboard
keepMoving start 300 --warn  # instead: pop a topmost message box, then disarm
keepMoving query              # how many seconds are left
keepMoving query --watch      # refresh a live countdown line every second
keepMoving stop               # disarm the watchdog
```

> **Warning**: this is a real bugcheck, not a simulation. Unsaved work is
> lost when it fires, Windows writes a dump per your current dump settings
> (defaults to `%SystemRoot%\MEMORY.DMP` when memory allows), and BitLocker
> may trigger a recovery flow. Run `--dry-run` first to confirm the behaviour
> before pointing it at a real machine.

---

## 1. How "no keyboard/mouse activity" is detected

It uses `GetLastInputInfo()`, the user32 API that answers "when was the last
keyboard/mouse input in this session?". It returns a tick count; the program
polls it every 50 ms and subtracts `GetTickCount64()` to get the idle time.

Why this API, mapped to the constraints:

| Requirement | Decision |
| --- | --- |
| Change no system settings | No registry, no screensaver, no power policy — one read-only API |
| No hooks | No hooks installed, no injection, nothing in AV red zones |
| Cover keyboard and mouse | The API counts session-wide input events, not one window's messages |

Known boundaries (don't expect more than it can deliver):

- Covers only the **current session**. Input in another user session on the
  same machine does not count, and vice versa.
- Needs an interactive window station (`WinSta0`). Run it in a non-interactive
  session and `GetLastInputInfo` fails; the program **does not pretend to
  work** — `start` fails outright, the log says why, exit code 5.
- Touch, pen and RDP-injected input all count as input, so "connected via RDP
  but idle" counts as idle.
- Playing a video is not input, so watching a movie without touching the
  mouse will still bugcheck — that is the whole point of the tool.
- **The 49.7-day `GetTickCount` wrap is handled explicitly**: internal timing
  uses `GetTickCount64()` (64-bit, effectively never wraps), and when the 32-bit
  `GetLastInputInfo().dwTime` shows "the current low 32 bits are smaller than
  the last input", the code detects a wrap and reconstructs the idle value
  against the previous window. A machine uptime of 50 days does not misfire.

If on a real machine this API is genuinely unavailable, the program chooses to
**fail loudly** rather than silently degrade.

## 2. How the bugcheck is raised

### 2.1 Common kernel driver

`driver/kmbugcheck.c` is a minimal legacy NT driver. Its `DriverEntry` calls:

```c
KeBugCheckEx(0xABCDEF12, 0, 0, 0, 0x4B4D5645);  /* tag "KMVE" */
```

`KeBugCheckEx` does not return; the machine stops immediately in kernel mode,
which does not depend on the user-mode hard-error path behaving correctly.

### 2.2 BYOVD variant

The driver has no EV certificate, so on stock x64 Windows it cannot load
directly. This variant loads it through the vendored
[GDRVLoader](https://github.com/zer0condition/gdrvloader) bypass (MIT, under
`third_party/gdrvloader`): the loader drops the embedded vulnerable Gigabyte
`gdrv.sys`, uses its arbitrary-memcpy IOCTL to briefly clear `g_CiOptions`,
loads our driver through the service manager, restores `g_CiOptions`, then
unloads and deletes the loader service. Our own driver service key is removed
after load.

**Caveats:**

- Modern Windows ships a **vulnerable-driver blocklist** (HVCI / Microsoft
  recommended block rules) that blocks many known vulnerable drivers, including
  the Gigabyte GIO target. On an updated, hardened machine the bypass will
  fail; the watchdog logs the NTSTATUS and **falls back to the user-mode path**
  (section 2.4).
- The bypass needs an elevated token with `SeLoadDriverPrivilege`.

### 2.3 testsigning variant

This variant does **not** use BYOVD or any third-party vulnerable driver. The
driver is signed with an HFunction2013 self-signed code-signing certificate
(generated in CI; the private key never leaves the runner and is not committed)
and loaded directly with `NtLoadDriver`.

The package ships the public key as `HFunction2013-driver-cert.cer`. The target
machine must trust that cert by one of two routes:

1. **Normal signed mode (recommended for a fixed machine):** import the
   `.cer` into both **Trusted Root Certification Authorities** and **Trusted
   Publishers** (Local Machine store). No boot-config change is needed; the
   driver loads under regular DSE.
2. **Testsigning mode:** enable testsigning (`bcdedit /set testsigning on`,
   reboot) and import the `.cer` to Trusted Publishers. The desktop shows the
   usual test-mode watermark.

In this variant a direct-load failure is **not** followed by any user-mode
bugcheck: the NTSTATUS is logged, the watchdog disarms, and the process exits
with code 7.

**Secure Boot:** when Secure Boot is enabled, testsigning is disabled and a
self-signed driver will not pass DSE unless the public key is enrolled in the
UEFI `db`. On a locked-down machine use the BYOVD variant or enroll the cert
in firmware.

### 2.4 User-mode path (BYOVD fallback only)

When the third "response option" argument of `ntdll!NtRaiseHardError` is
`OptionShutdownSystem` (enum value 6, zero-based in `winnt.h`), the executive
does not show a dialog — it triggers a bugcheck with the given NTSTATUS:

```c
ULONG_PTR params[4] = { idle_ms, limit_ms, interval_sec, 0x4B4D5645 };  /* "KMVE" */
NtRaiseHardError(0xABCDEF12, 4, 0, params, OptionShutdownSystem, &response);
```

The bugcheck screen then shows:

```
Stop code: 0xABCDEF12
```

The four params show up as `(0x..., 0x..., 0x..., 0x...)` — actual idle ms,
limit ms, configured seconds, tag — so you can tell from a dump that this was
keepMoving, not a real hardware fault.

This path needs privileges: the caller's token must be able to enable
`SeShutdownPrivilege` (some configurations also check `SeTcbPrivilege`). The
program **tries both** and logs every step. On failure the watchdog stays armed
and retries in 60 seconds.

So: **run it elevated** (being in the Administrators group per `whoami` is not
enough — you need a truly elevated token). If the log shows
`STATUS_PRIVILEGE_NOT_HELD`, run as SYSTEM (a service or `psexec -s`).
`keepMoving diag` tells you up front whether these privileges are available.

## 3. Usage

```
keepMoving start <seconds> [--dry-run] [--warn] [--quiet]
keepMoving stop [--force]
keepMoving query [--json] [--clear] [--watch]
keepMoving run <seconds> [--dry-run] [--warn]
keepMoving diag
keepMoving crash --confirm
keepMoving version | help
```

- `start`: spawns a detached background worker (`DETACHED_PROCESS`), confirms
  it is up and the state file is written, then returns immediately. Closing
  the terminal or dropping the SSH session does not affect it.
  Intervals accept `30`, `90s`, `5m`, `1h`; range 1 second to 7 days.
- `stop`: signals the worker via a named event and waits up to 10 s; use
  `--force` if it refuses to leave.
- `query`: prints `state / pid / interval / idle / remaining / uptime`.
  `--json` is for scripts. `--watch` refreshes one line in place every second
  (Ctrl+C to quit; note that typing `query` itself counts as keyboard input and
  resets the idle timer, so use `--watch` for long observation).
  `--clear` wipes the previous crash marker.
- `run`: foreground mode, log mirrored to the console, Ctrl+C to stop. Use it
  to tune thresholds, not to stand guard.
- `diag`: version, variant, session id, window station, whether
  `GetLastInputInfo` works, whether `SeShutdown`/`SeTcb` can be held, where the
  data directory is. **Run this first.**
- `crash --confirm`: triggers a bugcheck immediately to verify the whole chain.
  The `--confirm` guard is deliberate.

### Examples

```
> keepMoving diag
keepMoving diagnostics
version        : 2.1.0
variant        : testsigning
session id     : 1
window station : WinSta0
interactive    : yes
GetLastInputInfo: ok (last input 3210 ms ago)
SeShutdownPriv : held
SeTcbPriv      : NOT held - privilege SeTcbPrivilege is not held by this token
...

> keepMoving start 5m
keepMoving: watchdog started (pid=18424, interval=300 s)

> keepMoving query
state     : RUNNING
pid       : 18424
interval  : 300 s
idle      : 42.5 s
remaining : 257.5 s
started   : uptime 00:03:11
mechanism : GetLastInputInfo polling every 50 ms
bugcheck  : 0xABCDEF12 (kernel driver, testsigning variant)
log       : C:\Users\me\AppData\Local\keepMoving\keepMoving.log
```

### Exit codes

| Code | Meaning |
| --- | --- |
| 0 | OK |
| 1 | Bad arguments |
| 2 | A worker is already running |
| 3 | `stop` called with no running worker |
| 4 | Internal error (spawn failed, state file unwritable, etc.) |
| 5 | Cannot observe input (non-interactive window station); refusing to arm |
| 7 | Driver launch / bugcheck call failed (usually missing privilege or untrusted cert) |

## 4. Logging

`%LOCALAPPDATA%\keepMoving\keepMoving.log`, rolling over to `keepMoving.log.1`
above 2 MiB. Every line carries a millisecond timestamp, pid, tid and level, and
every write is `fflush`ed — the last line before the bugcheck must hit disk, or
the log loses its only evidence value.

A `%LOCALAPPDATA%\keepMoving\last-crash.txt` is also written; after a reboot
`query` surfaces it, so you do not have to dig through Event Viewer to find out
why the last crash happened.

`%LOCALAPPDATA%\keepMoving\state.ini` is the worker's identity card (pid,
interval, process creation time, dry-run / warn flags). Process creation time
is cross-checked so a reused pid does not make us believe the old worker is
still alive.

## 5. Design notes: driver, loader, screensaver

**Why a kernel driver at all**: on some machines `NtRaiseHardError` with
`OptionShutdownSystem` returns without stopping the box. Calling
`KeBugCheckEx` from our own driver is the deterministic stop path; it bypasses
whatever made the user-mode call no-op.

**Two load paths**: the BYOVD variant keeps the GDRVLoader bypass for machines
where no signing trust can be established; the testsigning variant trades the
third-party vulnerable driver for a self-signed cert the target machine must
explicitly trust. Pick the one that matches your machine's policy.

**Why not a screensaver**: renaming the exe to `.scr` and pointing
`SCRNSAVE.EXE` at it does get launched when the system thinks it is idle, but
it changes system settings, only gives you the system's own idle judgement
(granularity 1 minute, lives in the power plan), and the screensaver exits on
any keypress — its lifetime is out of your control. As a trigger it is less
clean than one `start`.

**Input detection** still uses `GetLastInputInfo` polling: the driver only
raises the bugcheck; it does not observe input.

## 6. Building

Artifacts are built by GitHub Actions on `windows-latest`. The image ships the
DriverKit VS extension but not the km headers/lib payload, so the job first
installs the matching WDK 26100 (`scripts/install-wdk.ps1`) before compiling the
driver; nothing heavy is compiled locally:

```powershell
# 1) Build the kernel driver with the WDK
./scripts/build-driver.ps1 -Source driver/kmbugcheck.c -Out build/kmbugcheck.sys
# 2) Sign it with the HFunction2013 self-signed cert (exports the public .cer)
./scripts/sign-driver.ps1 -Sys build/kmbugcheck.sys -CertOut build/HFunction2013-driver-cert.cer
# 3) Embed the signed driver blob into src/sys_bytes.h
./scripts/gen-sys-header.ps1 -Out src/sys_bytes.h -Sys build/kmbugcheck.sys
# 4) Build one variant
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DKM_VARIANT=BYOVD
cmake --build build --config Release
```

- Matrix: `BYOVD` + `TESTSIGNING`, both x64. `KM_VARIANT` selects the loader
  path; only the BYOVD build compiles the vendored GDRVLoader sources.
- CRT statically linked (`/MT`); target machines need no VC++ runtime.
- Exe links `user32`, `advapi32`, `ntdll`; the BYOVD build additionally links
  `shlwapi` and pulls the loader sources from the vendored submodule.
- CI runs a `--dry-run` smoke test: `version` / `diag` / `start 120 --dry-run`
  / `query` / a duplicate `start` (must be rejected) / `stop` / `query` again,
  plus a `start 120 --warn` that is stopped before the dialog fires.
  **CI never actually bugchecks**, or the runner would die on the spot.

### Release artifacts

Each tag builds two x64 zips:

- `keepMoving-BYOVD-x64.zip` — `keepMoving-BYOVD-x64.exe`, signed
  `kmbugcheck-BYOVD-x64.sys`, `README.md`.
- `keepMoving-testsigning-x64.zip` — `keepMoving-testsigning-x64.exe`, signed
  `kmbugcheck-testsigning-x64.sys`, `HFunction2013-driver-cert.cer`, `README.md`.

## 7. If `GetLastInputInfo` does not work in your environment

Run `keepMoving diag` and look at the `window station` and `GetLastInputInfo`
lines. Most "it doesn't work" cases come from running in session 0 or in a
container without an interactive window station. Options:

1. **Run it in the user's desktop session** (easiest): an interactive cmd /
   PowerShell, elevated.
2. **Add a raw-input fallback**: create a message-only window,
   `RegisterRawInputDevices` with `RIDEV_INPUTSINK`, and use the `WM_INPUT`
   timestamp as the "last input" time, taking the max with
   `GetLastInputInfo`. Still pure user mode, still no system changes — but it
   only works in a process with a window station, so it cannot rescue case 1.
   Not built into this version; the hook is left in `input.c`.
3. **Kernel driver**: shipped in v2.1.0 (x64) to raise the bugcheck in kernel
   mode; it does not observe input. See section 2.
4. **Screensaver**: it changes system settings; not recommended.

## 8. Layout

```
keepMoving/
├─ CMakeLists.txt
├─ README.md
├─ .github/workflows/build.yml     # windows-latest + WDK/MSVC + Ninja matrix build
├─ driver/kmbugcheck.c              # KeBugCheckEx kernel driver (x64)
├─ scripts/
│  ├─ install-wdk.ps1              # install the WDK km headers/libs in CI
│  ├─ build-driver.ps1             # WDK cl/link build of kmbugcheck.sys
│  ├─ sign-driver.ps1              # HFunction2013 self-signed cert + signtool sign
│  ├─ gen-sys-header.ps1           # embed the .sys blob into sys_bytes.h
│  └─ smoke-test.ps1               # dry-run-only smoke test
├─ third_party/gdrvloader/          # vendored MIT unsigned-driver loader (submodule, BYOVD only)
└─ src/
   ├─ km.h             # shared declarations, constants, exit codes, variant macros
   ├─ main.c           # wmain: command parsing and dispatch
   ├─ worker.c         # watchdog loop, start/stop/query/diag/crash
   ├─ input.c         # GetLastInputInfo wrapper
   ├─ bsod.c          # privilege enablement + NtRaiseHardError
   ├─ driver_launch.c # variant dispatch: BYOVD bridge / direct load
   ├─ direct_loader.c # TESTSIGNING: NtLoadDriver direct load (x64)
   ├─ gdrv_bridge.cpp # extern "C" wrapper around the vendored loader (BYOVD)
   ├─ state.c         # state.ini and last-crash.txt
   ├─ log.c           # timestamped/pid/tid file logging
   └─ util.c          # paths, process liveness, error formatting
```

## 9. Risk, in one line

This program's job is to stop the machine when you stop touching it. It does
exactly that, and by design pollutes nothing: it writes files under its own
directory, calls one read-only input API, and leaves screensaver/power/display
settings alone. The loader writes only temporary service keys it removes
itself. But a bugcheck does destroy unsaved work — run `--dry-run` first, then
`start 5m`.
