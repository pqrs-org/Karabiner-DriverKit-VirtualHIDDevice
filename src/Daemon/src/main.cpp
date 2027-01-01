#include "io_service_client.hpp"
#include "version.hpp"
#include "virtual_hid_device_service_server.hpp"
#include <chrono>
#include <iostream>
#include <memory>
#include <pqrs/hid.hpp>
#include <pqrs/osx/autorelease_pool.hpp>
#include <pqrs/osx/iokit_return.hpp>
#include <pqrs/osx/process_info.hpp>

int main() {
  std::signal(SIGINT,
              SIG_IGN);
  std::signal(SIGTERM,
              SIG_IGN);
  std::signal(SIGUSR1,
              SIG_IGN);
  std::signal(SIGUSR2,
              SIG_IGN);

  umask(0022);

  pqrs::osx::process_info::enable_sudden_termination();

  pqrs::dispatcher::extra::initialize_shared_dispatcher(
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);

  // If the CFRunLoop can no longer start properly, exit and let launchd restart it.
  pqrs::osx::iokit_service_monitor::initialize_shared_run_loop_thread(
      pqrs::cf::run_loop_thread::failure_policy::exit);

  logger::set_async_rotating_logger("virtual_hid_device_service",
                                    "/var/log/karabiner/virtual_hid_device_service.log",
                                    pqrs::spdlog::filesystem::log_directory_perms_0755);

  logger::get_logger()->info("version {0}",
                             VERSION);
  logger::get_logger()->info("driver_version {0}",
                             DRIVER_VERSION);
  logger::get_logger()->info("client_protocol_version {0}",
                             CLIENT_PROTOCOL_VERSION);

  //
  // Create instances
  //

  auto created_server = virtual_hid_device_service_server::make({
      .dispatcher = pqrs::dispatcher::extra::get_shared_dispatcher(),
  });
  if (!created_server) {
    logger::get_logger()->error("Could not create DriverKit service server: {0}",
                                virtual_hid_device_service_server::make_error_message(created_server.error()));
    pqrs::osx::iokit_service_monitor::terminate_shared_run_loop_thread();
    pqrs::dispatcher::extra::terminate_shared_dispatcher();
    return EXIT_FAILURE;
  }
  auto server = std::move(*created_server);

  //
  // Set signal handler
  //

  auto termination_handler = [&server] {
    server = nullptr;

    pqrs::osx::iokit_service_monitor::terminate_shared_run_loop_thread();
    pqrs::dispatcher::extra::terminate_shared_dispatcher();
    exit(0);
  };

  {
    dispatch_source_t sigint_source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL,
                                                             SIGINT,
                                                             0,
                                                             dispatch_get_main_queue());
    dispatch_source_set_event_handler(sigint_source,
                                      ^{
                                        logger::get_logger()->debug("SIGINT");
                                        termination_handler();
                                      });
    dispatch_resume(sigint_source);
  }
  {
    dispatch_source_t sigterm_source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL,
                                                              SIGTERM,
                                                              0,
                                                              dispatch_get_main_queue());
    dispatch_source_set_event_handler(sigterm_source,
                                      ^{
                                        logger::get_logger()->debug("SIGTERM");
                                        termination_handler();
                                      });
    dispatch_resume(sigterm_source);
  }

  //
  // Run
  //

  dispatch_main();

  return 0;
}
