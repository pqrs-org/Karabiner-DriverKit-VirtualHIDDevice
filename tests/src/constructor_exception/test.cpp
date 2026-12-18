#include "io_service_client.hpp"
#include "virtual_hid_device_service_clients_manager.hpp"
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <new>
#include <pqrs/osx/autorelease_pool.hpp>

namespace pqrs::karabiner::driverkit::virtual_hid_device_service {
struct client_test_access final {
  static void detach(client& value) {
    value.detach_from_dispatcher();
  }

  static bool has_active_transport(const client& value) {
    return value.client_ && value.client_connection_.connected();
  }

  static bool transport_released(const client& value) {
    return !value.client_connection_.connected() && !value.client_;
  }
};
} // namespace pqrs::karabiner::driverkit::virtual_hid_device_service

namespace {
// Fail one allocation on the constructing thread only. Cleanup and background
// dispatcher/run-loop work must remain able to allocate after the injected failure.
thread_local long allocations_before_failure = -1;
} // namespace

void* operator new(std::size_t size) {
  if (allocations_before_failure >= 0 && allocations_before_failure-- == 0) {
    throw std::bad_alloc();
  }
  if (auto p = std::malloc(size ? size : 1)) {
    return p;
  }
  throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
  return ::operator new(size);
}

void operator delete(void* p) noexcept {
  std::free(p);
}

void operator delete[](void* p) noexcept {
  ::operator delete(p);
}

namespace {
class test_dispatcher_client final : public pqrs::dispatcher::dispatcher_client {
public:
  explicit test_dispatcher_client(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher)
      : dispatcher_client(std::move(dispatcher)) {
  }

  ~test_dispatcher_client() override {
    detach_from_dispatcher();
  }

  void detach() {
    detach_from_dispatcher();
  }
};

template <typename Factory>
bool check_constructor(const char* name, Factory factory) {
  int failures = 0;
  for (long index = 0; index < 512; ++index) {
    allocations_before_failure = index;
    try {
      auto object = factory();
      // Do not inject failures into the normal destructor after construction.
      allocations_before_failure = -1;
      if (failures == 0) {
        return false;
      }
      std::printf("%s: recovered from %d allocation failures\n", name, failures);
      return true;
    } catch (const std::bad_alloc&) {
      allocations_before_failure = -1;
      ++failures;
    }
  }
  allocations_before_failure = -1;
  std::fprintf(stderr, "%s: never completed construction\n", name);
  return false;
}
} // namespace

int main() {
  pqrs::dispatcher::extra::initialize_shared_dispatcher(
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);
  auto dispatcher = pqrs::dispatcher::extra::get_shared_dispatcher();
  auto run_loop_thread = std::make_shared<pqrs::cf::run_loop_thread>(
      pqrs::cf::run_loop_thread::failure_policy::abort,
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);
  pqrs::osx::iokit_service_monitor::initialize_shared_run_loop_thread(
      pqrs::cf::run_loop_thread::failure_policy::abort);
  const std::string log_label(128, 'x');
  // Initialize the logger before injecting allocation failures.
  static_cast<void>(logger::get_logger());

  bool passed = true;
  passed &= check_constructor("public client", [] {
    return std::make_unique<pqrs::karabiner::driverkit::virtual_hid_device_service::client>();
  });
  passed &= check_constructor("io_service_client", [&] {
    return std::make_unique<io_service_client>(dispatcher, run_loop_thread, log_label);
  });
  passed &= check_constructor("clients_manager", [&] {
    return std::make_unique<virtual_hid_device_service_clients_manager>(dispatcher, run_loop_thread);
  });

  // Construct and destroy entries within one dispatcher task. Their queued
  // IOKit startup is canceled before it runs, so no driver connection is made.
  std::promise<bool> result;
  auto future = result.get_future();
  test_dispatcher_client task(dispatcher);
  task.enqueue_to_dispatcher([&] {
    result.set_value(check_constructor("client_entry", [&] {
      auto manager = std::make_unique<virtual_hid_device_service_clients_manager>(dispatcher, run_loop_thread);
      manager->create_client(pqrs::unix_domain_stream::peer_id{1});
      return manager;
    }));
  });
  passed &= future.get();

  {
    pqrs::karabiner::driverkit::virtual_hid_device_service::client client;
    bool keyboard_notified = false;
    bool pointing_notified = false;
    auto connection = client.connect({
        // .warning_reported, .connected, .connect_failed, .closed, .error_occurred,
        // .driver_activated, .driver_connected, and .driver_version_mismatched
        // are omitted because this test only checks readiness notifications from async_stop.
        .virtual_hid_keyboard_ready = [&](bool ready) {
          keyboard_notified = !ready;
          pqrs::karabiner::driverkit::virtual_hid_device_service::client_test_access::detach(client);
        },
        .virtual_hid_pointing_ready = [&](bool) {
          pointing_notified = true;
        },
    });
    std::promise<bool> stopped;
    auto stop_result = stopped.get_future();
    client.async_stop();
    task.enqueue_to_dispatcher([&] {
      stopped.set_value(keyboard_notified && !pointing_notified);
    });
    if (!stop_result.get()) {
      std::fprintf(stderr, "DriverKit client continued readiness delivery after detach\n");
      passed = false;
    }
  }

  {
    using namespace pqrs::karabiner::driverkit::virtual_hid_device_service;
    auto owner = std::make_unique<client>();
    bool transport_released_before_notifications = false;
    // Observe teardown while notifications_ is being destroyed and the transport members still exist.
    auto observer = std::shared_ptr<void>(nullptr, [instance = owner.get(), &transport_released_before_notifications](void*) {
      transport_released_before_notifications = client_test_access::transport_released(*instance);
    });
    auto connection = owner->connect({
        .connected = [observer] {},
    });
    observer.reset();

    std::promise<bool> detached;
    auto detach_result = detached.get_future();
    owner->async_start();
    task.enqueue_to_dispatcher([&] {
      // Run after both the public start task and the transport start it queued.
      task.enqueue_to_dispatcher([&] {
        const auto active = client_test_access::has_active_transport(*owner);
        client_test_access::detach(*owner);
        detached.set_value(active && !owner->attached());
      });
    });
    const auto detached_with_active_transport = detach_result.get();
    owner.reset();
    if (!detached_with_active_transport || !transport_released_before_notifications) {
      std::fprintf(stderr, "DriverKit client did not release its transport before destroying notifications after detach\n");
      passed = false;
    }
  }

  task.detach();

  run_loop_thread->terminate();
  pqrs::osx::iokit_service_monitor::terminate_shared_run_loop_thread();
  pqrs::dispatcher::extra::terminate_shared_dispatcher();
  return passed ? 0 : 1;
}
