#pragma once

// (C) Copyright Takayama Fumihiko 2018.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

// `pqrs::spdlog::monitor` can be used safely in a multi-threaded environment.

#include "reader.hpp"
#include "spdlog.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <pqrs/dispatcher.hpp>
#include <pqrs/gsl.hpp>
#include <string_view>
#include <system_error>
#include <utility>

namespace pqrs::spdlog {
class monitor final : public dispatcher::dispatcher_client {
private:
  using log_lines = pqrs::not_null_shared_ptr_t<const std::deque<std::string>>;

  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    std::function<void(log_lines)> log_file_updated{};
  };

  // Methods

  monitor(const monitor&) = delete;

  enum class make_error {
    invalid_interval,
    dispatcher_unavailable,
  };

  [[nodiscard]] static std::string_view make_error_message(make_error error) noexcept {
    switch (error) {
      case make_error::invalid_interval:
        return "Log polling interval must be between 1 millisecond and 24 hours";
      case make_error::dispatcher_unavailable:
        return "Dispatcher is unavailable";
    }
    return "Unknown log monitor factory error";
  }

  struct make_parameters final {
    std::weak_ptr<dispatcher::dispatcher> dispatcher;
    std::vector<::spdlog::filename_t> target_file_paths;
    size_t max_line_count{0}; // Zero keeps all lines.
    std::chrono::milliseconds interval{1000};
    monitor::handlers handlers{};
  };

  // Read-only log snapshots are delivered on the dispatcher. Handler exceptions
  // are reported to stderr and polling continues.
  // Installs handlers before automatically polling on the dispatcher. The first
  // poll is immediate; later polls use interval, from 1ms through 24 hours.
  // Handlers may run before make returns. Create and assign on the dispatcher
  // if a handler references the owning variable. Allocation failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<monitor>, make_error> make(make_parameters parameters) {
    // Reject excessive intervals before the timer adds them to a deadline or
    // converts the wait to its native clock duration.
    if (parameters.interval <= std::chrono::milliseconds::zero() ||
        parameters.interval > std::chrono::hours(24)) {
      return std::unexpected(make_error::invalid_interval);
    }
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    const auto interval = parameters.interval;
    auto result = std::unique_ptr<monitor>(new monitor(dispatcher, std::move(parameters)));
    if (!result->attached()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    result->start(interval);
    if (!result->timer_.enabled()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    return result;
  }

  // Cancels queued polls and waits for an executing handler before returning.
  // Destroy before stopping the dispatcher. Destruction from one of this
  // monitor's notification handlers aborts; defer it to a later dispatcher job.
  ~monitor() override {
    for (auto scope = notification_scope::current_; scope; scope = scope->previous_) {
      if (scope->owner_ == this) { std::abort(); }
    }
    detach_from_dispatcher([this] {
      timer_.stop();
    });
  }

private:
  monitor(std::weak_ptr<dispatcher::dispatcher> dispatcher, make_parameters parameters)
      : dispatcher_client(std::move(dispatcher)),
        target_file_paths_(std::move(parameters.target_file_paths)),
        max_line_count_(parameters.max_line_count),
        callbacks_(std::move(parameters.handlers)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  struct notification_scope final {
    explicit notification_scope(monitor& owner) noexcept : owner_(&owner), previous_(current_) { current_ = this; }
    ~notification_scope() { current_ = previous_; }
    const monitor* owner_;
    notification_scope* previous_;
    inline static thread_local notification_scope* current_{nullptr};
  };

  void start(std::chrono::milliseconds interval) {
    timer_.start(
        [this] {
          bool updated = false;

          for (const auto& file_path : target_file_paths_) {
            for (const auto& monitored_file_path : {
                     file_path,
                     spdlog::make_rotated_file_path(file_path),
                 }) {
              // Log files are expected to be append-only, so file size is enough to detect updates.
              std::error_code error_code;
              auto file_size = std::filesystem::file_size(monitored_file_path, error_code);
              if (!error_code) {
                if (auto it = file_sizes_.find(monitored_file_path);
                    it == file_sizes_.end() ||
                    it->second != file_size) {
                  file_sizes_[monitored_file_path] = file_size;
                  updated = true;
                }
              } else if (error_code == std::errc::no_such_file_or_directory) {
                // Rotation can leave a path temporarily absent. Forget its
                // size so its reappearance triggers an update.
                file_sizes_.erase(monitored_file_path);
              }
            }
          }

          if (updated) {
            log_lines lines = read_log_files(target_file_paths_,
                                             max_line_count_);
            notify(std::move(lines));
          }
        },
        interval);
  }

  void notify(log_lines lines) {
    if (const auto& callback = callbacks_.log_file_updated) {
      notification_scope scope(*this);
      try {
        callback(std::move(lines));
      } catch (const std::exception& error) {
        std::fprintf(stderr, "cpp-spdlog: log_file_updated handler threw: %s\n", error.what());
      } catch (...) {
        std::fputs("cpp-spdlog: log_file_updated handler threw an unknown exception\n", stderr);
      }
    }
  }

  std::vector<::spdlog::filename_t> target_file_paths_;
  size_t max_line_count_;
  const handlers callbacks_;

  std::unordered_map<std::string, std::uintmax_t> file_sizes_;

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::timer timer_{*this};
};
} // namespace pqrs::spdlog
