#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <thread>
#include <utility>

#include "xenon/cpu/memory_ordering.hpp"

#if defined(_M_X64) || defined(__x86_64__)
#define XENON_CPU_HOST_SSE2 1
#include <emmintrin.h>
// pshufb, for the partial vector loads: generated game code is built for
// x86-64-v3 (AVX2); other builds keep the byte-copy path.
#if defined(__AVX__) || defined(__SSSE3__)
#define XENON_CPU_HOST_SSSE3 1
#include <tmmintrin.h>
#endif
#endif
#include "xenon/cpu/types.hpp"

// Generated functions are large enough that MSVC declines to inline even a
// short accessor into them, so every guest load and store became a call.
// The native RAM fast path is forced inline; the checked path behind it is
// kept out of line so it does not bloat every access site.
#if defined(_MSC_VER) && !defined(__clang__)
#define XENON_CPU_FORCEINLINE __forceinline
#define XENON_CPU_NOINLINE __declspec(noinline)
#else
#define XENON_CPU_FORCEINLINE inline __attribute__((always_inline))
#define XENON_CPU_NOINLINE __attribute__((noinline))
#endif

namespace xenon::cpu {

class MemoryPort;

// Opt-in write trap for investigations. XENON_WRITE_TRAP=<hex>[,<hex>...]
// names up to kMaxWriteTraps guest addresses; every guest store that changes
// a byte of one of those 32-bit words is reported by
// debug_signal_write_trap() in the probe log signal_write_trap_diag.log
// (with the host stack on Windows), which also needs XENON_PROBE_LOGS=1.
// It generalises an Ace Combat 6 hook that compared two hard-coded addresses
// on every store.
inline constexpr std::size_t kMaxWriteTraps = 4;

namespace write_trap_detail {
inline std::atomic<std::uint32_t> trap_count{0};
inline std::array<std::atomic<GuestAddress>, kMaxWriteTraps> trap_addresses{};
// The overlap test against every trapped word. Out of line: this header is
// inlined into every store of every generated function, so each store site
// carries only the count check and a call (AC6 shard: 0.5% less code than
// the loop inlined at every store).
[[nodiscard]] bool store_hits_trap(GuestAddress address, std::uint32_t size) noexcept;
}  // namespace write_trap_detail

// True when a store of `size` bytes at `address` changes any byte of a
// trapped 32-bit word, whatever its width. With no trap set - every
// production run - a store pays one relaxed load and a branch.
[[nodiscard]] inline bool is_write_trapped(GuestAddress address, std::uint32_t size = 4u) noexcept {
  if (write_trap_detail::trap_count.load(std::memory_order_relaxed) == 0u) [[likely]] return false;
  return write_trap_detail::store_hits_trap(address, size);
}

// Replaces the trapped addresses; at most kMaxWriteTraps are kept.
void set_write_traps(std::span<const GuestAddress> addresses) noexcept;

// Reports one trapped store. Defined out of line (memory_port.cpp) to keep
// <windows.h> and file I/O out of this header.
void debug_signal_write_trap(GuestAddress address, std::uint64_t value);

// Opt-in physical write watch for investigations.
// XENON_WRITE_WATCH=<physical hex>[:<length hex>] (length 16 if omitted)
// reports every guest store that overlaps the range - any width, vector
// stores, block writes and fills included, through whichever virtual alias
// the guest used - in the probe log write_watch_diag.log (with the guest
// cia/lr and the host stack, which names the translated function), up to
// XENON_WRITE_WATCH_REPORTS (decimal, default kMaxWriteWatchReports) of them;
// the log goes beside the probe logs, which need not be enabled. With no
// watch set, a store pays one relaxed load.
inline constexpr std::uint32_t kMaxWriteWatchReports = 256;

// The report limit: XENON_WRITE_WATCH_REPORTS, read once, or the default.
[[nodiscard]] std::uint32_t write_watch_report_limit() noexcept;

namespace write_watch_detail {
inline std::atomic<std::uint32_t> length{0};
inline std::atomic<std::uint32_t> base{0};
}  // namespace write_watch_detail

[[nodiscard]] inline bool write_watch_hit(std::uint32_t physical, std::uint32_t size) noexcept {
  const auto length = write_watch_detail::length.load(std::memory_order_relaxed);
  if (length == 0u) [[likely]] return false;
  const auto base = write_watch_detail::base.load(std::memory_order_relaxed);
  return std::uint64_t(physical) < std::uint64_t(base) + length &&
         std::uint64_t(base) < std::uint64_t(physical) + size;
}

// Replaces the watched range; a zero length turns the watch off.
void set_write_watch(std::uint32_t physical, std::uint32_t length) noexcept;

// Extends the watch to stores the accessors above never see - those of
// separately compiled game code, which inlines them - by write-protecting the
// watched pages in the host physical view and the guest aperture's physical
// aliases (Windows). Called once guest memory exists; without a watch it only
// records where guest memory is, for arm_write_watch().
void guard_write_watch_pages(std::byte* physical_base, std::byte* aperture_base) noexcept;

// Undoes guard_write_watch_pages() for guest memory at `physical_base`, which
// is going away: stops and joins the thread that re-protects the guarded
// pages, makes them writable and removes the exception handler. A no-op for
// memory that is not the guarded one. A later guard_write_watch_pages() can
// guard new memory.
void release_write_watch_pages(std::byte* physical_base) noexcept;
// How many host pages are guarded now, and whether the re-protecting thread
// runs (0 / false off Windows).
[[nodiscard]] std::size_t write_watch_guarded_page_count() noexcept;
[[nodiscard]] bool write_watch_reprotector_running() noexcept;

// The guest page table (fast_memory page entries) a report reads the storing
// thread's guest stack through: each report walks the r1 back chain and lists
// the saved return addresses - the guest call stack, which names the caller
// that the guest cia/lr alone do not. Set once guest memory exists.
void set_write_watch_page_table(std::byte* physical_base,
                                const std::atomic<std::uint64_t>* page_table,
                                std::uint32_t page_count, std::uint32_t page_shift) noexcept;

// Forgets `page_table` if it is the one set (its address space is going).
void release_write_watch_page_table(const std::atomic<std::uint64_t>* page_table) noexcept;

// One big-endian guest word read through that page table without faulting;
// false when the page is not mapped readable RAM or no table is set.
[[nodiscard]] bool write_watch_read_guest32(GuestAddress address, std::uint32_t& value) noexcept;

// The guest call stack from `r1`: the return address saved in each frame
// along the back chain (the Xbox ABI saves LR at -8 from the caller's stack
// pointer), innermost first, at most `capacity` of them.
[[nodiscard]] std::size_t write_watch_guest_backtrace(GuestAddress r1, GuestAddress* out,
                                                      std::size_t capacity) noexcept;

// Sets the watch while the title runs, on a range found only then - the
// buffer a traced call points to (XENON_CALL_TRACE "@watch[...]") - and, once
// guest memory exists, guards its pages as guard_write_watch_pages() does.
// `alias` is the guest address the range was found at: when it is a virtual
// mapping (below 0xA0000000) its pages are guarded too, since the title's
// stores through it reach neither the physical view nor the physical aliases.
// The guarded range is kept for the rest of the run: returns false, changing
// nothing, when a guarded watch is already set or `length` is zero.
[[nodiscard]] bool arm_write_watch(std::uint32_t physical, std::uint32_t length,
                                   GuestAddress alias = 0) noexcept;

// Reports one watched store: `data` is what was stored, in guest byte order
// (at most its first 16 bytes are shown); a fill passes its one byte with
// `fill` set.
void debug_signal_write_watch(GuestAddress address, std::uint32_t physical, std::uint32_t size,
                              const void* data, std::uint32_t data_size, bool fill = false);

// The guest registers of the thread the calling host thread is running, so a
// trapped store also reports the guest cia/lr (the host stack alone cannot
// name the guest instruction when the interpreter executed it). Set for the
// length of a guest dispatch; returns the previous value to restore. Each
// module linking xenon_cpu keeps its own copy.
const struct CpuState* set_write_trap_guest_state(const CpuState* state) noexcept;

// Stable executable-page identity consumed by the native translation cache.
// The physical page prevents an unmap/remap ABA from validating merely because
// a replacement page happens to have the same generation value. A zero
// generation means the guest page is not currently executable.
struct ExecutablePageStamp {
  static constexpr std::uint32_t kInvalidPhysicalPage = 0xFFFFFFFFu;

  std::uint32_t physical_page{kInvalidPhysicalPage};
  std::uint32_t generation{};

  [[nodiscard]] constexpr bool executable() const noexcept {
    return physical_page != kInvalidPhysicalPage && generation != 0u;
  }
  friend constexpr bool operator==(const ExecutablePageStamp&,
                                   const ExecutablePageStamp&) = default;
};

// Compact page-entry contract published by the production Xenon memory system.
// The CPU only consumes this representation; AddressSpace remains the authority
// that creates mappings, permissions, aliases and MMIO overlays.
namespace fast_memory {
inline constexpr std::uint64_t kPhysicalPageMask = (1ull << 17u) - 1u;
inline constexpr std::uint64_t kMapped = 1ull << 17u;
inline constexpr std::uint64_t kRead = 1ull << 18u;
inline constexpr std::uint64_t kWrite = 1ull << 19u;
inline constexpr std::uint64_t kExecute = 1ull << 20u;
inline constexpr std::uint64_t kSlow = 1ull << 21u;
inline constexpr std::uint64_t kNoCache = 1ull << 22u;
inline constexpr std::uint64_t kWriteCombine = 1ull << 23u;
inline constexpr std::uint64_t kDirectAperture = 1ull << 24u;

[[nodiscard]] constexpr std::uint64_t encode_page(
    std::uint32_t physical_page, bool read, bool write, bool execute,
    bool slow = false, bool no_cache = false,
    bool write_combine = false) noexcept {
  return (std::uint64_t{physical_page} & kPhysicalPageMask) | kMapped |
         (read ? kRead : 0) | (write ? kWrite : 0) |
         (execute ? kExecute : 0) | (slow ? kSlow : 0) |
         (no_cache ? kNoCache : 0) |
         (write_combine ? kWriteCombine : 0);
}
}  // namespace fast_memory

// store_conditional32/64's commit step is serialized process-wide through
// this gate - one commit at a time, regardless of which physical address
// each caller's store targets (see claim_store_conditional). A plain
// CAS-and-yield spin here is unfair: a guest thread issuing stwcx./stdcx. in
// a tight retry loop (a legitimate, common pattern - e.g. a timed wait
// polled with no backoff) can keep winning the race against a thread that
// only needs the gate once, starving it indefinitely. That starvation is
// exactly what turned out to be stalling AC6's GPU pump thread: a real
// livelock in this gate, not a guest logic bug. A ticket lock gives every
// waiter strict FIFO service - no matter how hot one caller spins, it
// cannot be served twice while another ticket holder is still waiting.
class ReservationCommitGate {
 public:
  // Deliberately NOT defined inline (see memory_port.cpp): this header is
  // transitively included by every one of a static-recompilation project's
  // generated-function translation units, each already enormous and under
  // heavy /Ob2 inlining pressure. An inline acquire()/release() here was
  // measured to blow up MSVC's per-TU optimization time by well over an
  // order of magnitude (minutes becoming 30+ and still climbing) on the
  // largest generated shards - the actual gate logic is a handful of
  // instructions, so a real call is runtime-free compared to that cost.
  void acquire() noexcept;
  void release() noexcept;
  // True while any ticket is outstanding - i.e. someone holds the gate or is
  // actively waiting to be served. Used by callers that only need to wait
  // for the gate to go quiet (e.g. draining readers before a commit) rather
  // than take it themselves.
  [[nodiscard]] bool held() const noexcept {
    return now_serving_.load(std::memory_order_acquire) !=
           next_ticket_.load(std::memory_order_acquire);
  }
  void reset() noexcept {
    next_ticket_.store(0u, std::memory_order_relaxed);
    now_serving_.store(0u, std::memory_order_relaxed);
  }

