#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

// `pqrs::unix_domain_stream::client` can be used safely in a multi-threaded environment.

#include "impl/credentials.hpp"
#include "impl/dispatcher_schedule.hpp"
#include "impl/handler_signal.hpp"
#include "impl/notification_scope.hpp"
#include "impl/peer.hpp"
#include "impl/request_manager.hpp"
#include "impl/runtime.hpp"
#include "impl/send_submission_queue.hpp"
#include "options.hpp"
#include "peer_credentials.hpp"
#include "types.hpp"
#include <atomic>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <pqrs/dispatcher.hpp>
#include <vector>

namespace pqrs::unix_domain_stream {

[[nodiscard]] inline bool default_client_verify_peer(const peer_credentials&) noexcept {
  return true;
}

namespace impl {
class client_state;
}

// A reply target is valid only on the connection that delivered the request.
class client_request final {
public:
  [[nodiscard]] request_id id() const noexcept {
    return id_;
  }

private:
  friend class impl::client_state;

  client_request(request_id id, std::weak_ptr<impl::peer> peer) noexcept
      : id_(id), peer_(std::move(peer)) {}

  request_id id_;
  std::weak_ptr<impl::peer> peer_;
};

namespace impl {

class client_state final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    // A handler or request completion threw. This transport stops permanently; defer its destruction
    // until signal delivery returns, then recreate it if service is still needed.
    // Remaining subscribers receive the original notification before this signal.
    std::function<void(std::exception_ptr)> transport_failed{};
    // Each successful reconnect has a new session ID.
    std::function<void(const session_context&, const peer_credentials&)> session_started{};
    std::function<void(const peer_credentials&)> peer_verification_failed{};
    std::function<void(const asio::error_code&)> connect_failed{};
    // Reports the close reason for an announced session while the client is alive.
    std::function<void(const session_context&, const std::error_code&)> session_ended{};
    std::function<void(const asio::error_code&)> error_occurred{};
    std::function<void(not_null_shared_ptr_t<const std::vector<uint8_t>>)> received{};
    std::function<void(client_request, not_null_shared_ptr_t<const std::vector<uint8_t>>)> request_received{};
  };

  [[nodiscard]] signal_slot::scoped_connection connect(const handlers& callbacks) const {
    return notifications_.connect(callbacks);
  }

  [[nodiscard]] signal_slot::scoped_connection connect(handlers&& callbacks) const {
    return notifications_.connect(std::move(callbacks));
  }

  client_state(const client_state&) = delete;

