#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <system_error>
#include <thread>
#include <utility>

#if !defined(_WIN32)
#include <pthread.h>
#include <unistd.h>
#endif

namespace xenon::kernel {

// The host stack a guest thread's compiled code runs on. A recompiled guest
// frame is larger than the PowerPC frame it replaces and call depth follows the
// guest's, so the host stack must be at least what the guest asked for, and
// never below a floor: the process default of a small-stack libc (musl: 128
// KiB) or a restricted `ulimit -s` overflows on ordinary guest recursion.
inline constexpr std::size_t kMinimumGuestHostStackBytes = 8u * 1024u * 1024u;
inline constexpr std::size_t kMaximumGuestHostStackBytes = 512u * 1024u * 1024u;
inline constexpr std::size_t kGuestHostStackGranule = 64u * 1024u;

[[nodiscard]] constexpr std::size_t guest_host_stack_bytes(
    std::uint32_t guest_requested_bytes) noexcept {
  std::size_t bytes = (std::max)(static_cast<std::size_t>(guest_requested_bytes),
                                 kMinimumGuestHostStackBytes);
  bytes = (std::min)(bytes, kMaximumGuestHostStackBytes);
  return (bytes + kGuestHostStackGranule - 1u) / kGuestHostStackGranule *
         kGuestHostStackGranule;
}

// An OS thread with the std::thread operations KernelThread uses, created with
// a chosen stack size. std::thread cannot take one, so on POSIX hosts this
// wraps pthread_create with an explicit attribute; Windows keeps std::thread
// (the executable's linked stack applies there).
class HostThread {
 public:
  HostThread() noexcept = default;
  HostThread(const HostThread&) = delete;
  HostThread& operator=(const HostThread&) = delete;

  // Throws std::system_error when the thread cannot be created.
  HostThread(std::function<void()> body, std::size_t stack_bytes) {
#if defined(_WIN32)
    static_cast<void>(stack_bytes);
    thread_ = std::thread(std::move(body));
#else
    pthread_attr_t attributes;
    if (const int error = pthread_attr_init(&attributes); error != 0)
      throw std::system_error(error, std::generic_category(), "pthread_attr_init");
    struct AttributeGuard {
      pthread_attr_t* attributes;
      ~AttributeGuard() { pthread_attr_destroy(attributes); }
    } guard{&attributes};
    const long page = sysconf(_SC_PAGESIZE);
    const std::size_t granule = page > 0 ? static_cast<std::size_t>(page) : 4096u;
    stack_bytes = (std::max)(stack_bytes, static_cast<std::size_t>(PTHREAD_STACK_MIN));
    stack_bytes = (stack_bytes + granule - 1u) / granule * granule;
    if (const int error = pthread_attr_setstacksize(&attributes, stack_bytes); error != 0)
      throw std::system_error(error, std::generic_category(), "pthread_attr_setstacksize");
    auto payload = std::make_unique<std::function<void()>>(std::move(body));
    if (const int error = pthread_create(&handle_, &attributes, &HostThread::trampoline,
                                         payload.get());
        error != 0) {
      throw std::system_error(error, std::generic_category(), "pthread_create");
    }
    payload.release();  // owned by the new thread now
    joinable_ = true;
#endif
  }

  ~HostThread() {
    // As std::thread: destroying a joinable thread is a bug in the owner.
    if (joinable()) std::terminate();
  }

  [[nodiscard]] bool joinable() const noexcept {
#if defined(_WIN32)
    return thread_.joinable();
#else
    return joinable_;
#endif
  }

  void join() {
#if defined(_WIN32)
    thread_.join();
#else
    if (!joinable_) return;
    joinable_ = false;
    pthread_join(handle_, nullptr);
#endif
  }

  void detach() {
#if defined(_WIN32)
    thread_.detach();
#else
    if (!joinable_) return;
    joinable_ = false;
    pthread_detach(handle_);
#endif
  }

  // Whether the calling thread is this one.
  [[nodiscard]] bool is_current() const noexcept {
#if defined(_WIN32)
    return thread_.get_id() == std::this_thread::get_id();
#else
    return joinable_ && pthread_equal(handle_, pthread_self()) != 0;
#endif
  }

#if defined(_WIN32)
  [[nodiscard]] std::thread::native_handle_type native_handle() noexcept {
    return thread_.native_handle();
  }
#endif

 private:
#if !defined(_WIN32)
  static void* trampoline(void* argument) noexcept {
    const std::unique_ptr<std::function<void()>> body(
        static_cast<std::function<void()>*>(argument));
    (*body)();
    return nullptr;
  }
  pthread_t handle_{};
  bool joinable_{false};
#else
  std::thread thread_{};
#endif
};

}  // namespace xenon::kernel
