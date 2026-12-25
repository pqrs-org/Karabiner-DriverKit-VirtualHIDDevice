#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <pqrs/gsl.hpp>
#include <utility>

namespace pqrs::unix_domain_stream::impl {

// Tracks one transport's I/O, including operations posted by a completion.
// wait() is called after detaching dispatcher work and scheduling socket cleanup.
class async_operations final {
  struct state final {
    std::mutex mutex;
    std::condition_variable finished;
    std::size_t count{0};
  };

  class token final {
  public:
    explicit token(const not_null_shared_ptr_t<state>& state) : state_(state.get()) {
      retain();
    }
    token(const token& other) : state_(other.state_) {
      if (state_) { retain(); }
    }
    token(token&&) noexcept = default;
    ~token() {
      if (state_) {
        {
          std::lock_guard lock(state_->mutex);
          --state_->count;
        }
        state_->finished.notify_all();
      }
    }

  private:
    void retain() {
      std::lock_guard lock(state_->mutex);
      ++state_->count;
    }
    std::shared_ptr<state> state_;
  };

  // Asio tests completion handlers for executor members by deriving from them.
  template <typename Function>
  struct operation {
    // Destroy the function and its captures before releasing the token, so a
    // waiter also observes peer destruction and dispatcher detachment.
    token lifetime;
    Function function;

    template <typename... Args>
    decltype(auto) operator()(Args&&... args) {
      return std::invoke(function, std::forward<Args>(args)...);
    }
  };

public:
  template <typename Function>
  [[nodiscard]] auto track(Function function) const {
    return operation<Function>{token(state_), std::move(function)};
  }

  void wait() const {
    std::unique_lock lock(state_->mutex);
    state_->finished.wait(lock, [&] {
      return state_->count == 0;
    });
  }

private:
  const not_null_shared_ptr_t<state> state_{std::make_shared<state>()};
};

} // namespace pqrs::unix_domain_stream::impl