  client_state(validated_arguments,
               not_null_shared_ptr_t<runtime> runtime,
               std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
               const std::filesystem::path& socket_file_path,
               const client_options& options,
               std::function<bool(const peer_credentials&)> verify_peer,
               handlers callbacks)
      : dispatcher_client(weak_dispatcher),
        notifications_(
            std::move(callbacks),
            [this](std::exception_ptr error) {
              stop_on_callback_exception(error);
            }),
        socket_file_path_(socket_file_path), options_(options), verify_peer_(verify_peer), runtime_(std::move(runtime)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  ~client_state() override {
    // Waiting on the shared I/O worker would prevent cancellation from finishing.
    if (io_ctx_.get_executor().running_in_this_thread()) {
      std::abort();
    }
    detach_from_dispatcher();
    notification_scope_.stop();
    notifications_.close();
    asio::post(io_ctx_, operations_->track([this] {
      close_connecting_socket();
      close_peer(asio::error::operation_aborted);
    }));
    operations_->wait();
  }

  void start() {
    enqueue_to_dispatcher([this] {
      notification_scope_.start();
      connect();
    });
  }

  void async_invalidate_connection() {
    enqueue_to_dispatcher([this] {
      invalidate_connection();
    });
  }

  submission_result async_send(const std::vector<uint8_t>& data, std::optional<session_id> expected_session = std::nullopt) {
    return submit(
        data, protocol::type_size,
        [](client_state&, const auto& peer, const auto& data, const auto&) {
          if (peer) {
            peer->send(data);
          }
        },
        nullptr, expected_session);
  }

  submission_result async_respond(const client_request& request,
                                  const std::vector<uint8_t>& data) {
    const auto result = submit(
        data, protocol::request_body_prefix_size,
        [id = request.id()](client_state&, const auto& peer, const auto& data, const auto&) {
          if (peer) {
            peer->send_response(id, data);
          }
        },
        &request);
    // The request handle cannot be used after reconnecting.
    return result == submission_result::retryable ? submission_result::permanent_failure : result;
  }

  submission_result async_request(const std::vector<uint8_t>& data,
                                  async_request_callback callback,
                                  std::optional<session_id> expected_session = std::nullopt) {
    return async_request(data, options_.common_parameters.request_timeout, std::move(callback), expected_session);
  }

  submission_result async_request(const std::vector<uint8_t>& data,
                                  std::chrono::milliseconds timeout,
                                  async_request_callback callback,
                                  std::optional<session_id> expected_session = std::nullopt) {
    return async_request_with_context(data, timeout, with_context(std::move(callback)), expected_session);
  }

  submission_result async_request_with_context(const std::vector<uint8_t>& data,
                                               async_request_callback_with_context callback,
                                               std::optional<session_id> expected_session = std::nullopt) {
    return async_request_with_context(data,
                                      options_.common_parameters.request_timeout,
                                      std::move(callback), expected_session);
  }

  submission_result async_request_with_context(const std::vector<uint8_t>& data,
                                               std::chrono::milliseconds timeout,
                                               async_request_callback_with_context callback,
                                               std::optional<session_id> expected_session = std::nullopt) {
    if (!callback) {
      return submission_result::permanent_failure;
    }
    callback = guard_callback(std::move(callback));

    return submit(
        data, protocol::request_body_prefix_size,
        [deadline = asio_helper::time_point::after(timeout), callback = std::move(callback)](client_state& self, const auto& peer, const auto& data, const auto& session) mutable {
          self.send_request(peer, data, deadline, [callback = std::move(callback), session](request_result result, auto context) {
            if (!session->announced) {
              context.ended_session.reset();
            }
            callback(std::move(result), context);
          },
                            session->id);
        },
        nullptr, expected_session);
  }

private:
  handler_signal<handlers,
                 &handlers::transport_failed,
                 &handlers::session_started,
                 &handlers::peer_verification_failed,
                 &handlers::connect_failed,
                 &handlers::session_ended,
                 &handlers::error_occurred,
                 &handlers::received,
                 &handlers::request_received>
      notifications_;

  template <typename Handler, typename... Args>
  void notify(Handler handlers::* member, const Args&... args) {
    if (!failed_.load()) {
      notifications_.emit(member, args...);
    }
  }

  async_request_callback_with_context guard_callback(async_request_callback_with_context callback) {
    return [this, callback = std::move(callback)](request_result result, request_completion_context context) {
      if (!failed_.load()) {
        try {
          callback(std::move(result), context);
        } catch (...) {
          stop_on_callback_exception(std::current_exception());
        }
      }
    };
  }

  // Runs on the dispatcher. Stopping I/O is asynchronous; destruction waits for it.
  void stop_on_callback_exception(std::exception_ptr error) noexcept {
    if (failed_.exchange(true)) {
      return;
    }
    try {
      notification_scope_.stop();
      reconnect_task_.cancel();
      asio::post(io_ctx_, operations_->track([this] {
        close_connecting_socket();
        close_peer(asio::error::operation_aborted);
      }));
      enqueue_to_dispatcher([this, error] {
        notifications_.emit(&handlers::transport_failed, error);
      });
    } catch (...) {
      // Shutdown cannot safely continue if its own cleanup cannot be scheduled.
      std::terminate();
    }
  }

  std::atomic_bool failed_{false};

  friend class client_test_access;

  template <typename Function>
  submission_result submit(const std::vector<uint8_t>& data, size_t body_prefix_size, Function function, const client_request* request = nullptr, std::optional<session_id> expected_session = std::nullopt) {
    if (failed_.load()) {
      return submission_result::permanent_failure;
    }

    if (!protocol::fits_outgoing_payload(data.size(), options_.common_parameters.max_message_size, body_prefix_size) ||
        !send_submissions_.fits(data.size())) {
      return submission_result::permanent_failure;
    }

    std::shared_ptr<peer> current;
    std::lock_guard lock(submission_mutex_);

    {
      std::lock_guard lock(peer_mutex_);
      current = peer_;
    }
    if (request && current != request->peer_.lock()) {
      return submission_result::permanent_failure;
    }
    if (!current || current->closed_on_executor()) {
      return submission_result::retryable;
    }
    if (expected_session && current->get_session_id() != *expected_session) {
      return submission_result::session_mismatch;
    }

    auto target = std::weak_ptr(current);
    return send_submissions_.post(
        io_ctx_, data,
        [&] {
          return [this, target, session = current->get_session_state(), function = std::move(function)](const auto& data) mutable {
            auto peer = target.lock();
            if (peer != peer_) {
              peer.reset();
            }
            if (!failed_.load()) {
              function(*this, peer, data, session);
            }
          };
        },
        [&] {
          return current->send_queue_congested();
        },
        [&] {
          current->async_send_queue_congested();
        });
  }

  std::shared_ptr<peer> exchange_peer(std::shared_ptr<peer> replacement) {
    std::lock_guard lock(peer_mutex_);
    return std::exchange(peer_, std::move(replacement));
  }

  // This method is executed in the dispatcher thread.
  void connect() {
    auto notification_token = notification_scope_.capture();

    asio::post(
        io_ctx_,
        operations_->track([this, notification_token] {
          if (!notification_scope_.is_current(notification_token) ||
              connecting_socket_ ||
              peer_) {
            return;
          }

          asio::error_code endpoint_error_code;
          auto endpoint = asio_helper::make_endpoint(socket_file_path_,
                                                     endpoint_error_code);
          if (endpoint_error_code) {
            notification_scope_.enqueue(
                notification_token,
                [this, endpoint_error_code] {
                  notify(&handlers::connect_failed, endpoint_error_code);
                  schedule_reconnect();
                });
            return;
          }

          not_null_shared_ptr_t<asio::local::stream_protocol::socket> socket(
              std::make_shared<asio::local::stream_protocol::socket>(io_ctx_));
          connecting_socket_ = socket;

          socket->async_connect(
              endpoint,
              operations_->track([this, socket, notification_token](auto&& error_code) mutable {
                // A newer connect attempt or invalidate_connection has replaced this socket.
                if (!notification_scope_.running() ||
                    connecting_socket_ != socket.get()) {
                  asio::error_code close_error_code;
                  socket->close(close_error_code);
                  return;
                }

                if (error_code) {
                  connecting_socket_.reset();

                  notification_scope_.enqueue(
                      notification_token,
                      [this, error_code] {
                        notify(&handlers::connect_failed, error_code);
                        schedule_reconnect();
                      });
                  return;
                }

                auto credentials = impl::make_peer_credentials(*socket);

                if (!notification_scope_.enqueue(
                        notification_token,
                        [this, socket, credentials, notification_token] {
                          auto verified = verify_peer_or_reject(verify_peer_, credentials);

                          asio::post(io_ctx_,
                                     operations_->track([this, socket, credentials, verified, notification_token] {
                                       handle_connected_socket(socket,
                                                               credentials,
                                                               verified,
                                                               notification_token);
                                     }));
                        })) {
                  connecting_socket_.reset();

                  asio::error_code close_error_code;
                  socket->close(close_error_code);
                }
              }));
        }));
  }

  // This method is executed in the dispatcher thread.
  void invalidate_connection() {
    notification_scope_.invalidate();
    reconnect_task_.cancel();

    auto notification_token = notification_scope_.capture();

    asio::post(
        io_ctx_,
        operations_->track([this, notification_token] {
          close_connecting_socket();
          close_peer(asio::error::operation_aborted);

          notification_scope_.enqueue(
              notification_token,
              [this] {
                schedule_reconnect();
              });
        }));
  }

  // This method is executed in the shared I/O runtime thread.
  void close_connecting_socket() {
    if (connecting_socket_) {
      asio::error_code close_error_code;
      connecting_socket_->close(close_error_code);
      connecting_socket_.reset();
    }
  }

  // This method is executed in the shared I/O runtime thread.
  void handle_connected_socket(not_null_shared_ptr_t<asio::local::stream_protocol::socket> socket,
                               const peer_credentials& credentials,
                               bool verified,
                               notification_scope::token notification_token) {
    // A newer connect attempt or invalidate_connection has replaced this socket.
    if (connecting_socket_ != socket.get()) {
      asio::error_code close_error_code;
      socket->close(close_error_code);
      return;
    }

    connecting_socket_.reset();

    if (!notification_scope_.is_current(notification_token)) {
      asio::error_code close_error_code;
      socket->close(close_error_code);
      return;
    }

    if (!verified) {
      asio::error_code close_error_code;
      socket->close(close_error_code);

      notification_scope_.enqueue(
          notification_token,
          [this, credentials] {
            notify(&handlers::peer_verification_failed, credentials);
            schedule_reconnect();
          });
      return;
    }

    not_null_shared_ptr_t<impl::peer> p(std::make_shared<impl::peer>(weak_dispatcher_,
                                                                     std::move(*socket),
                                                                     options_,
                                                                     pending_receive_count_, operations_));

    auto weak_p = make_weak(p);

    p->set_handlers({
        .received = [this, weak_p, notification_token](const auto& delivery) {
          asio::post(io_ctx_,
                     operations_->track([this, weak_p, delivery, notification_token] {
                       auto p = weak_p.lock();
                       if (!p ||
                           peer_ != p) {
                         return;
                       }

                       notification_scope_.enqueue(
                           notification_token,
                           [this, delivery] {
                             notify(&handlers::received, delivery.data);
                           });
                     }));
        },
        .request_received = [this, weak_p, notification_token](auto request_id, const auto& delivery) {
          asio::post(io_ctx_,
                     operations_->track([this, weak_p, request_id, delivery, notification_token] {
                       auto p = weak_p.lock();
                       if (!p ||
                           peer_ != p) {
                         return;
                       }

                       notification_scope_.enqueue(
                           notification_token,
                           [this, request = client_request(request_id, weak_p), delivery] {
                             notify(&handlers::request_received, request, delivery.data);
                           });
                     }));
        },
        .response_received = [this, weak_p](auto request_id, auto&& buffer) {
          auto p = weak_p.lock();
          if (p && peer_ == p) {
            request_manager_.complete_response(std::nullopt, request_id, buffer, [&] {
              return p->reserve_receive_slot();
            });
          }
        },
        .transport_closed = [this, weak_p](const auto& error_code) {
          if (auto p = weak_p.lock(); p && peer_ == p) {
            request_manager_.complete_all(error_code);
          }
        },
        .error_occurred = [this, weak_p, notification_token](auto&& error_code) {
          asio::post(io_ctx_,
                     operations_->track([this, weak_p, error_code, notification_token] {
                       auto p = weak_p.lock();
                       if (!p ||
                           peer_ != p) {
                         return;
                       }

                       notification_scope_.enqueue(
                           notification_token,
                           [this, error_code] {
                             notify(&handlers::error_occurred, error_code);
                           });
                     }));
        },
        .closed = [this, weak_p, notification_token](const auto& error_code) {
          asio::post(io_ctx_,
                     operations_->track([this, weak_p, notification_token, error_code] {
                       auto p = weak_p.lock();
                       if (!p ||
                           peer_ != p) {
                         return;
                       }

                       exchange_peer(nullptr);
                       enqueue_session_ended(p->get_session_id(), error_code);

                       notification_scope_.enqueue(
                           notification_token,
                           [this] {
                             schedule_reconnect();
                           });
                     }));
        },
    });

    p->async_start();
    exchange_peer(p.get());

    // Queue readiness before the I/O executor processes any submissions for
    // this peer. The socket can close before the dispatcher delivers readiness.
    notification_scope_.enqueue(
        notification_token,
        [this, credentials, session = p->get_session_state()] {
          session->announced = true;
          announced_session_ = session->id;
          notify(&handlers::session_started, session_context{session->id, std::nullopt}, credentials);
        });
  }

  // This method is executed in the dispatcher thread.
  void schedule_reconnect() {
    if (!notification_scope_.running()) {
      return;
    }

    schedule_after(
        *this, reconnect_task_, options_.client_parameters.reconnect_interval,
        [this] {
          if (!notification_scope_.running()) {
            return;
          }

          connect();
        });
  }

  // This method is executed in the shared I/O runtime thread.
  void send_request(const std::shared_ptr<peer>& peer,
                    const std::vector<uint8_t>& data,
                    asio::steady_timer::time_point deadline,
                    async_request_callback_with_context callback, session_id session) {
    asio::error_code error;
    if (!peer || !peer->is_open()) {
      error = asio::error::not_connected;
    } else if (asio_helper::time_point::now() >= deadline) {
      error = asio::error::timed_out;
    }

    if (error) {
      enqueue_to_dispatcher([callback = std::move(callback), error, session] {
        callback(std::unexpected(error), {.ended_session = session});
      });
      if (error == asio::error::timed_out) {
        peer->handle_error(error);
      }
      return;
    }

    auto id = request_manager_.add_with_context(std::nullopt, deadline, std::move(callback), [this, weak_peer = std::weak_ptr(peer), notification_token = notification_scope_.capture()](auto id) {
      if (auto peer = weak_peer.lock(); peer && peer->request_waits_to_write(id)) {
        peer->handle_error(asio::error::timed_out);
      } else {
        if (close_peer(asio::error::connection_reset, asio::error::timed_out)) {
          notification_scope_.enqueue(
              notification_token,
              [this] {
                schedule_reconnect();
              });
        }
      }
    },
                                                peer->get_session_id());

    if (id) {
      peer->send_request(*id, data, deadline);
    } else {
      peer->handle_error(asio::error::no_buffer_space);
    }
  }

  // This method is executed in the shared I/O runtime thread.
  bool close_peer(const asio::error_code& pending_request_error_code,
                  const asio::error_code& session_reason = {}) {
    if (auto peer = exchange_peer(nullptr)) {
      request_manager_.complete_all(pending_request_error_code);
      const auto reason = session_reason ? session_reason : pending_request_error_code;
      peer->async_close([this, session = peer->get_session_id()](const auto& error) {
        enqueue_session_ended(session, error);
      },
                        reason);

      return true;
    }

    return false;
  }

  void enqueue_session_ended(session_id session, const asio::error_code& error) {
    enqueue_to_dispatcher([this, session, error] {
      if (announced_session_ == session) {
        announced_session_.reset();
        notify(&handlers::session_ended, session_context{session, std::nullopt}, error);
      }
    });
  }

  // Only accessed on the dispatcher.
  std::optional<session_id> announced_session_;
  std::filesystem::path socket_file_path_;
  client_options options_;
  std::function<bool(const peer_credentials&)> verify_peer_;

  notification_scope notification_scope_{*this};
  // Release after I/O-dependent members, on the state destructor's caller thread.
  const not_null_shared_ptr_t<runtime> runtime_;
  asio::io_context& io_ctx_{runtime_->io_context_};
  const not_null_shared_ptr_t<async_operations> operations_{std::make_shared<async_operations>()};
  // Serializes submissions through I/O queue insertion.
  std::mutex submission_mutex_;
  send_submission_queue send_submissions_{options_.common_parameters.max_pending_send_count,
                                          options_.common_parameters.max_pending_send_bytes, operations_};
  const not_null_shared_ptr_t<std::atomic_size_t> pending_receive_count_{std::make_shared<std::atomic_size_t>(0)};
  request_manager request_manager_{io_ctx_, *this, options_.common_parameters.max_pending_request_count, operations_};

  // Keeps the current async_connect attempt alive and lets teardown/invalidate
  // close it. Completion handlers compare against this pointer so stale
  // connect attempts are ignored after async_invalidate_connection.
  std::shared_ptr<asio::local::stream_protocol::socket> connecting_socket_;
  // The I/O thread owns peer_; submitting threads take a snapshot under this mutex.
  std::mutex peer_mutex_;
  std::shared_ptr<peer> peer_;

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::debounced_task reconnect_task_{*this};
};

} // namespace impl

