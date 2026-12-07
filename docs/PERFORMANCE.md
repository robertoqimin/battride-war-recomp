# Performance measurement and tuning

Use the same SDK, CPU, save copy, mission, camera, input sequence, window size,
and capture settings for comparisons. Run one game process at a time. Compare
several alternating runs: the number and behavior of enemies are not deterministic.
Do not compare menus or video playback with combat.

## Frame intervals and CPU samples

```bash
PORT_FRAME_TIMES=/tmp/combat.csv PORT_PROFILE=/tmp/combat.samples ./scripts/run-vulkan.sh
python3 scripts/perf/frame_report.py /tmp/combat.csv --start 180 --end 240
```

The CSV records monotonic **guest frame completion intervals**, after the frame
is handed to Vulkan. It does not measure scanout, GPU execution time, or input
latency. It is buffered and flushed every 60 frames; an abrupt stop can lose the
last partial buffer. Select only the combat window, excluding loads and menus.
The report gives average FPS, median/p95/p99 and maximum interval, and the count
of frames over the 30 FPS budget. Captures and CPU sampling add overhead; use
identical settings on both sides, then check a run without them.

`PORT_PROFILE_HZ` controls the existing CPU sampler (default 1000). Each line is
`<thread id> <address> <caller>`; the last field is the first of the top 32
stack words that points into the executable's code (0 if none), usually the
return address into the caller, also for samples inside libc or the vDSO. It
attributes memory-helper and clock-read samples to the code that made them. Symbolize against `nm -n` output from the exact executable tested.
The process CPU-time timer delivers at most about one sample per millisecond
for the whole process, so samples are shares, not per-thread CPU time; read
`/proc/<pid>/task/*/stat` to see which thread is saturated.
Samples in shared libraries need their loaded address mappings; do not attribute
them to the last executable symbol. CPU samples locate candidates; they do not
by themselves prove that an optimization improves frame pacing.

## Huge pages

On Linux the runner copies the 2 MB-aligned part of its code segment (about 92
MiB, mostly translated PPU code) into anonymous transparent huge pages at
startup and moves them over the original mapping, so the busy PPU thread misses
the instruction TLB less often. Addresses and bytes are unchanged; profiles and
symbols still match. It needs THP in `madvise` or `always` mode
(`/sys/kernel/mm/transparent_hugepage/enabled`); check `AnonHugePages` of the
`r-xp` mapping in `/proc/<pid>/smaps`. `PORT_HUGEPAGES=0` disables it.

Measured in STG02 combat on a Ryzen 5 4600H (`bench.py`-style 60-second windows,
alternating runs): code huge pages 50.8 fps against 49.9 without (three and
five runs), within run-to-run noise. Huge pages for the guest memory arena were
tried and rejected: 45.7 fps over six runs, with twice the frames over 33 ms.

## Guest lwmutex waits

Every guest `sys_lwmutex_lock`/`trylock` starts with a zero-timeout
`WaitForSingleObject` on the mutex's semaphore. The SDK's Win32 layer read the
monotonic clock twice per call, though only waitable timers depend on it; in
crowded combat the `[vdso]` clock reads were about 6.5% of the busy PPU thread.
`sync_bridge.c` compiles the SDK's `win32_compat.c` unchanged except for that
function, which now reads the clock only for timers and bounded waits.

Measured in STG02 combat on a Ryzen 5 4600H, four alternating runs each: 46.6
against 46.4 fps average, p95 28.7 against 30.2 ms, frames over 33 ms 17
against 52 (ranges 10-23 and 43-61), worst five seconds 35.0 against 32.3 fps.
The average barely moves; the dips in the busiest moments shrink.

The audio SPU thread (about 45% of a core) is not the limit on that machine:
its interpreted remainder was 1.2% of its samples, so translating the last
interpreted entries was not pursued.

## Vulkan changes

- Identical VS/PS constant blocks retain their batch UBO slice.
- Pipeline binds are skipped when the pipeline is already bound. Command buffer
  resets invalidate this cache; video and fallback draws use the same binder.
- Identical resolved image views, samplers, UBO slices, and layout reuse the last
  immutable descriptor set within the same batch generation. Pool resets prevent
  stale reuse. Texture uploads do not change a view's identity.
- Adjacent draws with the same framebuffer/render pass can share a pass. Generic
  operations and submission close it before copies, uploads, clears, or snapshots.
  `PORT_VK_MERGE_PASSES=0` restores separate passes for comparison.

Texture content detection remains unchanged: no additional skipped hashes or
approximate dirty tracking were introduced. Such changes need evidence that
hashing is expensive and a reliable way to observe all guest writes.

## Profiled CPU paths

The initial 60-second crowded STG02 run measured about 24.4 FPS. Its CPU
samples put roughly 43% of process CPU in the busy PPU thread, 25% in the FIFO
thread, and 23% in the audio SPU thread. These are sampling shares, not frame
budgets. PPU memory helpers and `func_004B5120` were prominent; vertex decoding
was 16.5% of the FIFO thread's samples. Texture hashes together were about 2.7%
of that thread, so their detection policy was preserved.

`PORT_HOT_PPU_O3` selects O3 only for generated PPU chunk 029, which contains
that tree traversal function. Disable it for comparison with
`cmake --preset linux-vulkan -DPORT_HOT_PPU_O3=OFF`, then rebuild. Other PPU
chunks keep the existing preset optimization. No fast-math is enabled.

`rsx_vertex_bridge.c` has exact four-component SSE4.1 paths for float, UNORM8,
and UINT8 attributes; other formats and component counts retain SDK behavior.
`bash tests/test_vertex_decode.sh` compares 5.4 million decodes with the SDK.
`rsx_vertex_fetch_many` picks each attribute's format once and decodes the
common ones (float, half, UNORM8/UINT8 x4, CMP32, SNORM16) inline instead of
calling `rsx_vertex_decode_element` per vertex; the same test checks the batch
path against single decodes. In real fighting it is neutral (59.0 against
59.2 fps, worst five seconds 54.9 against 54.7, p95 19.4 against 19.8 ms): it
speeds the frame clock thread, and `runTaskMain` sets the frame rate.

## Guarded PPU memory paths

The manual crowd profile collected 16,806 samples over 30 seconds. On the busy
PPU thread (96.4% of one logical CPU in a five-second observation), read32,
write64, and write32 helpers represented 9.2%, 8.6%, and 8.0% of that thread's
samples. The tree traversal function accounted for 5.7%; its earlier 26.9%
figure came from a much shorter, different interval and is not representative
of every combat scene. Percentages are self samples, not inclusive call costs.

`include/port_ppu_memory.h` is force-included only in profiled generated chunks
015, 017, 021, 029 and 030. It does not modify generated files or the SDK:

- Existing inline reads are forced inline, keeping their original predicates
  and fallback for diagnostics, low addresses, raw SPU windows, reference-word
  polling and memory bounds.
