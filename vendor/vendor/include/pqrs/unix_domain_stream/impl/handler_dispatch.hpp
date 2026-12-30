#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace pqrs::unix_domain_stream::impl {

// One immutable handler group. Emission retains its captures if a callback
// destroys the owning transport; close suppresses any later delivery.
template <typename Handlers>
class handler_dispatch final {
  struct state final {
    state(Handlers callbacks, std::function<void(std::exception_ptr)> on_exception)
        : callbacks(std::move(callbacks)), on_exception(std::move(on_exception)) {}
    const Handlers callbacks;
    const std::function<void(std::exception_ptr)> on_exception;
    std::atomic_bool closed{false};
  };

public:
  explicit handler_dispatch(Handlers callbacks, std::function<void(std::exception_ptr)> on_exception)
      : state_(std::make_shared<state>(std::move(callbacks), std::move(on_exception))) {}

  template <typename Handler, typename... Args>
  void emit(Handler Handlers::* member, const Args&... args) const {
    auto current = snapshot();
    invoke(current, [&] {
      if (const auto& callback = current->callbacks.*member) {
        callback(args...);
      }
    });
  }

  template <typename Callback>
  [[nodiscard]] auto guard(Callback callback) const {
    return [weak = std::weak_ptr<state>(snapshot()), callback = std::move(callback)](auto&&... args) {
      invoke(weak.lock(), [&] {
        callback(std::forward<decltype(args)>(args)...);
      });
    };
  }

  void close() noexcept {
    std::shared_ptr<state> retiring;
    {
      std::lock_guard lock(mutex_);
      if (state_) {
        state_->closed = true;
        retiring = std::move(state_);
      }
    }
    // Release captures outside the mutex and before other owner members die.
  }

private:
  template <typename Callback>
  static void invoke(const std::shared_ptr<state>& current, Callback&& callback) {
    if (!current || current->closed.load()) { return; }
    try {
      std::forward<Callback>(callback)();
    } catch (...) {
      // on_exception borrows the owner. It is no longer callable if the
      // callback destroyed that owner before throwing.
      if (!current->closed.load()) {
        current->on_exception(std::current_exception());
      }
    }
  }

  [[nodiscard]] std::shared_ptr<state> snapshot() const {
    std::lock_guard lock(mutex_);
    return state_;
  }
  mutable std::mutex mutex_;
  std::shared_ptr<state> state_;
};
} // namespace pqrs::unix_domain_stream::impl
