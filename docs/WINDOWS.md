# Windows port

The Windows port was developed on the `windows` branch and merged into `main`
on November 14, 2026; the Windows package ships from v0.6.0
([WINDOWS_PACKAGE.md](WINDOWS_PACKAGE.md)). Changes to the SDK go upstream
to ps3recomp, since the build pins an SDK revision; until then they are kept as
`patches/ps3recomp/0002-vulkan-backend-on-windows.patch`.

## Status (November 12, 2026)

**The opening mission plays through on Windows.** On Windows 11 with a Ryzen 5
4600H and a GTX 1650 (the Linux reference machine), built with MSYS2 UCRT64:
data installation, the opening movie with sound, menus, tutorial and STG02 were
completed by hand, with the result screens, a save and the return to the menus.
Audio, a controller (XInput), keyboard and mouse, windowed and borderless
fullscreen (Alt+Enter), internal resolution 1x/2x/4x and FSR 1 work.

The GTK 4 launcher imports the ISO and builds the game on Windows from a
self-contained package that carries its own MSYS2 subset, with PGO profiles and
the licences and source list of everything it carries (stages 5 and 6). It
plays on the laptop's integrated Radeon too (table below). Not done: an
installer, testing on other machines, and a build of this branch on Linux (every change is behind `_WIN32`, `WIN32` or
`__MINGW32__`, and was checked by reading, not by building there).

Performance in STG02 fighting, 60 s windows of the scripted route of
`scripts/perf/bench_combat.py`, alternating builds:

| Build | Average | p95 frame | Worst 5 seconds |
|---|---|---|---|
| 0.6.0 package, built by `--import-only` (November 18, two runs) | 57.7 fps | 21.3 ms | 52.0 fps |
| The same, on the integrated Radeon (two runs) | 55.0 fps | 22.8 ms | 49.7 fps |
| Windows, PGO, built by the launcher from the `--bundle --pgo` package (three runs) | 56.3 fps | 22.5 ms | 46.4 fps |
| The same, on the integrated AMD Radeon (Vega 6 class) instead of the GTX 1650 (three runs) | 46.3 fps | 27.7 ms | 38.5 fps |
| Windows, PGO (three runs) | 52.9 fps | 24.2 ms | 45.4 fps |
| Windows, no PGO (four runs) | 41.9 fps | 32.1 ms | 33.3 fps |
| Linux, PGO (`docs/PERFORMANCE.md`) | 51.3 fps | 22.9 ms | 47.0 fps |

A 13-minute session played by hand on the PGO build averaged 55.2 fps; the
most crowded fights (650-880 draws) ran at 38-44 fps in 5-second windows.

## Building and running

