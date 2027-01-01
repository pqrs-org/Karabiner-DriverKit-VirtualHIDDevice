#pragma once

#include "io_service_test.hpp"
#include "virtual_hid_device_service_server.hpp"
#include <filesystem>
#include <fstream>
#include <future>
#include <semaphore>
#include <thread>
#include <type_traits>

namespace service_factory_test {
using manager = virtual_hid_device_service_clients_manager;
using server = virtual_hid_device_service_server;
using namespace std::chrono_literals;

static_assert(!std::is_default_constructible_v<server>);
static_assert(!std::is_constructible_v<manager, std::weak_ptr<pqrs::dispatcher::dispatcher>>);
static_assert(!std::is_constructible_v<io_service_client, std::weak_ptr<pqrs::dispatcher::dispatcher>, const std::string&>);
static_assert(std::is_same_v<decltype(server::make({})), std::expected<std::unique_ptr<server>, server::make_error>>);
static_assert(std::is_same_v<decltype(manager::make({})), std::expected<std::unique_ptr<manager>, manager::make_error>>);
static_assert(std::is_same_v<decltype(io_service_client::make({})), std::expected<std::unique_ptr<io_service_client>, io_service_client::make_error>>);

inline bool require(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr,
                 "DriverKit service factory: %s\n",
                 message);
  }
  return condition;
}

template <typename Condition>
bool wait_until(Condition condition) {
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

class temporary_directory final {
public:
  temporary_directory() {
    char name[] = "/private/tmp/dk-factory-XXXXXX";
    if (auto value = mkdtemp(name)) {
      path = value;
    } else {
      throw std::runtime_error("mkdtemp failed");
    }
  }
  ~temporary_directory() {
    std::error_code error;
    std::filesystem::remove_all(path,
                                error);
  }
  std::filesystem::path path;
};

inline bool check_errors(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher) {
  auto missing_server = server::make({});
  auto missing_manager = manager::make({});
  auto missing_io = io_service_client::make({});
  bool ok = require(!missing_server && missing_server.error() == server::make_error::dispatcher_unavailable,
                    "missing server dispatcher");
  ok &= require(!missing_manager && missing_manager.error() == manager::make_error::dispatcher_unavailable,
                "missing manager dispatcher");
  ok &= require(!missing_io && missing_io.error() == io_service_client::make_error::dispatcher_unavailable,
                "missing IOKit dispatcher");

  auto time = std::make_shared<pqrs::dispatcher::hardware_time_source>();
  auto stopped = std::make_shared<pqrs::dispatcher::dispatcher>(time);
  stopped->terminate();
  auto stopped_server = server::make({.dispatcher = stopped});
  auto stopped_manager = manager::make({.dispatcher = stopped});
  auto stopped_io = io_service_client::make({.dispatcher = stopped});
  ok &= require(!stopped_server && stopped_server.error() == server::make_error::dispatcher_unavailable,
                "stopped server dispatcher");
  ok &= require(!stopped_manager && stopped_manager.error() == manager::make_error::dispatcher_unavailable,
                "stopped manager dispatcher");
  ok &= require(!stopped_io && stopped_io.error() == io_service_client::make_error::dispatcher_unavailable,
                "stopped IOKit dispatcher");

  auto invalid_server = server::make({.dispatcher = dispatcher,
                                      .socket_file_path = {}});
  ok &= require(!invalid_server && invalid_server.error() == server::make_error::invalid_options,
                "invalid server path");
  auto options = server::make_parameters{}.options;
  options.common_parameters.max_pending_request_count = 0;
  auto invalid_options = server::make({.dispatcher = dispatcher,
                                       .options = options});
  ok &= require(!invalid_options && invalid_options.error() == server::make_error::invalid_options,
                "invalid server options");
  auto invalid_io = io_service_client::make({.dispatcher = dispatcher,
                                             .service_name = std::string("service\0suffix",
                                                                         14)});
  ok &= require(!invalid_io && invalid_io.error() == io_service_client::make_error::invalid_matching_dictionary,
                "invalid IOKit matching name");
  return ok;
}

// Native matching is canceled before any driver connection can be delivered.
inline bool check_missing_run_loop(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher) {
  auto io = io_service_client::make({.dispatcher = dispatcher,
                                     .service_name = "org.pqrs.test.driverkit.missing"});
  bool ok = require(!io && io.error() == io_service_client::make_error::shared_run_loop_unavailable,
                    "missing native run loop error");
  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    auto owner = manager::make({.dispatcher = dispatcher}).value();
    auto entry = owner->create_client(pqrs::unix_domain_stream::peer_id{42});
    ok &= require(!entry && entry.error() == manager::make_error::shared_run_loop_unavailable,
                  "entry setup error propagated");
    ok &= require(owner->make_response(pqrs::unix_domain_stream::peer_id{42}).empty(),
                  "failed entry was not installed");
  });
  return ok;
}