 private:
  std::atomic<std::uint64_t> next_ticket_{0u};
  std::atomic<std::uint64_t> now_serving_{0u};
};

// Data needed by the generated-memory fast path. All pointers refer to storage
// whose lifetime is owned by the concrete MemoryPort implementation.
struct FastMemoryView {
  std::byte* physical_base{};
  std::byte* guest_aperture_base{};
  const std::atomic<std::uint64_t>* page_table{};
  std::uint32_t page_count{};
  std::uint32_t page_shift{12};
  std::uint32_t physical_size{};

  // Memory V2 reservation monitor. Xenon has six hardware threads, so active
  // reservations are represented by six compact slots rather than one atomic
  // generation counter for every 128-byte physical granule. The bitmap is a
  // sticky "has ever hosted a reservation" hint: ordinary stores to untouched
  // granules pay only a bit test and never scan the six slots.
  std::atomic<std::uint64_t>* reservation_slots{};
  std::atomic<std::uint64_t>* reservation_seen_bitmap{};
  std::uint32_t reservation_slot_count{};
  std::uint32_t reservation_seen_word_count{};
  std::uint32_t reservation_granule_size{};
  std::uint32_t reservation_granule_count{};
  ReservationCommitGate* reservation_commit_gate{};
  std::atomic<std::uint32_t>* active_reservation_ops{};
  std::atomic<std::uint32_t>* reservation_next_generation{};

  std::atomic<std::uint64_t>* physical_page_epochs{};
  std::uint32_t physical_page_count{};
  std::atomic<std::uint64_t>* global_write_epoch{};
  std::atomic<std::uint32_t>* active_coherency_writers{};
  // Cold GPU/DMA readback reconciliation may briefly close this gate to
  // obtain a stable physical-RAM ownership point. Ordinary stores only pay
  // the uncontended atomic load; no global mutex is involved.
  std::atomic<std::uint32_t>* coherency_commit_gate{};
  std::atomic<std::uint64_t>* coherency_journal_epochs{};
  std::atomic<std::uint64_t>* coherency_journal_ranges{};
  std::atomic<std::uint8_t>* coherency_journal_domains{};
  std::uint32_t coherency_journal_capacity{};

  // Sticky executable-page generations. Zero means the physical page has not
  // hosted executable guest code. Writes increment nonzero generations so
  // native code caches can validate translations without synchronous store
  // callbacks.
  std::atomic<std::uint32_t>* executable_page_generations{};

  // Read-side quiescence for mapping reclamation. A context holds one reader
  // reference for its lifetime. Cold mapping code may unpublish a hot entry
  // immediately, but physical pages retired by that change are not recycled
  // until no context that could have observed the old entry remains alive.
  std::atomic<std::uint32_t>* active_fast_readers{};
  // Grace-period latch for physical-page reclaim. Under sustained concurrent
  // guest memory traffic, active_fast_readers above can be legitimately
  // non-zero essentially continuously (many short-lived accesses overlapping
  // in time), so a reclaim that simply waits for it to hit zero can starve
  // forever even though every individual access is brief. When reclaim needs
  // to run, it sets this flag first; resolve_fast() then declines the fast
  // path for every NEW access (falling back to the always-available slow
  // port) until reclaim clears it, so active_fast_readers is guaranteed to
  // drain within the time it takes already-in-flight (bounded, brief)
  // accesses to finish - not whenever the guest's access pattern happens to
  // produce a natural lull. See AddressSpace::reclaim_retired_physical_pages().
  std::atomic<bool>* reclaim_pending{};

  // Native guest access (AddressSpace::set_native_access). An access then
  // pays no shared atomic: no read guard, no in-flight writer count, no
  // global write epoch or journal entry, and lwarx/stwcx. become a host
  // compare-and-swap against the reserved value, as in XenonRecomp/rexglue.
  // A store only sets its physical page's bit in cpu_dirty_page_bits, and
  // only when the bit is clear; GuestMemoryCoherency collects the bits into
  // page epochs when a consumer asks for an epoch. The reservation, journal,
  // coherency-writer and reader-guard pointers above are left null.
  bool native_access{};
  std::atomic<std::uint64_t>* cpu_dirty_page_bits{};
  // One bit per cpu_dirty_page_bits word, set when that word stops being
  // zero, so an idle collection scans 32 words instead of 2048.
  std::atomic<std::uint64_t>* cpu_dirty_summary_bits{};
};

// Concrete, compiler-inlinable access facade used by generated PPC. Common RAM
// accesses use the compact atomic page table directly. MMIO, faults, unusual
// cross-page accesses and test/reference ports fall back to MemoryPort.
class MemoryAccessContext {
 public:
  explicit MemoryAccessContext(MemoryPort& slow,
                               FastMemoryView fast = {}) noexcept
      : slow_(&slow), fast_(fast), native_inline_(native_inline_eligible(fast)) {
    acquire_read_guard();
  }
  ~MemoryAccessContext() noexcept { release_read_guard(); }
  MemoryAccessContext(const MemoryAccessContext&) = delete;
  MemoryAccessContext& operator=(const MemoryAccessContext&) = delete;
  MemoryAccessContext(MemoryAccessContext&& other) noexcept
      : slow_(std::exchange(other.slow_, nullptr)),
        fast_(other.fast_),
        read_guard_active_(std::exchange(other.read_guard_active_, false)),
        native_inline_(other.native_inline_) {}
  MemoryAccessContext& operator=(MemoryAccessContext&& other) noexcept {
    if (this == &other) return *this;
    release_read_guard();
    slow_ = std::exchange(other.slow_, nullptr);
    fast_ = other.fast_;
    read_guard_active_ = std::exchange(other.read_guard_active_, false);
    native_inline_ = other.native_inline_;
    return *this;
  }