Install [MSYS2](https://www.msys2.org) and, in the **MSYS2 UCRT64** shell:

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-{gcc,clang,lld,cmake,ninja,SDL2,vulkan-headers,glslang,spirv-tools,python,pkgconf}
```

**SDL2, not sdl2-compat.** Since August 2026 MSYS2 installs `sdl2-compat`
(SDL2's API on SDL3) for `SDL2`. Its `SDL_config_windows.h` includes
`sdkddkver.h` before anything sets `_WIN32_WINNT`, which then defaults to
0x0502, and the SDK's `cellPad.c` fails with "call to undeclared function
'GetTickCount64'". The release is built and tested with the real SDL2 2.32.8;
install it from the MSYS2 archive and keep pacman from replacing it:

```bash
curl -LO https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-SDL2-2.32.8-1-any.pkg.tar.zst
pacman -Rdd mingw-w64-ucrt-x86_64-sdl2-compat
pacman -U mingw-w64-ucrt-x86_64-SDL2-2.32.8-1-any.pkg.tar.zst
# /etc/pacman.conf:  IgnorePkg = mingw-w64-ucrt-x86_64-SDL2
```

FFmpeg (and whisper.cpp, one of its dependencies) then list a missing
`mingw-w64-ucrt-x86_64-sdl2` (`pacman -Dk`); they run with the real SDL2.dll.
`scripts/release/build_windows_package.py` follows those dependency names, so
for the package change `mingw-w64-ucrt-x86_64-sdl2` to
`mingw-w64-ucrt-x86_64-SDL2` in their `desc` files under
`/var/lib/pacman/local/`.

**Clock on a computer that also runs Linux.** If Linux keeps the hardware
clock in UTC, Windows reads it as local time and runs hours ahead until it
syncs. Files written before the sync are dated in the future, and a build then
fails with "manifest 'build.ninja' still dirty after 100 tries": reset their
times, and set `RealTimeIsUniversal` on Windows or `timedatectl set-local-rtc 1`
on Linux.

Then follow `docs/BUILD.md` with these differences:

- Clone and patch with `core.autocrlf=false` (Git for Windows defaults to
  `true`, and the SDK patches then do not apply): `git -c core.autocrlf=false
  clone ...`, and set it in the port's checkout too.
- Decrypt the EBOOT with the official RPCS3 Windows build of the commit in
  `packaging/linux/rpcs3.json`, `rpcs3-v0.0.43-20370-0b0fa082_win64_msvc.7z`
  (SHA-256 `2fc3324b15fb979b6ec6b578b3c695b03e369888dffea34d91b5ae3e4f08cead`):
  `rpcs3.exe --allow-any-location --headless --decrypt game/PS3_GAME/USRDIR/EBOOT.BIN`,
  and `--installfw` with the disc's `PS3UPDAT.PUP` for the codecs. Extract the
  ISO with 7-Zip; its "Headers Error" on these UDF images is expected.
- Build with the Windows preset; each lifted chunk takes up to 1.5 GB to
  compile, hence 3 jobs on 16 GB:

```bash
cmake --preset windows-vulkan
cmake --build --preset windows-vulkan
```

- Run from the UCRT64 shell (the executable uses its DLLs), with `ffmpeg.exe`
  and `ffprobe.exe` on `PATH` for the movies:

```bash
export PS3_VFS_ROOT="$(cygpath -m "$PWD")/game" PS3_GAMEDATA_ROOT="$(cygpath -m "$PWD")/gamedata" \
       PS3_DEV_FLASH="$(cygpath -m "$PWD")/firmware/dev_flash" \
       PS3RECOMP_VK_GUEST_PROGRAMS=1 PS3RECOMP_VK_WINDOW=1 PORT_GCM_EXPAND_BUFFERS=0
./build-windows/kamenriderbattridewarsport.exe "$(cygpath -m "$PWD")/game/EBOOT.ELF"
```

Paths are passed with `/`: the runner derives the VFS root from the EBOOT path.
Do not stop the game during its first data installation: the half-installed
data then fails with `BROKEN_EXIT_GAMEDATA` (the title screen, and nothing
more); delete `game/game/BLJS10220DATA` and start again. The launcher does this
itself: the game writes `nativePS/system/BLJS10220DATA.start` there before
installing and `.installed` after, and a folder without `.installed` is removed
before the game starts.

**PGO and the benchmark:** `scripts/perf/pgo_train.py` and `scripts/perf/bench_combat.py`
run on Windows from the UCRT64 shell, with ffmpeg on `PATH` (no per-thread CPU,
`--pin` or `--stacks` there: they read `/proc`):

```bash
# a package stage first (build_windows_package.py), then the importer's layout:
python scripts/perf/pgo_tree.py --stage <stage> --root C:/pgo060
cmake -S C:/pgo060/port -B C:/pgo060/build -G Ninja -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS_DEBUG=-O2 \
  -DCMAKE_CXX_FLAGS_DEBUG=-O2 -DPORT_ENABLE_SPU=ON -DPS3RECOMP_RSX_VULKAN=ON \
  -DPORT_MARCH=native -DPS3RECOMP_DIR=<stage>/usr/share/battride/ps3recomp \
  -DPython3_EXECUTABLE=$(which python) -DPORT_PGO=generate -DPORT_PGO_DIR=C:/pgo060/pgo
cmake --build C:/pgo060/build -j 2
python scripts/perf/pgo_train.py --build C:/pgo060/build
cmake -S C:/pgo060/port -B C:/pgo060/build -DPORT_PGO=use -DPORT_PGO_DIR=C:/pgo060/pgo-use  # a copy of pgo
cmake --build C:/pgo060/build -j 3
python scripts/perf/bench_combat.py --binary C:/pgo060/build/kamenriderbattridewarsport.exe --runs 3
```

Train in that layout, not in the repository: PGO builds compile with the
tree's paths relative to the build directory (`scripts/build/pgo_relpaths.py`),
and the launcher's build has its sources in `<work>/port` and builds in
`<work>/build`; profiles trained elsewhere only partly apply there
([APPIMAGE.md](APPIMAGE.md), "Optimization profiles"). The configure options
are the importer's (`packaging/importer.py`, `build_runner`).

A training session ends with Ctrl+Break to the game's process group, which the
training build takes as `SIGTERM` (`SIGBREAK` in `main.cpp`). MinGW GCC
compares `-fprofile-prefix-path` with the working directory as Windows spells
it (`C:\...`), so CMake passes the build directory in that form there; with `/`
the whole absolute path stayed in the `.gcda` names (`pgo/C~/Users/...`) and
the profiles applied only in the directory that made them. Pass them to
`scripts/release/build_windows_package.py --pgo` to ship them; the launcher's build
then uses them. Profiles trained before the sources moved into `port/` carry
the old object names; `scripts/perf/move_profiles.py <dir>` renames them (done
for `build-pgo/pgo-win`: all six of the port's C++ files found their profile).

## What was changed, and why

| Problem on Windows | Change |
|---|---|
| `PS3RECOMP_RSX_VULKAN` was Linux-only; SDL2 was linked only off Windows | SDK patch 0002: Vulkan on Windows, SDL2 pad and audio backends, pthreads |
| The D3D12 draw path linked into a Vulkan build | `rsx_live_draw.c` stubs, as off Windows (patch 0002) |
| `cellPad.c` called the XInput-only keyboard poll on every Windows build | Guarded by `PAD_BACKEND_XINPUT` (patch 0002) |
| `main.cpp` picked D3D12 on any Windows build | D3D12 only without `PS3RECOMP_RSX_VULKAN` |
| `dlopen("libvulkan.so.1")` | `vulkan-1.dll` through SDL's loader |
| SAIL decoder over `posix_spawn`, `poll`, `waitpid` | `CreateProcess`, anonymous pipes and `PeekNamedPipe`; the program is looked up on `PATH` only, as `posix_spawnp` does |
| `pread` | `ReadFile` at an offset, restoring the file position |
| MSVC `__try`/`__except` in the sampler | `ReadProcessMemory` under MinGW |
| Every other audio block silent: WASAPI drains SDL's queue a device period (about two blocks) at a time, so the mixer ran in bursts and the guest woke for one block of two | The port's mixer (`audio_bridge.c`) on Windows too, spaced by the clock |
| No sound in most boots, and the opening movie never ended (a black screen): `cellSurMixerStart` reads the notify queue key that `_cellsurMixerMain` stores, with nothing ordering the two, and the Windows thread often started too late, so key 0 was registered | Patch 0002: the creator of `_cellsurMixerMain` waits until it first blocks (at most 1 s) |
| Controllers gave only their triggers: SDL's RawInput driver gets buttons and sticks as window messages it did not receive here | `SDL_JOYSTICK_RAWINPUT=0` (XInput driver) unless set |
| Lifted chunks exceed COFF's section limit | `-Wa,-mbig-obj` |

## Stages

### 0. Setup: done

MSYS2 UCRT64 on the reference laptop (no Wine cross-build was needed).

### 1. Configure and link: done

- [x] The executable runs outside the UCRT64 shell: the launcher copies the
  DLLs it imports beside it (stage 5).

### 2. First boot: done

- [x] `long` and `off_t` (32-bit on Windows) audited in the bridges and the
  SDK's file code: `pread` was the only fix. Game reads seek with
  `_fseeki64`/`_ftelli64`; the remaining `long` sizes and positions are the
  EBOOT and debug-only logging, and the largest disc file is 339 MB.

### 3. Playable: done, except

- [x] Data installation (21,107 files identical to the disc), movies (played,
  ended, skipped; 6,533,120 audio samples per channel as in `docs/SAIL.md`),
  saves, keyboard and mouse, XInput controller, display modes, FSR, internal
  resolution.
- [x] STG02 completed by hand.
- [x] A session longer than 30 minutes (2026-12-07): the player's build of the
  0.6.1 package (compiled by the launcher on 03/12), GTX 1650, 33 minutes in
  all, 31 of them fighting in STG02 under `bench_combat.py --seconds 1860`
  (scripted attacks, tutorials closed) until the mission ended. No crash or
  stall; 58.1 fps, worst 5 s 43.6, p95 20.9 ms, 1,137 of about 108,000 frames
  over 33 ms, the longest 80 ms (the 0.5-0.8 s frames were loading, before
  the fight). By five minutes: 58.7, 53.5 (the crowded first wave, up to 962
  draws), then 58.6 and 59.2 fps for 20 minutes. No growth: private memory
  949 MB at 3.5 min and 951.5 MB at 32 min, handles about 3,556, 47 threads
  (sampled every 30 s).
- [x] Exclusive fullscreen (`PORT_DISPLAY_MODE=fullscreen`), STG02 bench plus
  scripted Alt+Tab away and back, on the RTX 4060 laptop:
  - Desktop size (1920x1080): the log says "exclusive fullscreen", the
    swapchain is 1920x1080, Alt+Tab minimizes the game (swapchain released),
    Alt+Tab back restores it and the picture comes back. The bench finished at
    55.5 fps, worst 5 s 49.0.
  - `PORT_DISPLAY_SIZE=1280x720`: the display switches to 1280x720 and the
    swapchain follows. Here the mode switch left focus on another window at
    start, so the scripted Alt+Tab ran in reverse (back to the game, then away),
    but the game survived the same minimize and restore, and the desktop went
    back to 1920x1080 when it lost focus. The bench finished at 57.2 fps,
    worst 5 s 52.2.

### 4. Performance: mostly done

- [x] `store_wrap.c`, `port_ppu_memory.h` and `ppu_native.cpp` on MinGW (GNU ld
  takes `--wrap` and the weak alias). Three pairs: 43.8 against 41.0 fps, worst
  5 s 34.4 against 31.2. `PORT_PPU_NATIVE=check`: two million calls, no mismatch.
- [x] PGO trained on Windows (table above).
- [x] Thread pinning ported (`SetThreadAffinityMask`), but **opt-in**
  (`PORT_THREAD_PIN=1`): no clear gain over the Windows scheduler in three pairs.
- [x] Buffered logging measured and rejected: no difference.
- [ ] A hitch of about one second in the most crowded fight seen so far (945 ms
  at 1,027 draws), cause not found; shader compilation on first use is a
  suspect, not confirmed.
- [ ] The heaviest fights, 38-44 fps against about 45 on Linux.
- [x] The guest memory base as a constant (`PORT_VM_FIXED`, adopted on Linux)
  measured on Windows: a tie in three pairs (57.4 against 57.6 fps, worst 5 s
  53.2 against 53.4), executable 7 MB larger; not adopted
  ([PERFORMANCE.md](PERFORMANCE.md)).
- [x] `bench_combat.py` and `pgo_train.py` run on Windows (one benchmark run
  and one training session checked).
- [x] The `PORT_PROFILE` sampler, ported (2026-12-03): a thread samples the
  busy threads by suspending them; `scripts/perf/win_profile.py` summarizes
  runTaskMain ([PERFORMANCE.md](PERFORMANCE.md), "runTaskMain on Windows").
- [x] A user-space `sys_lwmutex` (`WaitOnAddress` only when contended), the
  6% of runTaskMain that the sampler found in lwmutex kernel calls: the calls
  went to about 0.02%, the frame rate tied in three pairs (58.0 against 57.9
  fps, worst 5 s 53.3 against 53.8); not adopted (commit b62a822, reverted).
- [x] Huge pages for the code: not ported, by decision. On Linux they gave
  50.8 against 49.9 fps, within run-to-run noise (PERFORMANCE.md, "Huge
  pages"). Windows has no transparent huge pages: `MEM_LARGE_PAGES` needs the
  "Lock pages in memory" right (`SeLockMemoryPrivilege`), which an
  administrator must grant to the account in the security policy, followed by
  a new sign-in. And the code is part of the `.exe` image, which cannot be
  remapped in place as `mremap` does on Linux, so the translated code would
  have to be copied and relocated. That is a system security change for every
  player, for a gain within the noise.

### 5. Launcher and importer: done

The launcher keeps its GTK 4 / libadwaita interface (MSYS2's `gtk4`,
`libadwaita` and `python-gobject`). `scripts/release/build_windows_package.py` assembles
the AppImage's layout for Windows, and the launcher, run from that package,
imported the ISO and built the game end to end (42 minutes, 2 jobs); the built
game then started with a plain Windows `PATH`. `tests/test_importer.py` passes
there.

- [x] RPCS3 for Windows (`packaging/windows/rpcs3-windows.json`): downloaded and
  SHA-256 checked, unpacked with 7-Zip, run portable (its `dev_flash` beside
  `rpcs3.exe`).
- [x] `7z.exe`, `ffmpeg.exe` and `ffprobe.exe` from the package; 7-Zip lists
  disc paths with `\`, turned back into `/`.
- [x] CPU check and identity via `IsProcessorFeaturePresent` and the registry;
  build jobs from `GlobalMemoryStatusEx`.
- [x] Data in `%LOCALAPPDATA%\battride-war-port`, settings in
  `%APPDATA%\battride-war-port`; the file manager is Explorer.
- [x] Tools in a process group of their own without a console window; Stop
  ends the whole tree (`taskkill /T`). No `patchelf`: the toolchain DLLs the game
  imports (found with `objdump -p`, never `vulkan-1.dll`) are copied beside
  `runner\game-runner.exe`.
- [x] `graphics-probe.exe`.
- [x] Paths: without long path support, Windows stops at 260 characters and the
  build nests about 155 below the data folder (the SPU generator's stage folders
  carry a 64-character hash), so the data folder may have at most 100: the
  launcher says so before starting, and its temporary folders have short names.
- [x] The build identity hashes the sources' paths with `/`, so MSYS2's Python
  and the Windows one agree and a built game is not rebuilt for nothing.
- [x] Self-contained package: `build_windows_package.py --bundle` copies the
  MSYS2 UCRT64 packages the build and the launcher need (compilers, CMake, Ninja,
  SDL2, glslang, Python with capstone, pycryptodome and PyGObject, GTK 4,
  libadwaita and its icons, FFmpeg) with every dependency pacman lists, without
  documentation and locales, into `usr/toolchain/ucrt64`: 176 packages, 28,683
  files, 2.8 GB in all. With a plain Windows `PATH` the launcher loaded no DLL
  from `C:\msys64`, `--check` passed, and Install & Play imported, built and
  started the game. Without `--bundle`, `--python` points the package at this
  computer's MSYS2.
- [x] An interrupted first data installation is cleared before the next
  start (above).
- [x] Stop during the import, with the bundled package (`Runner.stop`, as the
  button, 8 s into the ISO extraction): the import ended in 1.3 s, no 7-Zip
  process or temporary folder remained, only the verified RPCS3 in `tools/`,
  which the next import reused; that import ran to the end in 88 s.
- [x] PGO profiles in the package (`--pgo`), as in the AppImage: flat names,
  the SDK's path replaced by a neutral one that the importer renames to the
  player's SDK copy (`C:` as `C_`, as CMake names the objects).
- [x] Graphics card choice (Settings, Rendering): Automatic, the game's own
  pick of the first dedicated GPU, or a GPU by name, which the launcher turns
  into `PS3RECOMP_VK_DEVICE` in the order `graphics-probe` lists them before
  each start (a name survives a driver changing Vulkan's order).
- [x] MangoHud and GameMode are hidden (Linux tools), by decision: Windows has
  no per-program equivalent to start the game through. Its own Game Mode is a
  system setting, on by default, and the frame-rate overlays of the GPU drivers
  and of the Xbox Game Bar work without the launcher.

### 6. Packaging and licences: mostly done

- [x] Every bundled binary is an MSYS2 package at a recorded version
  (`usr/toolchain/packages.json`: name, version, source package, licence),
  except 7-Zip. FFmpeg is MSYS2's too, not a static third-party build: it
  decodes the game's movie to exactly the same pixels as Gyan's 9.0.2 build,
  and its sources come from the same place. Each package's licence files are
  kept (`share/licenses`), 7-Zip's in `usr/share/licenses/7zip`.
- [x] `scripts/release/collect_windows_sources.py` gathers the corresponding source:
  the MSYS2 source package of each bundled version from repo.msys2.org, and
  7-Zip's from its author's GitHub releases. `--check` found all 166 (2.3 GB).
  `THIRD_PARTY_NOTICES.md` has a Windows section.
- [x] The package works from a folder of at most 130 characters (the deepest
  file is 124 below it; Windows stops at 260); the build says so first.
- [x] Portable zip of the `--bundle` package, and the player's guide with
  SmartScreen, Defender and Smart App Control: `docs/WINDOWS_PACKAGE.md`.
- [x] An installer (`scripts/release/build_windows_installer.py`, Inno Setup
  6.7.3, 307 MB): per user, no administrator, path checked before copying,
  updates in place, uninstall that asks about the data folder. Tested end to
  end in [PLANO0.6.1.md](PLANO0.6.1.md) (W1, W3); its icon on 2026-12-07; the launcher window and its taskbar button show it too (2026-12-08: the SVG in `usr/share/icons`, and the shortcuts' AppUserModelID).
- [x] Trimming the package (2026-12-07/08, `build_windows_package.py`): static
  and import libraries only from the packages the game's build links (crt,
  GCC's, SDL2, glslang, SPIRV-Tools, Vulkan's), and no programs that nothing
  runs (ctest, cpack, GTK demos, sqlite and gstreamer tools, rsvg-convert,
  cstool): 740 MB left out, the 0.6.1 stage from 1.9 GB to 1,228 MB. Checked
  from that stage: `launcher.py --check`; `--import-only` from the ISO into a
  new data folder (import, translation, build with 3 jobs in 23 min, 0 files
  without a profile); the built game with only the package's tools on `PATH`,
  STG02 60 s: 57.7 fps, worst 5 s 53.0, p95 20.7 ms, as the full package's.
- [x] Second pass (2026-12-08): no `lld` (clang links with binutils' `ld`), no
  `libclang.dll` (no program imports it), no `cc1.exe` (the C compiler is
  clang) or `lto1.exe` (no `-flto`), only `clang`, `g++` and `gcc` of the
  compiler drivers (no prefixed copies, other clang tools or gcov), headers only
  from the linked packages, none of the Windows umbrella import libraries
  (onecore, windowsapp...), no Tcl/Tk (only tkinter used them), no Vulkan XML
  registry or terminfo: 990 MB left out in all, the stage from 1,228 to 923 MB
  (121 packages, 11,252 files). Checked as before, with only the Windows folders
  on `PATH`: `--check`, `--import-only` from the ISO into a new data folder
  (build with 2 jobs in 29 min, the same profile warnings as the previous
  stage), the launcher window, and STG02 60 s: 57.9 fps, worst 5 s 53.8.
- [x] Third pass: no second copies of binutils (`x86_64-w64-mingw32/bin`; GCC
  uses those in `bin/`) and no GStreamer plugins: the stage at 901 MB. Its
  installer is 150 MB (was 307), installed over the W3 test install
  (folder with spaces and accents, 13,513 files: the stage's plus the icon
  and the uninstaller). From that installed copy, with only the Windows
  folders on `PATH`: `--check`, import and build from the ISO in 28 min (2
  jobs, the same profile warnings), STG02 60 s at 57.3 fps, worst 5 s 53.8.
- [x] Keyboard: Tab and Shift+Tab move the focus (ring shown), the arrows and
  Enter switch the five pages (Windows package).
- [ ] Still possible: one compiler for both languages (needs C profiles from
  GCC). Not tested: switching pages during an import, and the taskbar
  grouping under the installed shortcut.

### 7. Test matrix and beta: started

- [x] Dual-GPU laptop: the integrated Radeon chosen with `PS3RECOMP_VK_DEVICE=0`
  ran the benchmark at 46.3 fps (the GTX 1650: 56.3).
- [ ] Windows 10; other NVIDIA, AMD and Intel GPUs; other computers' build time.
- GitHub Actions (windows-latest + MSYS2) for the SDK and its tests only: the
  lifted code comes from the game and is not public.
- Milestone: Windows beta release.

## Main risks

- The Linux build of this branch has not been run.
- The `_cellsurMixerMain` ordering is not guaranteed on Linux either; it has not
  been seen to fail there, and the Linux code was left unchanged.
- Size of the bundled toolchain and build time with Defender active.