inline bool check_retry() {
  temporary_directory directory;
  const auto blocked = directory.path / "blocked";
  const auto socket = blocked / "service.sock";
  std::ofstream(blocked).put('x');
  auto time = std::make_shared<pqrs::dispatcher::pseudo_time_source>();
  time->set_now(pqrs::dispatcher::time_point(10s));
  auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time);
  bool ok = true;
  {
    auto owner = server::make({.dispatcher = dispatcher,
                               .socket_file_path = socket})
                     .value();
    client_lifecycle_test::on_dispatcher(dispatcher, [] {});
    std::filesystem::remove(blocked);
    // A timer restarted after every failure used to execute its initial tick
    // immediately, binding here without waiting for the one-second deadline.
    std::this_thread::sleep_for(100ms);
    ok &= require(!std::filesystem::exists(socket) && !std::filesystem::exists(blocked),
                  "retry ran before its deadline");
    time->set_now(pqrs::dispatcher::time_point(10999ms));
    dispatcher->invoke();
    client_lifecycle_test::on_dispatcher(dispatcher, [] {});
    ok &= require(!std::filesystem::exists(blocked),
                  "retry ran before one second");
    time->set_now(pqrs::dispatcher::time_point(11s));
    dispatcher->invoke();
    ok &= require(wait_until([&] {
                    return std::filesystem::exists(socket);
                  }),
                  "server did not recover after directory failure");
  }
  ok &= require(!std::filesystem::exists(socket),
                "destructor left a socket behind");
  {
    const auto canceled = directory.path / "canceled";
    std::ofstream(canceled).put('x');
    auto owner = server::make({.dispatcher = dispatcher,
                               .socket_file_path = canceled / "service.sock"})
                     .value();
    owner.reset();
    std::filesystem::remove(canceled);
    time->set_now(pqrs::dispatcher::time_point(20s));
    dispatcher->invoke();
    client_lifecycle_test::on_dispatcher(dispatcher, [] {});
    std::this_thread::sleep_for(50ms);
    ok &= require(!std::filesystem::exists(canceled),
                  "destroyed server retried native startup");
  }
  dispatcher->terminate();
  return ok;
}

inline bool check_device_recreation() {
  auto time = std::make_shared<pqrs::dispatcher::pseudo_time_source>();
  time->set_now(pqrs::dispatcher::time_point(10s));
  auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time);
  std::unique_ptr<manager> owner;
  const pqrs::unix_domain_stream::peer_id peer{99};
  using keyboard_parameters = pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters;
  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    owner = manager::make({.dispatcher = dispatcher}).value();
    owner->create_client(peer).value();
    owner->initialize_keyboard(peer,
                               keyboard_parameters{});
    owner->initialize_pointing(peer);
  });
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});
  const auto initial = io_service_test::matching_requests.load();
  time->set_now(pqrs::dispatcher::time_point(14999ms));
  dispatcher->invoke();
  std::this_thread::sleep_for(25ms);
  bool ok = require(io_service_test::matching_requests == initial,
                    "devices recreated before five seconds");
  time->set_now(pqrs::dispatcher::time_point(15s));
  dispatcher->invoke();
  ok &= require(wait_until([&] {
                  return io_service_test::matching_requests >= initial + 2;
                }),
                "keyboard and pointing did not recreate after five seconds");
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});

  // Changing keyboard settings must replace its old wait without disturbing
  // the pointing wait. Each native startup requests one matching dictionary.
  time->set_now(pqrs::dispatcher::time_point(16s));
  dispatcher->invoke();
  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    auto parameters = keyboard_parameters{};
    parameters.set_product_id(pqrs::hid::product_id::value_t{0x1234});
    owner->initialize_keyboard(peer,
                               parameters);
  });
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});
  const auto changed = io_service_test::matching_requests.load();
  time->set_now(pqrs::dispatcher::time_point(20s));
  dispatcher->invoke();
  ok &= require(wait_until([&] {
                  return io_service_test::matching_requests >= changed + 1;
                }),
                "pointing retry was canceled by keyboard settings");
  std::this_thread::sleep_for(25ms);
  ok &= require(io_service_test::matching_requests == changed + 1,
                "old keyboard wait survived settings replacement");
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});
  time->set_now(pqrs::dispatcher::time_point(21s));
  dispatcher->invoke();
  ok &= require(wait_until([&] {
                  return io_service_test::matching_requests >= changed + 2;
                }),
                "replacement keyboard wait did not run");

  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    owner->terminate_keyboard(peer);
    owner->terminate_pointing(peer);
  });
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});
  const auto stopped = io_service_test::matching_requests.load();
  time->set_now(pqrs::dispatcher::time_point(30s));
  dispatcher->invoke();
  std::this_thread::sleep_for(50ms);
  ok &= require(io_service_test::matching_requests == stopped,
                "stopped device recreated");

  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    owner->initialize_keyboard(peer,
                               keyboard_parameters{});
    owner->initialize_pointing(peer);
  });
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});
  owner.reset();
  const auto destroyed = io_service_test::matching_requests.load();
  time->set_now(pqrs::dispatcher::time_point(40s));
  dispatcher->invoke();
  std::this_thread::sleep_for(50ms);
  ok &= require(io_service_test::matching_requests == destroyed,
                "destroyed entry recreated a device");
  dispatcher->terminate();
  return ok;
}

