#pragma once

#include "io_service_client.hpp"
#include "logger.hpp"
#include <algorithm>
#include <array>
#include <expected>
#include <functional>
#include <memory>
#include <pqrs/dispatcher.hpp>
#include <pqrs/karabiner/driverkit/virtual_hid_device_service.hpp>
#include <pqrs/unix_domain_stream.hpp>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class virtual_hid_device_service_clients_manager final : public pqrs::dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    std::function<void(pqrs::unix_domain_stream::peer_id,
                       const std::vector<uint8_t>&)>
        status_changed;
  };

  using make_error = io_service_client::make_error;

  [[nodiscard]] static std::string_view make_error_message(make_error error) noexcept {
    return io_service_client::make_error_message(error);
  }

  struct make_parameters final {
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    virtual_hid_device_service_clients_manager::handlers handlers{};
  };

  // The manager is ready to create client entries on the supplied dispatcher.
  // Each entry automatically starts native monitoring and readiness polling.
  // Keep the dispatcher alive through destruction. Allocation failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<virtual_hid_device_service_clients_manager>, make_error> make(make_parameters parameters) {
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto result = std::unique_ptr<virtual_hid_device_service_clients_manager>(
        new virtual_hid_device_service_clients_manager(dispatcher,
                                                       std::move(parameters.handlers)));
    if (!result->attached()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    return result;
  }

  ~virtual_hid_device_service_clients_manager() override {
    detach_from_dispatcher([this] {
      client_entries_.clear();
    });
  }

  // This method needs to be called in the dispatcher thread.
  [[nodiscard]] std::expected<void, make_error> create_client(pqrs::unix_domain_stream::peer_id peer_id) {
    require_dispatcher_thread(__func__);

    auto log_label = fmt::format("peer_id:{0}",
                                 peer_id);

    if (client_entries_.contains(peer_id)) {
      logger::get_logger()->debug(
          "{0} client already exists",
          log_label);
      return {};
    }

    auto entry = client_entry::make({
        .dispatcher = weak_dispatcher_,
        .log_label = log_label,
        .status_handler = [this, peer_id](const auto& response) {
          auto callbacks = callbacks_;
          if (callbacks->status_changed) {
            callbacks->status_changed(peer_id,
                                      response);
          }
        },
    });

    if (!entry) {
      return std::unexpected(entry.error());
    }
    client_entries_[peer_id] = std::move(*entry);

    logger::get_logger()->debug("{0} virtual_hid_device_service_clients_manager client is added (size: {1})",
                                log_label,
                                client_entries_.size());
    return {};
  }

  // This method needs to be called in the dispatcher thread.
  void async_check_status_changed(pqrs::unix_domain_stream::peer_id peer_id) {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->async_check_status_changed();
    }
  }

  // This method needs to be called in the dispatcher thread.
  void erase_client(pqrs::unix_domain_stream::peer_id peer_id) {
    require_dispatcher_thread(__func__);

    auto log_label = fmt::format("peer_id:{0}",
                                 peer_id);

    client_entries_.erase(peer_id);

    logger::get_logger()->debug("{0} virtual_hid_device_service_clients_manager client is removed (size: {1})",
                                log_label,
                                client_entries_.size());
  }

  void initialize_keyboard(pqrs::unix_domain_stream::peer_id peer_id,
                           const pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters& parameters) {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->initialize_keyboard(parameters);
    }
  }

  void terminate_keyboard(pqrs::unix_domain_stream::peer_id peer_id) {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->terminate_keyboard();
    }
  }

  void initialize_pointing(pqrs::unix_domain_stream::peer_id peer_id) {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->initialize_pointing();
    }
  }

  void terminate_pointing(pqrs::unix_domain_stream::peer_id peer_id) {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->terminate_pointing();
    }
  }

  // This method needs to be called in the dispatcher thread.
  void virtual_hid_keyboard_reset(pqrs::unix_domain_stream::peer_id peer_id) const {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      if (auto client = it->second->get_virtual_hid_keyboard_io_service_client()) {
        client->async_virtual_hid_keyboard_reset();
      }
    }
  }

  // This method needs to be called in the dispatcher thread.
  void virtual_hid_pointing_reset(pqrs::unix_domain_stream::peer_id peer_id) const {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      if (auto client = it->second->get_virtual_hid_pointing_io_service_client()) {
        client->async_virtual_hid_pointing_reset();
      }
    }
  }

  // This method needs to be called in the dispatcher thread.
  std::vector<uint8_t> make_response(pqrs::unix_domain_stream::peer_id peer_id) const {
    require_dispatcher_thread(__func__);

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      return it->second->make_response();
    }

    return {};
  }

  // This method needs to be called in the dispatcher thread.
  void post_keyboard_report(pqrs::unix_domain_stream::peer_id peer_id,
                            std::shared_ptr<const std::vector<uint8_t>> buffer,
                            size_t report_offset,
                            pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                            const char* report_name,
                            size_t expected_size) const {
    post_report(peer_id,
                std::move(buffer),
                report_offset,
                user_client_method,
                report_name,
                expected_size,
                [](const client_entry& client_entry) {
                  return client_entry.get_virtual_hid_keyboard_io_service_client();
                });
  }

  // This method needs to be called in the dispatcher thread.
  void post_pointing_report(pqrs::unix_domain_stream::peer_id peer_id,
                            std::shared_ptr<const std::vector<uint8_t>> buffer,
                            size_t report_offset,
                            pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                            const char* report_name,
                            size_t expected_size) const {
    post_report(peer_id,
                std::move(buffer),
                report_offset,
                user_client_method,
                report_name,
                expected_size,
                [](const client_entry& client_entry) {
                  return client_entry.get_virtual_hid_pointing_io_service_client();
                });
  }

