// The write-watch page guard (XENON_CALL_TRACE "@watch") is owned by the
// guest memory it protects.
//
// Regression: the thread that re-protects the guarded pages every half second
// was detached and ran for the rest of the process, and the guard kept the
// first address space's host pointers after that address space was destroyed:
// the thread kept write-protecting freed (possibly reused) host memory, and no
// later address space could be guarded. Destroying the guarded memory must now
// stop and join that thread and drop the guard; new memory can be guarded again.

#include <cassert>
#include <cstdint>
#include <iostream>

#include "xenon/cpu/memory_port.hpp"
#include "xenon/memory/address_space.hpp"

namespace {

constexpr std::uint32_t kWatchedPhysical = 0x00200000u;

void test_destroying_guarded_memory_stops_the_guard() {
#if defined(_WIN32)
  {
    xenon::memory::AddressSpace memory;
    assert(memory.initialize());
    assert(xenon::cpu::arm_write_watch(kWatchedPhysical, 16u));
    assert(xenon::cpu::write_watch_guarded_page_count() != 0u);
    assert(xenon::cpu::write_watch_reprotector_running());
  }
  assert(xenon::cpu::write_watch_guarded_page_count() == 0u &&
         "no page of freed guest memory stays guarded");
  assert(!xenon::cpu::write_watch_reprotector_running() &&
         "the re-protecting thread is joined with the memory it protects");

  // The watch is still set: the next guest memory is guarded in its turn.
  {
    xenon::memory::AddressSpace memory;
    assert(memory.initialize());
    assert(xenon::cpu::write_watch_guarded_page_count() != 0u &&
           "a later address space is guarded once the first is gone");
    assert(xenon::cpu::write_watch_reprotector_running());
    // A second, unguarded address space going away leaves the guard alone.
    {
      xenon::memory::AddressSpace other;
      assert(other.initialize());
    }
    assert(xenon::cpu::write_watch_guarded_page_count() != 0u);
  }
  assert(xenon::cpu::write_watch_guarded_page_count() == 0u);
  assert(!xenon::cpu::write_watch_reprotector_running());
  xenon::cpu::set_write_watch(0u, 0u);
  std::cout << "  [PASS] destroying guarded memory stops the guard\n";
#else
  assert(xenon::cpu::write_watch_guarded_page_count() == 0u);
  assert(!xenon::cpu::write_watch_reprotector_running());
  std::cout << "  [SKIP] page guards are Windows-only\n";
#endif
}

}  // namespace

int main() {
  std::cout << "Testing write-watch guard ownership...\n";
  test_destroying_guarded_memory_stops_the_guard();
  std::cout << "All write-watch guard tests passed!\n";
  return 0;
}
