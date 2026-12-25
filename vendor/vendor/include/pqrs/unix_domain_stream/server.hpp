#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

// `pqrs::unix_domain_stream::server` can be used safely in a multi-threaded environment.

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
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <pqrs/dispatcher.hpp>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pqrs::unix_domain_stream {

[[nodiscard]] inline bool default_verify_peer(const peer_credentials&) noexcept {
  return true;
}

namespace impl {
class server_state;
}

// A reply target is valid only on the connection that delivered the request.
// Copies do not keep that connection alive.
class server_request final {
public:
  [[nodiscard]] request_id id() const noexcept {
    return id_;
  }

  [[nodiscard]] peer_id peer() const noexcept {
    return peer_id_;
  }

private:
  friend class impl::server_state;

  server_request(peer_id peer_id, request_id id, std::weak_ptr<impl::peer> peer) noexcept
      : id_(id), peer_id_(peer_id), peer_(std::move(peer)) {}

  request_id id_;
  peer_id peer_id_;
  std::weak_ptr<impl::peer> peer_;
};

namespace impl {

class server_state final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    // A handler or request completion threw. This transport stops permanently; defer its destruction
    // until signal delivery returns, then recreate it if service is still needed.
    // Remaining subscribers receive the original notification before this signal.
    std::function<void(std::exception_ptr)> transport_failed{};
    // Listener notifications.
    std::function<void()> bound{};
    std::function<void(const asio::error_code&)> bind_failed{};

    std::function<void(const session_context&, const peer_credentials&)> session_started{};
    // Reports the close reason for an announced session while the server is alive.
    std::function<void(const session_context&, const std::error_code&)> session_ended{};
    std::function<void(peer_id, const asio::error_code&)> peer_error_occurred{};
    std::function<void(peer_id, not_null_shared_ptr_t<const std::vector<uint8_t>>)> received{};
    std::function<void(server_request, not_null_shared_ptr_t<const std::vector<uint8_t>>)> request_received{};
  };

  [[nodiscard]] signal_slot::scoped_connection connect(const handlers& callbacks) const {
    return notifications_.connect(callbacks);
  }

  [[nodiscard]] signal_slot::scoped_connection connect(handlers&& callbacks) const {
    return notifications_.connect(std::move(callbacks));
  }

  server_state(const server_state&) = delete;

  server_state(validated_arguments,
               not_null_shared_ptr_t<runtime> runtime,
               std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
               const std::filesystem::path& socket_file_path,
               const server_options& options,
               std::function<bool(const peer_credentials&)> verify_peer,
               handlers callbacks)
      : dispatcher_client(weak_dispatcher),
        notifications_(std::move(callbacks), [this](std::exception_ptr error) {
          stop_on_callback_exception(error);
        }),
        socket_file_path_(socket_file_path), options_(options), verify_peer_(verify_peer), runtime_(std::move(runtime)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  ~server_state() override {
    // Waiting on the shared I/O worker would prevent cancellation from finishing.
    if (io_ctx_.get_executor().running_in_this_thread()) {
      std::abort();
    }
    detach_from_dispatcher();
    notification_scope_.stop();
    notifications_.close();
    asio::post(io_ctx_, operations_->track([this] {
      close_acceptor();
      close_all_peers();
    }));
    operations_->wait();
  }

  void start() {
    enqueue_to_dispatcher([this] {
      notification_scope_.start();
      bind();
    });
  }

  submission_result async_send(peer_id id,
                               const std::vector<uint8_t>& data, std::optional<session_id> expected_session = std::nullopt) {
    return submit(
        id, data, protocol::type_size,
        [](server_state&, const auto& peer, const auto& data, session_id) {
          if (peer) {
            peer->send(data);
          }
        },
        expected_session);
  }

  submission_result async_respond(const server_request& request,
                                  const std::vector<uint8_t>& data) {
    const auto result = submit(
        request.peer(), data, protocol::request_body_prefix_size,
        [request_id_value = request.id()](server_state&, const auto& peer, const auto& data, session_id) {
          if (peer) {
            peer->send_response(request_id_value, data);
          }
        },
        std::nullopt, &request);
    // A reply cannot be moved to a replacement connection or another server.
    return result == submission_result::retryable ? submission_result::permanent_failure : result;
  }

  submission_result async_request(peer_id id,
                                  const std::vector<uint8_t>& data,
                                  async_request_callback callback,
                                  std::optional<session_id> expected_session = std::nullopt) {
    return async_request(id, data, options_.common_parameters.request_timeout, std::move(callback), expected_session);
  }

  submission_result async_request(peer_id id,
                                  const std::vector<uint8_t>& data,
                                  std::chrono::milliseconds timeout,
                                  async_request_callback callback,
                                  std::optional<session_id> expected_session = std::nullopt) {
    return async_request_with_context(id, data, timeout, with_context(std::move(callback)), expected_session);
  }

  submission_result async_request_with_context(peer_id id,
                                               const std::vector<uint8_t>& data,
                                               async_request_callback_with_context callback,
                                               std::optional<session_id> expected_session = std::nullopt) {
    return async_request_with_context(id,
                                      data,
                                      options_.common_parameters.request_timeout,
                                      std::move(callback), expected_session);
  }

  submission_result async_request_with_context(peer_id id,
                                               const std::vector<uint8_t>& data,
                                               std::chrono::milliseconds timeout,
                                               async_request_callback_with_context callback,
                                               std::optional<session_id> expected_session = std::nullopt) {
    if (!callback) {
      return submission_result::permanent_failure;
    }
    callback = guard_callback(std::move(callback));

    return submit(
        id, data, protocol::request_body_prefix_size,
        [id, deadline = asio_helper::time_point::after(timeout), callback = std::move(callback)](server_state& self, const auto& peer, const auto& data, session_id session) mutable {
          asio::error_code error;
          if (!peer) {
            error = asio::error::not_connected;
          } else if (asio_helper::time_point::now() >= deadline) {
            error = asio::error::timed_out;
          }

          if (error) {
            self.enqueue_to_dispatcher([callback = std::move(callback), error, session] {
              callback(std::unexpected(error), {.ended_session = session});
            });
            if (error == asio::error::timed_out) {
              peer->handle_error(error);
            }
            return;
          }

          self.send_request(id, not_null_shared_ptr_t<impl::peer>(peer), data, deadline, std::move(callback));
        },
        expected_session);
  }

  void async_close_peer(peer_id id, session_id expected_session) {
    asio::post(io_ctx_,
               operations_->track([this, id, expected_session] {
                 if (auto it = peers_.find(id);
                     it != peers_.end() && it->second->get_session_id() == expected_session) {
                   close_peer(id);
                 }
               }));
  }

private:
  handler_signal<handlers,
                 &handlers::transport_failed,
                 &handlers::bound,
                 &handlers::bind_failed,
                 &handlers::session_started,
                 &handlers::session_ended,
                 &handlers::peer_error_occurred,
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
      bind_retry_task_.cancel();
      socket_path_health_check_task_.cancel();
      asio::post(io_ctx_, operations_->track([this] {
        close_acceptor();
        close_all_peers();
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

  friend class server_test_access;

  template <typename Function>
  submission_result submit(peer_id id, const std::vector<uint8_t>& data, size_t body_prefix_size, Function function, std::optional<session_id> expected_session = std::nullopt, const server_request* request = nullptr) {
    if (failed_.load()) {
      return submission_result::permanent_failure;
    }

    if (!protocol::fits_outgoing_payload(data.size(), options_.common_parameters.max_message_size, body_prefix_size) ||
        !send_submissions_.fits(data.size())) {
      return submission_result::permanent_failure;
    }

    std::lock_guard lock(submission_mutex_);

    auto target = find_submission_target(id);
    auto peer = target.lock();
    if (!peer || peer->closed_on_executor()) {
      return submission_result::permanent_failure;
    }
    if (request && peer != request->peer_.lock()) {
      return submission_result::permanent_failure;
    }
    if (expected_session && peer->get_session_id() != *expected_session) {
      return submission_result::session_mismatch;
    }
    return send_submissions_.post(
        io_ctx_, data,
        [&] {
          return [this, id, target, session = peer->get_session_id(), function = std::move(function)](const auto& data) mutable {
            auto peer = target.lock();
            auto current = peers_.find(id);
            if (!peer || current == peers_.end() || current->second.get() != peer || !peer->is_open()) {
              peer.reset();
            }
            if (!failed_.load()) {
              function(*this, peer, data, session);
            }
          };
        },
        [&] {
          return peer->send_queue_congested();
        },
        [&] {
          peer->async_send_queue_congested();
        });
  }

  [[nodiscard]] std::weak_ptr<peer> find_submission_target(peer_id id) const {
    std::lock_guard lock(exposed_peers_mutex_);
    if (auto it = exposed_peers_.find(id); it != exposed_peers_.end()) {
      return it->second;
    }
    return {};
  }

  [[nodiscard]] bool has_exposed_peer(peer_id id) const {
    std::lock_guard lock(exposed_peers_mutex_);
    return exposed_peers_.contains(id);
  }

  // This method is executed in the dispatcher thread.
  void bind() {
    auto notification_token = notification_scope_.capture();

    asio::post(io_ctx_,
               operations_->track([this, notification_token] {
                 if (!notification_scope_.is_current(notification_token)) {
                   return;
                 }

                 if (acceptor_) {
                   return;
                 }

                 asio::error_code error_code;
                 auto endpoint = asio_helper::make_endpoint(socket_file_path_,
                                                            error_code);
                 if (error_code) {
                   handle_bind_failed(error_code,
                                      notification_token);
                   return;
                 }

                 auto resolved_socket_file_path = runtime::make_socket_file_path_key(socket_file_path_);
                 error_code = runtime_->remove_socket_file_path(socket_file_path_, resolved_socket_file_path);
                 if (error_code) {
                   handle_bind_failed(error_code, notification_token);
                   return;
                 }

                 acceptor_ = std::make_unique<asio::local::stream_protocol::acceptor>(io_ctx_);

                 acceptor_->open(endpoint.protocol(),
                                 error_code);
                 if (error_code) {
                   handle_bind_failed(error_code,
                                      notification_token);
                   return;
                 }

                 acceptor_->bind(endpoint,
                                 error_code);
                 if (error_code) {
                   handle_bind_failed(error_code,
                                      notification_token);
                   return;
                 }

                 error_code = runtime_->set_socket_file_path_owner(resolved_socket_file_path, this);
                 if (error_code) {
                   handle_bind_failed(error_code, notification_token);
                   return;
                 }
                 bound_socket_file_path_ = std::move(resolved_socket_file_path);

                 acceptor_->listen(asio::socket_base::max_listen_connections,
                                   error_code);
                 if (error_code) {
                   handle_bind_failed(error_code,
                                      notification_token);
                   return;
                 }

                 notification_scope_.enqueue(
                     notification_token,
                     [this, notification_token] {
                       notify(&handlers::bound);
                       notification_scope_.enqueue(notification_token, [this] {
                         run_socket_path_health_check();
                       });
                     });

                 accept(notification_token);
               }));
  }

  // This method is executed in the shared I/O runtime thread.
  void handle_bind_failed(const asio::error_code& error_code,
                          notification_scope::token notification_token) {
    close_acceptor();

    notification_scope_.enqueue(
        notification_token,
        [this, error_code] {
          notify(&handlers::bind_failed, error_code);
          schedule_bind_retry();
        });
  }

  // This method is executed in the shared I/O runtime thread.
  void accept(notification_scope::token notification_token) {
    if (!notification_scope_.is_current(notification_token) ||
        !acceptor_) {
      return;
    }

    acceptor_->async_accept(operations_->track([this, notification_token, generation = acceptor_generation_](auto&& error_code, auto socket) {
      handle_accept(error_code, std::move(socket), notification_token, generation);
    }));
  }

  // This method is executed in the shared I/O runtime thread.
  void handle_accept(const asio::error_code& error_code,
                     asio::local::stream_protocol::socket socket,
                     notification_scope::token notification_token,
                     uint64_t generation) {
    // A rebind can replace the acceptor without stopping the running session.
    if (generation != acceptor_generation_ || !notification_scope_.is_current(notification_token)) {
      return;
    }

    if (error_code) {
      if (error_code != asio::error::operation_aborted) {
        close_acceptor();

        notification_scope_.enqueue(
            notification_token,
            [this] {
              schedule_bind_retry();
            });
      }
      return;
    }

    handle_accepted_socket(std::move(socket), notification_token);
  }

  // This method is executed in the shared I/O runtime thread.
  void handle_accepted_socket(asio::local::stream_protocol::socket socket,
                              notification_scope::token notification_token) {
    if (!notification_scope_.is_current(notification_token)) {
      asio::error_code close_error_code;
      socket.close(close_error_code);
      return;
    }

    if (at_peer_capacity()) {
      if (socket_path_health_check_timeout_ ||
          std::ranges::any_of(peers_, [](const auto& entry) {
            return entry.second->is_health_check_peer();
          })) {
        pending_accept_.emplace(std::move(socket), notification_token);
        return;
      }
      asio::error_code close_error;
      socket.close(close_error);
      accept(notification_token);
      return;
    }

    auto credentials = impl::make_peer_credentials(socket);
    auto id = ++next_peer_id_;
    not_null_shared_ptr_t<impl::peer> p(std::make_shared<impl::peer>(weak_dispatcher_,
                                                                     std::move(socket),
                                                                     options_,
                                                                     pending_receive_count_, operations_));

    peers_.emplace(id,
                   p);

    auto weak_p = make_weak(p);

    p->set_handlers({
        .ready = [this, weak_p, id, credentials, notification_token, session = p->get_session_id()] {
          notification_scope_.enqueue(
              notification_token,
              [this, weak_p, id, credentials, session] {
                if (verify_peer_or_reject(verify_peer_, credentials)) {
                  {
                    std::lock_guard lock(exposed_peers_mutex_);
                    exposed_peers_.emplace(id, weak_p);
                  }
                  announced_sessions_.insert(session);
                  notify(&handlers::session_started, session_context{session, id}, credentials);
                } else {
                  asio::post(io_ctx_,
                             operations_->track([this, id] {
                               close_peer(id);
                             }));
                }
              });
        },
        .received = [this, id](const auto& delivery) {
          enqueue_to_dispatcher([this, id, delivery] {
            if (has_exposed_peer(id)) {
              notify(&handlers::received, id,
                     delivery.data);
            }
          });
        },
        .request_received = [this, id, weak_p](auto request_id, const auto& delivery) {
          enqueue_to_dispatcher([this, id, request_id, weak_p, delivery] {
            if (has_exposed_peer(id)) {
              notify(&handlers::request_received, server_request(id, request_id, weak_p),
                     delivery.data);
            }
          });
        },
        .response_received = [this, id, weak_p](auto request_id, auto&& buffer) {
          auto p = weak_p.lock();
          if (p) {
            if (auto it = peers_.find(id);
                it != peers_.end() && it->second.get() == p) {
              request_manager_.complete_response(id, request_id, buffer, [&] {
                return p->reserve_receive_slot();
              });
            }
          }
        },
        .transport_closed = [this, id](const auto& error_code) {
          request_manager_.complete_peer(id, error_code);
        },
        .error_occurred = [this, id](auto&& error_code) {
          enqueue_to_dispatcher([this, id, error_code] {
            if (has_exposed_peer(id)) {
              notify(&handlers::peer_error_occurred, id,
                     error_code);
            }
          });
        },
        .closed = [this, id, session = p->get_session_id()](const auto& error_code) {
          asio::post(io_ctx_,
                     operations_->track([this, id] {
                       peers_.erase(id);
                       resume_pending_accept();
                     }));

          // Remote disconnects and peer I/O errors bypass close_peer(), so they
          // need this notification path. For local closes, enqueue_session_ended()
          // suppresses duplicates from the async_close completion callback.
          enqueue_session_ended(id, session, error_code);
        },
    });

    p->async_start();

    accept(notification_token);
  }

  // Only one accept is outstanding. Pause it while a probe is competing for
  // capacity, then give this socket the freed slot before starting another probe.
  void resume_pending_accept() {
    if (pending_accept_ && !at_peer_capacity()) {
      auto pending = std::move(*pending_accept_);
      pending_accept_.reset();
      handle_accepted_socket(std::move(pending.socket), pending.notification_token);
    }
  }

  // Access only on the shared I/O runtime thread.
  [[nodiscard]] bool at_peer_capacity() const noexcept {
    return peers_.size() >= options_.server_parameters.max_peer_count;
  }

  // This method is executed in the shared I/O runtime thread.
  void close_acceptor() {
    pending_accept_.reset();
    close_socket_path_health_check_peer();

    asio::error_code error_code;
    if (acceptor_) {
      ++acceptor_generation_;
      acceptor_->cancel(error_code);
      acceptor_->close(error_code);
      acceptor_.reset();
    }

    if (bound_socket_file_path_) {
      runtime_->remove_socket_file_path_if_owned(*bound_socket_file_path_,
                                                 this);
      bound_socket_file_path_.reset();
    }
  }

  // This method is executed in the dispatcher thread.
  void schedule_bind_retry() {
    socket_path_health_check_task_.cancel();

    if (!notification_scope_.running()) {
      return;
    }

    schedule_after(
        *this, bind_retry_task_, options_.server_parameters.bind_retry_interval,
        [this] {
          if (!notification_scope_.running()) {
            return;
          }

          bind();
        });
  }

  // This method is executed in the dispatcher thread.
  void run_socket_path_health_check() {
    if (!notification_scope_.running()) {
      return;
    }

    socket_path_health_check();
    schedule_after(*this, socket_path_health_check_task_,
                   options_.server_parameters.socket_path_health_check_interval,
                   [this] {
                     run_socket_path_health_check();
                   });
  }

  // This method is executed in the dispatcher thread.
  // Use a fresh connection for each probe to verify that the socket path still
  // accepts new connections. Reusing an established connection would not detect
  // an unlinked or replaced socket path. Close the probe connection on completion.
  void socket_path_health_check() {
    auto notification_token = notification_scope_.capture();

    asio::post(io_ctx_,
               operations_->track([this, notification_token] {
                 if (!notification_scope_.is_current(notification_token) ||
                     !acceptor_ ||
                     at_peer_capacity() ||
                     socket_path_health_check_timeout_) {
                   return;
                 }

                 auto timeout = std::make_shared<asio::steady_timer>(io_ctx_);
                 socket_path_health_check_timeout_ = timeout;
                 asio::error_code endpoint_error_code;
                 auto endpoint = asio_helper::make_endpoint(socket_file_path_,
                                                            endpoint_error_code);
                 if (endpoint_error_code) {
                   handle_socket_path_health_check_failed(notification_token, timeout);
                   return;
                 }

                 not_null_shared_ptr_t<asio::local::stream_protocol::socket> socket(std::make_shared<asio::local::stream_protocol::socket>(io_ctx_));

                 asio_helper::expires_after(*timeout, options_.server_parameters.socket_path_health_check_timeout);
                 timeout->async_wait(operations_->track([this, socket, timeout, notification_token](const auto& error_code) {
                   // Cancellation must also close a probe whose connect is still pending.
                   asio::error_code close_error_code;
                   socket->close(close_error_code);
                   if (!error_code) {
                     handle_socket_path_health_check_failed(notification_token, timeout);
                   }
                 }));

                 socket->async_connect(endpoint,
                                       operations_->track([this, socket, timeout, notification_token](auto&& error_code) mutable {
                                         if (!is_current_socket_path_health_check(notification_token, timeout)) {
                                           timeout->cancel();

                                           asio::error_code close_error_code;
                                           socket->close(close_error_code);
                                           return;
                                         }

                                         if (error_code) {
                                           timeout->cancel();
                                           handle_socket_path_health_check_failed(notification_token, timeout);
                                           return;
                                         }

                                         not_null_shared_ptr_t<impl::peer> p(std::make_shared<impl::peer>(weak_dispatcher_,
                                                                                                          std::move(*socket),
                                                                                                          options_,
                                                                                                          pending_receive_count_, operations_));

                                         socket_path_health_check_peer_ = p;

                                         const auto on_failure = [this, timeout, notification_token](const auto&) {
                                           if (notification_scope_.is_current(notification_token)) {
                                             asio::post(io_ctx_, operations_->track([this, timeout, notification_token] {
                                               handle_socket_path_health_check_failed(notification_token, timeout);
                                             }));
                                           }
                                         };
                                         p->set_handlers({
                                             .health_check_response_received = [this, timeout, notification_token] {
                                               if (is_current_socket_path_health_check(notification_token, timeout)) {
                                                 close_socket_path_health_check_peer();
                                               }
                                             },
                                             .error_occurred = on_failure,
                                             .closed = on_failure,
                                         });

                                         p->async_start();
                                         p->async_send_health_check();
                                       }));
               }));
  }

  // This method is executed in the shared I/O runtime thread.
  [[nodiscard]] bool is_current_socket_path_health_check(
      notification_scope::token notification_token,
      const std::shared_ptr<asio::steady_timer>& timeout) const noexcept {
    return notification_scope_.is_current(notification_token) &&
           socket_path_health_check_timeout_ == timeout;
  }

  // This method is executed in the shared I/O runtime thread.
  void handle_socket_path_health_check_failed(notification_scope::token notification_token,
                                              const std::shared_ptr<asio::steady_timer>& timeout) {
    if (!is_current_socket_path_health_check(notification_token, timeout)) {
      return;
    }

    // A probe can lose its slot to a real client while its connect is pending.
    // Capacity is not evidence that the socket path was replaced or removed.
    if (at_peer_capacity()) {
      close_socket_path_health_check_peer();
      return;
    }

    close_acceptor();

    notification_scope_.enqueue(
        notification_token,
        [this] {
          schedule_bind_retry();
        });
  }

  // This method is executed in the shared I/O runtime thread.
  void close_peer(peer_id id, const asio::error_code& session_reason = asio::error::operation_aborted) {
    if (auto it = peers_.find(id);
        it != peers_.end()) {
      request_manager_.complete_peer(id,
                                     asio::error::operation_aborted);
      // When the server initiates a disconnect, removing the peer from peers_
      // may destroy it before its queued closed signal runs. Therefore, queue
      // the server-owned notification explicitly in the async_close completion
      // callback instead of relying on that signal. This also ensures the
      // socket is closed before session_ended is delivered.
      auto session = it->second->get_session_id();
      it->second->async_close([this, id, session](const auto& error) {
        enqueue_session_ended(id, session, error);
      },
                              session_reason);
      peers_.erase(it);
      resume_pending_accept();
    }
  }

  void enqueue_session_ended(peer_id id, session_id session, const asio::error_code& error) {
    enqueue_to_dispatcher([this, id, session, error] {
      {
        std::lock_guard lock(exposed_peers_mutex_);
        exposed_peers_.erase(id);
      }
      // Already queued deliveries for this peer have run or been suppressed.
      if (announced_sessions_.erase(session)) {
        notify(&handlers::session_ended, session_context{session, id}, error);
      }
    });
  }

  // This method is executed in the shared I/O runtime thread.
  void close_socket_path_health_check_peer() {
    if (socket_path_health_check_timeout_) {
      socket_path_health_check_timeout_->cancel();
      socket_path_health_check_timeout_.reset();
    }

    if (socket_path_health_check_peer_) {
      socket_path_health_check_peer_->async_close();
      socket_path_health_check_peer_.reset();
    }
  }

  // This method is executed in the shared I/O runtime thread.
  void close_all_peers() {
    request_manager_.complete_all(asio::error::operation_aborted);

    for (auto& [id, p] : peers_) {
      p->async_close([this, id, session = p->get_session_id()](const auto& error) {
        enqueue_session_ended(id, session, error);
      },
                     asio::error::operation_aborted);
    }

    peers_.clear();
    resume_pending_accept();
  }

  // This method is executed in the shared I/O runtime thread.
  void send_request(peer_id peer_id_value,
                    not_null_shared_ptr_t<impl::peer> peer,
                    const std::vector<uint8_t>& data,
                    asio::steady_timer::time_point deadline,
                    async_request_callback_with_context callback) {
    auto id = request_manager_.add_with_context(peer_id_value, deadline, std::move(callback), [this, peer_id_value, weak_peer = make_weak(peer)](auto id) {
      if (auto peer = weak_peer.lock(); peer && peer->request_waits_to_write(id)) {
        peer->handle_error(asio::error::timed_out);
      } else {
        close_peer(peer_id_value, asio::error::timed_out);
      }
    },
                                                peer->get_session_id());

    if (id) {
      peer->send_request(*id, data, deadline);
    } else {
      peer->handle_error(asio::error::no_buffer_space);
    }
  }

  // Only accessed on the dispatcher.
  std::unordered_set<session_id> announced_sessions_;
  std::filesystem::path socket_file_path_;
  server_options options_;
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
  std::unique_ptr<asio::local::stream_protocol::acceptor> acceptor_;
  uint64_t acceptor_generation_{0};
  struct pending_accept final {
    asio::local::stream_protocol::socket socket;
    notification_scope::token notification_token;
  };
  std::optional<pending_accept> pending_accept_; // only accessed on the I/O thread

  // Remember the absolute path resolved when the socket file was created.
  // If a symlink in an intermediate directory changes while the server is
  // running, resolving socket_file_path_ again may produce a different path.
  // Cleanup must use this saved path to remove the original socket file.
  std::optional<std::filesystem::path> bound_socket_file_path_;
  std::unordered_map<peer_id, not_null_shared_ptr_t<peer>> peers_;
  mutable std::mutex exposed_peers_mutex_;
  std::unordered_map<peer_id, std::weak_ptr<peer>> exposed_peers_;
  std::shared_ptr<peer> socket_path_health_check_peer_;
  // The active timer also identifies the individual probe on the I/O thread.
  // Late callbacks from a completed probe must not affect its successor.
  std::shared_ptr<asio::steady_timer> socket_path_health_check_timeout_;
  peer_id next_peer_id_{0};

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::debounced_task bind_retry_task_{*this};
  dispatcher::extra::debounced_task socket_path_health_check_task_{*this};
};

} // namespace impl

// Destroy the transport to stop it; create a new instance to start again.
// Handler and request-completion exceptions stop this transport and report transport_failed once.
// Exceptions thrown by transport_failed itself are suppressed.
// Defer destruction from any handler or peer verifier until it has returned,
// for example by enqueueing destruction as a new dispatcher task.
class server final {
private:
  mutable impl::server_state state_;

public:
  using handlers = impl::server_state::handlers;
  using request = server_request;

  struct make_parameters final {
    // Keep this dispatcher alive until transport destruction finishes.
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    std::filesystem::path socket_file_path;
    server_options options{};
    server::handlers handlers{};
    std::function<bool(const peer_credentials&)> verify_peer{default_verify_peer};
  };

  // Handlers run on the supplied dispatcher; empty handlers are allowed.
  // Handlers are retained and installed before automatic startup. They may run
  // before make() returns. Create and assign on the dispatcher when handlers
  // reference the owning variable.
  // Startup is asynchronous; observe bound or session_started for readiness.
  // Verifier exceptions reject the peer.
  // Report an unavailable dispatcher, invalid options, or an empty verifier without throwing.
  // Return runtime_shutting_down once the process-wide static runtime owner exits.
  // Standard C++ allocation failures may still throw.
  [[nodiscard]] static std::expected<std::unique_ptr<server>, make_error> make(make_parameters parameters) {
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
    auto result = std::unique_ptr<server>(new server(std::move(runtime), dispatcher, parameters.socket_file_path, parameters.options, std::move(parameters.handlers), std::move(parameters.verify_peer)));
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

  server(const server&) = delete;

  bool enqueue_to_dispatcher(std::function<void()> function,
                             dispatcher::time_point when = dispatcher::dispatcher::when_immediately()) const {
    return state_.enqueue_to_dispatcher(std::move(function), when);
  }

  [[nodiscard]] bool dispatcher_thread() const { return state_.dispatcher_thread(); }
  [[nodiscard]] bool attached() const { return state_.attached(); }
  [[nodiscard]] dispatcher::time_point when_now() const { return state_.when_now(); }

private:
  server(not_null_shared_ptr_t<impl::runtime> runtime,
         std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
         const std::filesystem::path& socket_file_path,
         const server_options& options,
         handlers callbacks,
         std::function<bool(const peer_credentials&)> verify_peer)
      : state_(impl::validated_arguments{}, std::move(runtime), std::move(weak_dispatcher), socket_file_path,
               options, std::move(verify_peer), std::move(callbacks)) {}

public:
  // Suppresses local notifications and pending request completions. Returns
  // after sockets, timers, I/O completions, and peer dispatcher registrations
  // are released; the dispatcher can then be terminated. Destruction must run
  // outside handlers, peer verifiers, and the shared I/O runtime thread.
  ~server() = default;

  // Submit to a peer reported through session_started. Congestion closes only
  // that peer with asio::error::no_buffer_space. Retry a send or request with
  // the new peer ID after session_started. An unavailable peer ID, a payload
  // above the message or frame limit, or a payload too large for an empty
  // queue is permanently rejected.
  // Pass the session from session_started to reject work for an older connection.
  [[nodiscard]] submission_result async_send(peer_id id,
                                             const std::vector<uint8_t>& data, std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_send(id,
                             data, expected_session);
  }

  // Only the connection that delivered this request can receive the reply.
  // A request from another server or an ended connection fails permanently.
  [[nodiscard]] submission_result async_respond(const request& request,
                                                const std::vector<uint8_t>& data) const {
    return state_.async_respond(request, data);
  }

  // An empty completion handler returns permanent_failure. Rejected
  // submissions do not call the handler. An accepted request whose peer is
  // no longer available completes with asio::error::not_connected.
  // The deadline includes time spent waiting to send. Expiry completes the
  // request with asio::error::timed_out and closes the connection.
  [[nodiscard]] submission_result async_request(peer_id id,
                                                const std::vector<uint8_t>& data,
                                                async_request_callback callback,
                                                std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request(id,
                                data,
                                std::move(callback), expected_session);
  }

  [[nodiscard]] submission_result async_request(peer_id id,
                                                const std::vector<uint8_t>& data,
                                                std::chrono::milliseconds timeout,
                                                async_request_callback callback,
                                                std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request(id,
                                data,
                                timeout,
                                std::move(callback), expected_session);
  }

  // Session information is provided for failures caused by a connection ending.
  [[nodiscard]] submission_result async_request_with_context(peer_id id,
                                                             const std::vector<uint8_t>& data,
                                                             async_request_callback_with_context callback,
                                                             std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request_with_context(id,
                                             data,
                                             std::move(callback), expected_session);
  }

  [[nodiscard]] submission_result async_request_with_context(peer_id id,
                                                             const std::vector<uint8_t>& data,
                                                             std::chrono::milliseconds timeout,
                                                             async_request_callback_with_context callback,
                                                             std::optional<session_id> expected_session = std::nullopt) const {
    return state_.async_request_with_context(id,
                                             data,
                                             timeout,
                                             std::move(callback), expected_session);
  }

  // Pass the session from session_started to close only that connection.
  // Check on the I/O thread immediately before closing; stale sessions are ignored.
  void async_close_peer(peer_id id, session_id expected_session) const {
    state_.async_close_peer(id, expected_session);
  }
};

} // namespace pqrs::unix_domain_stream