  // True when this context's accessors translate native guest RAM inline
  // (see native_inline_eligible). Exposed for tests and diagnostics.
  [[nodiscard]] bool native_inline() const noexcept { return native_inline_; }

  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint8_t read8(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint16_t read16_be(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint32_t read32_be(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint64_t read64_be(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE Vector128 read128(GuestAddress address);

  XENON_CPU_FORCEINLINE void write8(GuestAddress address, std::uint8_t value);
  XENON_CPU_FORCEINLINE void write16_be(GuestAddress address, std::uint16_t value);
  XENON_CPU_FORCEINLINE void write32_be(GuestAddress address, std::uint32_t value);
  XENON_CPU_FORCEINLINE void write64_be(GuestAddress address, std::uint64_t value);
  XENON_CPU_FORCEINLINE void write128(GuestAddress address, const Vector128& value);

  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint16_t read16_le(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint32_t read32_le(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE std::uint64_t read64_le(GuestAddress address);
  XENON_CPU_FORCEINLINE void write16_le(GuestAddress address, std::uint16_t value);
  XENON_CPU_FORCEINLINE void write32_le(GuestAddress address, std::uint32_t value);
  XENON_CPU_FORCEINLINE void write64_le(GuestAddress address, std::uint64_t value);

  // Range-oriented access used by PPC string/vector-partial operations and
  // cache-block operations. Common RAM is translated page-by-page and performs
  // one reservation/coherency publication per physical chunk rather than one
  // callback/bookkeeping operation per byte. Exceptional pages fall back to
  // the reference MemoryPort range methods.
  void read_bytes(GuestAddress address, std::span<std::byte> destination);
  void write_bytes(GuestAddress address, std::span<const std::byte> source);
  void fill_bytes(GuestAddress address, std::uint32_t size, std::uint8_t value);
  // read_bytes()/write_bytes() of a range inside one aligned 16-byte block
  // (the VMX partial loads and stores): an aligned block never crosses a
  // page, so native RAM takes one page-table lookup and the bytes are copied
  // as they are - no other byte of the block is touched - with a store's
  // write watch and dirty-page publication as write128() has them.
  XENON_CPU_FORCEINLINE void read_quadword_part(GuestAddress address,
                                                std::span<std::byte> destination);
  // lvlx: the bytes from `address` to the end of its 16-byte block, at the
  // start of the result, zeros after. lvrx: the bytes of the block before
  // `address`, at the end of the result, zeros before (all zeros, with no
  // access, when `address` is aligned).
  [[nodiscard]] XENON_CPU_FORCEINLINE Vector128 read_vector_left(GuestAddress address);
  [[nodiscard]] XENON_CPU_FORCEINLINE Vector128 read_vector_right(GuestAddress address);
  XENON_CPU_FORCEINLINE void write_quadword_part(GuestAddress address,
                                                 std::span<const std::byte> source);
  void zero_cache_block(GuestAddress address, std::uint32_t bytes);

  // Reservation operations use the same Memory V2 fast view as ordinary RAM.
  // Slow/MMIO/reference ports retain the virtual fallback contract.
  [[nodiscard]] std::uint64_t reserve32(GuestAddress address, std::uint32_t& value);
  [[nodiscard]] std::uint64_t reserve64(GuestAddress address, std::uint64_t& value);
  [[nodiscard]] bool store_conditional32(GuestAddress address, std::uint64_t token,
                                         std::uint32_t value);
  [[nodiscard]] bool store_conditional64(GuestAddress address, std::uint64_t token,
                                         std::uint64_t value);
  void cancel_reservation(std::uint64_t token) noexcept;

  // Barriers map directly to the canonical host ordering implementation. icbi
  // remains a cold MemoryPort callback because executable-code subscribers live
  // above the raw page table and must be notified synchronously.
  void barrier(BarrierKind kind) noexcept { host_memory_ordering::apply(kind); }
  void instruction_cache_invalidate(GuestAddress address);

  [[nodiscard]] bool has_fast_path() const noexcept {
    return fast_.physical_base && fast_.page_table && fast_.page_count;
  }

  // Classify the guest mapping for PPC ordering semantics without forcing the
  // common generated path back through cold allocation/MMIO metadata. Normal
  // RAM, write-combined and cache-inhibited pages are encoded in the hot page
  // entry. Slow/MMIO pages delegate to the owning MemoryPort.
  [[nodiscard]] MemoryOrderingDomain ordering_domain(
      GuestAddress address) const noexcept;
  [[nodiscard]] ExecutablePageStamp executable_page_stamp(
      GuestAddress address) const noexcept;

  struct PhysicalResolution {
    std::byte* ptr{};
    std::uint32_t physical_address{};
  };

  // Internal fast-resolution hook used by specialized CPU operations such as
  // lwarx/stwcx. The context's read-side guard keeps the translated physical
  // backing alive for the lifetime of the returned resolution.
  [[nodiscard]] bool resolve_physical_ram(GuestAddress address,
                                          std::size_t width, bool write,
                                          std::size_t alignment,
                                          PhysicalResolution& out) const noexcept {
    Resolved resolved{};
    if (!resolve_fast(address, width, write, alignment, resolved)) return false;
    out = {resolved.ptr, resolved.physical_address};
    return true;
  }

  // Releases the constructor-acquired standing guard immediately, for a
  // context whose own object lifetime outlives any single memory access (see
  // ExecutionContext, which holds one MemoryAccessContext for an entire guest
  // thread's run). Physical-page reclamation waits for the guard count to
  // reach zero; a guard held for a whole thread's lifetime - rather than one
  // resolve-and-touch - means it may never do so under sustained
  // multi-threaded guest execution, permanently starving reclaim even though
  // the guest has genuinely freed the memory. Each accessor below instead
  // takes its own ScopedReadGuard around just its resolve-and-touch, so
  // correctness is preserved while the standing guard is dropped.
  void detach_standing_guard() noexcept { release_read_guard(); }

  // RAII helper scoping a guard to exactly one resolve-and-touch operation.
  // Deliberately self-contained (does not touch read_guard_active_, which
  // exists only to make the constructor/destructor/move guard correct) so it
  // can be taken and released many times over a context's lifetime, nested or
  // sequential, without disturbing that separate bookkeeping.
  class ScopedReadGuard {
   public:
    explicit ScopedReadGuard(const MemoryAccessContext& owner) noexcept {
      if (owner.fast_.active_fast_readers && owner.has_fast_path()) {
        counter_ = owner.fast_.active_fast_readers;
        counter_->fetch_add(1u, std::memory_order_acq_rel);
      }
    }
    ~ScopedReadGuard() noexcept {
      if (counter_) counter_->fetch_sub(1u, std::memory_order_release);
    }
    ScopedReadGuard(const ScopedReadGuard&) = delete;
    ScopedReadGuard& operator=(const ScopedReadGuard&) = delete;

   private:
    std::atomic<std::uint32_t>* counter_{};
  };

 private:
  struct Resolved {
    std::byte* ptr{};
    std::uint32_t physical_address{};
    MemoryOrderingDomain ordering_domain{MemoryOrderingDomain::Normal};
  };

  [[nodiscard]] bool resolve_fast(GuestAddress address, std::size_t width,
                                  bool write, std::size_t alignment,
                                  Resolved& out) const noexcept;
  [[nodiscard]] bool begin_write(std::uint32_t physical_address,
                                 std::uint32_t width) const noexcept;
  void complete_write(std::uint32_t physical_address, std::uint32_t width,
                      bool reservation_participant,
                      MemoryOrderingDomain ordering_domain) const noexcept;

  // The native RAM fast path. A native view (AddressSpace::set_native_access)
  // with the production geometry - 4 KiB pages covering the whole 32-bit
  // space, 512 MiB of page-aligned physical RAM, no aperture, reclaim latch
  // or reader guard - translates a naturally aligned access with one page
  // table load. Anything else (another geometry, a strict view, an unaligned
  // or page-crossing access, MMIO, a slow or unmapped page) takes the checked
  // path below, which is the complete implementation.
  static constexpr std::uint32_t kNativePageShift = 12u;
  static constexpr std::uint32_t kNativePageMask = (1u << kNativePageShift) - 1u;
  [[nodiscard]] static bool native_inline_eligible(const FastMemoryView& fast) noexcept {
    constexpr std::uint64_t kPhysicalPages = fast_memory::kPhysicalPageMask + 1u;
    return fast.native_access && fast.physical_base && fast.page_table &&
           fast.page_shift == kNativePageShift &&
           fast.page_count == (1u << (32u - kNativePageShift)) &&
           !fast.guest_aperture_base && !fast.reclaim_pending &&
           !fast.active_fast_readers &&
           std::uint64_t{fast.physical_size} >= (kPhysicalPages << kNativePageShift) &&
           fast.physical_page_count >= kPhysicalPages && fast.cpu_dirty_page_bits &&
           fast.executable_page_generations &&
           (reinterpret_cast<std::uintptr_t>(fast.physical_base) & kNativePageMask) == 0u;
  }
  template <std::uint32_t Width, std::uint32_t Align>
  [[nodiscard]] XENON_CPU_FORCEINLINE std::byte* native_ram(
      GuestAddress address, std::uint64_t permission,
      std::uint32_t& physical_page) const noexcept {
    static_assert(Align != 0u && (Align & (Align - 1u)) == 0u && Width <= 16u);
    if (!native_inline_) return nullptr;
    if ((address & (Align - 1u)) != 0u) return nullptr;
    if constexpr (Width > Align) {
      if ((address & kNativePageMask) > (kNativePageMask + 1u) - Width) return nullptr;
    }
    const auto entry =
        fast_.page_table[address >> kNativePageShift].load(std::memory_order_acquire);
    if ((entry & (fast_memory::kMapped | permission | fast_memory::kSlow)) !=
        (fast_memory::kMapped | permission)) {
      return nullptr;
    }
    physical_page = static_cast<std::uint32_t>(entry & fast_memory::kPhysicalPageMask);
    return fast_.physical_base + (std::size_t{physical_page} << kNativePageShift) +
           (address & kNativePageMask);
  }
  // What a native store publishes (publish_write_metadata): its page's CPU
  // dirty bit, and a new generation when the page holds executable code.
  // Both are a load in the common case of a dirty data page.
  XENON_CPU_FORCEINLINE void native_note_store(std::uint32_t physical_page) const noexcept {
    const auto bit = std::uint64_t{1} << (physical_page & 63u);
    if ((fast_.cpu_dirty_page_bits[physical_page >> 6u].load(std::memory_order_relaxed) & bit) ==
            0u ||
        fast_.executable_page_generations[physical_page].load(std::memory_order_relaxed) !=
            0u) [[unlikely]] {
      native_publish_store(physical_page);
    }
  }
  XENON_CPU_NOINLINE void native_publish_store(std::uint32_t physical_page) const noexcept;
  template <typename T>
  [[nodiscard]] XENON_CPU_FORCEINLINE T read_value(GuestAddress address, bool little_endian);
  template <typename T>
  XENON_CPU_FORCEINLINE void write_value(GuestAddress address, T value, bool little_endian);

  // The checked path: the full Memory V2 implementation for every access.
  template <typename T>
  [[nodiscard]] XENON_CPU_NOINLINE T read_integer(GuestAddress address, bool little_endian);
  template <typename T>
  XENON_CPU_NOINLINE void write_integer(GuestAddress address, T value, bool little_endian);
  [[nodiscard]] XENON_CPU_NOINLINE std::uint8_t read8_checked(GuestAddress address);
  XENON_CPU_NOINLINE void write8_checked(GuestAddress address, std::uint8_t value);
  [[nodiscard]] XENON_CPU_NOINLINE Vector128 read128_checked(GuestAddress address);
  XENON_CPU_NOINLINE void write128_checked(GuestAddress address, const Vector128& value);
  template <typename T>
  [[nodiscard]] bool native_store_conditional(GuestAddress address,
                                              std::uint64_t token, T value);

  template <typename T>
  [[nodiscard]] static T byteswap_if(T value, bool swap) noexcept;

  void acquire_read_guard() noexcept {
    if (!fast_.active_fast_readers || !has_fast_path()) return;
    fast_.active_fast_readers->fetch_add(1u, std::memory_order_acq_rel);
    read_guard_active_ = true;
  }
  void release_read_guard() noexcept {
    if (!read_guard_active_ || !fast_.active_fast_readers) return;
    fast_.active_fast_readers->fetch_sub(1u, std::memory_order_release);
    read_guard_active_ = false;
  }

  MemoryPort* slow_{};
  FastMemoryView fast_{};
  bool read_guard_active_{};
  // Sits in read_guard_active_'s tail padding, so ExecutionContext, which
  // embeds this class ahead of fields game modules read, keeps its layout.
  bool native_inline_{};
};

// Deliberately tiny CPU-facing contract. This is NOT the RAM subsystem.
class MemoryPort {
 public:
  virtual ~MemoryPort() = default;

  // One acquisition per generated function replaces virtual dispatch on each
  // ordinary load/store. Test fixtures use the default slow-only context;
  // production AddressSpace overrides this with the compact Memory V2 view.
  [[nodiscard]] virtual MemoryAccessContext access_context() noexcept {
    return MemoryAccessContext(*this);
  }

  virtual std::uint8_t read8(GuestAddress address) = 0;
  virtual std::uint16_t read16_be(GuestAddress address) = 0;
  virtual std::uint32_t read32_be(GuestAddress address) = 0;
  // Instruction fetch stays distinct from an ordinary data read so the
  // production memory model can enforce Execute protection for dynamic/native
  // translation without adding an interpreter. Test/reference memories may
  // use ordinary big-endian reads.
  virtual std::uint32_t fetch32_be(GuestAddress address) {
    return read32_be(address);
  }
  virtual std::uint64_t read64_be(GuestAddress address) = 0;
  virtual Vector128 read128(GuestAddress address) = 0;

  virtual void write8(GuestAddress address, std::uint8_t value) = 0;
  virtual void write16_be(GuestAddress address, std::uint16_t value) = 0;
  virtual void write32_be(GuestAddress address, std::uint32_t value) = 0;
  virtual void write64_be(GuestAddress address, std::uint64_t value) = 0;
  virtual void write128(GuestAddress address, const Vector128& value) = 0;

  // Byte-reversed PPC instructions are explicitly little-endian relative to
  // normal big-endian guest accesses.
  virtual std::uint16_t read16_le(GuestAddress address) = 0;
  virtual std::uint32_t read32_le(GuestAddress address) = 0;
  virtual std::uint64_t read64_le(GuestAddress address) = 0;
  virtual void write16_le(GuestAddress address, std::uint16_t value) = 0;
  virtual void write32_le(GuestAddress address, std::uint32_t value) = 0;
  virtual void write64_le(GuestAddress address, std::uint64_t value) = 0;

  // Cold/reference range fallback. Production generated code reaches these
  // only for MMIO, faults, unusual mappings, or MemoryPort implementations
  // without a Memory V2 fast view. Concrete reference/test ports may override
  // them with native contiguous operations.
  virtual void read_bytes(GuestAddress address, std::span<std::byte> destination) {
    for (std::size_t i = 0; i < destination.size(); ++i) {
      destination[i] = static_cast<std::byte>(read8(address + static_cast<GuestAddress>(i)));
    }
  }
  virtual void write_bytes(GuestAddress address, std::span<const std::byte> source) {
    for (std::size_t i = 0; i < source.size(); ++i) {
      write8(address + static_cast<GuestAddress>(i),
             std::to_integer<std::uint8_t>(source[i]));
    }
  }
  virtual void fill_bytes(GuestAddress address, std::uint32_t size,
                          std::uint8_t value) {
    for (std::uint32_t i = 0; i < size; ++i) write8(address + i, value);
  }

  // Reservation operations return an opaque monitor token. The production
  // memory system owns invalidation across aliases and hardware threads.
  virtual std::uint64_t reserve32(GuestAddress address, std::uint32_t& value) = 0;
  virtual std::uint64_t reserve64(GuestAddress address, std::uint64_t& value) = 0;
  virtual bool store_conditional32(GuestAddress address, std::uint64_t token,
                                   std::uint32_t value) = 0;
  virtual bool store_conditional64(GuestAddress address, std::uint64_t token,
                                   std::uint64_t value) = 0;
  // A new load-reserve replaces the previous reservation held by that Xenon
  // hardware thread. Generated code calls this before overwriting CpuState's
  // token, and also when a mismatched conditional store must clear it. Test
  // ports that use generation-only reservations may leave this as a no-op.
  virtual void cancel_reservation(std::uint64_t token) noexcept { (void)token; }

  // Atomic compare-and-swap of a naturally aligned big-endian guest word, for
  // host code that implements a guest-visible atomic (kernel spin locks,
  // interlocked lists): when the word holds `expected` it becomes `desired`.
  // Returns the value observed, which equals `expected` exactly when the swap
  // happened. Coherent with guest lwarx/stwcx. on the same word. This default
  // is the guest's own sequence - load-reserve, compare, store-conditional,
  // retried when the conditional store loses its reservation; a memory system
  // with a cheaper coherent atomic overrides it.
  virtual std::uint32_t compare_exchange32_be(GuestAddress address, std::uint32_t expected,
                                              std::uint32_t desired) {
    for (;;) {
      std::uint32_t current = 0u;
      const auto token = reserve32(address, current);
      if (current != expected) {
        cancel_reservation(token);
        return current;
      }
      if (store_conditional32(address, token, desired)) return expected;
    }
  }
  virtual std::uint64_t compare_exchange64_be(GuestAddress address, std::uint64_t expected,
                                              std::uint64_t desired) {
    for (;;) {
      std::uint64_t current = 0u;
      const auto token = reserve64(address, current);
      if (current != expected) {
        cancel_reservation(token);
        return current;
      }
      if (store_conditional64(address, token, desired)) return expected;
    }
  }

  // Ordering-domain query is intentionally cold: barrier instructions need it
  // for validation/tooling, while ordinary loads/stores never call it. Test
  // ports default to normal cached RAM.
  [[nodiscard]] virtual MemoryOrderingDomain ordering_domain(
      GuestAddress address) const noexcept {
    (void)address;
    return MemoryOrderingDomain::Normal;
  }

  // Cold executable-translation validation hook. Normal loads/stores never
  // call this. Production AddressSpace returns physical identity + generation;
  // fixtures without executable-memory semantics may retain the zero default.
  [[nodiscard]] virtual ExecutablePageStamp executable_page_stamp(
      GuestAddress address) const noexcept {
    (void)address;
    return {};
  }

  virtual void barrier(BarrierKind kind) = 0;
  virtual void zero_cache_block(GuestAddress address, std::uint32_t bytes) = 0;
  virtual void instruction_cache_invalidate(GuestAddress address) = 0;
};

namespace detail {

template <typename T>
[[nodiscard]] inline T atomic_load_relaxed(std::byte* ptr) noexcept {
  auto& object = *reinterpret_cast<T*>(ptr);
  std::atomic_ref<T> atomic(object);
  return atomic.load(std::memory_order_relaxed);
}

template <typename T>
inline void atomic_store_relaxed(std::byte* ptr, T value) noexcept {
  auto& object = *reinterpret_cast<T*>(ptr);
  std::atomic_ref<T> atomic(object);
  atomic.store(value, std::memory_order_relaxed);
}

// A guest vector load or store (lvx/stvx and the VMX128 forms) as one
// 16-byte host access. Two 8-byte atomics (the portable form) left the value
// in two halves that the vector unit then read back through memory as one
// 16-byte load, which store forwarding cannot satisfy: a stall on every
// guest vector access, measured as most of AC6's audio mixer loop. On x86-64
// one unaligned-capable SSE access replaces them; where the address is
// 16-byte aligned (every lvx/stvx) it is also a single-copy atomic access on
// processors with AVX, which the generated code requires.
// Returned as a value (bit_cast), not stored into a caller's Vector128: a
// default-constructed Vector128 is zero-filled first, and the compiler kept
// it in a stack slot that every use then reloaded.
[[nodiscard]] XENON_CPU_FORCEINLINE Vector128 load128_relaxed(std::byte* ptr) noexcept {
#if defined(XENON_CPU_HOST_SSE2)
  return std::bit_cast<Vector128>(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr)));
#else
  const auto lo = atomic_load_relaxed<std::uint64_t>(ptr);
  const auto hi = atomic_load_relaxed<std::uint64_t>(ptr + 8u);
  Vector128 out;
  std::memcpy(out.bytes.data(), &lo, sizeof(lo));
  std::memcpy(out.bytes.data() + 8u, &hi, sizeof(hi));
  return out;
#endif
}

XENON_CPU_FORCEINLINE void store128_relaxed(std::byte* ptr, const Vector128& value) noexcept {
#if defined(XENON_CPU_HOST_SSE2)
  _mm_storeu_si128(reinterpret_cast<__m128i*>(ptr),
                   _mm_load_si128(reinterpret_cast<const __m128i*>(value.bytes.data())));
#else
  std::uint64_t lo{}, hi{};
  std::memcpy(&lo, value.bytes.data(), sizeof(lo));
  std::memcpy(&hi, value.bytes.data() + 8u, sizeof(hi));
  atomic_store_relaxed<std::uint64_t>(ptr, lo);
  atomic_store_relaxed<std::uint64_t>(ptr + 8u, hi);
#endif
}

inline void atomic_copy_from_guest(std::byte* source,
                                   std::span<std::byte> destination) noexcept {
  std::size_t offset = 0;
  while (offset < destination.size() &&
         (reinterpret_cast<std::uintptr_t>(source + offset) & 7u)) {
    destination[offset] = static_cast<std::byte>(
        atomic_load_relaxed<std::uint8_t>(source + offset));
    ++offset;
  }
  while (offset + sizeof(std::uint64_t) <= destination.size()) {
    const auto value = atomic_load_relaxed<std::uint64_t>(source + offset);
    std::memcpy(destination.data() + offset, &value, sizeof(value));
    offset += sizeof(value);
  }
  while (offset < destination.size()) {
    destination[offset] = static_cast<std::byte>(
        atomic_load_relaxed<std::uint8_t>(source + offset));
    ++offset;
  }
}

inline void atomic_copy_to_guest(std::byte* destination,
                                 std::span<const std::byte> source) noexcept {
  std::size_t offset = 0;
  while (offset < source.size() &&
         (reinterpret_cast<std::uintptr_t>(destination + offset) & 7u)) {
    atomic_store_relaxed<std::uint8_t>(
        destination + offset, std::to_integer<std::uint8_t>(source[offset]));
    ++offset;
  }
  while (offset + sizeof(std::uint64_t) <= source.size()) {
    std::uint64_t value{};
    std::memcpy(&value, source.data() + offset, sizeof(value));
    atomic_store_relaxed<std::uint64_t>(destination + offset, value);
    offset += sizeof(value);
  }
  while (offset < source.size()) {
    atomic_store_relaxed<std::uint8_t>(
        destination + offset, std::to_integer<std::uint8_t>(source[offset]));
    ++offset;
  }
}

inline void atomic_memmove_guest(std::byte* destination, std::byte* source,
                                 std::size_t size) noexcept {
  if (!size || destination == source) return;

  const bool backward = destination > source && destination < source + size;
  if (!backward) {
    std::size_t offset = 0;
    while (offset < size &&
           (((reinterpret_cast<std::uintptr_t>(destination + offset) |
              reinterpret_cast<std::uintptr_t>(source + offset)) &
             (alignof(std::uint64_t) - 1u)) != 0u)) {
      const auto value = atomic_load_relaxed<std::uint8_t>(source + offset);
      atomic_store_relaxed<std::uint8_t>(destination + offset, value);
      ++offset;
    }
    while (offset + sizeof(std::uint64_t) <= size) {
      const auto value = atomic_load_relaxed<std::uint64_t>(source + offset);
      atomic_store_relaxed<std::uint64_t>(destination + offset, value);
      offset += sizeof(std::uint64_t);
    }
    while (offset < size) {
      const auto value = atomic_load_relaxed<std::uint8_t>(source + offset);
      atomic_store_relaxed<std::uint8_t>(destination + offset, value);
      ++offset;
    }
    return;
  }

  std::size_t offset = size;
  while (offset &&
         (((reinterpret_cast<std::uintptr_t>(destination + offset) |
            reinterpret_cast<std::uintptr_t>(source + offset)) &
           (alignof(std::uint64_t) - 1u)) != 0u)) {
    --offset;
    const auto value = atomic_load_relaxed<std::uint8_t>(source + offset);
    atomic_store_relaxed<std::uint8_t>(destination + offset, value);
  }
  while (offset >= sizeof(std::uint64_t)) {
    offset -= sizeof(std::uint64_t);
    const auto value = atomic_load_relaxed<std::uint64_t>(source + offset);
    atomic_store_relaxed<std::uint64_t>(destination + offset, value);
  }
  while (offset) {
    --offset;
    const auto value = atomic_load_relaxed<std::uint8_t>(source + offset);
    atomic_store_relaxed<std::uint8_t>(destination + offset, value);
  }
}

inline void atomic_fill_guest(std::byte* destination, std::size_t size,
                              std::uint8_t value) noexcept {
  std::size_t offset = 0;
  while (offset < size &&
         (reinterpret_cast<std::uintptr_t>(destination + offset) & 7u)) {
    atomic_store_relaxed<std::uint8_t>(destination + offset, value);
    ++offset;
  }
  const auto wide = std::uint64_t{value} * 0x0101010101010101ull;
  while (offset + sizeof(std::uint64_t) <= size) {
    atomic_store_relaxed<std::uint64_t>(destination + offset, wide);
    offset += sizeof(wide);
  }
  while (offset < size) {
    atomic_store_relaxed<std::uint8_t>(destination + offset, value);
    ++offset;
  }
}

}  // namespace detail

inline bool MemoryAccessContext::resolve_fast(GuestAddress address,
                                              std::size_t width, bool write,
                                              std::size_t alignment,
                                              Resolved& out) const noexcept {
  if (!has_fast_path() || !width) return false;
  // Decline the fast path while a reclaim is draining readers - see
  // FastMemoryView::reclaim_pending's comment. The caller's existing
  // fallback (slow_->...) handles this exactly like any other "fast path
  // unavailable" case; no accessor-specific change is needed.
  if (fast_.reclaim_pending && fast_.reclaim_pending->load(std::memory_order_acquire)) {
    return false;
  }
  const auto last64 = std::uint64_t{address} + width - 1u;
  if (last64 > (std::numeric_limits<GuestAddress>::max)()) return false;
  const auto last = static_cast<GuestAddress>(last64);
  const auto first_page = address >> fast_.page_shift;
  if (first_page >= fast_.page_count ||
      first_page != (last >> fast_.page_shift)) {
    return false;
  }

  const auto entry = fast_.page_table[first_page].load(std::memory_order_acquire);
  const auto permission = write ? fast_memory::kWrite : fast_memory::kRead;
  if ((entry & (fast_memory::kMapped | permission)) !=
          (fast_memory::kMapped | permission) ||
      (entry & fast_memory::kSlow)) {
    return false;
  }

  const auto page_size = std::uint32_t{1} << fast_.page_shift;
  const auto physical_page = static_cast<std::uint32_t>(
      entry & fast_memory::kPhysicalPageMask);
  const auto physical64 = std::uint64_t{physical_page} * page_size +
                          (address & (page_size - 1u));
  if (physical64 + width > fast_.physical_size) return false;
  const auto physical = static_cast<std::uint32_t>(physical64);
  auto* ptr = (entry & fast_memory::kDirectAperture) &&
                  fast_.guest_aperture_base
              ? fast_.guest_aperture_base + address
              : fast_.physical_base + physical;
  if (alignment > 1u &&
      (reinterpret_cast<std::uintptr_t>(ptr) & (alignment - 1u)) != 0) {
    return false;
  }
  const auto ordering_domain =
      (entry & fast_memory::kNoCache)
          ? MemoryOrderingDomain::CacheInhibited
          : (entry & fast_memory::kWriteCombine)
                ? MemoryOrderingDomain::WriteCombined
                : MemoryOrderingDomain::Normal;
  out = {ptr, physical, ordering_domain};
  return true;
}

inline MemoryOrderingDomain MemoryAccessContext::ordering_domain(
    GuestAddress address) const noexcept {
  if (!has_fast_path()) return slow_->ordering_domain(address);
  const auto page = address >> fast_.page_shift;
  if (page >= fast_.page_count) return slow_->ordering_domain(address);
  const auto entry = fast_.page_table[page].load(std::memory_order_acquire);
  if (entry & fast_memory::kSlow) return slow_->ordering_domain(address);
  if ((entry & fast_memory::kMapped) == 0u) {
    return slow_->ordering_domain(address);
  }
  if (entry & fast_memory::kNoCache) {
    return MemoryOrderingDomain::CacheInhibited;
  }
  if (entry & fast_memory::kWriteCombine) {
    return MemoryOrderingDomain::WriteCombined;
  }
  return MemoryOrderingDomain::Normal;
}

inline ExecutablePageStamp MemoryAccessContext::executable_page_stamp(
    GuestAddress address) const noexcept {
  if (has_fast_path() && fast_.executable_page_generations &&
      fast_.physical_page_count) {
    const auto page = static_cast<std::uint32_t>(address >> fast_.page_shift);
    if (page < fast_.page_count) {
      const auto entry = fast_.page_table[page].load(std::memory_order_acquire);
      if ((entry & (fast_memory::kMapped | fast_memory::kExecute)) ==
          (fast_memory::kMapped | fast_memory::kExecute)) {
        const auto physical_page = static_cast<std::uint32_t>(
            entry & fast_memory::kPhysicalPageMask);
        if (physical_page < fast_.physical_page_count) {
          const auto generation = fast_.executable_page_generations[physical_page]
                                      .load(std::memory_order_acquire);
          if (generation) return {physical_page, generation};
        }
      }
      return {};
    }
  }
  return slow_ ? slow_->executable_page_stamp(address) : ExecutablePageStamp{};
}


namespace reservation_monitor_detail {

inline constexpr std::uint64_t kReservationTokenSlotMask = 0x7ull;

[[nodiscard]] constexpr std::uint64_t make_token(
    std::uint32_t slot_index, std::uint32_t generation) noexcept {
  return (std::uint64_t{generation} << 3u) |
         std::uint64_t{slot_index + 1u};
}

[[nodiscard]] constexpr bool decode_token(
    std::uint64_t token, std::uint32_t& slot_index,
    std::uint32_t& generation) noexcept {
  const auto encoded_slot =
      static_cast<std::uint32_t>(token & kReservationTokenSlotMask);
  if (encoded_slot == 0u || encoded_slot > 6u) return false;
  slot_index = encoded_slot - 1u;
  generation = static_cast<std::uint32_t>(token >> 3u);
  return generation != 0u;
}

inline constexpr std::uint64_t kPhysicalAddressMask = (1ull << 29u) - 1u;
inline constexpr unsigned kStatusShift = 29u;
inline constexpr std::uint64_t kStatusMask = 0x3ull << kStatusShift;
inline constexpr std::uint64_t kWidth64 = 1ull << 31u;
inline constexpr unsigned kGenerationShift = 32u;

enum class SlotStatus : std::uint64_t {
  Inactive = 0,
  Active = 1,
  Committing = 2,
};

[[nodiscard]] inline SlotStatus slot_status(std::uint64_t descriptor) noexcept {
  return static_cast<SlotStatus>((descriptor & kStatusMask) >> kStatusShift);
}
[[nodiscard]] inline std::uint32_t slot_physical_address(
    std::uint64_t descriptor) noexcept {
  return static_cast<std::uint32_t>(descriptor & kPhysicalAddressMask);
}
[[nodiscard]] inline std::uint32_t slot_generation(
    std::uint64_t descriptor) noexcept {
  return static_cast<std::uint32_t>(descriptor >> kGenerationShift);
}
[[nodiscard]] inline std::uint32_t slot_width(
    std::uint64_t descriptor) noexcept {
  return descriptor & kWidth64 ? 8u : 4u;
}
[[nodiscard]] inline std::uint64_t encode_slot(
    std::uint32_t physical_address, std::uint32_t width,
    std::uint32_t generation, SlotStatus status) noexcept {
  return (std::uint64_t{generation} << kGenerationShift) |
         (width == 8u ? kWidth64 : 0u) |
         (static_cast<std::uint64_t>(status) << kStatusShift) |
         (std::uint64_t{physical_address} & kPhysicalAddressMask);
}

// Reservation <-> plain-store ordering (XEN-005). A reserve publishes its
// claim (seen bit, slot) and then reads the in-flight writer count; a plain
// writer publishes itself in that count and then reads the seen bits and
// slots. That is the store-buffering pattern: with acquire/release alone both
// sides may read the other's old value, so the reserve keeps a reservation a
// writer never invalidated. These operations are sequentially consistent so
// at least one side sees the other (the same instructions as acq_rel on x86-64
// and ARMv8, whose acquire/release are already RCsc).
[[nodiscard]] inline bool reservation_seen(const FastMemoryView& fast,
                                           std::uint32_t granule) noexcept {
  if (!fast.reservation_seen_bitmap || !fast.reservation_seen_word_count) {
    return false;
  }
  const auto word = granule >> 6u;
  if (word >= fast.reservation_seen_word_count) return false;
  const auto bit = std::uint64_t{1} << (granule & 63u);
  return (fast.reservation_seen_bitmap[word].load(std::memory_order_seq_cst) &
          bit) != 0u;
}

[[nodiscard]] inline bool range_has_seen_reservation(
    const FastMemoryView& fast, std::uint32_t physical_address,
    std::uint32_t width) noexcept {
  if (!width || !fast.reservation_granule_size ||
      !fast.reservation_granule_count) {
    return false;
  }
  const auto first = physical_address / fast.reservation_granule_size;
  const auto last = static_cast<std::uint32_t>(std::min<std::uint64_t>(
      (std::uint64_t{physical_address} + width - 1u) /
          fast.reservation_granule_size,
      fast.reservation_granule_count - 1u));
  for (auto granule = first; granule <= last; ++granule) {
    if (reservation_seen(fast, granule)) return true;
  }
  return false;
}

inline void invalidate_range(const FastMemoryView& fast,
                             std::uint32_t physical_address,
                             std::uint32_t width) noexcept {
  if (!width || !fast.reservation_slots || !fast.reservation_slot_count ||
      !fast.reservation_granule_size || !fast.reservation_granule_count) {
    return;
  }
  const auto first = physical_address / fast.reservation_granule_size;
  const auto last = static_cast<std::uint32_t>(std::min<std::uint64_t>(
      (std::uint64_t{physical_address} + width - 1u) /
          fast.reservation_granule_size,
      fast.reservation_granule_count - 1u));
  bool any_seen = false;
  for (auto granule = first; granule <= last; ++granule) {
    if (reservation_seen(fast, granule)) {
      any_seen = true;
      break;
    }
  }
  if (!any_seen) return;

  for (std::uint32_t slot_index = 0; slot_index < fast.reservation_slot_count;
       ++slot_index) {
    auto& slot = fast.reservation_slots[slot_index];
    auto descriptor = slot.load(std::memory_order_seq_cst);
    for (;;) {
      if (slot_status(descriptor) != SlotStatus::Active) break;
      const auto slot_granule =
          slot_physical_address(descriptor) / fast.reservation_granule_size;
      if (slot_granule < first || slot_granule > last) break;
      if (slot.compare_exchange_weak(descriptor, 0u,
                                     std::memory_order_acq_rel,
                                     std::memory_order_acquire)) {
        break;
      }
    }
  }
}

[[nodiscard]] inline bool reservation_fast_ready(
    const FastMemoryView& fast) noexcept {
  return fast.reservation_slots && fast.reservation_seen_bitmap &&
         fast.reservation_slot_count && fast.reservation_seen_word_count &&
         fast.reservation_granule_size && fast.reservation_granule_count &&
         fast.reservation_commit_gate && fast.active_reservation_ops &&
         fast.reservation_next_generation && fast.global_write_epoch &&
         fast.active_coherency_writers;
}

inline void begin_reservation_operation(const FastMemoryView& fast) noexcept {
  for (;;) {
    while (fast.reservation_commit_gate->held()) std::this_thread::yield();
    fast.active_reservation_ops->fetch_add(1u, std::memory_order_acq_rel);
    if (!fast.reservation_commit_gate->held()) return;
    fast.active_reservation_ops->fetch_sub(1u, std::memory_order_release);
  }
}

inline void end_reservation_operation(const FastMemoryView& fast) noexcept {
  fast.active_reservation_ops->fetch_sub(1u, std::memory_order_release);
}

[[nodiscard]] inline std::uint64_t claim_reservation(
    const FastMemoryView& fast, std::uint32_t physical_address,
    std::uint32_t width) noexcept {
  if (!reservation_fast_ready(fast) || physical_address >= fast.physical_size ||
      (width != 4u && width != 8u)) return 0u;

  const auto granule = physical_address / fast.reservation_granule_size;
  if (granule >= fast.reservation_granule_count) return 0u;
  const auto word = granule >> 6u;
  if (word >= fast.reservation_seen_word_count) return 0u;
  const auto bit = std::uint64_t{1} << (granule & 63u);
  fast.reservation_seen_bitmap[word].fetch_or(bit, std::memory_order_seq_cst);

  auto generation = fast.reservation_next_generation->fetch_add(
      1u, std::memory_order_acq_rel);
  if (generation == 0u) {
    generation = fast.reservation_next_generation->fetch_add(
        1u, std::memory_order_acq_rel);
    if (generation == 0u) generation = 1u;
  }

  const auto descriptor = encode_slot(
      physical_address, width, generation, SlotStatus::Active);
  for (std::uint32_t slot_index = 0; slot_index < fast.reservation_slot_count;
       ++slot_index) {
    auto expected = std::uint64_t{0};
    if (fast.reservation_slots[slot_index].compare_exchange_strong(
            expected, descriptor, std::memory_order_seq_cst,
            std::memory_order_acquire)) {
      return make_token(slot_index, generation);
    }
  }
  return 0u;
}

inline void cancel_reservation(const FastMemoryView& fast,
                               std::uint64_t token) noexcept {
  std::uint32_t slot_index = 0u;
  std::uint32_t generation = 0u;
  if (!reservation_fast_ready(fast) ||
      !decode_token(token, slot_index, generation) ||
      slot_index >= fast.reservation_slot_count) return;
  auto& slot = fast.reservation_slots[slot_index];
  auto descriptor = slot.load(std::memory_order_acquire);
  for (;;) {
    if (descriptor == 0u || slot_generation(descriptor) != generation ||
        slot_status(descriptor) != SlotStatus::Active) return;
    if (slot.compare_exchange_weak(descriptor, 0u, std::memory_order_acq_rel,
                                   std::memory_order_acquire)) return;
  }
}

[[nodiscard]] inline bool claim_store_conditional(
    const FastMemoryView& fast, std::uint32_t physical_address,
    std::uint32_t width, std::uint64_t token, std::uint32_t& slot_index,
    std::uint64_t& committing_descriptor) noexcept {
  std::uint32_t generation = 0u;
  if (!reservation_fast_ready(fast) ||
      !decode_token(token, slot_index, generation) ||
      slot_index >= fast.reservation_slot_count) return false;

  auto& slot = fast.reservation_slots[slot_index];
  auto descriptor = slot.load(std::memory_order_acquire);
  if (descriptor == 0u || slot_status(descriptor) != SlotStatus::Active ||
      slot_generation(descriptor) != generation ||
      slot_physical_address(descriptor) != physical_address ||
      slot_width(descriptor) != width) {
    cancel_reservation(fast, token);
    return false;
  }

  committing_descriptor = encode_slot(
      physical_address, width, generation, SlotStatus::Committing);
  return slot.compare_exchange_strong(descriptor, committing_descriptor,
                                      std::memory_order_acq_rel,
                                      std::memory_order_acquire);
}

// Native access: sets the dirty bit of every physical page in the range.
// The bit is tested first so a page that is already dirty costs one load,
// not a shared read-modify-write. A store whose test saw the bit set can
// still sit in the store buffer when the collector clears the bit; the
// collector's process-wide write-buffer flush (GuestMemoryCoherency::
// collect_cpu_dirty_pages) makes it visible before any consumer reads.
inline void mark_cpu_dirty_pages(const FastMemoryView& fast,
                                 std::uint32_t physical_address,
                                 std::uint32_t width) noexcept {
  if (!fast.cpu_dirty_page_bits || !fast.physical_page_count || !width) return;
  constexpr std::uint32_t kPhysicalPageShift = 12u;
  const auto first = physical_address >> kPhysicalPageShift;
  if (first >= fast.physical_page_count) return;
  const auto last = static_cast<std::uint32_t>(std::min<std::uint64_t>(
      (std::uint64_t{physical_address} + width - 1u) >> kPhysicalPageShift,
      fast.physical_page_count - 1u));
  for (auto page = first; page <= last; ++page) {
    const auto word_index = page >> 6u;
    auto& word = fast.cpu_dirty_page_bits[word_index];
    const auto bit = std::uint64_t{1} << (page & 63u);
    if ((word.load(std::memory_order_relaxed) & bit) != 0u) continue;
    if (word.fetch_or(bit, std::memory_order_release) == 0u &&
        fast.cpu_dirty_summary_bits) {
      fast.cpu_dirty_summary_bits[word_index >> 6u].fetch_or(
          std::uint64_t{1} << (word_index & 63u), std::memory_order_release);
    }
  }
}

[[nodiscard]] inline bool enter_write(const FastMemoryView& fast,
                                      std::uint32_t physical_address,
                                      std::uint32_t width) noexcept {
  // Native access keeps no in-flight writer count and no reservation
  // participants: lwarx/stwcx. compare values instead.
  if (fast.native_access) return false;
  // Coherency tracks every writer. Reservation serialization is colder: only
  // granules that have ever hosted a reservation participate in the LR/SC
  // commit gate. The boolean return is carried to finish_write so a sticky-bit
  // transition while the store is in flight cannot unbalance the counter.
  //
  // A writer waits for either gate only while it is NOT counted. A conditional
  // store (and physical_write_window) holds the reservation commit gate while
  // it waits for active_coherency_writers to drain, so a writer that stayed
  // counted while waiting for that gate would deadlock with it. When either
  // gate is raised after the writer counted itself, both counts are backed out
  // before waiting.
  bool reservation_participant = false;
  for (;;) {
    if (fast.active_coherency_writers && fast.coherency_commit_gate) {
      while (fast.coherency_commit_gate->load(std::memory_order_acquire) !=
             0u) {
        std::this_thread::yield();
      }
    }
    if (fast.active_coherency_writers) {
      fast.active_coherency_writers->fetch_add(1u,
                                                std::memory_order_seq_cst);
    }
    reservation_participant =
        range_has_seen_reservation(fast, physical_address, width) &&
        fast.active_reservation_ops;
    if (reservation_participant) {
      fast.active_reservation_ops->fetch_add(1u, std::memory_order_acq_rel);
    }
    const bool coherency_blocked =
        fast.active_coherency_writers && fast.coherency_commit_gate &&
        fast.coherency_commit_gate->load(std::memory_order_acquire) != 0u;
    const bool reservation_blocked =
        reservation_participant && fast.reservation_commit_gate &&
        fast.reservation_commit_gate->held();
    if (!coherency_blocked && !reservation_blocked) break;
    if (reservation_participant) {
      fast.active_reservation_ops->fetch_sub(1u, std::memory_order_release);
    }
    if (fast.active_coherency_writers) {
      fast.active_coherency_writers->fetch_sub(1u,
                                                std::memory_order_release);
    }
    if (reservation_blocked) {
      while (fast.reservation_commit_gate->held()) std::this_thread::yield();
    }
  }

  invalidate_range(fast, physical_address, width);
  return reservation_participant;
}

inline std::uint64_t publish_write_metadata(
    const FastMemoryView& fast, std::uint32_t physical_address,
    std::uint32_t width, MemoryOrderingDomain ordering_domain) noexcept {
  std::uint64_t published_epoch = 0u;
  mark_cpu_dirty_pages(fast, physical_address, width);
  if (fast.global_write_epoch && fast.physical_page_epochs &&
      fast.physical_page_count) {
    auto epoch = fast.global_write_epoch->fetch_add(
                     1u, std::memory_order_acq_rel) +
                 1u;
    if (epoch == 0u) {
      fast.global_write_epoch->store(1u, std::memory_order_release);
      epoch = 1u;
    }
    published_epoch = epoch;
    constexpr std::uint32_t kPhysicalPageShift = 12u;
    const auto first = physical_address >> kPhysicalPageShift;
    const auto last = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        (std::uint64_t{physical_address} + width - 1u) >> kPhysicalPageShift,
        fast.physical_page_count - 1u));
    for (std::uint32_t i = first; i <= last; ++i) {
      fast.physical_page_epochs[i].store(epoch, std::memory_order_release);
    }
    if (fast.coherency_journal_epochs && fast.coherency_journal_ranges &&
        fast.coherency_journal_domains && fast.coherency_journal_capacity) {
      const auto index = static_cast<std::uint32_t>(epoch) &
                         (fast.coherency_journal_capacity - 1u);
      fast.coherency_journal_ranges[index].store(
          (std::uint64_t{physical_address} << 32u) | width,
          std::memory_order_relaxed);
      fast.coherency_journal_domains[index].store(
          static_cast<std::uint8_t>(ordering_domain),
          std::memory_order_relaxed);
      fast.coherency_journal_epochs[index].store(epoch,
                                                 std::memory_order_release);
    }
  }
  if (fast.executable_page_generations && fast.physical_page_count) {
    constexpr std::uint32_t kPhysicalPageShift = 12u;
    const auto first = physical_address >> kPhysicalPageShift;
    const auto last = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        (std::uint64_t{physical_address} + width - 1u) >> kPhysicalPageShift,
        fast.physical_page_count - 1u));
    for (std::uint32_t i = first; i <= last; ++i) {
      auto generation = fast.executable_page_generations[i].load(
          std::memory_order_relaxed);
      while (generation &&
             !fast.executable_page_generations[i].compare_exchange_weak(
                 generation, generation == (std::numeric_limits<std::uint32_t>::max)()
                                 ? 1u
                                 : generation + 1u,
                 std::memory_order_release, std::memory_order_relaxed)) {}
    }
  }
  return published_epoch;
}

inline std::uint64_t finish_write(
    const FastMemoryView& fast, std::uint32_t physical_address,
    std::uint32_t width, bool reservation_participant,
    MemoryOrderingDomain ordering_domain) noexcept {
  const auto published_epoch = publish_write_metadata(
      fast, physical_address, width, ordering_domain);
  if (reservation_participant && fast.active_reservation_ops) {
    fast.active_reservation_ops->fetch_sub(1u, std::memory_order_release);
  }
  if (fast.active_coherency_writers) {
    fast.active_coherency_writers->fetch_sub(1u, std::memory_order_release);
  }
  return published_epoch;
}

}  // namespace reservation_monitor_detail

inline bool MemoryAccessContext::begin_write(
    std::uint32_t physical_address, std::uint32_t width) const noexcept {
  if (!width || physical_address >= fast_.physical_size) return false;
  return reservation_monitor_detail::enter_write(fast_, physical_address, width);
}

inline void MemoryAccessContext::complete_write(
    std::uint32_t physical_address, std::uint32_t width,
    bool reservation_participant,
    MemoryOrderingDomain ordering_domain) const noexcept {
  if (!width || physical_address >= fast_.physical_size) return;
  reservation_monitor_detail::finish_write(
      fast_, physical_address, width, reservation_participant, ordering_domain);
}

template <typename T>
inline T MemoryAccessContext::byteswap_if(T value, bool swap) noexcept {
  if (!swap || sizeof(T) == 1u) return value;
  if constexpr (sizeof(T) == 2u) {
    const auto v = static_cast<std::uint16_t>(value);
    return static_cast<T>((v << 8u) | (v >> 8u));
  } else if constexpr (sizeof(T) == 4u) {
    const auto v = static_cast<std::uint32_t>(value);
    return static_cast<T>(((v & 0x000000FFu) << 24u) |
                          ((v & 0x0000FF00u) << 8u) |
                          ((v & 0x00FF0000u) >> 8u) |
                          ((v & 0xFF000000u) >> 24u));
  } else if constexpr (sizeof(T) == 8u) {
    const auto v = static_cast<std::uint64_t>(value);
    return static_cast<T>(((v & 0x00000000000000FFull) << 56u) |
                          ((v & 0x000000000000FF00ull) << 40u) |
                          ((v & 0x0000000000FF0000ull) << 24u) |
                          ((v & 0x00000000FF000000ull) << 8u) |
                          ((v & 0x000000FF00000000ull) >> 8u) |
                          ((v & 0x0000FF0000000000ull) >> 24u) |
                          ((v & 0x00FF000000000000ull) >> 40u) |
                          ((v & 0xFF00000000000000ull) >> 56u));
  } else {
    return value;
  }
}

template <typename T>
inline T MemoryAccessContext::read_integer(GuestAddress address,
                                           bool little_endian) {
  ScopedReadGuard guard(*this);
  Resolved resolved{};
  if (!resolve_fast(address, sizeof(T), false, alignof(T), resolved)) {
    if constexpr (sizeof(T) == 2u) {
      return little_endian ? static_cast<T>(slow_->read16_le(address))
                           : static_cast<T>(slow_->read16_be(address));
    } else if constexpr (sizeof(T) == 4u) {
      return little_endian ? static_cast<T>(slow_->read32_le(address))
                           : static_cast<T>(slow_->read32_be(address));
    } else {
      return little_endian ? static_cast<T>(slow_->read64_le(address))
                           : static_cast<T>(slow_->read64_be(address));
    }
  }
  const auto raw = detail::atomic_load_relaxed<T>(resolved.ptr);
  const bool host_little = std::endian::native == std::endian::little;
  const bool swap = little_endian ? !host_little : host_little;
  return byteswap_if(raw, swap);
}

template <typename T>
inline void MemoryAccessContext::write_integer(GuestAddress address, T value,
                                               bool little_endian) {
  if (is_write_trapped(address, sizeof(T))) [[unlikely]] {
    debug_signal_write_trap(address, static_cast<std::uint64_t>(value));
  }
  ScopedReadGuard guard(*this);
  Resolved resolved{};
  if (!resolve_fast(address, sizeof(T), true, alignof(T), resolved)) {
    if constexpr (sizeof(T) == 2u) {
      if (little_endian) slow_->write16_le(address, value);
      else slow_->write16_be(address, value);
    } else if constexpr (sizeof(T) == 4u) {
      if (little_endian) slow_->write32_le(address, value);
      else slow_->write32_be(address, value);
    } else {
      if (little_endian) slow_->write64_le(address, value);
      else slow_->write64_be(address, value);
    }
    return;
  }
  const bool host_little = std::endian::native == std::endian::little;
  const bool swap = little_endian ? !host_little : host_little;
  if (write_watch_hit(resolved.physical_address, sizeof(T))) [[unlikely]] {
    const auto stored = byteswap_if(value, swap);
    debug_signal_write_watch(address, resolved.physical_address, sizeof(T), &stored, sizeof(T));
  }
  const bool reservation_participant =
      begin_write(resolved.physical_address, sizeof(T));
  detail::atomic_store_relaxed<T>(resolved.ptr, byteswap_if(value, swap));
  complete_write(resolved.physical_address, sizeof(T),
                 reservation_participant, resolved.ordering_domain);
}

inline void MemoryAccessContext::native_publish_store(
    std::uint32_t physical_page) const noexcept {
  reservation_monitor_detail::publish_write_metadata(
      fast_, physical_page << kNativePageShift, 1u, MemoryOrderingDomain::Normal);
}

template <typename T>
XENON_CPU_FORCEINLINE T MemoryAccessContext::read_value(GuestAddress address,
                                                        bool little_endian) {
  std::uint32_t physical_page{};
  if (auto* ptr = native_ram<sizeof(T), sizeof(T)>(address, fast_memory::kRead,
                                                   physical_page)) [[likely]] {
    const bool host_little = std::endian::native == std::endian::little;
    return byteswap_if(detail::atomic_load_relaxed<T>(ptr),
                       little_endian ? !host_little : host_little);
  }
  return read_integer<T>(address, little_endian);
}

template <typename T>
XENON_CPU_FORCEINLINE void MemoryAccessContext::write_value(GuestAddress address, T value,
                                                            bool little_endian) {
  std::uint32_t physical_page{};
  auto* ptr = native_ram<sizeof(T), sizeof(T)>(address, fast_memory::kWrite, physical_page);
  if (is_write_trapped(address, sizeof(T))) [[unlikely]] ptr = nullptr;
  if (ptr) [[likely]] {
    const bool host_little = std::endian::native == std::endian::little;
    const auto stored = byteswap_if(value, little_endian ? !host_little : host_little);
    const auto physical = (physical_page << kNativePageShift) | (address & kNativePageMask);
    if (write_watch_hit(physical, sizeof(T))) [[unlikely]]
      debug_signal_write_watch(address, physical, sizeof(T), &stored, sizeof(T));
    detail::atomic_store_relaxed<T>(ptr, stored);
    native_note_store(physical_page);
    return;
  }
  write_integer(address, value, little_endian);
}

inline std::uint8_t MemoryAccessContext::read8(GuestAddress address) {
  std::uint32_t physical_page{};
  if (auto* ptr = native_ram<1u, 1u>(address, fast_memory::kRead, physical_page)) [[likely]]
    return detail::atomic_load_relaxed<std::uint8_t>(ptr);
  return read8_checked(address);
}
inline std::uint8_t MemoryAccessContext::read8_checked(GuestAddress address) {
  ScopedReadGuard guard(*this);
  Resolved resolved{};
  if (!resolve_fast(address, 1, false, 1, resolved)) return slow_->read8(address);
  return detail::atomic_load_relaxed<std::uint8_t>(resolved.ptr);
}
inline std::uint16_t MemoryAccessContext::read16_be(GuestAddress address) {
  return read_value<std::uint16_t>(address, false);
}
inline std::uint32_t MemoryAccessContext::read32_be(GuestAddress address) {
  return read_value<std::uint32_t>(address, false);
}
inline std::uint64_t MemoryAccessContext::read64_be(GuestAddress address) {
  return read_value<std::uint64_t>(address, false);
}
inline Vector128 MemoryAccessContext::read128(GuestAddress address) {
  std::uint32_t physical_page{};
  if (auto* ptr = native_ram<16u, alignof(std::uint64_t)>(address, fast_memory::kRead,
                                                          physical_page)) [[likely]] {
    return detail::load128_relaxed(ptr);
  }
  return read128_checked(address);
}
inline Vector128 MemoryAccessContext::read128_checked(GuestAddress address) {
  ScopedReadGuard guard(*this);
  Resolved resolved{};
  if (!resolve_fast(address, 16, false, alignof(std::uint64_t), resolved)) {
    return slow_->read128(address);
  }
  return detail::load128_relaxed(resolved.ptr);
}

inline void MemoryAccessContext::write8(GuestAddress address,
                                        std::uint8_t value) {
  std::uint32_t physical_page{};
  if (auto* ptr = native_ram<1u, 1u>(address, fast_memory::kWrite, physical_page)) [[likely]] {
    const auto physical = (physical_page << kNativePageShift) | (address & kNativePageMask);
    if (write_watch_hit(physical, 1u)) [[unlikely]]
      debug_signal_write_watch(address, physical, 1u, &value, 1u);
    detail::atomic_store_relaxed<std::uint8_t>(ptr, value);
    native_note_store(physical_page);
    return;
  }
  write8_checked(address, value);
}
inline void MemoryAccessContext::write8_checked(GuestAddress address,
                                                std::uint8_t value) {
  ScopedReadGuard guard(*this);
  Resolved resolved{};
  if (!resolve_fast(address, 1, true, 1, resolved)) {
    slow_->write8(address, value);
    return;
  }
  if (write_watch_hit(resolved.physical_address, 1u)) [[unlikely]]
    debug_signal_write_watch(address, resolved.physical_address, 1u, &value, 1u);
  const bool reservation_participant = begin_write(resolved.physical_address, 1);
  detail::atomic_store_relaxed<std::uint8_t>(resolved.ptr, value);
  complete_write(resolved.physical_address, 1, reservation_participant,
                 resolved.ordering_domain);
}
inline void MemoryAccessContext::write16_be(GuestAddress address,
                                            std::uint16_t value) {
  write_value(address, value, false);
}
inline void MemoryAccessContext::write32_be(GuestAddress address,
                                            std::uint32_t value) {
  write_value(address, value, false);
}
inline void MemoryAccessContext::write64_be(GuestAddress address,
                                            std::uint64_t value) {
  write_value(address, value, false);
}
inline void MemoryAccessContext::write128(GuestAddress address,
                                          const Vector128& value) {
  std::uint32_t physical_page{};
  if (auto* ptr = native_ram<16u, alignof(std::uint64_t)>(address, fast_memory::kWrite,
                                                          physical_page)) [[likely]] {
    const auto physical = (physical_page << kNativePageShift) | (address & kNativePageMask);
    if (write_watch_hit(physical, 16u)) [[unlikely]]
      debug_signal_write_watch(address, physical, 16u, value.bytes.data(), 16u);
    detail::store128_relaxed(ptr, value);
    native_note_store(physical_page);
    return;
  }
  write128_checked(address, value);
}
inline void MemoryAccessContext::write128_checked(GuestAddress address,
                                                  const Vector128& value) {
  ScopedReadGuard guard(*this);
  Resolved resolved{};
  if (!resolve_fast(address, 16, true, alignof(std::uint64_t), resolved)) {
    slow_->write128(address, value);
    return;
  }
  if (write_watch_hit(resolved.physical_address, 16u)) [[unlikely]]
    debug_signal_write_watch(address, resolved.physical_address, 16u, value.bytes.data(), 16u);
  const bool reservation_participant = begin_write(resolved.physical_address, 16);
  detail::store128_relaxed(resolved.ptr, value);
  complete_write(resolved.physical_address, 16, reservation_participant,
                 resolved.ordering_domain);
}

inline std::uint16_t MemoryAccessContext::read16_le(GuestAddress address) {
  return read_value<std::uint16_t>(address, true);
}
inline std::uint32_t MemoryAccessContext::read32_le(GuestAddress address) {
  return read_value<std::uint32_t>(address, true);
}
inline std::uint64_t MemoryAccessContext::read64_le(GuestAddress address) {
  return read_value<std::uint64_t>(address, true);
}
inline void MemoryAccessContext::write16_le(GuestAddress address,
                                            std::uint16_t value) {
  write_value(address, value, true);
}
inline void MemoryAccessContext::write32_le(GuestAddress address,
                                            std::uint32_t value) {
  write_value(address, value, true);
}
inline void MemoryAccessContext::write64_le(GuestAddress address,
                                            std::uint64_t value) {
  write_value(address, value, true);
}

inline void MemoryAccessContext::read_bytes(
    GuestAddress address, std::span<std::byte> destination) {
  ScopedReadGuard guard(*this);
  auto cursor = address;
  auto remaining = destination;
  while (!remaining.empty()) {
    const auto page_size = std::uint32_t{1} << fast_.page_shift;
    const auto page_remaining = has_fast_path()
                                    ? page_size - (cursor & (page_size - 1u))
                                    : static_cast<std::uint32_t>(remaining.size());
    const auto chunk = std::min<std::size_t>(remaining.size(), page_remaining);
    Resolved resolved{};
    if (resolve_fast(cursor, chunk, false, 1u, resolved)) {
      detail::atomic_copy_from_guest(resolved.ptr, remaining.first(chunk));
    } else {
      slow_->read_bytes(cursor, remaining.first(chunk));
    }
    cursor += static_cast<GuestAddress>(chunk);
    remaining = remaining.subspan(chunk);
  }
}

inline void MemoryAccessContext::read_quadword_part(GuestAddress address,
                                                    std::span<std::byte> destination) {
  if (destination.empty()) return;
  if ((address & 15u) + destination.size() <= 16u) {
    std::uint32_t physical_page{};
    if (auto* block = native_ram<16u, 16u>(GuestAddress(address & ~GuestAddress{15}),
                                           fast_memory::kRead, physical_page)) [[likely]] {
      detail::atomic_copy_from_guest(block + (address & 15u), destination);
      return;
    }
  }
  read_bytes(address, destination);
}

// One 16-byte load of the aligned block and one byte shuffle, instead of a
// byte-at-a-time copy of up to 15 bytes (AC6's audio mixer runs lvlx in its
// inner loop). The shuffle index for result byte i is i + shift; an index
// outside 0..15 has its top bit set, which makes pshufb write a zero.
inline Vector128 MemoryAccessContext::read_vector_left(GuestAddress address) {
  const auto n = static_cast<unsigned>(address & 15u);
#if defined(XENON_CPU_HOST_SSSE3)
  std::uint32_t physical_page{};
  if (auto* block = native_ram<16u, 16u>(GuestAddress(address & ~GuestAddress{15}),
                                         fast_memory::kRead, physical_page)) [[likely]] {
    const __m128i iota = _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    __m128i index = _mm_add_epi8(iota, _mm_set1_epi8(static_cast<char>(n)));
    index = _mm_or_si128(index, _mm_cmpgt_epi8(index, _mm_set1_epi8(15)));
    const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(block));
    return std::bit_cast<Vector128>(_mm_shuffle_epi8(bytes, index));
  }
#endif
  Vector128 result{};
  read_quadword_part(address, std::as_writable_bytes(std::span(result.bytes)).first(16u - n));
  return result;
}