- Aligned ordinary 1/2/4/8-byte writes use big-endian relaxed atomic stores when
  no store diagnostic or SPU reservation applies. Aligned accesses cannot cross
  a 128-byte reservation line.
- Reserved lines always delegate to the original accessor, retaining its lock,
  notification and wakeup behavior. Unaligned, low/null, raw SPU/MMIO, out-of-range
  and diagnostic accesses also delegate. Dynamic barrier watches and null-sweep
  diagnostics are checked on every fast-path candidate.

Use `PORT_PPU_MEMORY_SLOW=1 ./scripts/run-vulkan.sh` to disable the new inline **stores**
at startup. To restore both the original read and write compilation paths,
configure `-DPORT_PPU_FAST_MEMORY=OFF` and rebuild. The cache variable
`PORT_PPU_FAST_MEMORY_CHUNKS` controls the selected generated chunks. Windows
retains the existing accessors. These changes require a new manual performance
comparison; unit tests do not establish an FPS gain. Inlining moves CPU samples
from helper symbols into their guest callers, so a lower helper percentage
alone is not evidence of reduced CPU time.

Widening the list was measured and rejected (STG02 combat, Ryzen 5 4600H, four
alternating runs each against the five-chunk build): adding the next twelve
chunks by heavy-combat samples (001, 009-011, 013, 016, 018, 020, 024, 026-028)
gave 46.7 against 45.9 fps but twice the frames over 33 ms (110 against 55),
with a 27 MB larger executable; adding only 013, 020 and 028 gave 46.0 against
45.9 fps and more frames over 33 ms (71 against 48). Combat on that machine is
limited by the busy PPU thread at 98% of a core; the inlined helpers do not
shorten it measurably beyond the original chunks.

```bash
bash tests/test_ppu_memory.sh
CXX=clang++ SANITIZE=1 bash tests/test_ppu_memory.sh
```

The regression checks 300,000 mixed-width memory round trips, byte equivalence,
unaligned and truncated addresses, bounds and diagnostic fallbacks, and the
actual SDK's reservation invalidation/wakeup implementation. ASan/UBSan are
available through Clang on the development system; its GCC ASan runtime is
currently unavailable. The fixture verifies routing to the existing slow
accessors; it does not emulate every MMIO device or every diagnostic.

## Optional GCC PGO

PGO is disabled by default. It applies to GCC C++ (translated PPU and harness),
not the clang C runtime. Use the same build directory and unchanged source/object
paths for training and use:

```bash
cmake --preset linux-vulkan -DPORT_PGO=generate
cmake --build --preset linux-vulkan
# Train on representative gameplay, then exit normally to write GCC .gcda files.
cmake --preset linux-vulkan -DPORT_PGO=use
cmake --build --preset linux-vulkan
# Repeat the same benchmark and compare with the ordinary build.
```

Do not use a forced kill as a training shutdown. GCC writes profiles at a normal
exit, which the runner does not reliably reach, so a training build writes them
on SIGTERM or SIGINT (`kill <pid>` or Ctrl+C) and exits. PGO is experimental and
is not enabled in the validated default build.
Configuration rejects use mode if no .gcda files exist. Investigate missing-profile
or mismatched-profile compiler diagnostics before claiming a trained build.
Measured on a Ryzen 5 4600H with GCC 16, trained on two runs of the STG02
benchmark below (boot, menus and 60 s of combat, each ending with SIGTERM; the
instrumented build runs at about 7 fps): over four alternating 60-second combat
runs against the same source without PGO, 51.3 against 47.2 fps, p95 22.9
against 28.0 ms, frames over 33 ms 4 against 24, worst five seconds 47.0
against 35.2 fps. In a different scripted fight (walking into new groups),
frames with 550-800 draws ran at 50.6 against 36.5 fps. The profiles come from
running the title's translated code: keep them private like the generated
sources, and note that `.gcda` files only match the GCC version that made them.

`PORT_PGO_DIR` chooses the private profile directory (default: build directory/pgo).
Restore the normal build with `-DPORT_PGO=off`. Native CPU builds may not run on
older CPUs; choose `PORT_MARCH` for the intended target when distributing binaries.

## Combat benchmark and the frame's critical path (2026-10-25)

`scripts/perf/bench_combat.py --binary <game> --runs 3` plays the scripted route into STG02 and measures 60 s of fighting: average fps, p95/p99, frames over 16.7/33 ms, 1% low, worst 5 s, per-thread CPU (guest thread names from the log) and the draw-count range of the window. Run-to-run spread of the average is about ±3 fps, so compare builds with interleaved A/B runs (A, B, A, B, ...). Two traps it now avoids: the tutorial prompt pauses the first fight (identical draw counts in every `[fstat]` line), and the scripted menus sometimes stall (the run is retried). `pgo_train.py` has the same fixes and SIGKILLs a stalled attempt so it writes no profile.

The game runs on wall-clock time (opening logos 20.2 s at 60 fps, 20.9 s with `PORT_FPS_LIMIT=20`) and caps itself at 60 fps. A `PS3_FTRACE` timeline shows each frame as the FIFO walker (`frame_clock`) processing the frame's commands (~12.5 ms), then the guest main thread working ~5.6 ms after the frame's fence. In frames over 20 ms the walker stays at ~13 ms and the main thread grows to ~10.5 ms, mostly building the command list (`func_005B2930`, chunk 020). `PORT_ENG_PROFILE=1` times `sink_end`'s parts per frame.

Adopted (Ryzen 5 4600H, GTX 1650; average fighting fps 48 -> 58, worst 5 s 45 -> 47): busy threads on physical cores of their own (`thread_affinity.c`), two colour targets per guest address (the shadow pass and the scene shared address 0 and recreated two images a frame), faster vertex remap/fetch and index reads, a word-wise vertex-program hash, and the guarded fast store for every translated store (`store_wrap.c`).

Measured and rejected: GameMode (no change; amd-pstate already boosts), C runtime at `-O3`, 1 us timer slack, a shorter fence publication gap, inline fast memory in chunks 016/020, profiles retrained on fighting, and GCC 12.3 with its own profiles (58.2 against 58.4 fps).

## The frame clock thread (2026-10-28)

CPU samples of the `frame_clock` thread (FIFO walk, draw engine and Vulkan; about 68% of a core) in STG02 combat, by group: vertex fetch and decode ~22% (`rsx_vertex_decode_element` alone 11%), the FIFO walk and method dispatch ~21%, analysis of the guest fragment program ~12%, texture hashes and lookups ~11%, the NVIDIA driver ~6%. The executable is PIE: subtract its load address (from `/proc/<pid>/maps`) from the sampled addresses before looking them up with `nm`.

