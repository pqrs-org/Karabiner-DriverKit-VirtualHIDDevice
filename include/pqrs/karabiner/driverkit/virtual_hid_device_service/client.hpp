#pragma once

// (C) Copyright Takayama Fumihiko 2020.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include "../client_protocol_version.hpp"
#include "../virtual_hid_device_driver.hpp"
#include "constants.hpp"
#include "parameters.hpp"
#include "request.hpp"
#include "response.hpp"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <pqrs/dispatcher.hpp>
#include <pqrs/gsl.hpp>
#include <pqrs/hid.hpp>
#include <pqrs/signal_slot/scoped_connection.hpp>
#include <pqrs/unix_domain_stream.hpp>
#include <ranges>
#include <string_view>
#include <type_traits>
#include <utility>

namespace pqrs::karabiner::driverkit::virtual_hid_device_service {
class client final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    std::function<void(const std::string&)> warning_reported{};
    std::function<void()> connected{};
    std::function<void(const asio::error_code&)> connect_failed{};
    std::function<void()> closed{};
    std::function<void(const asio::error_code&)> error_occurred{};
    std::function<void(bool)> driver_activated{};
    std::function<void(bool)> driver_connected{};
    std::function<void(bool)> driver_version_mismatched{};
    std::function<void(bool)> virtual_hid_keyboard_ready{};
    std::function<void(bool)> virtual_hid_pointing_ready{};
  };

  // Methods

  using make_error = unix_domain_stream::make_error;

  [[nodiscard]] static std::string_view make_error_message(make_error error) noexcept {
    switch (error) {
      case make_error::invalid_options:
        return "Invalid transport options";
      case make_error::dispatcher_unavailable:
        return "Dispatcher is unavailable";
      case make_error::empty_peer_verifier:
        return "Peer verifier is empty";
      case make_error::runtime_shutting_down:
        return "Transport runtime is shutting down";
    }
    return "Unknown client factory error";
  }

  struct make_parameters final {
    std::weak_ptr<dispatcher::dispatcher> dispatcher;
    client::handlers handlers{};
  };

  // Install handlers before automatically starting the connection. Connection
  // establishment and recovery remain asynchronous. Handlers run on the
  // dispatcher; exceptions are reported to stderr and delivery continues.
  // Native transport creation runs on the dispatcher; make waits for it and
  // returns its failure reason.
  // Handlers may run before make returns. Create and assign on the dispatcher
  // when a handler references the owning variable. Allocation failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<client>, make_error> make(make_parameters parameters) {
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto result = std::unique_ptr<client>(new client(dispatcher, std::move(parameters.handlers)));
    if (!result->attached()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    if (result->dispatcher_thread()) {
      if (auto started = result->create_client(); !started) {
        return std::unexpected(started.error());
      }
    } else {
      auto task = std::make_shared<std::packaged_task<std::expected<void, make_error>()>>(
          [state = result.get()] {
            return state->create_client();
          });
      auto ready = task->get_future();
      if (!result->enqueue_to_dispatcher([task] {
            (*task)();
          })) {
        return std::unexpected(make_error::dispatcher_unavailable);
      }
      // A live client keeps its registration until destruction; dispatcher
      // termination requires all clients to have detached first.
      if (auto started = ready.get(); !started) {
        return std::unexpected(started.error());
      }
    }
    return result;
  }

  // Discard queued notifications and wait for this process's transport cleanup
  // and executing callbacks. Destruction from this client's notification
  // handler aborts; enqueue destruction on the dispatcher to run after it returns.
  // Destroy before stopping the dispatcher. Daemon-side cleanup has an
  // independent lifetime.
  ~client() override {
    for (auto scope = notification_scope::current_; scope; scope = scope->previous_) {
      if (scope->owner_ == this) {
        std::abort();
      }
    }
    detach_from_dispatcher([this] {
      reset_transport();
    });
  }

  void async_virtual_hid_keyboard_initialize(const pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters& parameters,
                                             bool force = false) {
    enqueue_to_dispatcher([this, parameters, force] {
      if (!force) {
        if (last_virtual_hid_keyboard_ready_ == true &&
            last_virtual_hid_keyboard_parameters_ == parameters) {
          return;
        }
      }

      last_virtual_hid_keyboard_parameters_ = parameters;

      async_request(make_request_buffer(request::virtual_hid_keyboard_initialize,
                                        parameters));
    });
  }

  void async_virtual_hid_keyboard_terminate() {
    async_request(make_request_buffer(request::virtual_hid_keyboard_terminate));
  }

  void async_virtual_hid_keyboard_reset() {
    async_request(make_request_buffer(request::virtual_hid_keyboard_reset));
  }

  void async_virtual_hid_pointing_initialize(bool force = false) {
    enqueue_to_dispatcher([this, force] {
      if (!force) {
        if (last_virtual_hid_pointing_ready_ == true) {
          return;
        }
      }

      async_request(make_request_buffer(request::virtual_hid_pointing_initialize));
    });
  }

  void async_virtual_hid_pointing_terminate() {
    async_request(make_request_buffer(request::virtual_hid_pointing_terminate));
  }

  void async_virtual_hid_pointing_reset() {
    async_request(make_request_buffer(request::virtual_hid_pointing_reset));
  }

  void async_post_report(const virtual_hid_device_driver::hid_report::keyboard_input& report) {
    async_request(make_request_buffer(request::post_keyboard_input_report,
                                      report),
                  request_error_handling::discard);
  }

  void async_post_report(const virtual_hid_device_driver::hid_report::consumer_input& report) {
    async_request(make_request_buffer(request::post_consumer_input_report,
                                      report),
                  request_error_handling::discard);
  }

  void async_post_report(const virtual_hid_device_driver::hid_report::apple_vendor_keyboard_input& report) {
    async_request(make_request_buffer(request::post_apple_vendor_keyboard_input_report,
                                      report),
                  request_error_handling::discard);
  }

  void async_post_report(const virtual_hid_device_driver::hid_report::apple_vendor_top_case_input& report) {
    async_request(make_request_buffer(request::post_apple_vendor_top_case_input_report,
                                      report),
                  request_error_handling::discard);
  }

  void async_post_report(const virtual_hid_device_driver::hid_report::generic_desktop_input& report) {
    async_request(make_request_buffer(request::post_generic_desktop_input_report,
                                      report),
                  request_error_handling::discard);
  }

  void async_post_report(const virtual_hid_device_driver::hid_report::pointing_input& report) {
    async_request(make_request_buffer(request::post_pointing_input_report,
                                      report),
                  request_error_handling::discard);
  }