// Exercise the public client's session recovery without contacting the installed daemon.
inline bool check_reconnection(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher) {
  using client = client_lifecycle_test::client;
  using response = pqrs::karabiner::driverkit::virtual_hid_device_service::response;
  using request = pqrs::karabiner::driverkit::virtual_hid_device_service::request;
  std::unique_ptr<pqrs::unix_domain_stream::server> transport;
  std::unique_ptr<client> owner;
  std::optional<pqrs::unix_domain_stream::peer_id> peer;
  std::optional<pqrs::unix_domain_stream::session_id> session;
  std::atomic<int> initialized{0};
  std::atomic<int> connected{0};
  std::atomic<int> closed{0};
  std::atomic<int> ready_true{0};
  std::atomic<int> ready_false{0};
  std::atomic<bool> replied{true};
  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    auto created = pqrs::unix_domain_stream::server::make({
        .dispatcher = dispatcher,
        .socket_file_path = pqrs::karabiner::driverkit::virtual_hid_device_service::constants::test_endpoint(),
        .handlers = {
            .session_started = [&](const auto& context,
                                   const auto&) {
              peer = context.peer;
              session = context.session;
            },
            .request_received = [&](auto target,
                                    const auto& buffer) {
              if (buffer->size() >= 3 && (*buffer)[2] == std::to_underlying(request::virtual_hid_keyboard_initialize)) {
                ++initialized;
                const std::vector<uint8_t> status{std::to_underlying(response::virtual_hid_keyboard_ready),
                                                  1};
                if (transport->async_respond(target,
                                             status) != pqrs::unix_domain_stream::submission_result::accepted) {
                  replied = false;
                }
              }
            },
        },
    });
    transport = std::move(created).value();
    auto created_client = client::make({
        .dispatcher = dispatcher,
        .handlers = {
            .connected = [&] {
              ++connected;
              owner->async_virtual_hid_keyboard_initialize({});
            },
            .closed = [&] {
              ++closed;
            },
            .virtual_hid_keyboard_ready = [&](bool ready) {
              if (ready) {
                ++ready_true;
              } else {
                ++ready_false;
              }
            },
        },
    });
    owner = std::move(created_client).value();
  });
  bool ok = require(wait_until([&] {
                      return initialized >= 1 && ready_true >= 1;
                    }),
                    "initial session did not become ready");
  client_lifecycle_test::on_dispatcher(dispatcher, [&] {
    if (peer && session) {
      transport->async_close_peer(*peer,
                                  *session);
    }
  });
  ok &= require(wait_until([&] {
                  return closed >= 1 && ready_false >= 1;
                }),
                "closed session did not clear readiness");
  ok &= require(wait_until([&] {
                  return connected >= 2 && initialized >= 2 && ready_true >= 2;
                }),
                "client did not reconnect and initialize again");
  owner->async_virtual_hid_keyboard_initialize({});
  client_lifecycle_test::on_dispatcher(dispatcher, [] {});
  std::this_thread::sleep_for(50ms);
  ok &= require(initialized == 2 && replied,
                "ready session did not suppress duplicate initialization");
  owner.reset();
  transport.reset();
  return ok;
}

inline bool check_native_cleanup(const std::shared_ptr<pqrs::dispatcher::dispatcher>& dispatcher) {
  auto owner = io_service_client::make({.dispatcher = dispatcher,
                                        .service_name = "org.pqrs.test.driverkit.missing"})
                   .value();
  auto lease = pqrs::osx::detail::iokit_service_monitor_shared_run_loop_thread::instance().acquire();
  std::binary_semaphore native_entered(0);
  std::binary_semaphore native_resume(0);
  auto entered = &native_entered;
  auto resume = &native_resume;
  lease.thread()->enqueue(^{
    entered->release();
    resume->acquire();
  });
  native_entered.acquire();
  std::promise<void> releasing;
  auto started = releasing.get_future();
  auto released = std::async(std::launch::async, [owner = std::move(owner), &releasing]() mutable {
    releasing.set_value();
    owner.reset();
  });
  started.get();
  bool ok = require(released.wait_for(50ms) == std::future_status::timeout,
                    "IOKit destructor did not wait for native cleanup");
  native_resume.release();
  ok &= require(released.wait_for(5s) == std::future_status::ready,
                "IOKit destructor did not finish");
  released.get();
  return ok;
}
} // namespace service_factory_test