`PORT_ENG_PROFILE=1` reads the clock several times per draw. When the kernel has fallen back to the HPET clock source (`/sys/devices/system/clocksource/clocksource0/current_clocksource`; it does so when it finds the TSC unstable at boot), those reads alone dropped combat to about 35 fps; use the sampler there instead.

Fragment program memo (`rsx_engine_bridge.c`): every draw used to walk its fragment program five times (size, structural hash, sampled, gamma and expand units) and clear the 32 KB inline-constant block twice. A program is now analysed once per address and reused while its instruction blocks are unchanged; its inline constants are read again on every draw, since titles patch them in place. `PORT_FP_MEMO=0` turns it off; `PORT_FP_MEMO=check` recomputes every hit with the SDK functions (3.3 million hits, no mismatch, over boot, menus and combat). Three interleaved pairs: 58.3 against 57.0 fps, frames over 16.7 ms 1,696 against 2,782, p95 20.9 against 21.6 ms, worst five seconds 46.4 against 46.1 fps.

A second tutorial prompt pauses the first fight 15-30 s in, and until 2026-10-28 the benchmark only dismissed the first one: 32-49 s of each 60-second window were then a still screen at the game's own 60 fps cap (same draw count in every `[fstat]` line). The averages measured that way, including the ~58 fps above, are mostly that screen. The benchmark now presses START (or CIRCLE) when four `[fstat]` lines in a row show the same draw count, computes its statistics over the moving frames only, and reports the paused seconds (`paused_s`, about 2 s per run); `--keep-logs` also keeps each run's frame CSV. Real fighting, measured that way, runs at about 53-57 fps, and the limit is the guest `runTaskMain` thread at about 91% of a core, not the frame clock (about 55%).

## Native replacement for the guest list lookup

In real fighting `runTaskMain` spends 22.5% of its samples in one 59-line translated function, `func_004B5120`: a lookup, in the list headed at `r3+0x104`, of the node whose key at `+0xC` equals `r4`, over lists hundreds of entries long (about 17,000 calls a second at about 13 us each). The title's own code stores the current entry to `sp-4` and loads it back, and stores 1 to `sp-0xC`, on every step; translated, each step was six guarded guest accesses, three full CR updates and every register in `ctx`.

`ppu_native.cpp` writes it again with the registers in locals, the CR updates folded and the two stack slots stored once on the way out; every other guest load is the same `vm_read32` in the same order, and on return registers, CR and the stack slots hold what the lifted function leaves. `include/port_ppu_native.h`, force-included only into the chunk that defines it (`PORT_PPU_NATIVE_CHUNK`, 029), makes the lifted definition weak, so the linker sends every call to the native one, and keeps it reachable as `port_lifted_func_004B5120`. Configuration turns the replacement off when that chunk does not define the function. `PORT_PPU_NATIVE=0` runs the lifted function; `PORT_PPU_NATIVE=check` runs both and compares (3 million calls, no mismatch, over boot, menus and combat). `-DPORT_PPU_NATIVE=OFF` builds without it.

The function fell from 22.5% to 11.8% of `runTaskMain`. Three interleaved pairs in real fighting (the corrected benchmark, about 2 s paused per run): 57.1 against 55.5 fps (57.0/54.6, 56.5/53.9, 57.9/57.9), p95 21.2 against 22.4 ms, worst five seconds 48.5 against 47.1 fps. Measured with the kernel on the HPET clock source, where the title's timebase reads (`ppu_timebase_now`) cost a further 11-13% of `runTaskMain`.

## VMX: SIMD compares and reciprocal estimates, always inline

After the list lookup, `func_005C79B4` (chunk 021) led `runTaskMain`: straight-line vector maths (reciprocal square-root estimates refined by Newton-Raphson, compares), 3.5% of the thread itself and 2.1% more in VMX helpers it called. GCC left the `static inline` VMX helpers out of line in the large generated functions, a call per vector instruction, and `vcmpeqfp`/`vcmpgefp`/`vcmpgtfp` and `vrefp`/`vrsqrtefp` still worked lane by lane, byte by byte. `include/ppu_vmx.h` now has SSE versions of those five (ordered `cmpps` with the CR6 result; `divps`/`sqrtps`, which round exactly as the scalar `1.0f / f` and `1.0f / sqrtf(f)`, then the same flush and NaN rules) and marks every SIMD float op `always_inline`. `bash tests/test_vmx_simd.sh` compares all nine SIMD ops with the SDK's scalar ones on 8 million vectors in both NJ modes. The executable grows from 88 to 105 MB.

Three interleaved pairs in real fighting: 57.7 against 56.0 fps (57.6/56.8, 57.4/56.5, 58.1/54.8), p95 20.2 against 21.5 ms, frames over 16.7 ms 1,927 against 2,364, worst five seconds 49.6 against 48.7 fps.

Inline guest memory in more chunks, measured again in real fighting (2026-10-28) and rejected again. Callers of the memory helpers were 19.5% of `runTaskMain`, spread over many chunks (020 2.9%, 013 2.4%, 028 1.8%, 010, 024, 018, 016, 027 about 1% each). Adding those eight to `PORT_PPU_FAST_MEMORY_CHUNKS` (no profile mismatch; executable 105 to 129 MB), three interleaved pairs: 54.9 against 57.2 fps, p95 23.2 against 20.2 ms, worst five seconds 44.9 against 50.0 fps, worse in every pair.

## PGO profiles retrained on real fighting (2026-10-28)

The profiles shipped until v0.5.1 came from training sessions that, like the benchmark, stopped dismissing tutorial prompts after the first: most of each session profiled the paused screen. Retrained with the corrected `pgo_train.py` (two sessions, GCC 11.4.0, 93 profiles; the only mismatches are `main()`, which differs in the training build, and the one-time `ppu_hle_register_all()`), on the same code: 59.2 against 58.1 fps (58.8/57.1, 59.5/58.7, 59.3/58.6), worst five seconds 55.1 against 49.9 fps (better in every pair), p95 19.3 against 20.3 ms; `runTaskMain` falls from about 89% to about 85% of a core. The executable shrinks from 105 to 94 MB, as more of the translated code is now known to be cold. The new profiles are in `build-pgo11/pgo`, the previous ones in `build-pgo11/pgo-1025`.

## Clock reads and the store gate (2026-10-28)