private:
  client(std::weak_ptr<dispatcher::dispatcher> dispatcher, handlers callbacks)
      : dispatcher_client(std::move(dispatcher)), callbacks_(std::move(callbacks)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  struct notification_scope final {
    explicit notification_scope(client& owner) noexcept
        : owner_(&owner), previous_(current_) {
      current_ = this;
    }
    ~notification_scope() { current_ = previous_; }

    const client* owner_;
    notification_scope* previous_;
    inline static thread_local notification_scope* current_{nullptr};
  };

  template <auto Member, typename... Args>
  void notify(const Args&... args) {
    if (const auto& callback = callbacks_.*Member) {
      notification_scope scope(*this);
      try {
        callback(args...);
      } catch (const std::exception& error) {
        std::fprintf(stderr, "DriverKit client: notification handler threw: %s\n", error.what());
      } catch (...) {
        std::fputs("DriverKit client: notification handler threw an unknown exception\n", stderr);
      }
    }
  }

  enum class request_error_handling {
    report_error,
    discard,
  };

  // This method is executed in the dispatcher thread.
  void clear_state() {
    last_virtual_hid_keyboard_ready_ = std::nullopt;
    last_virtual_hid_pointing_ready_ = std::nullopt;
    last_virtual_hid_keyboard_parameters_ = std::nullopt;

    notify<&handlers::virtual_hid_keyboard_ready>(false);
    notify<&handlers::virtual_hid_pointing_ready>(false);
  }

  void reset_transport() noexcept {
    // Invalidate forwarded notifications before tearing down the old transport.
    ++transport_generation_;
    client_connection_.reset();
    client_.reset();
  }

  // This method is executed in the dispatcher thread.
  std::expected<void, make_error> create_client() {
    auto options = pqrs::unix_domain_stream::client_options(
        {
            .max_message_size = constants::unix_domain_stream_max_message_size,
            .heartbeat_timeout = std::chrono::milliseconds(30000),
            .read_timeout = std::chrono::milliseconds(15000),
            .write_timeout = std::chrono::milliseconds(15000),
        },
        {
            .reconnect_interval = std::chrono::milliseconds(1000),
        });

    auto result = unix_domain_stream::client::make({
        .dispatcher = weak_dispatcher_,
        .socket_file_path = constants::get_server_socket_file_path(),
        .options = options,
    });
    if (!result) {
      return std::unexpected(result.error());
    }
    client_ = std::move(*result);

    const auto generation = ++transport_generation_;
    client_connection_ = client_->connect({
        .session_started = [this](const auto& context, const auto&) {
          session_ = context.session;
          connected_ = true;
          enqueue_to_dispatcher([this, session = context.session] {
            if (session_ == session) {
              notify<&handlers::connected>();
            }
          });
        },
        .peer_verification_failed = [this](auto&&) {
          enqueue_to_dispatcher([this] {
            notify<&handlers::warning_reported>("peer_verification_failed");
          });
        },
        .connect_failed = [this](auto&& error_code) {
          enqueue_to_dispatcher([this, error_code] {
            notify<&handlers::connect_failed>(error_code);
          });
        },
        .session_ended = [this, generation](const auto& context, const auto& error) {
          if (session_ != context.session) {
            return;
          }

          session_.reset();
          const bool submission_rejected = !connected_;
          connected_ = false;
          enqueue_to_dispatcher([this, generation, error, submission_rejected] {
            if (transport_generation_ != generation) {
              return;
            }
            if (error != asio::error::operation_aborted &&
                (submission_rejected || error != asio::error::connection_reset)) {
              notify<&handlers::error_occurred>(error);
            }
            notify<&handlers::closed>();
            clear_state();
          });
        },
        // .error_occurred is omitted because .session_ended already reports
        // the I/O error that closed the connection.
        .received = [this](const auto& buffer) {
          enqueue_to_dispatcher([this, session = session_, buffer] {
            if (session && session_ == session) {
              handle_message(buffer);
            }
          });
        },
        .request_received = [this](auto request, const auto& buffer) {
          enqueue_to_dispatcher([this, session = session_, request, buffer] {
            if (session && session_ == session && client_ &&
                client_->async_respond(request, {}) == unix_domain_stream::submission_result::accepted) {
              handle_message(buffer);
            }
          });
        },
    });
    return {};
  }

  // This method is executed in the dispatcher thread.
  void handle_message(pqrs::not_null_shared_ptr_t<const std::vector<uint8_t>> buffer) {
    if (buffer->empty()) {
      return;
    }

    const auto& response_buffer = *buffer;
    if (response_buffer.size() % 2 != 0) {
      notify<&handlers::warning_reported>("virtual_hid_device_service::client: message buffer size is invalid");
      return;
    }

    for (auto index : std::views::iota(size_t{0}, response_buffer.size() / 2)) {
      auto response_type = response(response_buffer[index * 2]);
      auto value = response_buffer[index * 2 + 1];

      switch (response_type) {
        case response::none:
          // This response carries no status update.
          break;

        case response::driver_activated:
          notify<&handlers::driver_activated>(value);
          break;

        case response::driver_connected:
          notify<&handlers::driver_connected>(value);
          break;

        case response::driver_version_mismatched:
          notify<&handlers::driver_version_mismatched>(value);
          break;

        case response::virtual_hid_keyboard_ready:
          last_virtual_hid_keyboard_ready_ = value;
          notify<&handlers::virtual_hid_keyboard_ready>(value);
          break;

        case response::virtual_hid_pointing_ready:
          last_virtual_hid_pointing_ready_ = value;
          notify<&handlers::virtual_hid_pointing_ready>(value);
          break;

        default:
          notify<&handlers::warning_reported>("virtual_hid_device_service::client: unknown message");
          break;
      }
    }
  }

  void async_request(pqrs::not_null_shared_ptr_t<std::vector<uint8_t>> request_buffer,
                     request_error_handling error_handling = request_error_handling::report_error) {
    enqueue_to_dispatcher([this, request_buffer, error_handling] {
      // Input reports describe transient state and must not be replayed after
      // reconnection. Discard them while there is no server connection rather
      // than reporting one not_connected error for every input event.
      if (!connected_ && (session_ || error_handling == request_error_handling::discard)) {
        return;
      }

      if (client_) {
        const auto result = client_->async_request_with_context(
            *request_buffer,
            [this, generation = transport_generation_, session = session_, error_handling](auto result, auto context) {
              // session_ended reports this connection failure once.
              if (context.ended_session) {
                return;
              }
              enqueue_to_dispatcher([this, generation, session, result = std::move(result), error_handling] {
                if (transport_generation_ != generation || (session && session_ != session)) {
                  return;
                }
                if (!result) {
                  if (error_handling == request_error_handling::discard) {
                    return;
                  }

                  notify<&handlers::error_occurred>(result.error());
                  return;
                }

                handle_message(result->get());
              });
            });
        if (result == unix_domain_stream::submission_result::retryable && session_) {
          connected_ = false;
          return;
        }
        if (result != unix_domain_stream::submission_result::accepted &&
            error_handling == request_error_handling::report_error) {
          last_virtual_hid_keyboard_parameters_.reset();
          notify<&handlers::error_occurred>(
              std::make_error_code(result == unix_domain_stream::submission_result::retryable
                                       ? std::errc::resource_unavailable_try_again
                                       : std::errc::operation_canceled));
        }
      }
    });
  }

  pqrs::not_null_shared_ptr_t<std::vector<uint8_t>> make_request_buffer(request request_type) const {
    pqrs::not_null_shared_ptr_t<std::vector<uint8_t>> buffer(std::make_shared<std::vector<uint8_t>>());

    append_data(*buffer, client_protocol_version::embedded_client_protocol_version);
    append_data(*buffer, request_type);

    return buffer;
  }

  template <typename T>
  pqrs::not_null_shared_ptr_t<std::vector<uint8_t>> make_request_buffer(request request_type, const T& data) const {
    auto buffer = make_request_buffer(request_type);

    append_data(*buffer, data);

    return buffer;
  }

  template <typename T>
  void append_data(std::vector<uint8_t>& buffer, const T& data) const {
    static_assert(std::is_trivially_copyable_v<T>);

    auto size = buffer.size();
    buffer.resize(size + sizeof(data));
    std::memcpy(buffer.data() + size,
                std::addressof(data),
                sizeof(data));
  }

  std::unique_ptr<unix_domain_stream::client> client_;
  signal_slot::scoped_connection client_connection_;
  handlers callbacks_;
  uint64_t transport_generation_{0};
  std::optional<unix_domain_stream::session_id> session_;
  bool connected_{false};

  std::optional<bool> last_virtual_hid_keyboard_ready_;
  std::optional<bool> last_virtual_hid_pointing_ready_;

  std::optional<pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters> last_virtual_hid_keyboard_parameters_;
};
} // namespace pqrs::karabiner::driverkit::virtual_hid_device_service