inline Vector128 MemoryAccessContext::read_vector_right(GuestAddress address) {
  const auto n = static_cast<unsigned>(address & 15u);
  if (n == 0u) return Vector128{};
#if defined(XENON_CPU_HOST_SSSE3)
  std::uint32_t physical_page{};
  if (auto* block = native_ram<16u, 16u>(GuestAddress(address & ~GuestAddress{15}),
                                         fast_memory::kRead, physical_page)) [[likely]] {
    // Result byte i is block byte i - (16 - n): negative (top bit set) for
    // the leading zeros.
    const __m128i iota = _mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    const __m128i index =
        _mm_add_epi8(iota, _mm_set1_epi8(static_cast<char>(static_cast<int>(n) - 16)));
    const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(block));
    return std::bit_cast<Vector128>(_mm_shuffle_epi8(bytes, index));
  }
#endif
  Vector128 result{};
  read_quadword_part(GuestAddress(address & ~15u),
                     std::as_writable_bytes(std::span(result.bytes)).subspan(16u - n, n));
  return result;
}

inline void MemoryAccessContext::write_quadword_part(GuestAddress address,
                                                     std::span<const std::byte> source) {
  if (source.empty()) return;
  if ((address & 15u) + source.size() <= 16u) {
    std::uint32_t physical_page{};
    if (auto* block = native_ram<16u, 16u>(GuestAddress(address & ~GuestAddress{15}),
                                           fast_memory::kWrite, physical_page)) [[likely]] {
      const auto size = static_cast<std::uint32_t>(source.size());
      const auto physical = (physical_page << kNativePageShift) | (address & kNativePageMask);
      if (write_watch_hit(physical, size)) [[unlikely]]
        debug_signal_write_watch(address, physical, size, source.data(), size);
      detail::atomic_copy_to_guest(block + (address & 15u), source);
      native_note_store(physical_page);
      return;
    }
  }
  write_bytes(address, source);
}