// Destroy the transport to stop it; create a new instance to start again.
// Handler and request-completion exceptions stop this transport and report transport_failed once.
// Exceptions thrown by transport_failed itself are suppressed.
// Defer destruction from any handler or peer verifier until it has returned,
// for example by enqueueing destruction as a new dispatcher task.
class client final {
private:
  mutable impl::client_state state_;

public:
  using handlers = impl::client_state::handlers;
  using request = client_request;

  struct make_parameters final {
    // Keep this dispatcher alive until transport destruction finishes.
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    std::filesystem::path socket_file_path;
    client_options options{};
    client::handlers handlers{};
    std::function<bool(const peer_credentials&)> verify_peer{default_client_verify_peer};
  };

  // Handlers run on the supplied dispatcher; empty handlers are allowed.
  // Handlers are retained and installed before automatic startup. They may run
  // before make() returns. Create and assign on the dispatcher when handlers
  // reference the owning variable.
  // Startup is asynchronous; observe session_started for readiness.
  // Verifier exceptions reject the peer.
  // Report an unavailable dispatcher, invalid options, or an empty verifier without throwing.
  // Return runtime_shutting_down once the process-wide static runtime owner exits.
  // Standard C++ allocation failures may still throw.
  [[nodiscard]] static std::expected<std::unique_ptr<client>, make_error> make(make_parameters parameters) {
    if (!parameters.options.validate()) {
      return std::unexpected(make_error::invalid_options);
    }
    if (!parameters.verify_peer) {
      return std::unexpected(make_error::empty_peer_verifier);
    }
    // Hold a strong reference through registration and startup. An expired
    // dispatcher or a rejected registration cannot deliver any notification.
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto runtime = impl::runtime::get_shared_instance();
    if (!runtime) {
      return std::unexpected(make_error::runtime_shutting_down);
    }
    auto result = std::unique_ptr<client>(new client(std::move(runtime), dispatcher, parameters.socket_file_path, parameters.options, std::move(parameters.handlers), std::move(parameters.verify_peer)));
    if (!result->state_.attached()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    result->state_.start();
    return result;
  }

  // Retain the returned subscription to receive callbacks on the dispatcher.
  [[nodiscard]] signal_slot::scoped_connection connect(const handlers& callbacks) const {
    return state_.connect(callbacks);
  }

  [[nodiscard]] signal_slot::scoped_connection connect(handlers&& callbacks) const {
    return state_.connect(std::move(callbacks));
  }

  client(const client&) = delete;

  bool enqueue_to_dispatcher(std::function<void()> function,
                             dispatcher::time_point when = dispatcher::dispatcher::when_immediately()) const {
    return state_.enqueue_to_dispatcher(std::move(function), when);
  }

  [[nodiscard]] bool dispatcher_thread() const { return state_.dispatcher_thread(); }
  [[nodiscard]] bool attached() const { return state_.attached(); }
  [[nodiscard]] dispatcher::time_point when_now() const { return state_.when_now(); }

private:
  client(not_null_shared_ptr_t<impl::runtime> runtime,
         std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
         const std::filesystem::path& socket_file_path,
         const client_options& options,
         handlers callbacks,
         std::function<bool(const peer_credentials&)> verify_peer)
      : state_(impl::validated_arguments{}, std::move(runtime), std::move(weak_dispatcher), socket_file_path,
               options, std::move(verify_peer), std::move(callbacks)) {}

public:
  // Suppresses local notifications and pending request completions. Returns
  // after sockets, timers, I/O completions, and peer dispatcher registrations
  // are released; the dispatcher can then be terminated. Destruction must run
  // outside handlers, peer verifiers, and the shared I/O runtime thread.
  ~client() = default;

  // Discard the current connection and reconnect automatically.
  void async_invalidate_connection() const {
    state_.async_invalidate_connection();
  }

  // An accepted operation entered the local submission queue. If there is
  // no connection, or pending submissions fill the queue, send and request
  // can be retried after session_started. Congestion closes the affected connection
  // with asio::error::no_buffer_space. Payloads above the message or frame
  // limit, or too large for an empty queue, are permanently rejected.
  // A send queued on a connection that closes before I/O is discarded.
  // Pass the session from session_started to reject work for an older connection.
  [[nodiscard]] submission_result async_send(const std::vector<uint8_t>& data, std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_send(data, expected_session);
  }

  // Pass the request handle from request_received. It identifies the connection
  // that received the request and can be retained for a later response.
  // A rejected reply cannot be retried after reconnecting. A queued reply
  // is discarded if its connection is no longer current.
  [[nodiscard]] submission_result async_respond(const request& request,
                                                const std::vector<uint8_t>& data) const {
    return state_.async_respond(request, data);
  }

  // An empty completion handler returns permanent_failure. Rejected
  // submissions do not call the handler. An accepted request whose peer is
  // no longer available completes with asio::error::not_connected.
  // The deadline includes time spent waiting to send. Expiry completes the
  // request with asio::error::timed_out and closes the connection.
  [[nodiscard]] submission_result async_request(const std::vector<uint8_t>& data,
                                                async_request_callback callback,
                                                std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request(data,
                                std::move(callback), expected_session);
  }

  [[nodiscard]] submission_result async_request(const std::vector<uint8_t>& data,
                                                std::chrono::milliseconds timeout,
                                                async_request_callback callback,
                                                std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request(data,
                                timeout,
                                std::move(callback), expected_session);
  }

  // Session information is provided for failures caused by a connection ending.
  [[nodiscard]] submission_result async_request_with_context(const std::vector<uint8_t>& data,
                                                             async_request_callback_with_context callback,
                                                             std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request_with_context(data,
                                             std::move(callback), expected_session);
  }

  [[nodiscard]] submission_result async_request_with_context(const std::vector<uint8_t>& data,
                                                             std::chrono::milliseconds timeout,
                                                             async_request_callback_with_context callback,
                                                             std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request_with_context(data,
                                             timeout,
                                             std::move(callback), expected_session);
  }
};

} // namespace pqrs::unix_domain_stream
