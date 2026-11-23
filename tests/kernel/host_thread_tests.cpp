// Host stack of guest threads: the stack a guest asks for (and a floor) is what
// the host thread runs on, not the host's small default.

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>

#include "xenon/kernel/host_thread.hpp"
#include "xenon/kernel/thread.hpp"

#if !defined(_WIN32)
#include <pthread.h>
#endif

using namespace xenon::kernel;
using namespace std::chrono_literals;

namespace {

void test_stack_policy() {
  // A small or absent request gets the floor, a larger one is honoured, and
  // the result is a whole number of granules and bounded.
  assert(guest_host_stack_bytes(0) == kMinimumGuestHostStackBytes);
  assert(guest_host_stack_bytes(64u * 1024u) == kMinimumGuestHostStackBytes);
  assert(guest_host_stack_bytes(16u * 1024u * 1024u) == 16u * 1024u * 1024u);
  assert(guest_host_stack_bytes(16u * 1024u * 1024u + 1u) == 16u * 1024u * 1024u + kGuestHostStackGranule);
  assert(guest_host_stack_bytes(0xFFFFFFFFu) == kMaximumGuestHostStackBytes);
  for (std::uint32_t request : {0u, 1u, 100000u, 8388608u, 9999999u, 300000000u}) {
    const auto bytes = guest_host_stack_bytes(request);
    assert(bytes % kGuestHostStackGranule == 0u);
    assert(bytes >= kMinimumGuestHostStackBytes && bytes >= request);
  }
}

void test_host_thread_runs_and_joins() {
  std::atomic<int> ran{0};
  HostThread thread([&] { ran.store(1); }, kMinimumGuestHostStackBytes);
  assert(thread.joinable());
  assert(!thread.is_current());
  thread.join();
  assert(!thread.joinable());
  assert(ran.load() == 1);

  // Detached: the body still runs to completion, and the object is not joinable.
  std::atomic<bool> done{false};
  {
    HostThread detached([&] { std::this_thread::sleep_for(20ms); done.store(true); },
                        kMinimumGuestHostStackBytes);
    detached.detach();
    assert(!detached.joinable());
  }
  for (int i = 0; i < 200 && !done.load(); ++i) std::this_thread::sleep_for(10ms);
  assert(done.load());
}

#if !defined(_WIN32)
// A frame that really occupies stack: the compiler cannot elide the buffer.
__attribute__((noinline)) std::size_t recurse(std::size_t depth, volatile char* sink) {
  volatile char frame[4096];
  frame[0] = static_cast<char>(depth);
  frame[sizeof(frame) - 1] = frame[0];
  *sink = frame[sizeof(frame) - 1];
  if (depth == 0) return 1;
  return 1u + recurse(depth - 1u, sink);
}

std::size_t own_stack_bytes() {
  pthread_attr_t attributes;
  std::size_t bytes = 0;
  if (pthread_getattr_np(pthread_self(), &attributes) == 0) {
    void* address = nullptr;
    pthread_attr_getstack(&attributes, &address, &bytes);
    pthread_attr_destroy(&attributes);
  }
  return bytes;
}

void test_host_stack_matches_request() {
  // The host thread has the whole requested stack: ~12 MiB of frames fit in a
  // 16 MiB request (they overflow an 8 MiB default).
  std::atomic<std::size_t> depth_reached{0};
  std::atomic<std::size_t> stack_bytes{0};
  constexpr std::size_t kDepth = 3000;  // x 4 KiB+ per frame
  HostThread thread(
      [&] {
        stack_bytes.store(own_stack_bytes());
        volatile char sink = 0;
        depth_reached.store(recurse(kDepth, &sink));
      },
      guest_host_stack_bytes(16u * 1024u * 1024u));
  thread.join();
  assert(stack_bytes.load() >= 16u * 1024u * 1024u);
  assert(depth_reached.load() == kDepth + 1u);
}

void test_kernel_thread_gets_guest_stack() {
  std::atomic<std::size_t> stack_bytes{0};
  std::atomic<bool> finished{false};
  ThreadCreationParams params{};
  params.stack_size = 32u * 1024u * 1024u;
  KernelThread thread(
      [&]() -> std::uint32_t {
        stack_bytes.store(own_stack_bytes());
        finished.store(true);
        return 0;
      },
      params);
  assert(thread.start());
  assert(thread.join(10000));
  assert(finished.load());
  assert(stack_bytes.load() >= 32u * 1024u * 1024u);

  // A tiny request still gets the floor.
  std::atomic<std::size_t> small_bytes{0};
  ThreadCreationParams small{};
  small.stack_size = 16u * 1024u;
  KernelThread small_thread(
      [&]() -> std::uint32_t {
        small_bytes.store(own_stack_bytes());
        return 0;
      },
      small);
  assert(small_thread.start());
  assert(small_thread.join(10000));
  assert(small_bytes.load() >= kMinimumGuestHostStackBytes);
}
#endif

}  // namespace

int main() {
  test_stack_policy();
  test_host_thread_runs_and_joins();
#if !defined(_WIN32)
  test_host_stack_matches_request();
  test_kernel_thread_gets_guest_stack();
#endif
  std::cout << "xenon_kernel_host_thread_tests: ok\n";
  return 0;
}