inline void MemoryAccessContext::write_bytes(
    GuestAddress address, std::span<const std::byte> source) {
  ScopedReadGuard guard(*this);
  auto cursor = address;
  auto remaining = source;
  while (!remaining.empty()) {
    const auto page_size = std::uint32_t{1} << fast_.page_shift;
    const auto page_remaining = has_fast_path()
                                    ? page_size - (cursor & (page_size - 1u))
                                    : static_cast<std::uint32_t>(remaining.size());
    const auto chunk = std::min<std::size_t>(remaining.size(), page_remaining);
    Resolved resolved{};
    if (resolve_fast(cursor, chunk, true, 1u, resolved)) {
      if (write_watch_hit(resolved.physical_address, static_cast<std::uint32_t>(chunk)))
          [[unlikely]]
        debug_signal_write_watch(cursor, resolved.physical_address,
                                 static_cast<std::uint32_t>(chunk), remaining.data(),
                                 static_cast<std::uint32_t>(chunk));
      const bool reservation_participant =
          begin_write(resolved.physical_address, static_cast<std::uint32_t>(chunk));
      detail::atomic_copy_to_guest(resolved.ptr, remaining.first(chunk));
      complete_write(resolved.physical_address, static_cast<std::uint32_t>(chunk),
                     reservation_participant, resolved.ordering_domain);
    } else {
      slow_->write_bytes(cursor, remaining.first(chunk));
    }
    cursor += static_cast<GuestAddress>(chunk);
    remaining = remaining.subspan(chunk);
  }
}

