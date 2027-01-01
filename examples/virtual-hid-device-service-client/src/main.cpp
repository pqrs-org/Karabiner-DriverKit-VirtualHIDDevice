#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <pqrs/karabiner/driverkit/virtual_hid_device_driver.hpp>
#include <pqrs/karabiner/driverkit/virtual_hid_device_service.hpp>
#include <pqrs/osx/autorelease_pool.hpp>
#include <pthread.h>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
std::atomic<bool> exit_flag{false};
}

int main() {
  // Worker threads inherit this mask. Handle SIGINT on the main thread so
  // shutdown can safely disconnect callbacks and join the worker threads.
  sigset_t signals;
  sigemptyset(&signals);
  sigaddset(&signals,
            SIGINT);
  if (const auto error = pthread_sigmask(SIG_BLOCK,
                                         &signals,
                                         nullptr);
      error != 0) {
    std::cerr << "pthread_sigmask failed: " << std::strerror(error) << std::endl;
    return EXIT_FAILURE;
  }

  // Needed before using `pqrs::karabiner::driverkit::virtual_hid_device_service::client`.
  pqrs::dispatcher::extra::initialize_shared_dispatcher(
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);

  std::mutex client_mutex;
  using client = pqrs::karabiner::driverkit::virtual_hid_device_service::client;
  std::unique_ptr<client> client1;
  std::unique_ptr<client> client2;

  std::mutex keyboard_thread_mutex;
  std::unique_ptr<std::thread> keyboard_thread1;
  std::unique_ptr<std::thread> keyboard_thread2;

  std::mutex pointing_thread_mutex;
  std::unique_ptr<std::thread> pointing_thread1;

  //
  // client1
  //

  client::handlers handlers1{
      .warning_reported = [](auto&& message) {
        std::cout << "warning: " << message << std::endl;
      },
      .connected = [&client1, &client_mutex] {
        std::lock_guard lock(client_mutex);
        if (!client1 || exit_flag) {
          return;
        }
        std::cout << "connected" << std::endl;

        pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters parameters;
        parameters.set_country_code(pqrs::hid::country_code::us);

        client1->async_virtual_hid_keyboard_initialize(parameters);
        client1->async_virtual_hid_pointing_initialize();
      },
      .connect_failed = [](auto&& error_code) {
        std::cout << "connect_failed " << error_code << std::endl;
      },
      .closed = [] {
        std::cout << "closed" << std::endl;
      },
      .error_occurred = [](auto&& error_code) {
        std::cout << "error_occurred " << error_code << std::endl;
      },
      .driver_activated = [](auto&& driver_activated) {
        static std::optional<bool> previous_value;

        if (previous_value != driver_activated) {
          std::cout << "driver_activated " << driver_activated << std::endl;
          previous_value = driver_activated;
        }
      },
      .driver_connected = [](auto&& driver_connected) {
        static std::optional<bool> previous_value;

        if (previous_value != driver_connected) {
          std::cout << "driver_connected " << driver_connected << std::endl;
          previous_value = driver_connected;
        }
      },
      .driver_version_mismatched = [](auto&& driver_version_mismatched) {
        static std::optional<bool> previous_value;

        if (previous_value != driver_version_mismatched) {
          std::cout << "driver_version_mismatched " << driver_version_mismatched << std::endl;
          previous_value = driver_version_mismatched;
        }
      },
      .virtual_hid_keyboard_ready = [&client1, &client_mutex, &keyboard_thread1, &keyboard_thread_mutex](auto&& ready) {
        if (!keyboard_thread1) {
          std::cout << "virtual_hid_keyboard_ready " << ready << std::endl;
        }

        if (ready && !exit_flag) {
          std::lock_guard<std::mutex> lock(keyboard_thread_mutex);

          if (!keyboard_thread1) {
            keyboard_thread1 = std::make_unique<std::thread>([&client1, &client_mutex] {
              std::this_thread::sleep_for(std::chrono::milliseconds(500));

              {
                std::lock_guard<std::mutex> lock(client_mutex);

                if (client1 && !exit_flag) {
                  // key down (shift+e)
                  {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::keyboard_input report;
                    report.modifiers.insert(pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::modifier::left_shift);
                    report.keys.insert(type_safe::get(pqrs::hid::usage::keyboard_or_keypad::keyboard_e));
                    client1->async_post_report(report);
                  }

#if 0
                  // key up
                  {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::keyboard_input report;
                    client1->async_post_report(report);
                  }
#endif

                  // key down (dpad down)
                  {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::generic_desktop_input report;
                    report.keys.insert(type_safe::get(pqrs::hid::usage::generic_desktop::dpad_down));
                    client1->async_post_report(report);
                  }

#if 0
                  // key up
                  {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::generic_desktop_input report;
                    client1->async_post_report(report);
                  }
#endif
                }
              }
            });
          }
        }
      },
      .virtual_hid_pointing_ready = [&client1, &client_mutex, &pointing_thread1, &pointing_thread_mutex](auto&& ready) {
        if (!pointing_thread1) {
          std::cout << "virtual_hid_pointing_ready " << ready << std::endl;
        }

        if (ready && !exit_flag) {
          std::lock_guard<std::mutex> lock(pointing_thread_mutex);

          if (!pointing_thread1) {
            pointing_thread1 = std::make_unique<std::thread>([&client1, &client_mutex] {
              for (int i = 0; i < 400 && !exit_flag; ++i) {
                {
                  std::lock_guard<std::mutex> lock(client_mutex);

                  if (client1 && !exit_flag) {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::pointing_input report;
                    report.x = static_cast<uint8_t>(cos(0.1 * i) * 20);
                    report.y = static_cast<uint8_t>(sin(0.1 * i) * 20);
                    client1->async_post_report(report);
                  }
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(5));
              }
            });
          }
        }
      },
  };

  //
  // client2
  //

  client::handlers handlers2{
      .warning_reported = [](const auto& message) {
        std::cout << "client2 warning: " << message << std::endl;
      },
      .connected = [&client2, &client_mutex] {
        std::lock_guard lock(client_mutex);
        if (!client2 || exit_flag) {
          return;
        }
        pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters parameters;
        parameters.set_country_code(pqrs::hid::country_code::us);

        client2->async_virtual_hid_keyboard_initialize(parameters);
      },
      .connect_failed = [](const auto& error_code) {
        std::cout << "client2 connect_failed " << error_code << std::endl;
      },
      .closed = [] {
        std::cout << "client2 closed" << std::endl;
      },
      .error_occurred = [](const auto& error_code) {
        std::cout << "client2 error_occurred " << error_code << std::endl;
      },
      // .driver_activated, .driver_connected, and .driver_version_mismatched
      // are omitted because client1 already displays them.
      .virtual_hid_keyboard_ready = [&client2, &client_mutex, &keyboard_thread2, &keyboard_thread_mutex](auto&& ready) {
        if (ready && !exit_flag) {
          std::lock_guard<std::mutex> lock(keyboard_thread_mutex);

          if (!keyboard_thread2) {
            keyboard_thread2 = std::make_unique<std::thread>([&client2, &client_mutex] {
              std::this_thread::sleep_for(std::chrono::milliseconds(1000));

              {
                std::lock_guard<std::mutex> lock(client_mutex);

                if (client2 && !exit_flag) {
                  // key down (g)
                  {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::keyboard_input report;
                    report.keys.insert(type_safe::get(pqrs::hid::usage::keyboard_or_keypad::keyboard_g));
                    client2->async_post_report(report);
                  }

#if 0
                  // key up
                  {
                    pqrs::karabiner::driverkit::virtual_hid_device_driver::hid_report::keyboard_input report;
                    client2->async_post_report(report);
                  }
#endif
                }
              }
            });
          }
        }
      },
      // .virtual_hid_pointing_ready is omitted because client2 only initializes a keyboard.
  };

  {
    struct startup_task final : pqrs::dispatcher::dispatcher_client {
      startup_task()
          : dispatcher_client(pqrs::dispatcher::extra::get_shared_dispatcher()) {}
      ~startup_task() override { detach_from_dispatcher(); }
    } startup;
    auto task = std::make_shared<std::packaged_task<void()>>([&] {
      auto first = client::make({
          .dispatcher = pqrs::dispatcher::extra::get_shared_dispatcher(),
          .handlers = std::move(handlers1),
      });
      if (!first) {
        throw std::runtime_error(std::string(client::make_error_message(first.error())));
      }
      client1 = std::move(*first);
      auto second = client::make({
          .dispatcher = pqrs::dispatcher::extra::get_shared_dispatcher(),
          .handlers = std::move(handlers2),
      });
      if (!second) {
        throw std::runtime_error(std::string(client::make_error_message(second.error())));
      }
      client2 = std::move(*second);
    });
    auto ready = task->get_future();
    if (!startup.enqueue_to_dispatcher([task] {
          (*task)();
        })) {
      throw std::runtime_error("Dispatcher is unavailable during client setup");
    }
    task.reset();
    ready.get();
  }

  //
  // Wait control-c
  //

  std::cout << std::endl;
  std::cout << "Press control+c to quit." << std::endl;
  std::cout << std::endl;

  std::cout << "pqrs::karabiner::driverkit::driver_version::embedded_driver_version: " << pqrs::karabiner::driverkit::driver_version::embedded_driver_version << std::endl;
  std::cout << "pqrs::karabiner::driverkit::client_protocol_version::embedded_client_protocol_version: " << pqrs::karabiner::driverkit::client_protocol_version::embedded_client_protocol_version << std::endl;

  int received_signal = 0;
  const auto wait_error = sigwait(&signals,
                                  &received_signal);
  if (wait_error != 0) {
    std::cerr << "sigwait failed: " << std::strerror(wait_error) << std::endl;
  }

  exit_flag = true;

  //
  // Termination
  //

  {
    // Destruction waits for callbacks, so release the mutex first.
    decltype(client1) stopping_client1;
    decltype(client2) stopping_client2;
    std::lock_guard<std::mutex> lock(client_mutex);
    stopping_client1 = std::move(client1);
    stopping_client2 = std::move(client2);
  }

  {
    std::lock_guard<std::mutex> lock(keyboard_thread_mutex);
    if (keyboard_thread1) {
      keyboard_thread1->join();
    }
    if (keyboard_thread2) {
      keyboard_thread2->join();
    }
  }

  {
    std::lock_guard<std::mutex> lock(pointing_thread_mutex);
    if (pointing_thread1) {
      pointing_thread1->join();
    }
  }

  // Needed after using `pqrs::karabiner::driverkit::virtual_hid_device_service::client`.
  pqrs::dispatcher::extra::terminate_shared_dispatcher();

  return wait_error == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
