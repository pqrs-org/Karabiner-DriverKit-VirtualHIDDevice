#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <pqrs/signal_slot/signal.hpp>
#include <utility>

namespace pqrs::unix_domain_stream::impl {

template <typename Handlers, auto... Members>
class handler_signal final {
  using notification = std::function<void(const Handlers&)>;

  struct publisher final {
    signal_slot::signal<void(const notification&, std::exception_ptr&)> signal;
    std::function<void(std::exception_ptr)> on_exception;
    std::atomic_bool closed{false};
    // emit() retains the publisher until signal delivery returns. Keeping this
    // subscription here allows a constructor handler to destroy its owner
    // without disconnecting its own active callback.
    signal_slot::scoped_connection initial_subscription;
  };

public:
  explicit handler_signal(Handlers callbacks = {}, std::function<void(std::exception_ptr)> on_exception = {}) {
    publisher_->on_exception = std::move(on_exception);
    publisher_->initial_subscription = subscribe(std::weak_ptr<publisher>(publisher_), std::move(callbacks));
  }

  [[nodiscard]] signal_slot::scoped_connection connect(const Handlers& callbacks) const {
    // A callable's copy constructor can destroy the public client or server.
    auto weak = std::weak_ptr<publisher>(get_publisher());
    return subscribe(weak, callbacks);
  }

  [[nodiscard]] signal_slot::scoped_connection connect(Handlers&& callbacks) const {
    auto weak = std::weak_ptr<publisher>(get_publisher());
    return subscribe(weak, std::move(callbacks));
  }

  template <typename Handler, typename... Args>
  void emit(Handler Handlers::* member, const Args&... args) const {
    if (auto state = get_publisher()) {
      const auto invoke = [&](const Handlers& callbacks) {
        if (auto& callback = callbacks.*member) {
          callback(args...);
        }
      };
      std::exception_ptr first_error;
      state->signal(std::cref(invoke), first_error);
      if (first_error) {
        if (state->on_exception) {
          state->on_exception(first_error);
        } else {
          std::rethrow_exception(first_error);
        }
      }
    }
  }

  void close() noexcept {
    // A callback can destroy the owner. Let the active emission retain the
    // publisher until it returns while suppressing the rest of its callbacks.
    // Release the publisher outside the mutex. Capture destructors may call connect.
    std::shared_ptr<publisher> state;
    {
      std::lock_guard lock(mutex_);
      if (publisher_) {
        publisher_->closed.store(true);
        state = std::move(publisher_);
      }
    }
  }

private:
  template <typename Callbacks>
  [[nodiscard]] static signal_slot::scoped_connection subscribe(const std::weak_ptr<publisher>& weak,
                                                                Callbacks&& callbacks) {
    if (!(... || static_cast<bool>(callbacks.*Members))) {
      return {};
    }

    auto stored = std::make_shared<Handlers>(std::forward<Callbacks>(callbacks));
    if (auto state = weak.lock(); state && !state->closed.load()) {
      return state->signal.connect([weak, stored = std::move(stored)](const notification& notify, std::exception_ptr& first_error) {
        if (auto state = weak.lock(); state && !state->closed.load()) {
          try {
            notify(*stored);
          } catch (...) {
            if (!first_error) {
              first_error = std::current_exception();
            }
          }
        }
      });
    }

    return {};
  }

  [[nodiscard]] std::shared_ptr<publisher> get_publisher() const {
    std::lock_guard lock(mutex_);
    return publisher_;
  }

  mutable std::mutex mutex_;
  std::shared_ptr<publisher> publisher_{std::make_shared<publisher>()};
};

} // namespace pqrs::unix_domain_stream::impl
