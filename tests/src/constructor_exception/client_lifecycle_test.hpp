#pragma once

#include <pqrs/karabiner/driverkit/virtual_hid_device_service/constants.hpp>
#include <string>
#include <unistd.h>

// Redirect only the public client to a process-specific missing endpoint.
namespace pqrs::karabiner::driverkit::virtual_hid_device_service::constants {
inline std::filesystem::path test_endpoint() {
  return std::filesystem::path("/private/tmp/driverkit-client-test-" + std::to_string(getpid()) + ".sock");
}
} // namespace pqrs::karabiner::driverkit::virtual_hid_device_service::constants
#define get_server_socket_file_path test_endpoint
#include <pqrs/karabiner/driverkit/virtual_hid_device_service/client.hpp>
#undef get_server_socket_file_path

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <crt_externs.h>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <future>
#include <mutex>
#include <spawn.h>
#include <stdexcept>
#include <sys/wait.h>
#include <type_traits>

namespace client_lifecycle_test {
using client = pqrs::karabiner::driverkit::virtual_hid_device_service::client;
using namespace std::chrono_literals;
static_assert(!std::is_default_constructible_v<client>);

// Assign callback-owned variables before notifications can run.
template <typename Function>
void on_dispatcher(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher,
                   Function function) {
  struct task_client final : pqrs::dispatcher::dispatcher_client {
    explicit task_client(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher)
        : dispatcher_client(dispatcher) {}
    ~task_client() override { detach_from_dispatcher(); }
  } task(dispatcher);
  auto work = std::make_shared<std::packaged_task<void()>>(std::move(function));
  auto ready = work->get_future();
  if (!task.enqueue_to_dispatcher([work] {
        (*work)();
      })) {
    throw std::runtime_error("Test dispatcher rejected setup");
  }
  ready.get();
}

inline int self_destruction_probe() {
  auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(
      std::make_shared<pqrs::dispatcher::hardware_time_source>());
  std::unique_ptr<client> owner;
  on_dispatcher(dispatcher, [&] {
    owner = client::make({
                             .dispatcher = dispatcher,
                             .handlers = {.connect_failed = [&](const auto&) {
                               // Only an abort reached from this handler counts. Avoid a crash
                               // report for this deliberately rejected destruction.
                               std::signal(SIGABRT, [](int) {
                                 std::_Exit(86);
                               });
                               owner.reset();
                               std::_Exit(EXIT_FAILURE);
                             }},
                         })
                .value();
  });
  std::promise<void> timeout;
  timeout.get_future().wait_for(8s);
  std::_Exit(EXIT_FAILURE);
}

inline bool rejects_self_destruction(const char* executable) {
  pid_t child;
  char* arguments[] = {const_cast<char*>(executable),
                       const_cast<char*>("--client-self-destruction"),
                       nullptr};
  if (posix_spawn(&child,
                  executable,
                  nullptr,
                  nullptr,
                  arguments,
                  *_NSGetEnviron()) != 0) {
    return false;
  }
  int status;
  while (waitpid(child,
                 &status,
                 0) < 0) {
    if (errno != EINTR) {
      return false;
    }
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 86;
}

inline bool check(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher) {
  bool ok = true;
  {
    bool released = false;
    auto capture = std::shared_ptr<void>(nullptr, [&](void*) {
      released = true;
    });
    auto result = client::make({
        .handlers = {.connected = [capture] {}},
    });
    capture.reset();
    ok &= !result && result.error() == client::make_error::dispatcher_unavailable && released;
  }
  {
    auto stopped = std::make_shared<pqrs::dispatcher::dispatcher>(
        std::make_shared<pqrs::dispatcher::hardware_time_source>());
    stopped->terminate();
    auto result = client::make({.dispatcher = stopped});
    ok &= !result && result.error() == client::make_error::dispatcher_unavailable;
  }

  // An unavailable test endpoint must report failure and retry without caller
  // intervention. No installed daemon or virtual HID device is used.
  {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned failures = 0;
    bool dispatcher_callbacks = true;
    auto result = client::make({
        .dispatcher = dispatcher,
        .handlers = {.connect_failed = [&](const auto&) {
          {
            std::lock_guard lock(mutex);
            dispatcher_callbacks &= dispatcher->dispatcher_thread();
            ++failures;
            changed.notify_all();
          }
          // A user exception must not prevent the transport's next recovery.
          throw std::runtime_error("test initial handler error");
        }},
    });
    if (!result) {
      return false;
    }
    {
      std::unique_lock lock(mutex);
      ok &= changed.wait_for(lock,
                             8s, [&] {
                               return failures >= 2;
                             });
      ok &= dispatcher_callbacks;
    }
    result->reset();
    unsigned finished_count;
    {
      std::lock_guard lock(mutex);
      finished_count = failures;
    }
    // Let a pending recovery/reconnect deadline pass after destruction.
    std::unique_lock lock(mutex);
    ok &= !changed.wait_for(lock,
                            1200ms, [&] {
                              return failures != finished_count;
                            });
  }

  // Destruction must wait for an executing initial handler and release its
  // captures before returning, even while transport recovery is pending.
  {
    std::promise<void> entered;
    auto entered_result = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    bool capture_released = false;
    auto capture = std::shared_ptr<void>(nullptr, [&](void*) {
      capture_released = true;
    });
    std::atomic<bool> first{true};
    auto result = client::make({
        .dispatcher = dispatcher,
        .handlers = {.connect_failed = [&, capture, released](const auto&) {
          if (first.exchange(false)) {
            entered.set_value();
            released.wait();
          }
        }},
    });
    capture.reset();
    if (!result) {
      return false;
    }
    if (entered_result.wait_for(8s) != std::future_status::ready) {
      release.set_value();
      return false;
    }
    std::promise<void> destroying;
    auto destroying_result = destroying.get_future();
    auto destroyed = std::async(std::launch::async, [owner = std::move(*result), &destroying]() mutable {
      destroying.set_value();
      owner.reset();
    });
    destroying_result.get();
    ok &= destroyed.wait_for(50ms) == std::future_status::timeout;
    release.set_value();
    destroyed.get();
    ok &= capture_released;
  }
  // Another instance can be destroyed from a notification: the guard must
  // track the callback's owning client rather than reject all destruction.
  {
    std::unique_ptr<client> other;
    std::unique_ptr<client> owner;
    std::promise<void> completed;
    auto ready = completed.get_future();
    bool first = true;
    on_dispatcher(dispatcher, [&] {
      other = client::make({.dispatcher = dispatcher}).value();
      owner = client::make({
                               .dispatcher = dispatcher,
                               .handlers = {.connect_failed = [&](const auto&) {
                                 if (std::exchange(first,
                                                   false)) {
                                   other.reset();
                                   completed.set_value();
                                 }
                               }},
                           })
                  .value();
    });
    ok &= ready.wait_for(8s) == std::future_status::ready;
    owner.reset();
    ok &= !other;
  }
  if (!ok) {
    std::fputs("Client factory/recovery/destruction checks failed\n",
               stderr);
  }
  return ok;
}
} // namespace client_lifecycle_test
