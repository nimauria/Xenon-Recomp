# Ace Combat 6 runtime stall: historical structural notes

Status: **historical investigation, superseded as a current progress summary**.
As of 11 November 2026, the project owner reports that AC6 loads through the
main menu into the first cutscene with fully working audio. Cutscene frame
rate/pacing is actively being fixed; gameplay remains unconfirmed. See the
[current milestone](../../README.md#current-milestone-project-gracemeria).

This note was written during the structural refactor
(branch `development-restructure`). That pass deliberately changed no runtime
behaviour, so nothing here is a fix. It records who owns what in the
GPU/audio/guest-callback paths, which existing probes cover them, and which
structural properties deserve investigation first.

## Historical symptom

At that snapshot, GPU and audio processing performed an initial pass, or a
small number of passes, and then useful activity stopped. The cause was not
established in that structural pass. The ownership map and hypotheses below
describe that earlier investigation, not the current cutscene issue.

## Ownership map

All three paths live in `XenonSession` (`src/core/session/`). Each runs guest
code on its own `KernelThread`, with its own KPCR/static-TLS block from
`setup_guest_thread_tls_context()`, so a guest export called from inside a
callback resolves the correct current thread through
`ThreadManager::set_current_thread()`.

| Path | Thread / stack | Started by | Drives guest code through |
|------|----------------|------------|---------------------------|
| Main guest thread | `main_thread_`, 1 MiB stack | `start()` (`lifecycle/execution_control.cpp`) | `run_execution()` -> `dispatch_guest_thread()` |
| Created guest threads | one `KernelThread` each | `ExCreateThread` / `XamTaskSchedule` (`threading/thread_creation.cpp`) | `run_created_guest_thread()` |
| GPU pump | `gpu_pump_thread_`, 128 KiB callback stack from `init_gpu()` | `create_guest_process()` (`threading/guest_process.cpp`) | `run_gpu_pump_thread()` (`pumps/gpu_pump.cpp`) |
| Audio callbacks | `audio_thread_`, 128 KiB callback stack from `init_audio()` | `create_guest_process()` | `run_audio_callback_thread()` -> `AudioSystem::callback_pump()` (`src/audio/system.cpp`) |

Guest callbacks from both pumps go through `run_guest_callback()`, which calls
`dispatch_guest_thread()` with dispatch tracing off
(`execution/guest_dispatch.cpp`).

### GPU pump tick (every ~3 ms)

1. `submit_ring()` decodes PM4 between the kernel's ring read index and the
   write index, which `VdSwap` and `CP_RB_WPTR` stores through the register
   aperture both advance. It writes the read pointer back to the
   guest-supplied physical address.
2. `execute_ir()` plays the pending graphics IR into the native backend.
   `PM4_INTERRUPT` packets invoke the title's graphics interrupt (source 1)
   **synchronously on this thread**, through the callback installed in
   `init_gpu()`.
3. At a ~60 Hz accumulator it presents the front buffer, samples the
   title probes, and then runs the vsync interrupt callback (source 0)
   **synchronously on this thread**. Delivered and failed counts go to
   `gpu_interrupts_delivered_` / `gpu_interrupts_failed_`.

### Audio callback pump (every <= 2 ms)

`AudioSystem::callback_pump()` invokes each render client's guest callback
only while that client has **callback credits**:

- A client starts with `kMaxQueuedRenderFrames` (8) credits.
- Each callback spends one credit.
- A credit is returned only when the host mixer (`AudioSystem::render()`)
  finishes consuming a frame that the guest submitted with
  `XAudioSubmitRenderDriverFrame`.

## Structural properties to investigate first

1. **Audio stops after eight callbacks if the guest submits nothing.** If the
   title's render callback runs but does not submit a frame, no credit ever
   comes back and the pump stops calling it after exactly eight invocations.
   That matches "an initial number of passes". A submission rejected by
   `submit_render_frame()` has the same effect: invalid handle, untranslatable
   frame, suspended client or full queue.
2. **Pump callbacks are synchronous and unbounded.** A guest ISR or render
   callback that blocks in a kernel wait or spins on a lock stops its entire
   pump. A stalled vsync callback also stops ring draining and presentation.
   There is no watchdog or timeout. The stop-time report (`stop()` ->
   `report_stop_diagnostics()`) lists threads blocked inside kernel calls and
   threads running guest code, which tells these cases apart. It also always
   prints each pump's `CallbackWatch` line: the callback it is inside and for
   how long, how many callbacks took longer than a frame, and the longest.
   With `XENON_DIAG_EVENTS=1`, a callback that began and never returned is
   listed next to the open waits of the same thread. On hardware an
   interrupt callback runs at raised IRQL and cannot block, so either finding
   points at a semantics gap.
3. **GPU-CPU handshakes through memory.** The stop report prints the
   `WAIT_REG_MEM` fence the command processor is parked on and the
   surrounding indirect-buffer words. The vsync ISR probe comments note that
   the guest's per-tick chain only signals when two counters at
   `ctx+0x412C`/`ctx+0x4130` differ.
4. **Kernel event state read once (fixed in V3-03).** The handshake-event
   probe tests whether the title signals two render-setup events by writing
   `SignalState` directly, rather than by calling `KeSetEvent`. The host-side
   `KernelEvent` used to read that field only once, at first resolution. It
   now writes `SignalState` on every change and adopts a direct guest write at
   the next `Ke*` call on that object, recording a `GuestStateAdopted`
   diagnostic event. As on hardware, a direct write does not wake a thread
   already blocked in a wait, so if both render-setup threads are blocked
   before the write, they stay blocked; the event ring shows which happened.
5. **Thread identity.** `anonymous_thread_export_diag.log` records exports
   issued by a host thread with no registered `KernelThread`. These break
   thread-keyed semantics such as mutant ownership and waits.

## Diagnostics

Opt-in switches, all off by default. Set them in the environment of the
process that runs the game (the runtime host).

| Variable | Effect |
|----------|--------|
| `XENON_DIAG_EVENTS=1` | Records every guest wait, signal, spin-lock and critical-section acquire/release, and every pump callback's begin and end, in a bounded in-memory ring (`xenon/logging/diagnostic_events.hpp`). The stop report then lists each thread still waiting, the object it waits on, and the thread that last signalled that object, including whether that signal came after the wait began. |
| `XENON_PROBE_LOGS=1` | Writes the `*_diag.log` investigation probes listed below to the working directory. Each file is replaced by its first record in a run and capped at 4 MiB per run. |
| `XENON_PROBE_FRONTBUFFER_HASH=1` | With `XENON_PROBE_LOGS=1`, also copies and hashes every full-screen colour resolve and every dumped frame into `frontbuffer_diag.log`. It costs about a sixth of the backend thread's running time, so do not set it in a run that measures performance. |
| `XENON_WRITE_TRAP=<hex>[,<hex>...]` | Reports every 32-bit guest store to up to four guest addresses in `signal_write_trap_diag.log`, with the host stack on Windows. Needs `XENON_PROBE_LOGS=1`. The two handshake events' `SignalState` words are `XENON_WRITE_TRAP=0x62D78,0x62DC8`. The kernel's own `SignalState` write-backs are reported too. |

These replaced unconditional files: `ke_wait_diag.log` (35 MB in one test
run), `set_event_all_diag.log`, `nt_set_event_diag.log`,
`critical_section_contention_diag.log`, `spinlock_contention_diag.log` and
`lock_641b8_history_diag.log` are now diagnostic events. To follow the lock
at guest `0x641B8`, filter the events by that address; the generic runtime no
longer names it. The write trap used to compare two hard-coded addresses on
every guest store.

### Probe logs (`XENON_PROBE_LOGS=1`)

The title-specific probes are isolated in
`src/core/session/diagnostics/title_probes.cpp` and are called from the same
points as before the refactor.

| File | Where | Records |
|------|-------|---------|
| `event_dispatch_823AD848_diag.log` | GPU pump, per vsync (title) | event-dispatcher bitmask/counter changes |
| `subsystem_label_diag.log` | GPU pump, once (title) | label string of the subsystem that owns the stuck events |
| `handshake_event_raw_memory_diag.log` | GPU pump, per vsync (title) | raw `SignalState` of the two handshake events |
| `vsync_isr_obj_chain_diag.log` | GPU pump, per vsync (title) | the vsync ISR's counter/gate words |
| `ex_create_thread_caller_diag.log` | ExCreateThread (title) | callers creating the 0x821EEDE0 render-setup thread |
| `vsync_tick_diag.log`, `vsync_cb_diag.log`, `tick_phase_diag.log` | GPU pump | vsync ticks, callback timing, slow ring/IR/present phases |
| `all_threads_export_trace_diag.log` | GPU pump, every ~30 s | each thread's recent export calls |
| `audio_callback_diag.log` | audio callbacks | callback entry/return, first 20 then every 500th |
| `thread_identity_diag.log`, `thread_start_diag.log`, `set_current_thread_diag.log`, `thread_create_flags_diag.log` | thread creation/start | thread ids, start addresses, suspend flags |
| `dispatch_lookup_diag.log`, `dispatch_outcome_diag.log` | guest dispatch | compiled-entry lookups and per-thread dispatch outcomes |
| `anonymous_thread_export_diag.log`, `unique_exports_seen_diag.log` | export dispatch | exports with no thread identity; first use of each export |
| `ring_init_diag.log`, `wptr_diag.log`, `rptr_diag.log` | kernel GPU ring | ring setup and read/write pointer updates |
| `thread_resume_diag.log`, `thread_main_entry_diag.log` | kernel threads | resume calls and thread entry |
| `vdswap_calls_diag.log`, `vsync_callback_diag.log`, `nt_set_timer_ex_diag.log`, `nt_read_file_diag.log` | Xbox exports | VdSwap, vsync callback registration, timers, file reads |
| `allocate_early_fail_diag.log`, `virt_alloc_fail_diag.log`, `phys_alloc_fail_diag.log`, `heap_alloc_null_process_diag.log` | memory | allocation failures |
| `draw_calls_diag.log`, `truncation_diag.log` | graphics | draw packets, truncated PM4 packets |

In the PM4 interrupt path, the session also logs the title's interrupt
handler words to the console (first four deliveries, verbose logging only).

## Suggested order for the debugging phase

1. Confirm whether the audio client exhausts its eight credits: count
   callbacks against successful `submit_render_frame()` calls.
2. Use the stop report to see whether the GPU pump thread is still ticking,
   is inside the vsync callback, or is parked behind a `WAIT_REG_MEM` fence.
3. Correlate (2) with the handshake-event and ISR-counter probes to find the
   first producer that stops advancing.

Any fix belongs in generic runtime code with its own tests. Title-specific
probes stay in `title_probes.cpp` and are removed once the cause is found.
