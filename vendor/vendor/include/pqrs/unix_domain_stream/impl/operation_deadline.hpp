#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include "asio_helper.hpp"
#include "async_operations.hpp"
#include <cstdint>
#include <utility>

namespace pqrs::unix_domain_stream::impl {

// Access only on the timer executor. The expiration handler keeps the owner
// alive until the asynchronous wait finishes.
class operation_deadline final {
public:
  explicit operation_deadline(asio::any_io_executor executor,
                              not_null_shared_ptr_t<async_operations> operations = std::make_shared<async_operations>())
      : operations_(std::move(operations)), timer_(std::move(executor)) {}

  template <typename Handler>
  void start(std::chrono::milliseconds timeout, Handler on_expired) {
    const auto generation = ++generation_;
    asio_helper::expires_after(timer_, timeout);
    timer_.async_wait(operations_->track([this, generation, on_expired = std::move(on_expired)](const auto& error) {
      // Asio cannot cancel a successful completion that is already queued.
      if (!error && generation == generation_) {
        on_expired();
      }
    }));
  }

  void cancel() {
    ++generation_;
    timer_.cancel();
  }

private:
  const not_null_shared_ptr_t<async_operations> operations_;
  asio::steady_timer timer_;
  uint64_t generation_{0};
};

} // namespace pqrs::unix_domain_stream::impl