inline void MemoryAccessContext::fill_bytes(GuestAddress address,
                                            std::uint32_t size,
                                            std::uint8_t value) {
  ScopedReadGuard guard(*this);
  auto cursor = address;
  auto remaining = size;
  while (remaining) {
    const auto page_size = std::uint32_t{1} << fast_.page_shift;
    const auto page_remaining = has_fast_path()
                                    ? page_size - (cursor & (page_size - 1u))
                                    : remaining;
    const auto chunk = (std::min)(remaining, page_remaining);
    Resolved resolved{};
    if (resolve_fast(cursor, chunk, true, 1u, resolved)) {
      if (write_watch_hit(resolved.physical_address, chunk)) [[unlikely]]
        debug_signal_write_watch(cursor, resolved.physical_address, chunk, &value, 1u, true);
      const bool reservation_participant =
          begin_write(resolved.physical_address, chunk);
      detail::atomic_fill_guest(resolved.ptr, chunk, value);
      complete_write(resolved.physical_address, chunk, reservation_participant,
                     resolved.ordering_domain);
    } else {
      slow_->fill_bytes(cursor, chunk, value);
    }
    cursor += chunk;
    remaining -= chunk;
  }
}

inline void MemoryAccessContext::instruction_cache_invalidate(
    GuestAddress address) {
  slow_->instruction_cache_invalidate(address);
}