The 11–13% of `runTaskMain` in clock reads (`ppu_timebase_now`, the vDSO on this machine's HPET clocksource) is the game's own frame limiter, not work: a sampler that records three callers puts 14.2% of the thread in `func_003C4148` (read the timebase, retry on a zero low word) called from `func_003ABE20`, which sleeps whole milliseconds with `sys_timer_usleep` and then spins on the timebase to the frame deadline. A cheaper clock would only spin more often; it was not pursued.

Guest memory accessors are about 12% of the thread, spread over hundreds of callers (the largest is 1%). Inside `__wrap_vm_write*` the samples spread over the checks before the store. With the diagnostics, null-sweep and bounds checks removed (a measurement-only build), the worst five seconds rose from 54.8 to 56.7 fps in three pairs. `include/port_ppu_store_gate.h` folds those into one bound, `port_ppu_store_end`, which `loader_bridge.cpp` recomputes when diagnostics are set, a null sweep starts or ends, or `ppu_vm_size` is set; `store_wrap.c` now checks alignment, `g_barrier_sync_watch`, that bound and the SPU reservation bitmap. `bash tests/test_ppu_memory.sh` covers the bound and both store paths (inline and `store_wrap.c`). Three interleaved pairs: worst five seconds 56.3 against 54.7 fps (55.8/54.8, 56.4/54.8, 56.6/54.4), average 59.4 against 59.1 (the game's 60 fps cap). The inline stores in the five chunks of `include/port_ppu_memory.h` keep their own checks for now: changing them alters every function in those chunks and needs new PGO profiles.

## The list lookup is latency-bound (2026-10-29, not adopted)

`native_004B5120` is still about 10% of `runTaskMain`. Counted in combat: some 20,000–25,000 lookups a second, nearly all from `func_004C2830` (which, on a rarer path, repeats the lookup with the same key and always gets the same answer), every one a hit, after a walk of about 250 entries on average (80% walk more than 64). Within the function, 37% of the samples wait on the load of the node's key. Two versions with identical results (`PORT_PPU_NATIVE=check`: 4 million calls, 0 mismatches) did not help: guard checks hoisted out of the walk plus a read-only lookahead that prefetches the keys six entries ahead made it 12.5% of the thread and the worst five seconds 55.5 against 56.3 fps (three pairs); the hoisted checks alone measured 9.8% against 10.5% in one profiled run, within noise. Each step waits on the pointer the previous one loaded, so the remaining lever is not walking at all: a key-to-entry cache, which is only correct if every guest function that links, unlinks or re-keys entries invalidates it.

## A checked cache for the list lookup (2026-11-29)

The lookup no longer walks when it has seen the key before. Each guest thread keeps, per manager and key, the entry it last found, and uses it only after checking guest memory: the entry still holds the same node, the node still has the key, and the entry's previous entry still links to it. That is enough in this title: the list is doubly linked and removal clears both links, the insertions are at the tail, and keys come from a counter in the manager, so nothing with the same key can get in front of a live entry. A failed check walks, as before; not-found lookups are not cached. The registers, CR and stack slots a walk would leave are computed without walking. In the Premium edition the lookup, the three insertions and the two removals are the same code, apart from addresses; `check` there: 5 million lookups in 150 s of STG02, 0 mismatches, 842 walks. `PORT_PPU_LOOKUP_CACHE=0` walks every time.

`PORT_PPU_NATIVE=check` compares everything: 6 million lookups in three minutes of STG02 and 4 million over a fight, leaving the mission and a second fight, 0 mismatches, 99.98% answered by the cache (838 walks, 305 entries on average). In neither run was a cached entry refused: the game does not ask again for a removed key. `bash tests/test_ppu_lookup.sh` covers that, on a synthetic list (36,429 refusals in 299,915 lookups, all equal to the walk); it fails if the previous-entry check is removed.

Six interleaved pairs, no PGO, the same executable with the cache off and on. Worst 5 s: 42.6 fps off (42.2-43.0) and 43.7 on (43.4-44.0), so every run with the cache beats every run without it. Average 50.3 against 53.7 fps and p95 23.7 against 23.5 ms, but the runs with the cache drew less (594 against 668 draws a frame), so the average overstates it. Busy time fitted over 30-frame blocks with more than 400 draws, at 650 draws a frame: 19.09 against 18.22 ms (-0.87 ms, about 4.6%; a common slope of 0.93 ms per 100 draws). The gain is not even across the range: blocks with 650-750 draws show none. Not measured with PGO; `ppu_native.cpp` changed, so its profile needs retraining.

## Native early reject in the collision pair test (2026-11-29)

`func_0042D188` (`func_0042EA08` in the Premium edition) tests one pair of colliders and was 3.1% of `runTaskMain` with the lookup cache on: about 200,000 calls a second, each saving nineteen registers to the guest stack before its first test. `pair_rejected` in `port/core/ppu_native.cpp` makes those tests first (null, category flags, two 128-bit masks, same owner, the ignore bit, no shapes), only reading guest memory. A rejected pair returns with the registers, CR and XER the lifted function leaves; any other pair runs the lifted function from the start. The one difference is that a rejected call no longer writes its frame below the stack pointer, which is dead on return. `recompile.json` names the function per edition (`pair_test`), so the generated sources' cache key changes. `PORT_PPU_PAIR_TEST=0` turns it off.

`PORT_PPU_NATIVE=check`, 150 s of STG02: 32 million pairs, 0 mismatches, 89.3% rejected, almost all by the masks (28,568,384; owner 2,811, ignore bit 154, flags 6). `bash tests/test_ppu_pair.sh` compares 400,000 random pairs with the lifted function cut from the local `src/recomp`, every kind of reject included, and needs those sources. The Premium edition's function is the same code apart from addresses; `check` there: 35 million pairs in 150 s of STG02, 0 mismatches, 88.7% rejected, and the random pairs agree with its lifted function too.

Five interleaved pairs, no PGO, the same executable with it off and on. Worst 5 s: 43.8 fps off (43.6-44.0) and 45.2 on (45.0-45.6), so every run with it beats every run without. p99 27.3 against 26.0 ms. Average 52.6 against 54.3 fps, but the runs with it drew less (590 against 634 draws a frame); fitted over 30-frame blocks at 650 draws, 18.29 against 17.78 ms (-0.51 ms, 2.8%), a figure one slow run without it (off4, 19.52) inflates: without that run it is about -0.3 ms. Not measured with PGO.

## Native bone-palette loop (2026-11-29)

`func_005AAC60` (`func_005AC4D8` in the Premium edition) ends in a loop over a model's bones: world matrix times inverse bind matrix, transposed, into a palette entry. It was 3.9% of `runTaskMain` with its memory helpers, some eighty guest accesses a bone, most of them to scratch on the guest stack. `port/core/palette_native.cpp` does the loop in host registers, with the operations, order, flush and NaN rules of `include/ppu_vmx.h`, one 64-byte store per bone (through the full accessor when the line is reserved), and prefetches for the bones ahead. Only the loop is replaced: `scripts/build/generate.py` puts a call in front of its label and one after its exit's (`recompile.json`, `palette_loop`; not in a `PORT_PPU_NV` lift), so it takes effect after the sources are generated again. The registers the lifted loop leaves are left too; its stack scratch, dead afterwards, is not written. CPUs without FMA and SSE4.1 run the lifted loop. `PORT_PPU_PALETTE=0` turns it off.

`PORT_PPU_NATIVE=check`, 120 s of STG02: 6.2 million bones in the normal edition and 6.5 million in the Premium, 0 mismatches. `bash tests/test_ppu_palette.sh` compares 200,895 bones (NaNs, infinities, denormals, both NJ modes, reserved lines) with the loop cut from the local `src/recomp`.

Five interleaved pairs, no PGO, the same executable: worst 5 s 45.4 fps off (45.0-45.8) and 46.1 on (45.8-46.4), higher in four pairs and equal in one; p99 25.9 against 25.0 ms. The averages are within noise (54.5 against 54.7 fps; 17.78 against 17.55 ms at 650 draws, with the runs overlapping). A profile of one later fight puts the function with the native loop at 1.8% of `runTaskMain`.

## Vector leaf functions with registers in host locals (2026-11-29)

`func_005C79B4` (5.7% of `runTaskMain`, straight-line vector maths) compiles to 9,192 instructions, and 2% of its samples are the multiply-adds. The rest is how the lifted form works: each operation loads its registers from `ctx`, swaps bytes, flushes, operates, swaps back and stores. `scripts/build/vector_leaf.py`, run by `generate.py` on the functions `recompile.json` names (`vector_leaf`, 20 per edition, 12.2% of the thread in that profile), rewrites a function with its general, floating-point, condition and vector registers in C locals and the vectors in host lane order (`include/port_vector_leaf.h`), and writes back what changed on the way out. An operand known to be flushed is not flushed again; NaN, flush and compare rules are those of `include/ppu_vmx.h`; guest accesses stay one for one, in order. Functions that call something, or use a reservation, are left alone, and a vector statement the tool does not know is kept as lifted on spilled registers. The lifted function stays beside the rewritten one: `PORT_PPU_VECTOR=0`. It takes effect after the sources are generated again, and needs FMA and SSE4.1. The tool is not run in a `PORT_PPU_NV` lift.

One known difference: a signalling NaN loaded and stored through a scalar register keeps its bits (as the console should), where the lifted float -> double -> float may quiet it.

`PORT_PPU_NATIVE=check` (`port/core/vector_leaf.cpp`: the rewritten form with every store logged, undone, then the lifted form) in 120 s of STG02: 38 million calls and 930 million stores in the normal edition, 38 million and 934 million in the Premium, 0 mismatches. A first version of the check undid only memory near the pointer arguments and reported differences that were its own, in `func_005DB208`. `bash tests/test_vector_leaf.sh` runs each function and its lifted form on random registers and memory: all the same in both editions (1,200 runs each; `func_0042B458` 159, the rest timed out).

Five interleaved pairs, no PGO, the same executable: worst 5 s 46.0 fps off (45.8-46.6) and 50.4 on (50.2-50.8), p95 23.0 against 21.6 ms, p99 25.3 against 23.7 ms, average 55.2 against 57.1 fps (the game's cap is 60); fitted over 30-frame blocks at 650 draws, 17.40 against 16.12 ms (-1.28 ms, 7.4%), no overlap between the runs.

## Vector functions that call others (2026-11-29)

`vector_leaf.py` now takes functions that call others (and lwarx/stwcx.): before a call the registers changed since the last one go back to `ctx`, and all are read again after it. `recompile.json` names 23 more per edition (43 in all), from a fight's profile: those with much vector or floating-point work per call, when the test below runs at least 75% of the lifted lines. `func_005DBB08`, `func_005C317C`, `func_0042ECD8` and `func_005E1D4C` (2.9% of the thread) are left out for that reason, and a few functions with dozens of calls were not tried. (Later the same day the test learned to force branches, see below, and they pass it.) VSCR[NJ] is read once, at entry: nothing in the title writes it.

What a callee does cannot be undone, so these have no `check` in the game; `PORT_PPU_NATIVE=check` runs their rewritten form. `bash tests/test_vector_leaf.sh` replaces what they call by a stand-in that records a hash of the whole context and the stack at each call and changes registers and memory the same way on both sides, and draws values from the constants each function compares with: 43 functions, about 48,000 runs in each edition, all the same. Breaking the write-back or the reload in four ways fails it. The test now forces the branches in most inputs: both sides evaluate each condition, which is compared, and follow the same drawn decision, so every path is compared whether or not data would lead there. It counts the guest blocks of the lifted form that control can reach: with it the 43 functions of each edition reach 95-100% of theirs, 0 differences. Both editions played 120 s of STG02 with them in `check` mode (leaf functions: 40 and 39 million calls, 0 mismatches), and sources generated from scratch are identical to those tested.

Five interleaved pairs, no PGO, the 20-function executable against the 43-function one: worst 5 s 50.2 fps (49.6-50.8) against 51.4 (50.8-51.8), higher in every pair; p95 22.1 against 21.2 ms; average 56.8 against 57.4 fps; 16.39 against 16.12 ms at 650 draws a frame, with the runs overlapping.

## Indirect calls, lighter stores, and 17 more vector functions (2026-11-30)

Three changes, each measured on its own step: five interleaved rounds of five executables, 60 s of STG02, no PGO, integrated Radeon (`scripts/perf/test_suite.py --parts ab`).

| Executable | Worst 5 s (fps) | Runs | Average fps | Busy ms at 650 draws | Against the line above |
|---|---|---|---|---|---|
| 43 vector functions (as published) | 51.56 | 51.4-51.8 | 57.4 | 16.07 | - |
| 60 vector functions | 51.20 | 50.8-51.4 | 57.2 | 16.04 | -0.36, tie |
| + indirect calls | 52.32 | 52.0-52.6 | 57.7 | 15.98 | +1.12, better in every round |
| + lighter stores | 52.56 | 52.2-53.2 | 57.7 | 15.92 | +0.24, tie (three rounds better, two equal) |
| 43 functions, indirect calls and stores | 53.32 | 53.0-53.8 | 58.2 | 15.41 | +0.76, better in every round (runs overlap) |

Adopted: the last line, +1.76 fps over the published state, better in every round.

- Indirect calls (`PORT_ICALL_FAST=0` off): `ps3_indirect_call` takes a path without the diagnostics, with a per-thread target cache (`include/port_icall_cache.h`).
- Lighter stores (`port/core/store_wrap.c`): an earlier A/B of five rounds gave them +0.84 (better in all five), so over both 8 rounds were better, 2 equal and none worse. Alone they are small; 43 functions with the indirect calls and without them was not measured.
- 17 more vector functions, not adopted: they pass every test, and `check` of the leaf ones had 0 differences, but they do not pay here. They are in `29aef60`, reverted by `8c8cd7d`.

An earlier A/B (29 November) showed the 60 functions 1.5 fps below the 43. Its "60" was the executable with the indirect calls switched off by `PORT_ICALL_FAST=0`, whose slow path the published one does not have, so it is not evidence about the functions; the gain of the indirect calls it gave (+1.96) is too high for the same reason.

`PORT_PPU_NATIVE=check` played 120 s of STG02 and the first 12 Free Mission entries in both editions with the 60 functions and these two changes: 26 runs, 0 differences. The adopted executables (43 of the same functions) then played 120 s of STG02 in `check` in each edition: 41 and 40.5 million vector leaf calls, 0 differences. `check` compares the leaf functions, the palette loop, the pair test and the list lookup; the indirect calls, the stores and the functions that call others only run in it, and are covered by their tests.

## Where the time goes in a fight, and O3 on the busiest chunks (2026-11-15, not adopted)

STG02 fighting, no PGO, on the integrated Radeon and on the GTX 1650 (details in [RELEASE_0.6.0.md](RELEASE_0.6.0.md), step 1): `runTaskMain` is at 93% of a core with either GPU (48-52 fps), the render thread at 45%, the integrated GPU 31% busy, and the fastest core holds its 4.0 GHz boost, so the CPU thread alone limits the frame rate. Below the 60 fps cap the frame limiter does not spin: clock reads are 0.1% of `runTaskMain` in a fight. Chunks 021 and 015 hold 25% of the thread's samples and were built at `-O2`. Building them at `-O3` too (+0.7 MB) measured, over three interleaved pairs on the integrated GPU: 48.8 against 50.3 fps on average (lower in two pairs of three), worst 5 s 39.8 against 39.9, p95 26.1 against 25.6 ms. Not adopted; only chunk 029 stays at `-O3`.

Inline guest memory in single functions (2026-11-15, not adopted). The two largest callers of the memory helpers outside the fast chunks, `func_005AAC60` (chunk 020) and `func_003C7A98` (chunk 013), were wrapped, by guest address from `scripts/build/generate.py`, in `#pragma push_macro` scopes that switched only their bodies to always-inline reads and the guarded inline stores of `port_ppu_memory.h` (+25 KB; the out-of-line `vm_read*_inl` calls disappeared, each access keeping its slow-path call). Three interleaved pairs on the integrated GPU: 49.1 against 48.2 fps, worst 5 s 41.0 against 40.1, p95 25.7 against 26.4 ms, all inside run-to-run spread. A profile of the fight settles it: each function together with the helpers it calls went from 4.15% to 3.82% and from 1.90% to 1.83% of `runTaskMain`; the helper samples moved into the functions instead of disappearing. The helpers' cost is their checks and the memory access, not the call, so inlining by function saves about 0.4% of the thread. Not adopted; the generator and the generated sources stay unchanged.

## Pipeline cache on disk (2026-11-15)

Every graphics pipeline was created with `VK_NULL_HANDLE` for a cache, so the game relied on the driver's own disk cache. All four creation sites now go through one `VkPipelineCache` (`port/graphics/vulkan_bridge.c`), loaded at device creation from `pipelines-<vendor>-<device>.bin` in `$XDG_CACHE_HOME` (or `~/.cache`) / `%LOCALAPPDATA%`, folder `battride-war-port`, after checking the header against the device's vendor, device id and cache UUID. It is written to a temporary file and renamed, 3 s after the last new pipeline and when the window closes (the game ends with `_exit`), and only when the data has grown. `PORT_PIPELINE_CACHE=0` turns it off, any other value names the file. The log reports the pipelines created in the run and the time spent creating them.

That cache holds the driver's pipelines, not the step before them: each guest program is decompiled to HLSL for its render state and translated to SPIR-V, about 3.5 ms a program, and the engine translated both programs of every new pipeline. The first minute of STG02 made 336 translations (60 distinct programs) and spent 1.2 s on them, in the frames where an effect first appears; creating the 168 pipelines from the driver cache took 2.8 ms. The SPIR-V is now kept by the HLSL's own hash (`vulkan_bridge.c`, `vk_spirv`): a text is translated once per run, and `spirv.bin`, next to the pipeline cache, keeps it for the next runs. The file is tied to the translator (`PORT_SPIRV_ID`, from the SDK commit, the port's patches and the compilers, set by CMake), not to the executable, so both editions share it and another SDK starts it over. A second run of STG02 translated nothing (0 against 60 programs, 0 against 1,183 ms), and the Premium edition reused the normal edition's 60. `PORT_SHADER_CACHE=0` turns it off, any other value names the file; `PORT_SHADER_MISS_LOG=1` logs each translation, and the pipeline-cache line reports how many there were and how long they took.

Time spent in `vkCreate*Pipelines` from boot to 20 s into the STG02 fight (198 pipelines), one run per case:

| | No cache at all | Driver's cache only (before) | Driver's cache and ours |
|---|---|---|---|
| GTX 1650 (NVIDIA) | 1,548 ms | 113 ms | 13 ms |
| Integrated Radeon (RADV) | 462 ms | 8.5 ms | 4.5 ms |

"No cache at all" is `__GL_SHADER_DISK_CACHE=0` / `MESA_SHADER_CACHE_DISABLE=true`: a first start, or the first after a driver update. With only our cache on top of that the times are 13 and 4.5 ms. Fight fps did not change (single 20 s runs within the usual spread): no pipeline is created once the fight is under way. A file of random bytes is rejected by the header check, and a truncated one is accepted by the driver, which compiles what is missing; both ran normally. Kept: it costs about 1.6 MB on NVIDIA (165 KB on RADV) and saves about 0.1 s on NVIDIA when scenes load.

## Inline stores through the store gate, PGO retrained (2026-11-15)

The inline stores of the five fast chunks (`include/port_ppu_memory.h`) checked diagnostics, the null sweep, the low and high bounds and the arena size one by one; they now make the single compare against `port_ppu_store_end` that `store_wrap.c` has used since 2026-10-28 (`bash tests/test_ppu_memory.sh` covers both paths). As that changes every function in those chunks, the GCC 11.4 profiles were retrained on the new code (two `pgo_train.py` sessions, 93 profiles; the only mismatches are again `main()` and `ppu_hle_register_all()`), in a build configured as the AppImage's importer does (toolchain of the 0.6.0 AppImage). The baseline is the same code without the header change, built with the previous profiles. Three interleaved pairs on the integrated Radeon, STG02, 60 s: 59.0 against 58.3 fps (59.1/58.1, 59.0/58.2, 58.8/58.5), worst 5 s 54.3 against 53.0 (54.4/53.0, 54.2/52.8, 54.2/53.2), p95 19.5 against 19.7 ms, frames over 16.7 ms 1,831 against 1,956, 1% low 42.3 against 41.2. The executable goes from 93.4 to 90.2 MB. Adopted: the new profiles are in `build-pgo11/pgo`, the previous ones in `build-pgo11/pgo-1028-port`.

## PGO in the player's build: relative paths (2026-11-15)

The game the 0.6.0 AppImage compiled on this machine measured below the same code and profiles built in the training tree: two interleaved pairs, 57.7/58.1 against 58.8/59.1 fps, worst 5 s 50.0/50.8 against 53.6/53.8. The generated chunks and every compile flag were identical. Compiled with warnings on, the player-style chunk 021 reported "source locations ... have changed" for 321 of its 346 functions, and its hot functions came out with another hot/cold split (`func_005C79B4` 0x93e7 bytes against 0x80d6) and `ps3_indirect_call_impl` 10 KB against 1.2 KB: GCC 11 hashes each function's source file name into the line checksum and the profile id that indirect-call promotion matches by. The sysroot and SDK paths turned out not to matter; the port's own paths (source, `-I`, `-include`) did.

PGO builds now run the compiler through `scripts/build/pgo_relpaths.py` (`CXX_COMPILER_LAUNCHER`), which rewrites this tree's paths relative to the build directory, and training uses the importer's layout (`<work>/port` and `<work>/build`, prepared by `scripts/perf/pgo_tree.py`). Chunk 021 compiled in the training tree and in another folder with the placed profiles is then byte-identical, with no coverage warnings; the AppImage's full build reports only `main()` and some SDK sources (the SDK sits under the AppImage's mount point). Three interleaved pairs on the integrated GPU, AppImage build against the training-tree build: 58.7 against 58.5 fps, worst 5 s 54.3 against 54.0, p95 19.4 against 19.7 ms. Earlier releases were trained in the repository and had the same loss.

## busy_ms: the frame's work without the game's frame limiter (2026-11-19)

The game caps itself at 60 fps in `func_003ABE20`, so builds that differ in speed all read about 60 fps wherever the cap is reached. `PORT_FRAME_TIMES` now also has `limiter_wait_ms`, the time spent in that function since the previous frame (it is wrapped through a weak definition, `include/port_frame_limiter.h` and `port/core/frame_limiter.cpp`), and `busy_ms` = interval - that wait; `frame_report.py` and `bench_combat.py` report its mean, p95 and p99 and the potential fps, 1000 / busy. In STG02 on the integrated Radeon: in the fight 19.59 ms interval, 1.23 ms wait, 18.38 ms busy (52.9 potential fps against 50.7 measured); in the menus before it, capped at 60, 16.61 ms interval, 15.22 ms wait, 1.60 ms busy. `busy_ms` does not discount the port's own `PORT_FPS_LIMIT`, which sleeps on the frame clock while the game's thread goes on working: with it, busy_ms means nothing.

## The guest memory base as a constant (2026-11-19, adopted on Linux)

The translated code read `vm_base` from memory on every guest access (19,499 references in chunk 021 for 18,642 accesses): a store through `uint8_t*` may alias it, so the compiler reloaded it after each one. The access was already direct (RIP-relative, no GOT), so hidden visibility or `-no-pie` would not help. With `PORT_VM_FIXED` (Linux x86-64) the arena is mapped at 0x200000000000 (`MAP_FIXED_NOREPLACE`, no fallback) and `scripts/build/generate.py` (`pin_vm_base`) makes `vm_base` that constant in the chunks only: chunk 021 then has no `vm_base` load and 15,344 `movabs` of the constant (+0.8 MB executable). Three interleaved pairs on the integrated Radeon, no PGO on either side: busy 18.92 against 18.45 ms, 50.3 against 51.4 fps, p95 26.5 against 23.4 ms, worst 5 s 39.6 against 42.8 fps, 1% low 32.0 against 34.5 (p95 and worst 5 s better in every pair). The PGO profiles must be retrained: the chunks' line numbers changed.

On Windows (2026-12-03, not adopted) the same option was tried with MinGW: the arena reserved by `VirtualAlloc` at 0x200000000000, `PORT_VM_FIXED_ADDR` and `PORT_VM_BASE_CONST` as on Linux (`b55dda5`, reverted). Both executables were built from the 0.6.1 package stage in the importer's layout, with its toolchain (GCC 16.2) and its PGO profiles; the one with the constant is 88.5 MB against 81.4 MB. Three interleaved pairs, STG02, 60 s, on the test laptop: average 57.4 against 57.6 fps (57.3/57.4, 57.2/58.3, 57.7/57.0), worst 5 s 53.2 against 53.4 (53.6/52.6, 53.0/54.2, 53.0/53.4), p95 20.8 against 21.0 ms, busy 13.9 against 14.6 ms (14.4/14.6, 14.2/13.9, 13.2/15.2). Neither side wins in every pair, and the average and the worst 5 s are no better: a tie, under the adoption rule. On Windows the base stays a variable.

## The 29/11 native code with PGO (Windows, 2026-12-07)

The M1 lookup cache, the M2 pair test, the bone-palette loop and the rewritten vector functions (`ppu_native.cpp`, `palette_native.cpp`, `vector_leaf.cpp`) were each measured without PGO when they went in. All four keep the lifted code as a fallback behind an environment switch, so a PGO build can run either way; but its profiles were trained with them on, and the fallback is then code the compiler laid out as cold. GTX 1650 laptop, STG02, 60 s, sources of the 0.6.1 package.

**Fair comparison:** the same sources trained with everything off (`PORT_PPU_NATIVE=0`, two `pgo_train.py` sessions, 96 profiles) and run off, against the package's profiles run on. Three interleaved pairs:

| Pair | Off, trained off: avg / worst 5 s / busy | On, trained on: avg / worst 5 s / busy |
|---|---|---|
| 1 | 55.2 / 49.4 / 16.92 ms | 57.8 / 53.6 / 12.99 ms |
| 2 | 55.9 / 50.8 / 16.99 ms | 57.5 / 53.2 / 14.17 ms |
| 3 | 55.5 / 50.4 / 17.17 ms | 57.6 / 53.8 / 14.70 ms |

On is better in every pair: busy 17.03 → 13.95 ms (−18%), 55.5 → 57.6 fps, worst 5 s 50.2 → 53.5, p95 22.2 → 20.8 ms. Without PGO the four together were worth about 3 ms a frame; with PGO, 3.1. They stay on.

**Each one off in the package's PGO build** (switches on one binary, six conditions in turn, three rounds): busy 13.81 ms with all on, 19.74 with all off, and one at a time off: lookup cache 14.95, pair test 15.07, palette 16.94, vector functions 15.98 (fps 57.7, 50.4, 57.2, 56.8, 55.4, 56.6). These overstate each one: all off costs 5.9 ms here against 3.1 in the fair comparison, so about half of the difference is the cold fallback. The order is the useful part: palette and vector functions first, then pair test and lookup cache, all positive.

## runTaskMain on Windows (2026-12-03)

`PORT_PROFILE` works on Windows too (`port/core/stubs.cpp`). There is no CPU-time signal, so a sampler thread wakes every millisecond (about 450 times a second in practice: `Sleep(1)` with the 1 ms timer resolution) and, for every thread that used at least half a millisecond of cycles since the previous wake (`QueryThreadCycleTime`), suspends it, reads its instruction pointer and the first of the top 32 stack words in the executable, and resumes it. The file adds `# image`, `# limiter` (runTaskMain's thread, taken in `frame_limiter.cpp`), `# second`, `# ticks` and `# module` lines; addresses are absolute. Symbolize with `nm -n` of the same executable and `scripts/perf/win_profile.py <samples> <nm.txt> 100` (the last 100 seconds: the fight of `bench_combat.py --seconds 100`). Shares of a thread are of the sampler's wakes, not of CPU time.

Two 100 s STG02 fights, 0.6.1 package build with its profiles, GTX 1650 laptop (58.3 and 58.4 fps, busy 12.9 and 13.3 ms; the numbers below are the second, the first agrees within 0.5 points): runTaskMain busy in 83% of the wakes, a render-side thread in 101%, four more between 44% and 84%. Of runTaskMain's samples:

| | Share |
|---|---|
| Game code (`func_*`, 768 functions; top 10 29%, top 100 79%) | 51.9% |
| Guest reads (`vm_read*`) / stores (`__wrap_vm_write*`, `stwcx`) | 8.0% / 7.9% |
| Indirect calls | 1.4% |
| Other port and SDK code (frame limiter 2.4%, timebase 1.4%, pair test and palette 2.7%) | 9.7% |
| **Outside the executable: `ntdll.dll`** | **21.1%** |

Outside the executable, by the caller on the stack: `sys_timer_usleep` 6.5% (the game's frame limiter waiting at the 60 fps cap, not work), **`sys_lwmutex_lock` 3.7% and `sys_lwmutex_unlock` 2.5%**, `lv2_syscall` 1.9%, no caller found 5.4%. On Linux the lwmutex is 0.1% of the thread (profile of 02/12 in [PLANO0.6.1.md](PLANO0.6.1.md), M8). The SDK's lwmutex (`ppu_sysprx.cpp`) takes a kernel semaphore with `WaitForSingleObject(s, 0)` on every lock and gives it back with `ReleaseSemaphore` on every unlock, so even an uncontended lock is two system calls on Windows; on Linux `win32_compat.c` does the same in user space. A user-space lock (a guest-address-keyed word with `WaitOnAddress` only when contended) is the candidate, worth up to about 6% of runTaskMain's busy time.

Tried the same day (commit b62a822, reverted): a three-state word per guest address (free, locked, locked with waiters), one atomic instruction for an uncontended lock or unlock, `WaitOnAddress` / `WakeByAddressSingle` only under contention, the guest's owner and recursion fields, the lock timeout and trylock's result kept exactly as the SDK's. It did what the profile asked for: in a 100 s fight the lwmutex kernel calls fell from 6.2% to about 0.02% of runTaskMain's samples and `ntdll.dll` from 21.1% to 15.2%. The frame rate did not move. Three interleaved STG02 pairs, 60 s, one binary (A with `PORT_LWMUTEX_SDK=1`):

| Pair | A (SDK) avg / worst 5 s / busy | B (user space) avg / worst 5 s / busy |
|---|---|---|
| 1 | 57.9 / 52.8 / 13.26 ms | 57.8 / 54.0 / 13.75 ms |
| 2 | 57.6 / 53.0 / 14.51 ms | 58.5 / 54.2 / 11.54 ms |
| 3 | 58.6 / 54.2 / 11.08 ms | 57.5 / 53.2 / 13.77 ms |

Means 58.0 against 57.9 fps, worst 5 s 53.3 against 53.8, busy 12.95 against 13.02 ms: a tie, not adopted. The removed time is under a millisecond a frame, and busy time moves by 3 ms between runs of the same build with the fight's draw count. The spikes that keep the average under 60 are elsewhere.

Testing note: `bench_combat.py` needs `ffmpeg.exe` on `PATH` (`F:/battride-war/ffmpeg-win`, not a `bin` under it). Without it the title screen's movie never starts, the window turns white after the warning screen and the game stays on the title with the frame limiter running; it looks like a hang in whatever is being tested.

## Anisotropic filtering (2026-11-19, adopted)

16× anisotropic filtering on the guest's mipmapped, linearly filtered textures (`PORT_ANISO`, the launcher's **Texture filtering**) costs nothing measurable on the integrated Radeon in STG02: busy 18.33 against 17.87 ms and 18.20 against 17.98 ms (off against 16×), the GPU 26-27% busy either way. The ground at a distance is sharp instead of blurred; the HUD, render targets and shadow maps have no mips and are unchanged.

## Windows profiles in the importer's layout, and the 0.6.0 packages (2026-11-16 to 18)

The Windows profiles (MSYS2 GCC 16.2.0) were trained the same way, in the importer's layout from a package stage (`scripts/perf/pgo_tree.py`), with the MP3 codec translated as in the player's build (`pgo_tree.py` now passes the firmware to `generate.py`; before, training ran the codec interpreted). Built with them the tree reported no missing profile and 2 mismatches; with the previous profiles, trained in the repository, 209 mismatches. Three interleaved pairs per GPU, STG02, 60 s, better in all six: integrated Radeon 56.5 against 47.9 fps, worst 5 s 48.7 against 40.9, p95 21.8 against 26.7 ms; GTX 1650 58.4 against 54.0, 53.3 against 43.3, 20.6 against 24.4 ms. Adopted.

The game each 0.6.0 package built on the test laptop, STG02, 60 s:

| | Integrated Radeon: average / worst 5 s / p95 | GTX 1650: average / worst 5 s / p95 |
|---|---|---|
| AppImage 0.5.2 (three runs, interleaved) | 54.8 fps / 46.3 / 23.0 ms | 57.0 fps / 49.0 / 21.0 ms |
| AppImage 0.6.0 (three runs, interleaved) | 58.5 fps / 53.9 / 19.5 ms | 59.7 fps / 57.9 / 19.1 ms |
| Windows package of 2026-11-12 (three runs) | 46.3 fps / 38.5 / 27.7 ms | 56.3 fps / 46.4 / 22.5 ms |
| Windows 0.6.0 package (two runs) | 55.0 fps / 49.7 / 22.8 ms | 57.7 fps / 52.0 / 21.3 ms |

Both packages were rebuilt on 2026-11-17 and 18 with newly trained profiles after the earlier builds were lost; the numbers above are from the rebuilt Windows package and from the AppImage of 2026-11-15 (the rebuilt AppImage adds the minimized-window fix in `vulkan_bridge.c` and Windows-only audio code; it ran a 24-minute session at 59.7 fps on the GTX 1650). Details in [reports/2026-11-18-release-0.6.0.md](reports/2026-11-18-release-0.6.0.md).
