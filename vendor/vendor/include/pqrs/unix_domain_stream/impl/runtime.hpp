#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <asio.hpp>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <pqrs/gsl.hpp>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <unordered_map>

namespace pqrs::unix_domain_stream {
class client;
class server;
} // namespace pqrs::unix_domain_stream

namespace pqrs::unix_domain_stream::impl {

class client_state;
class runtime_test_access;
class server_state;

// The process-wide runtime owns the shared I/O executor and socket file path
// generations. States retain it until their I/O and peers have drained.
// The final owner joins the shared worker outside the I/O thread.
class runtime final {
public:
  runtime(const runtime&) = delete;

private:
  friend class pqrs::unix_domain_stream::client;
  friend class pqrs::unix_domain_stream::server;
  friend class state_test_access;
  friend class client_state;
  friend class runtime_test_access;
  friend class server_state;

  [[nodiscard]] static asio::io_context& get_io_context() {
    return get_instance().io_context_;
  }

  // These ownership operations use the path resolved at bind time. Do not
  // resolve it again: the original path's symlinks may have changed.
  struct socket_file_owner final {
    const server_state* server;
    dev_t device;
    ino_t inode;
  };

  [[nodiscard]] std::error_code set_socket_file_path_owner(
      const std::filesystem::path& resolved_socket_file_path,
      const server_state* owner) {
    struct stat status{};
    if (::lstat(resolved_socket_file_path.c_str(), &status) != 0) {
      return {errno, std::generic_category()};
    }
    if (!S_ISSOCK(status.st_mode)) {
      return asio::error::address_in_use;
    }
    socket_file_path_owners_[resolved_socket_file_path] = {
        owner, status.st_dev, status.st_ino};
    return {};
  }

  [[nodiscard]] std::error_code remove_socket_file_path(const std::filesystem::path& socket_file_path,
                                                        const std::filesystem::path& resolved_socket_file_path) {
    auto error_code = remove_socket_file(socket_file_path);
    if (!error_code) {
      socket_file_path_owners_.erase(resolved_socket_file_path);
    }
    return error_code;
  }

  void remove_socket_file_path_if_owned(const std::filesystem::path& resolved_socket_file_path,
                                        const server_state* owner) {
    auto& owners = socket_file_path_owners_;

    if (auto it = owners.find(resolved_socket_file_path);
        it != std::end(owners) &&
        it->second.server == owner) {
      const auto entry = it->second;
      owners.erase(it);

      struct stat status{};
      if (::lstat(resolved_socket_file_path.c_str(), &status) == 0 &&
          S_ISSOCK(status.st_mode) &&
          status.st_dev == entry.device &&
          status.st_ino == entry.inode) {
        ::unlink(resolved_socket_file_path.c_str());
      }
    }
  }

  static std::error_code remove_socket_file(const std::filesystem::path& path) {
    std::error_code error_code;
    const auto status = std::filesystem::symlink_status(path, error_code);
    if (error_code == std::errc::no_such_file_or_directory ||
        status.type() == std::filesystem::file_type::not_found) {
      return {};
    }
    if (error_code) {
      return error_code;
    }
    if (!std::filesystem::is_socket(status)) {
      return asio::error::address_in_use;
    }

    std::filesystem::remove(path, error_code);
    return error_code;
  }

  [[nodiscard]] static std::filesystem::path make_socket_file_path_key(const std::filesystem::path& socket_file_path) {
    std::error_code error_code;
    auto absolute_path = std::filesystem::absolute(socket_file_path, error_code);
    if (error_code) {
      return socket_file_path.lexically_normal();
    }

    auto key = std::filesystem::weakly_canonical(absolute_path, error_code);
    if (error_code) {
      return absolute_path.lexically_normal();
    }
    return key;
  }

  [[nodiscard]] static runtime& get_instance() {
    return *get_shared_instance();
  }

  struct registry final {
    std::mutex mutex;
    std::shared_ptr<runtime> instance;
    bool shutting_down{false};
  };

  struct static_owner final {
    registry& state;

    ~static_owner() {
      std::shared_ptr<runtime> retiring;
      {
        std::lock_guard lock(state.mutex);
        state.shutting_down = true;
        retiring.swap(state.instance);
      }
      // Joining may wait for work that calls a factory. Reject that work
      // without holding the registry mutex while the worker drains.
    }
  };

  // The registry survives static destruction so late factories can safely
  // reject creation. Only this small bookkeeping object has process lifetime;
  // static_owner releases the runtime, and states retain it through teardown.
  // Never capture runtime ownership in an I/O handler or store it in a peer.
  [[nodiscard]] static std::shared_ptr<runtime> get_shared_instance() {
    static auto* const state = new registry;
    std::lock_guard lock(state->mutex);
    if (state->shutting_down) {
      return {};
    }
    static const static_owner owner{*state};
    if (!state->instance) {
      state->instance = std::shared_ptr<runtime>(
          new runtime, [](runtime* value) {
            delete value;
          });
    }
    return state->instance;
  }

  runtime() = default;

  ~runtime() {
    if (io_context_.get_executor().running_in_this_thread()) {
      std::abort();
    }
    work_guard_.reset();

    if (thread_.joinable()) {
      thread_.join();
    }
  }

  asio::io_context io_context_;
  asio::executor_work_guard<asio::io_context::executor_type> work_guard_{asio::make_work_guard(io_context_)};
  std::thread thread_{[this] {
    io_context_.run();
  }};
  std::unordered_map<std::filesystem::path, socket_file_owner> socket_file_path_owners_;
};

} // namespace pqrs::unix_domain_stream::impl