inline void MemoryAccessContext::zero_cache_block(GuestAddress address,
                                                   std::uint32_t bytes) {
  if (!bytes || !std::has_single_bit(bytes)) return;
  fill_bytes(address & ~(bytes - 1u), bytes, 0u);
}

namespace native_reservation_detail {

// Native lwarx/ldarx keep the reserved word and the value they observed;
// stwcx./stdcx. succeed when that word still holds the value, by one host
// compare-and-swap. Each guest thread runs on its own host thread, so the
// reservation is per host thread, as a hardware thread's is. Bit 63 marks a
// native token; slot tokens from the strict monitor never set it.
inline constexpr std::uint64_t kNativeTokenBit = 1ull << 63u;

struct Reservation {
  std::byte* ptr{};
  std::uint64_t value{};
  std::uint32_t width{};
  std::uint64_t token{};
};

inline thread_local Reservation current{};
inline thread_local std::uint64_t next_token{};

[[nodiscard]] inline bool is_native(std::uint64_t token) noexcept {
  return (token & kNativeTokenBit) != 0u;
}

[[nodiscard]] inline std::uint64_t reserve(std::byte* ptr, std::uint64_t value,
                                           std::uint32_t width) noexcept {
  next_token = (next_token + 1u) & ~kNativeTokenBit;
  current = {ptr, value, width, next_token | kNativeTokenBit};
  return current.token;
}

// Takes the reservation named by token if it is this thread's current one
// for ptr and width. The reservation is cleared either way, as stwcx. clears
// it whether or not it stores.
[[nodiscard]] inline bool take(std::uint64_t token, std::byte* ptr,
                               std::uint32_t width, std::uint64_t& value) noexcept {
  const auto held = current;
  current = {};
  if (!token || held.token != token || held.ptr != ptr || held.width != width) {
    return false;
  }
  value = held.value;
  return true;
}

inline void cancel(std::uint64_t token) noexcept {
  if (current.token == token) current = {};
}

}  // namespace native_reservation_detail

