#include "client_lifecycle_test.hpp"
#include "io_service_test.hpp"
#include "service_factory_test.hpp"
#include "virtual_hid_device_service_clients_manager.hpp"
#include "virtual_hid_device_service_server.hpp"
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <new>
#include <pqrs/osx/autorelease_pool.hpp>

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
      std::printf("%s: recovered from %d allocation failures\n",
                  name,
                  failures);
      return true;
    } catch (const std::bad_alloc&) {
      allocations_before_failure = -1;
      ++failures;
    }
  }
  allocations_before_failure = -1;
  std::fprintf(stderr,
               "%s: never completed construction\n",
               name);
  return false;
}
} // namespace

int main(int argc, char* argv[]) {
  if (argc == 2 && std::strcmp(argv[1],
                               "--client-self-destruction") == 0) {
    return client_lifecycle_test::self_destruction_probe();
  }
  pqrs::dispatcher::extra::initialize_shared_dispatcher(
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);
  auto dispatcher = pqrs::dispatcher::extra::get_shared_dispatcher();
  pqrs::osx::iokit_service_monitor::initialize_shared_run_loop_thread(
      pqrs::cf::run_loop_thread::failure_policy::abort);
  const std::string log_label(128,
                              'x');
  // Initialize the logger before injecting allocation failures.
  static_cast<void>(logger::get_logger());

  bool passed = service_factory_test::check_errors(dispatcher);
  passed &= service_factory_test::check_retry();
  passed &= service_factory_test::check_native_cleanup(dispatcher);
  passed &= service_factory_test::check_device_recreation();
  passed &= check_constructor("public client", [&] {
    return pqrs::karabiner::driverkit::virtual_hid_device_service::client::make({.dispatcher = dispatcher}).value();
  });
  passed &= check_constructor("io_service_client", [&] {
    return io_service_client::make({.dispatcher = dispatcher,
                                    .log_label = log_label,
                                    .service_name = "org.pqrs.test.driverkit.missing"})
        .value();
  });
  passed &= check_constructor("clients_manager", [&] {
    return virtual_hid_device_service_clients_manager::make({.dispatcher = dispatcher}).value();
  });

  // Construct and destroy entries within one dispatcher task. Their queued
  // IOKit startup is canceled before it runs, so no driver connection is made.
  {
    std::promise<bool> result;
    auto future = result.get_future();
    test_dispatcher_client task(dispatcher);
    task.enqueue_to_dispatcher([&] {
      bool ok = check_constructor("IOKit monitor setup", [&] {
        return io_service_client::make({.dispatcher = dispatcher,
                                        .log_label = log_label,
                                        .service_name = "org.pqrs.test.driverkit.missing"})
            .value();
      });
      service_factory_test::temporary_directory directory;
      ok &= check_constructor("service server setup", [&] {
        return virtual_hid_device_service_server::make({.dispatcher = dispatcher,
                                                        .socket_file_path = directory.path / "service.sock"})
            .value();
      });
      ok &= check_constructor("client_entry", [&] {
        auto manager = virtual_hid_device_service_clients_manager::make({.dispatcher = dispatcher}).value();
        manager->create_client(pqrs::unix_domain_stream::peer_id{1}).value();
        return manager;
      });
      result.set_value(ok);
    });
    passed &= future.get();
  }

  passed &= service_factory_test::check_reconnection(dispatcher);
  passed &= client_lifecycle_test::check(dispatcher);
  passed &= client_lifecycle_test::rejects_self_destruction(argv[0]);

  pqrs::osx::iokit_service_monitor::terminate_shared_run_loop_thread();
  passed &= service_factory_test::check_missing_run_loop(dispatcher);
  pqrs::dispatcher::extra::terminate_shared_dispatcher();
  return passed ? 0 : 1;
}
