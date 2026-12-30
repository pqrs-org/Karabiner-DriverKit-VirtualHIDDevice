#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include "../options.hpp"
#include "../types.hpp"
#include "asio_helper.hpp"
#include "async_operations.hpp"
#include "operation_deadline.hpp"
#include "protocol.hpp"
#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <pqrs/dispatcher.hpp>
#include <pqrs/gsl.hpp>
#include <span>

namespace pqrs::unix_domain_stream::impl {

class peer final : public dispatcher::dispatcher_client,
                   public std::enable_shared_from_this<peer> {
private:
  struct construction_token final {
    explicit construction_token() = default;
  };

  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

  class receive_reservation final {
  public:
    receive_reservation(const not_null_shared_ptr_t<std::atomic_size_t>& peer_count,
                        const not_null_shared_ptr_t<std::atomic_size_t>& total_count)
        : peer_count_(peer_count), total_count_(total_count) {
      ++*peer_count_;
      ++*total_count_;
    }

    receive_reservation(const receive_reservation&) = delete;

    ~receive_reservation() {
      --*peer_count_;
      --*total_count_;
    }

  private:
    const not_null_shared_ptr_t<std::atomic_size_t> peer_count_;
    const not_null_shared_ptr_t<std::atomic_size_t> total_count_;
  };

public:
  struct received_payload final {
    not_null_shared_ptr_t<const std::vector<uint8_t>> data;
    std::shared_ptr<const void> reservation;
  };

  struct handlers final {
    std::function<void()> ready{};
    std::function<void(const received_payload&)> received{};
    std::function<void(uint64_t, const received_payload&)> request_received{};
    // These internal callbacks run on the socket executor to settle I/O deadlines.
    std::function<void(uint64_t, std::span<const uint8_t>)> response_received{};
    std::function<void()> health_check_response_received{};
    std::function<void(const asio::error_code&)> transport_closed{};
    std::function<void(const asio::error_code&)> error_occurred{};
    std::function<void(const asio::error_code&)> closed{};
  };

  struct make_parameters final {
    std::weak_ptr<dispatcher::dispatcher> dispatcher;
    asio::local::stream_protocol::socket socket;
    common_options options{};
    not_null_shared_ptr_t<std::atomic_size_t> total_pending_receive_count{std::make_shared<std::atomic_size_t>(0)};
    not_null_shared_ptr_t<async_operations> operations{std::make_shared<async_operations>()};
    // Called synchronously before I/O starts; the builder is not retained.
    // The weak reference and session identify this peer in its handlers.
    std::function<handlers(std::weak_ptr<peer>, session_id)> make_handlers{};
  };

  // Own the peer and install its handlers before publishing work to the socket
  // executor. Create on that executor or before running it if handlers refer to
  // an owning variable that is assigned from the result.
  [[nodiscard]] static not_null_shared_ptr_t<peer> make(make_parameters parameters) {
    not_null_shared_ptr_t<peer> result(std::make_shared<peer>(
        construction_token{}, parameters.dispatcher, std::move(parameters.socket),
        parameters.options, parameters.total_pending_receive_count, parameters.operations));
    try {
      if (parameters.make_handlers) {
        result->callbacks_ = std::make_shared<const handlers>(
            parameters.make_handlers(make_weak(result), result->get_session_id()));
      }
      result->start();
    } catch (...) {
      // No I/O was published if handler construction or posting startup failed.
      // Close directly before releasing the unpublished peer.
      result->close_socket();
      throw;
    }
    return result;
  }

  peer(const peer&) = delete;

  // Public only for make_shared; the private token restricts construction to make.
  peer(construction_token,
       std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
       asio::local::stream_protocol::socket socket,
       const common_options& options,
       const not_null_shared_ptr_t<std::atomic_size_t>& total_pending_receive_count,
       not_null_shared_ptr_t<async_operations> operations)
      : dispatcher_client(weak_dispatcher),
        operations_(std::move(operations)),
        socket_(std::move(socket)),
        options_(options),
        total_pending_receive_count_(total_pending_receive_count) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  // The owner must call async_close before releasing the last shared_ptr so
  // socket and timer state is closed on `socket_.get_executor()`.
  ~peer() override {
    if (!closed_on_executor_.load()) {
      abort();
    }

    detach_from_dispatcher();
  }

  // Only the I/O thread reserves capacity. The last queued delivery releases
  // it even when the dispatcher has stopped and the callback is discarded.
  [[nodiscard]] std::shared_ptr<const void> reserve_receive_slot() {
    if (pending_receive_count_->load() >= options_.common_parameters.max_pending_receive_count ||
        total_pending_receive_count_->load() >= options_.common_parameters.max_total_pending_receive_count) {
      handle_error(asio::error::no_buffer_space);
      return {};
    }

    return std::make_shared<receive_reservation>(pending_receive_count_, total_pending_receive_count_);
  }

  struct session_state final {
    const session_id id{make_session_id()};
    // Read and written only on the client dispatcher.
    bool announced{false};
  };

  [[nodiscard]] session_id get_session_id() const noexcept {
    return session_->id;
  }

  [[nodiscard]] std::shared_ptr<session_state> get_session_state() const noexcept {
    return session_.get();
  }

  // The completion runs on the socket executor with the first close reason.
  void async_close(std::function<void(const asio::error_code&)> completion = nullptr,
                   const asio::error_code& reason = asio::error::connection_reset) {
    asio::post(socket_.get_executor(),
               operations_->track([self = shared_from_this(), completion = std::move(completion), reason] {
                 self->close(reason);
                 if (completion) {
                   completion(*self->close_reason_);
                 }
               }));
  }

  // Called on the socket executor.
  void handle_error(const asio::error_code& error_code) {
    if (!socket_.is_open() || error_code == asio::error::operation_aborted) {
      return;
    }

    enqueue_to_dispatcher([this, error_code] {
      notify(&handlers::error_occurred, error_code);
    });

    close(error_code);
  }

  // Called by submitting threads. Rejections must not add an unbounded
  // number of close operations to an already congested executor.
  void async_send_queue_congested() {
    if (send_queue_congested_.exchange(true)) {
      return;
    }

    try {
      asio::post(executor_,
                 operations_->track([self = shared_from_this()] {
                   self->handle_error(asio::error::no_buffer_space);
                 }));
    } catch (...) {
      send_queue_congested_ = false;
      throw;
    }
  }

  [[nodiscard]] bool send_queue_congested() const noexcept {
    return send_queue_congested_.load();
  }

  [[nodiscard]] bool closed_on_executor() const noexcept {
    return closed_on_executor_.load();
  }

  // A health probe keeps its slot until the server removes the closed peer.
  // Access only on the socket executor.
  [[nodiscard]] bool is_health_check_peer() const noexcept {
    return close_after_write_;
  }

  // Called on the socket executor by the client or server.
  [[nodiscard]] bool is_open() const noexcept {
    return socket_.is_open();
  }

  // Called on the socket executor by the client or server.
  void send(const std::vector<uint8_t>& data) {
    push_frame([&] {
      return protocol::make_user_data_frame(data);
    },
               data.size());
  }

  void send_request(uint64_t request_id,
                    const std::vector<uint8_t>& data,
                    asio::steady_timer::time_point deadline) {
    push_frame([&] {
      return protocol::make_request_frame(request_id, data);
    },
               data.size(), protocol::request_body_prefix_size, deadline, request_id);
  }

  // Called on the socket executor.
  [[nodiscard]] bool request_waits_to_write(uint64_t request_id) const {
    return std::ranges::any_of(write_queue_, [request_id](const auto& frame) {
      return frame.request_id == request_id;
    });
  }

  void send_response(uint64_t request_id,
                     const std::vector<uint8_t>& data) {
    push_frame([&] {
      return protocol::make_response_frame(request_id, data);
    },
               data.size(), protocol::request_body_prefix_size);
  }

  void async_send_health_check() {
    asio::post(socket_.get_executor(),
               operations_->track([self = shared_from_this()] {
                 self->push_frame(protocol::make_health_check_frame);
               }));
  }

private:
  void start() {
    asio::post(socket_.get_executor(),
               operations_->track([self = shared_from_this()] {
                 self->start_ready_deadline();
                 self->start_heartbeat_timer();
                 self->refresh_heartbeat_deadline();
                 self->read_header();
               }));
  }

  friend class peer_test_access;

  struct queued_frame final {
    std::vector<uint8_t> bytes;
    std::optional<asio::steady_timer::time_point> deadline;
    std::optional<uint64_t> request_id;

    [[nodiscard]] bool expired(asio::steady_timer::time_point now) const noexcept {
      return deadline && now >= *deadline;
    }
  };

  template <typename Handler, typename... Args>
  void notify(Handler handlers::* member, const Args&... args) const {
    // Installed once before startup, then read on both the socket executor and
    // dispatcher. Retain the immutable group across invocation: a dispatcher
    // callback can release the final owner of an already closed peer.
    auto callbacks = callbacks_;
    if (callbacks) {
      if (const auto& callback = callbacks.get()->*member) {
        // Preserve the existing propagation of internal handler exceptions.
        callback(args...);
      }
    }
  }

  std::shared_ptr<const handlers> callbacks_;

  // Called on the socket executor.
  void start_heartbeat_timer() {
    asio_helper::expires_after(heartbeat_timer_, normalize_scheduling_interval(options_.common_parameters.heartbeat_interval));

    heartbeat_timer_.async_wait(operations_->track([self = shared_from_this()](const auto& error_code) {
      if (!error_code &&
          self->socket_.is_open()) {
        self->push_frame(protocol::make_heartbeat_frame);
        if (self->socket_.is_open()) {
          self->start_heartbeat_timer();
        }
      }
    }));
  }

  // Called on the socket executor.
  void refresh_heartbeat_deadline() {
    heartbeat_deadline_.start(options_.common_parameters.heartbeat_timeout, [self = shared_from_this()] {
      self->handle_error(asio::error::timed_out);
    });
  }

  // Called on the socket executor.
  void start_ready_deadline() {
    ready_deadline_.start(std::chrono::milliseconds(100), [self = shared_from_this()] {
      self->ensure_ready();
    });
  }

  // Called on the socket executor.
  void ensure_ready() {
    if (ready_) {
      return;
    }

    ready_ = true;
    ready_deadline_.cancel();

    enqueue_to_dispatcher([this] {
      notify(&handlers::ready);
    });
  }

  // Called on the socket executor.
  void read_header() {
    if (!socket_.is_open()) {
      return;
    }

    start_read_deadline();

    asio::async_read(socket_,
                     asio::buffer(read_header_),
                     operations_->track([self = shared_from_this()](auto&& error_code,
                                                                    auto bytes_transferred) {
                       if (!self->socket_.is_open()) {
                         return;
                       }
                       self->read_deadline_.cancel();

                       if (error_code) {
                         if (error_code == asio::error::eof &&
                             bytes_transferred == 0) {
                           self->close();
                           return;
                         }

                         self->handle_error(error_code);
                         return;
                       }

                       if (bytes_transferred != protocol::header_size) {
                         self->handle_error(asio::error::message_size);
                         return;
                       }

                       const auto body_size = protocol::decode_uint32(self->read_header_);
                       const auto max_payload_size = self->options_.common_parameters.max_message_size;
                       if (body_size < protocol::type_size ||
                           (body_size > protocol::request_body_prefix_size && body_size - protocol::request_body_prefix_size > max_payload_size)) {
                         self->handle_error(asio::error::message_size);
                         return;
                       }

                       self->read_body_.resize(body_size);
                       self->read_body();
                     }));
  }

  // Called on the socket executor.
  void read_body() {
    start_read_deadline();
    reading_body_ = true;

    asio::async_read(socket_,
                     asio::buffer(read_body_),
                     operations_->track([self = shared_from_this()](auto&& error_code,
                                                                    auto bytes_transferred) {
                       self->reading_body_ = false;
                       if (!self->socket_.is_open()) {
                         std::vector<uint8_t>{}.swap(self->read_body_);
                         return;
                       }
                       self->read_deadline_.cancel();

                       if (error_code) {
                         self->handle_error(error_code);
                         return;
                       }

                       if (bytes_transferred != self->read_body_.size()) {
                         self->handle_error(asio::error::message_size);
                         return;
                       }

                       const auto type = static_cast<protocol::message_type>(self->read_body_[0]);
                       const auto control_frame = type == protocol::message_type::heartbeat ||
                                                  type == protocol::message_type::health_check ||
                                                  type == protocol::message_type::health_check_response;
                       if (control_frame && self->read_body_.size() != protocol::type_size) {
                         self->handle_error(asio::error::message_size);
                         return;
                       }

                       self->refresh_heartbeat_deadline();

                       switch (type) {
                         case protocol::message_type::heartbeat:
                           break;

                         case protocol::message_type::user_data: {
                           if (self->read_body_.size() - protocol::type_size > self->options_.common_parameters.max_message_size) {
                             self->handle_error(asio::error::message_size);
                             return;
                           }

                           auto delivery = self->reserve_received_payload(protocol::type_size);
                           if (!delivery) {
                             return;
                           }
                           self->ensure_ready();
                           self->enqueue_to_dispatcher([p = self.get(), delivery = std::move(*delivery)] {
                             p->notify(&handlers::received, delivery);
                           });
                           break;
                         }

                         case protocol::message_type::request:
                         case protocol::message_type::response: {
                           if (self->read_body_.size() < protocol::request_body_prefix_size ||
                               self->read_body_.size() - protocol::request_body_prefix_size > self->options_.common_parameters.max_message_size) {
                             self->handle_error(asio::error::message_size);
                             return;
                           }

                           auto request_id = protocol::decode_uint64(self->read_body_, protocol::type_size);
                           if (type == protocol::message_type::request) {
                             auto delivery = self->reserve_received_payload(protocol::request_body_prefix_size);
                             if (!delivery) {
                               return;
                             }
                             self->ensure_ready();
                             self->enqueue_to_dispatcher([p = self.get(), request_id, delivery = std::move(*delivery)] {
                               p->notify(&handlers::request_received, request_id, delivery);
                             });
                           } else {
                             self->ensure_ready();
                             auto data = std::span<const uint8_t>(self->read_body_).subspan(protocol::request_body_prefix_size);
                             self->notify(&handlers::response_received, request_id, data);
                           }
                           break;
                         }

                         case protocol::message_type::health_check:
                           if (self->ready_) {
                             self->handle_error(asio::error::operation_not_supported);
                           } else {
                             // The health probe remains internal even if its reply is delayed.
                             self->ready_deadline_.cancel();
                             self->close_after_write_ = true;
                             self->push_frame(protocol::make_health_check_response_frame);
                           }
                           return;

                         case protocol::message_type::health_check_response:
                           self->notify(&handlers::health_check_response_received);
                           break;

                         default:
                           self->handle_error(asio::error::invalid_argument);
                           return;
                       }

                       self->read_header();
                     }));
  }

  [[nodiscard]] std::optional<received_payload> reserve_received_payload(size_t offset) {
    auto reservation = reserve_receive_slot();
    if (!reservation) {
      return std::nullopt;
    }

    return received_payload{
        .data = std::make_shared<const std::vector<uint8_t>>(std::begin(read_body_) + offset, std::end(read_body_)),
        .reservation = std::move(reservation),
    };
  }

  // Called on the socket executor.
  void start_read_deadline() {
    read_deadline_.start(options_.common_parameters.read_timeout, [self = shared_from_this()] {
      self->handle_error(asio::error::timed_out);
    });
  }

  // Called on the socket executor.
  template <typename MakeFrame>
  void push_frame(MakeFrame make_frame,
                  size_t payload_size = 0,
                  size_t body_prefix_size = protocol::type_size,
                  std::optional<asio::steady_timer::time_point> deadline = std::nullopt,
                  std::optional<uint64_t> request_id = std::nullopt) {
    if (!socket_.is_open()) {
      return;
    }

    if (!protocol::fits_outgoing_payload(payload_size, options_.common_parameters.max_message_size, body_prefix_size) ||
        write_queue_.size() + writing_frame_.has_value() >= options_.common_parameters.max_send_queue_size) {
      handle_error(asio::error::no_buffer_space);
      return;
    }

    write_queue_.push_back({.bytes = make_frame(), .deadline = deadline, .request_id = request_id});
    write();
  }

  // Called on the socket executor.
  void write() {
    if (!socket_.is_open() || writing_frame_) {
      return;
    }

    if (write_queue_.empty()) {
      if (close_after_write_) {
        close();
      }
      return;
    }

    if (write_queue_.front().expired(asio_helper::time_point::now())) {
      handle_error(asio::error::timed_out);
      return;
    }

    writing_frame_.emplace(std::move(write_queue_.front().bytes));
    write_queue_.pop_front();
    write_deadline_.start(options_.common_parameters.write_timeout, [self = shared_from_this()] {
      self->handle_error(asio::error::timed_out);
    });

    asio::async_write(socket_,
                      asio::buffer(*writing_frame_),
                      operations_->track([self = shared_from_this()](auto&& error_code,
                                                                     auto) {
                        self->write_deadline_.cancel();
                        self->writing_frame_.reset();

                        if (error_code) {
                          self->handle_error(error_code);
                          return;
                        }

                        self->write();
                      }));
  }

  // Called on the socket executor.
  void close(const asio::error_code& request_error = asio::error::connection_reset) {
    const auto socket_was_open = socket_.is_open();
    if (!close_reason_) {
      close_reason_ = request_error;
    }

    // Cancel timers even if the socket was already closed, so synchronous
    // shutdown can drain their completion handlers without waiting for expiry.
    close_socket();

    if (socket_was_open) {
      notify(&handlers::transport_closed, request_error);
      enqueue_to_dispatcher([this, request_error] {
        notify(&handlers::closed, request_error);
      });
    }
  }

  // Called on the socket executor.
  void close_socket() {
    closed_on_executor_ = true;

    asio::error_code error_code;
    ready_deadline_.cancel();
    heartbeat_timer_.cancel();
    heartbeat_deadline_.cancel();
    read_deadline_.cancel();
    write_deadline_.cancel();
    socket_.cancel(error_code);
    socket_.close(error_code);

    // Only active I/O owns buffers after close. Its handlers release them
    // once Asio has finished accessing them.
    write_queue_.clear();
    if (!reading_body_) {
      std::vector<uint8_t>{}.swap(read_body_);
    }
  }

  const not_null_shared_ptr_t<async_operations> operations_;
  const not_null_shared_ptr_t<session_state> session_{std::make_shared<session_state>()};
  asio::local::stream_protocol::socket socket_;
  common_options options_;
  const asio::any_io_executor executor_{socket_.get_executor()};

  std::atomic_bool closed_on_executor_{false};
  std::atomic_bool send_queue_congested_{false};
  std::optional<asio::error_code> close_reason_;
  bool ready_{false};
  bool close_after_write_{false};
  operation_deadline ready_deadline_{socket_.get_executor(), operations_};
  asio::steady_timer heartbeat_timer_{socket_.get_executor()};
  operation_deadline heartbeat_deadline_{socket_.get_executor(), operations_};
  operation_deadline read_deadline_{socket_.get_executor(), operations_};
  operation_deadline write_deadline_{socket_.get_executor(), operations_};
  std::array<uint8_t, protocol::header_size> read_header_;
  std::vector<uint8_t> read_body_;
  bool reading_body_{false};
  const not_null_shared_ptr_t<std::atomic_size_t> total_pending_receive_count_;
  const not_null_shared_ptr_t<std::atomic_size_t> pending_receive_count_{std::make_shared<std::atomic_size_t>(0)};
  std::deque<queued_frame> write_queue_;
  std::optional<std::vector<uint8_t>> writing_frame_;
};

} // namespace pqrs::unix_domain_stream::impl