inline std::uint64_t MemoryAccessContext::reserve32(
    GuestAddress address, std::uint32_t& value) {
  Resolved resolved{};
  if (fast_.native_access) {
    if (!resolve_fast(address, sizeof(value), false, alignof(std::uint32_t), resolved)) {
      return slow_->reserve32(address, value);
    }
    const auto raw = detail::atomic_load_relaxed<std::uint32_t>(resolved.ptr);
    value = byteswap_if(raw, std::endian::native == std::endian::little);
    return native_reservation_detail::reserve(resolved.ptr, value, sizeof(value));
  }
  {
    // Guard only the fallback-eligibility check; begin_reservation_operation()
    // below is an unbounded spin against other threads' reservation traffic,
    // not a memory touch, and must not hold a read-guard for its whole
    // duration - see the extended comment at store_conditional32's matching
    // guard split for why that previously starved physical-page reclaim.
    ScopedReadGuard guard(*this);
    if (!reservation_monitor_detail::reservation_fast_ready(fast_) ||
        !resolve_fast(address, sizeof(value), false, alignof(std::uint32_t), resolved)) {
      return slow_->reserve32(address, value);
    }
  }

  reservation_monitor_detail::begin_reservation_operation(fast_);
  // Re-guard and re-resolve now that we are past the (unguarded) contention
  // wait: a physical-page reclaim could have run in that window and recycled
  // the page `resolved` describes, so the pre-wait resolution cannot be
  // trusted - only a fresh resolve taken under the guard that now protects
  // it is safe to dereference below.
  ScopedReadGuard guard(*this);
  if (!resolve_fast(address, sizeof(value), false, alignof(std::uint32_t), resolved)) {
    reservation_monitor_detail::end_reservation_operation(fast_);
    return slow_->reserve32(address, value);
  }
  const auto epoch_before =
      fast_.global_write_epoch->load(std::memory_order_acquire);
  auto token = reservation_monitor_detail::claim_reservation(
      fast_, resolved.physical_address, sizeof(value));
  const auto raw = detail::atomic_load_relaxed<std::uint32_t>(resolved.ptr);
  value = byteswap_if(raw, std::endian::native == std::endian::little);
  // The writer count first, then the epoch: a writer in flight at the claim
  // is either still counted here or has finished, and then its epoch bump
  // (made before its release of the count) is visible below. Read the other
  // way round, a store that completed between the two loads went unseen and
  // the conditional store later overwrote it.
  const auto writers =
      fast_.active_coherency_writers->load(std::memory_order_seq_cst);
  const auto epoch_after =
      fast_.global_write_epoch->load(std::memory_order_acquire);
  if (token && (epoch_before != epoch_after || writers != 0u)) {
    reservation_monitor_detail::cancel_reservation(fast_, token);
    token = 0u;
  }
  reservation_monitor_detail::end_reservation_operation(fast_);
  return token;
}

inline std::uint64_t MemoryAccessContext::reserve64(
    GuestAddress address, std::uint64_t& value) {
  Resolved resolved{};
  if (fast_.native_access) {
    if (!resolve_fast(address, sizeof(value), false, alignof(std::uint64_t), resolved)) {
      return slow_->reserve64(address, value);
    }
    const auto raw = detail::atomic_load_relaxed<std::uint64_t>(resolved.ptr);
    value = byteswap_if(raw, std::endian::native == std::endian::little);
    return native_reservation_detail::reserve(resolved.ptr, value, sizeof(value));
  }
  {
    ScopedReadGuard guard(*this);
    if (!reservation_monitor_detail::reservation_fast_ready(fast_) ||
        !resolve_fast(address, sizeof(value), false, alignof(std::uint64_t), resolved)) {
      return slow_->reserve64(address, value);
    }
  }

  reservation_monitor_detail::begin_reservation_operation(fast_);
  ScopedReadGuard guard(*this);
  if (!resolve_fast(address, sizeof(value), false, alignof(std::uint64_t), resolved)) {
    reservation_monitor_detail::end_reservation_operation(fast_);
    return slow_->reserve64(address, value);
  }
  const auto epoch_before =
      fast_.global_write_epoch->load(std::memory_order_acquire);
  auto token = reservation_monitor_detail::claim_reservation(
      fast_, resolved.physical_address, sizeof(value));
  const auto raw = detail::atomic_load_relaxed<std::uint64_t>(resolved.ptr);
  value = byteswap_if(raw, std::endian::native == std::endian::little);
  // The writer count first, then the epoch: a writer in flight at the claim
  // is either still counted here or has finished, and then its epoch bump
  // (made before its release of the count) is visible below. Read the other
  // way round, a store that completed between the two loads went unseen and
  // the conditional store later overwrote it.
  const auto writers =
      fast_.active_coherency_writers->load(std::memory_order_seq_cst);
  const auto epoch_after =
      fast_.global_write_epoch->load(std::memory_order_acquire);
  if (token && (epoch_before != epoch_after || writers != 0u)) {
    reservation_monitor_detail::cancel_reservation(fast_, token);
    token = 0u;
  }
  reservation_monitor_detail::end_reservation_operation(fast_);
  return token;
}

inline void MemoryAccessContext::cancel_reservation(std::uint64_t token) noexcept {
  if (!token) return;
  if (native_reservation_detail::is_native(token)) {
    native_reservation_detail::cancel(token);
    return;
  }
  if (reservation_monitor_detail::reservation_fast_ready(fast_)) {
    reservation_monitor_detail::cancel_reservation(fast_, token);
    return;
  }
  slow_->cancel_reservation(token);
}

template <typename T>
inline bool MemoryAccessContext::native_store_conditional(GuestAddress address,
                                                          std::uint64_t token,
                                                          T value) {
  Resolved resolved{};
  if (!resolve_fast(address, sizeof(T), true, alignof(T), resolved)) {
    native_reservation_detail::cancel(token);
    return false;
  }
  std::uint64_t observed = 0u;
  if (!native_reservation_detail::take(token, resolved.ptr, sizeof(T), observed)) {
    return false;
  }
  const bool swap = std::endian::native == std::endian::little;
  auto expected = byteswap_if(static_cast<T>(observed), swap);
  std::atomic_ref<T> cell(*reinterpret_cast<T*>(resolved.ptr));
  if (!cell.compare_exchange_strong(expected, byteswap_if(value, swap),
                                    std::memory_order_acq_rel,
                                    std::memory_order_relaxed)) {
    return false;
  }
  reservation_monitor_detail::publish_write_metadata(
      fast_, resolved.physical_address, sizeof(T), resolved.ordering_domain);
  return true;
}

inline bool MemoryAccessContext::store_conditional32(
    GuestAddress address, std::uint64_t token, std::uint32_t value) {
  if (native_reservation_detail::is_native(token)) {
    return native_store_conditional<std::uint32_t>(address, token, value);
  }
  Resolved resolved{};
  {
    ScopedReadGuard guard(*this);
    if (!reservation_monitor_detail::reservation_fast_ready(fast_) ||
        !resolve_fast(address, sizeof(value), true, alignof(std::uint32_t), resolved)) {
      return slow_->store_conditional32(address, token, value);
    }
  }
  if (!token) return false;

  // The commit-gate acquisition and the coherency/reservation drain below are
  // an unbounded wait against OTHER threads' in-flight traffic, not a memory
  // touch - holding a read-guard for this whole wait (the previous
  // implementation) meant physical-page reclaim's "wait for all readers to
  // drain" check could see a permanently non-zero reader count under
  // sustained reservation contention from a multi-threaded title, even though
  // no one was actually touching the pages reclaim wanted to free. Dropping
  // the guard here, then re-acquiring it and re-resolving the address fresh
  // (below) before the actual dereference, fixes that without weakening the
  // guarantee the guard exists for: the dereferenced resolution is always one
  // taken while a guard protecting it is held, just not for longer than that.
  fast_.reservation_commit_gate->acquire();
  while (fast_.active_coherency_writers->load(std::memory_order_acquire) != 0u ||
         fast_.active_reservation_ops->load(std::memory_order_acquire) != 0u) {
    std::this_thread::yield();
  }

  ScopedReadGuard guard(*this);
  if (!resolve_fast(address, sizeof(value), true, alignof(std::uint32_t), resolved)) {
    fast_.reservation_commit_gate->release();
    return slow_->store_conditional32(address, token, value);
  }

  std::uint32_t slot_index = 0u;
  std::uint64_t committing = 0u;
  if (!reservation_monitor_detail::claim_store_conditional(
          fast_, resolved.physical_address, sizeof(value), token,
          slot_index, committing)) {
    fast_.reservation_commit_gate->release();
    return false;
  }

  reservation_monitor_detail::invalidate_range(
      fast_, resolved.physical_address, sizeof(value));
  detail::atomic_store_relaxed<std::uint32_t>(
      resolved.ptr,
      byteswap_if(value, std::endian::native == std::endian::little));
  reservation_monitor_detail::publish_write_metadata(
      fast_, resolved.physical_address, sizeof(value), resolved.ordering_domain);
  fast_.reservation_slots[slot_index].store(0u, std::memory_order_release);
  fast_.reservation_commit_gate->release();
  return true;
}

inline bool MemoryAccessContext::store_conditional64(
    GuestAddress address, std::uint64_t token, std::uint64_t value) {
  if (native_reservation_detail::is_native(token)) {
    return native_store_conditional<std::uint64_t>(address, token, value);
  }
  Resolved resolved{};
  {
    ScopedReadGuard guard(*this);
    if (!reservation_monitor_detail::reservation_fast_ready(fast_) ||
        !resolve_fast(address, sizeof(value), true, alignof(std::uint64_t), resolved)) {
      return slow_->store_conditional64(address, token, value);
    }
  }
  if (!token) return false;

  // See store_conditional32's matching comment: this wait must not hold a
  // read-guard, and the resolution must be re-taken fresh under a new guard
  // once the wait ends, since a physical-page reclaim could have run while
  // unguarded.
  fast_.reservation_commit_gate->acquire();
  while (fast_.active_coherency_writers->load(std::memory_order_acquire) != 0u ||
         fast_.active_reservation_ops->load(std::memory_order_acquire) != 0u) {
    std::this_thread::yield();
  }

  ScopedReadGuard guard(*this);
  if (!resolve_fast(address, sizeof(value), true, alignof(std::uint64_t), resolved)) {
    fast_.reservation_commit_gate->release();
    return slow_->store_conditional64(address, token, value);
  }

  std::uint32_t slot_index = 0u;
  std::uint64_t committing = 0u;
  if (!reservation_monitor_detail::claim_store_conditional(
          fast_, resolved.physical_address, sizeof(value), token,
          slot_index, committing)) {
    fast_.reservation_commit_gate->release();
    return false;
  }

  reservation_monitor_detail::invalidate_range(
      fast_, resolved.physical_address, sizeof(value));
  detail::atomic_store_relaxed<std::uint64_t>(
      resolved.ptr,
      byteswap_if(value, std::endian::native == std::endian::little));
  reservation_monitor_detail::publish_write_metadata(
      fast_, resolved.physical_address, sizeof(value), resolved.ordering_domain);
  fast_.reservation_slots[slot_index].store(0u, std::memory_order_release);
  fast_.reservation_commit_gate->release();
  return true;
}

}  // namespace xenon::cpu