private:
  virtual_hid_device_service_clients_manager(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher, handlers callbacks)
      : dispatcher_client(std::move(dispatcher)),
        callbacks_(std::make_shared<const handlers>(std::move(callbacks))) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  void require_dispatcher_thread(const char* function) const {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread",
                                         function));
    }
  }

  const pqrs::not_null_shared_ptr_t<const handlers> callbacks_;

  class client_entry final : public pqrs::dispatcher::dispatcher_client {
  private:
    // Keep the guard first so member initialization failures also detach.
    pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

  public:
    struct make_parameters final {
      std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
      std::string log_label;
      std::function<void(const std::vector<uint8_t>&)> status_handler;
    };

    [[nodiscard]] static std::expected<std::unique_ptr<client_entry>, make_error> make(make_parameters parameters) {
      auto entry = std::unique_ptr<client_entry>(new client_entry(
          std::move(parameters.dispatcher),
          std::move(parameters.log_label),
          std::move(parameters.status_handler)));
      if (!entry->attached()) {
        return std::unexpected(make_error::dispatcher_unavailable);
      }
      if (auto started = entry->start(); !started) {
        return std::unexpected(started.error());
      }
      return entry;
    }

    ~client_entry() override {
      detach_from_dispatcher([this] {
        cleanup();
      });
    }

    std::shared_ptr<io_service_client> get_virtual_hid_keyboard_io_service_client() const {
      return virtual_hid_keyboard_io_service_client_;
    }

    std::shared_ptr<io_service_client> get_virtual_hid_pointing_io_service_client() const {
      return virtual_hid_pointing_io_service_client_;
    }

    //
    // virtual_hid_keyboard_io_service_client_
    //

    void initialize_keyboard(const pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters& parameters) {
      enqueue_to_dispatcher([this, parameters] {
        // Destroy virtual_hid_keyboard_io_service_client_ if parameters is changed.
        if (virtual_hid_keyboard_io_service_client_ &&
            virtual_hid_keyboard_parameters_ != parameters) {
          logger::get_logger()->debug("destroy virtual_hid_keyboard_io_service_client_ due to parameter changes");

          virtual_hid_keyboard_retry_task_.cancel();
          virtual_hid_keyboard_io_service_client_.reset();
        }

        virtual_hid_keyboard_enabled_ = true;
        virtual_hid_keyboard_parameters_ = parameters;

        setup_virtual_hid_devices();
        check_status_changed();
      });
    }

    void terminate_keyboard() {
      enqueue_to_dispatcher([this] {
        virtual_hid_keyboard_enabled_ = false;

        virtual_hid_keyboard_retry_task_.cancel();
        virtual_hid_keyboard_io_service_client_.reset();

        check_status_changed();
      });
    }

    //
    // virtual_hid_pointing_io_service_client_
    //

    void initialize_pointing() {
      enqueue_to_dispatcher([this] {
        virtual_hid_pointing_enabled_ = true;

        setup_virtual_hid_devices();
        check_status_changed();
      });
    }

    void terminate_pointing() {
      enqueue_to_dispatcher([this] {
        virtual_hid_pointing_enabled_ = false;

        virtual_hid_pointing_retry_task_.cancel();
        virtual_hid_pointing_io_service_client_.reset();

        check_status_changed();
      });
    }

    void async_check_status_changed() {
      enqueue_to_dispatcher([this] {
        check_status_changed();
      });
    }

    std::vector<uint8_t> make_response() const {
      std::vector<uint8_t> buffer;
      using response = pqrs::karabiner::driverkit::virtual_hid_device_service::response;

      std::ranges::for_each(
          std::array{
              std::pair{response::driver_activated,
                        no_virtual_devices_io_service_client_->driver_activated()},
              std::pair{response::driver_connected,
                        no_virtual_devices_io_service_client_->driver_connected()},
              std::pair{response::driver_version_mismatched,
                        no_virtual_devices_io_service_client_->driver_version_mismatched()},
              std::pair{response::virtual_hid_keyboard_ready,
                        virtual_hid_keyboard_ready()},
              std::pair{response::virtual_hid_pointing_ready,
                        virtual_hid_pointing_ready()},
          },
          [this, &buffer](const auto& pair) {
            append_response(buffer,
                            pair.first,
                            pair.second);
          });

      return buffer;
    }

  private:
    client_entry(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher,
                 std::string log_label,
                 std::function<void(const std::vector<uint8_t>&)> status_handler)
        : dispatcher_client(std::move(dispatcher)),
          log_label_(std::move(log_label)),
          status_handler_(std::move(status_handler)) {
      dispatcher_client_constructor_exception_guard_.initialize();
    }

    [[nodiscard]] std::expected<void, make_error> start() {
      auto client = io_service_client::make({
          .dispatcher = weak_dispatcher_,
          .log_label = log_label_,
          .handlers = {.state_changed = [this] {
            check_status_changed();
          }},
      });
      if (!client) {
        return std::unexpected(client.error());
      }
      no_virtual_devices_io_service_client_ = std::move(*client);
      ready_timer_.start(
          [this] {
            if (auto client = virtual_hid_keyboard_io_service_client_) {
              client->async_virtual_hid_keyboard_ready();
            }
            if (auto client = virtual_hid_pointing_io_service_client_) {
              client->async_virtual_hid_pointing_ready();
            }
          },
          std::chrono::milliseconds(1000));
      if (!ready_timer_.enabled()) {
        return std::unexpected(make_error::dispatcher_unavailable);
      }
      return {};
    }

    // This method is executed in the dispatcher thread after detaching.
    void cleanup() noexcept {
      virtual_hid_keyboard_retry_task_.cancel();
      virtual_hid_pointing_retry_task_.cancel();
      virtual_hid_pointing_io_service_client_.reset();
      virtual_hid_keyboard_io_service_client_.reset();
      no_virtual_devices_io_service_client_ = nullptr;
    }

    // This method is executed in the dispatcher thread.
    void setup_virtual_hid_devices() {
      //
      // Setup virtual_hid_keyboard
      //

      if (virtual_hid_keyboard_enabled_) {
        if (!virtual_hid_keyboard_io_service_client_) {
          create_virtual_hid_keyboard_client();
        }
      } else {
        virtual_hid_keyboard_retry_task_.cancel();
        virtual_hid_keyboard_io_service_client_.reset();
      }

      //
      // Setup virtual_hid_pointing
      //

      if (virtual_hid_pointing_enabled_) {
        if (!virtual_hid_pointing_io_service_client_) {
          create_virtual_hid_pointing_client();
        }
      } else {
        virtual_hid_pointing_retry_task_.cancel();
        virtual_hid_pointing_io_service_client_.reset();
      }
    }

    // This method is executed in the dispatcher thread.
    void create_virtual_hid_keyboard_client() {
      create_virtual_hid_client(
          virtual_hid_keyboard_io_service_client_,
          virtual_hid_keyboard_retry_task_,
          [this](auto client) {
            client->async_virtual_hid_keyboard_initialize(virtual_hid_keyboard_parameters_);
          },
          [this] {
            return virtual_hid_keyboard_enabled_;
          },
          [this] {
            return virtual_hid_keyboard_ready();
          },
          "recreate virtual_hid_keyboard_io_service_client_ since virtual_hid_keyboard is not ready");
    }

    // This method is executed in the dispatcher thread.
    void create_virtual_hid_pointing_client() {
      create_virtual_hid_client(
          virtual_hid_pointing_io_service_client_,
          virtual_hid_pointing_retry_task_,
          [](auto client) {
            client->async_virtual_hid_pointing_initialize();
          },
          [this] {
            return virtual_hid_pointing_enabled_;
          },
          [this] {
            return virtual_hid_pointing_ready();
          },
          "recreate virtual_hid_pointing_io_service_client_ since virtual_hid_pointing is not ready");
    }

    // This method is executed in the dispatcher thread.
    template <typename InitializeClient, typename IsEnabled, typename IsReady>
    void create_virtual_hid_client(std::shared_ptr<io_service_client>& target,
                                   pqrs::dispatcher::extra::debounced_task& retry_task,
                                   InitializeClient initialize_client,
                                   IsEnabled is_enabled,
                                   IsReady is_ready,
                                   const char* recreate_log_message) {
      auto client = io_service_client::make({
          .dispatcher = weak_dispatcher_,
          .log_label = log_label_,
          .handlers = {
              .opened = [&target, initialize_client](io_service_client& opened) {
                if (auto client = target; client && client.get() == &opened) {
                  initialize_client(client);
                }
              },
              .state_changed = [this] {
                check_status_changed();
              },
          },
      });
      if (client) {
        target = std::move(*client);
      } else {
        logger::get_logger()->error("{0} could not create io_service_client: {1}",
                                    log_label_,
                                    io_service_client::make_error_message(client.error()));
      }

      retry_task.debounce_after(
          [this,
           target_ptr = &target,
           is_enabled,
           is_ready,
           recreate_log_message] {
            if (is_enabled() &&
                !is_ready()) {
              logger::get_logger()->debug(recreate_log_message);

              target_ptr->reset();
              setup_virtual_hid_devices();
            }
          },
          std::chrono::seconds(5));
    }

    // This method is executed in the dispatcher thread.
    bool virtual_hid_keyboard_ready() const {
      std::optional<bool> ready;

      if (virtual_hid_keyboard_io_service_client_) {
        ready = virtual_hid_keyboard_io_service_client_->get_virtual_hid_keyboard_ready();
      }

      return ready.value_or(false);
    }

    // This method is executed in the dispatcher thread.
    bool virtual_hid_pointing_ready() const {
      std::optional<bool> ready;

      if (virtual_hid_pointing_io_service_client_) {
        ready = virtual_hid_pointing_io_service_client_->get_virtual_hid_pointing_ready();
      }

      return ready.value_or(false);
    }

    void append_response(std::vector<uint8_t>& buffer,
                         pqrs::karabiner::driverkit::virtual_hid_device_service::response response,
                         bool value) const {
      buffer.insert(buffer.end(), {
                                      std::to_underlying(response),
                                      static_cast<uint8_t>(value),
                                  });
    }

    // This method is executed in the dispatcher thread.
    void check_status_changed() {
      auto response = make_response();

      if (last_response_ != response) {
        last_response_ = response;
        if (status_handler_) {
          status_handler_(response);
        }
      }
    }

    std::string log_label_;
    const std::function<void(const std::vector<uint8_t>&)> status_handler_;

    std::shared_ptr<io_service_client> no_virtual_devices_io_service_client_;

    std::shared_ptr<io_service_client> virtual_hid_keyboard_io_service_client_;
    std::shared_ptr<io_service_client> virtual_hid_pointing_io_service_client_;
    std::optional<std::vector<uint8_t>> last_response_;

    // virtual_hid_keyboard
    bool virtual_hid_keyboard_enabled_{false};
    pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters virtual_hid_keyboard_parameters_;

    // virtual_hid_pointing
    bool virtual_hid_pointing_enabled_{false};

    // Construct after potentially throwing members; destruction requires detach.
    pqrs::dispatcher::extra::timer ready_timer_{*this};
    pqrs::dispatcher::extra::debounced_task virtual_hid_keyboard_retry_task_{*this};
    pqrs::dispatcher::extra::debounced_task virtual_hid_pointing_retry_task_{*this};
  };

  template <typename GetIoServiceClient>
  void post_report(pqrs::unix_domain_stream::peer_id peer_id,
                   std::shared_ptr<const std::vector<uint8_t>> buffer,
                   size_t report_offset,
                   pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                   const char* report_name,
                   size_t expected_size,
                   GetIoServiceClient get_io_service_client) const {
    require_dispatcher_thread(__func__);

    if (!buffer ||
        report_offset > buffer->size()) {
      logger::get_logger()->warn(fmt::format("{0}: buffer range error",
                                             __func__));
      return;
    }

    auto report_size = buffer->size() - report_offset;
    if (expected_size != report_size) {
      logger::get_logger()->warn(fmt::format("{0}: buffer size error",
                                             __func__));
      return;
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      if (auto client = get_io_service_client(*(it->second))) {
        client->async_post_report(user_client_method,
                                  std::move(buffer),
                                  report_offset,
                                  report_name);
      }
    }
  }

  std::unordered_map<pqrs::unix_domain_stream::peer_id, std::unique_ptr<client_entry>> client_entries_;
};
