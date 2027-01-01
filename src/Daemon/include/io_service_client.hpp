#pragma once

#include "logger.hpp"
#include "version.hpp"
#include <IOKit/IOKitLib.h>
#include <array>
#include <expected>
#include <functional>
#include <future>
#include <gsl/gsl>
#include <memory>
#include <optional>
#include <os/log.h>
#include <pqrs/cf/cf_ptr.hpp>
#include <pqrs/dispatcher.hpp>
#include <pqrs/hid.hpp>
#include <pqrs/karabiner/driverkit/client_protocol_version.hpp>
#include <pqrs/karabiner/driverkit/driver_version.hpp>
#include <pqrs/karabiner/driverkit/virtual_hid_device_driver.hpp>
#include <pqrs/karabiner/driverkit/virtual_hid_device_service.hpp>
#include <pqrs/osx/iokit_object_ptr.hpp>
#include <pqrs/osx/iokit_return.hpp>
#include <pqrs/osx/iokit_service_monitor.hpp>
#include <string_view>
#include <utility>
#include <vector>

class io_service_client final : public pqrs::dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    std::function<void(io_service_client&)> opened;
    std::function<void()> closed;
    std::function<void()> state_changed;
  };

  // Methods

  using make_error = pqrs::osx::iokit_service_monitor::make_error;

  [[nodiscard]] static std::string_view make_error_message(make_error error) noexcept {
    return pqrs::osx::iokit_service_monitor::make_error_message(error);
  }

  struct make_parameters final {
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    std::string log_label;
    std::string service_name{"org_pqrs_Karabiner_DriverKit_VirtualHIDDeviceRoot"};
    io_service_client::handlers handlers{};
  };

  // Install handlers before starting service monitoring. Native matching and
  // reconnection remain asynchronous. Wait for local setup and return its error.
  // Keep the dispatcher and shared IOKit run loop alive until destruction ends.
  // Create and assign on the dispatcher when handlers reference the owner.
  // Allocation failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<io_service_client>, make_error> make(make_parameters parameters) {
    if (parameters.service_name.empty() || parameters.service_name.find('\0') != std::string::npos) {
      return std::unexpected(make_error::invalid_matching_dictionary);
    }
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto result = std::unique_ptr<io_service_client>(new io_service_client(dispatcher,
                                                                           std::move(parameters)));
    if (!result->attached()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    if (result->dispatcher_thread()) {
      if (auto started = result->start(); !started) {
        return std::unexpected(started.error());
      }
    } else {
      auto task = std::make_shared<std::packaged_task<std::expected<void, make_error>()>>(
          [state = result.get()] {
            return state->start();
          });
      auto ready = task->get_future();
      if (!result->enqueue_to_dispatcher([task] {
            (*task)();
          })) {
        return std::unexpected(make_error::dispatcher_unavailable);
      }
      if (auto started = ready.get(); !started) {
        return std::unexpected(started.error());
      }
    }
    return result;
  }

  ~io_service_client() override {
    detach_from_dispatcher([this] {
      if (auto matched_service = matched_services_.find_opened()) {
        close_connection(matched_service->get_registry_entry_id());
      }

      service_monitor_ = nullptr;
    });
  }

  bool driver_activated() const {
    auto service = pqrs::osx::adopt_iokit_object_ptr(
        IOServiceGetMatchingService(type_safe::get(pqrs::osx::iokit_mach_port::null),
                                    IOServiceNameMatching(service_name_.c_str())));
    return static_cast<bool>(service);
  }

  bool driver_connected() const {
    std::lock_guard<std::mutex> lock(driver_version_mutex_);

    return driver_version_ != std::nullopt;
  }

  bool driver_version_mismatched() const {
    std::lock_guard<std::mutex> lock(driver_version_mutex_);

    // Return false until driver is loaded to avoid treating it as unmatched at startup.
    if (driver_version_ == std::nullopt) {
      return false;
    }

    if (driver_version_ == pqrs::karabiner::driverkit::driver_version::embedded_driver_version) {
      return false;
    }

    auto message = fmt::format("{0} driver_version_ is mismatched: Karabiner-VirtualHIDDevice-Daemon expected: {1}, actual dext: {2}",
                               log_label_,
                               type_safe::get(pqrs::karabiner::driverkit::driver_version::embedded_driver_version),
                               type_safe::get(*driver_version_));
    if (driver_version_mismatched_log_message_ != message) {
      driver_version_mismatched_log_message_ = message;
      logger::get_logger()->warn(message);
    }

    return true;
  }

  std::optional<bool> get_virtual_hid_keyboard_ready() const {
    if (!driver_connected() ||
        driver_version_mismatched()) {
      return std::nullopt;
    }

    {
      std::lock_guard<std::mutex> lock(virtual_hid_keyboard_ready_mutex_);

      return virtual_hid_keyboard_ready_;
    }
  }

  std::optional<bool> get_virtual_hid_pointing_ready() const {
    if (!driver_connected() ||
        driver_version_mismatched()) {
      return std::nullopt;
    }

    {
      std::lock_guard<std::mutex> lock(virtual_hid_pointing_ready_mutex_);

      return virtual_hid_pointing_ready_;
    }
  }

  void async_virtual_hid_keyboard_initialize(const pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters& parameters) const {
    enqueue_to_dispatcher([this, parameters] {
      std::array<uint64_t, 3> input = {
          type_safe::get(parameters.get_vendor_id()),
          type_safe::get(parameters.get_product_id()),
          type_safe::get(parameters.get_country_code()),
      };

      auto result = call_scalar_method(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::virtual_hid_keyboard_initialize,
                                       input.data(),
                                       input.size());

      if (!result) {
        logger::get_logger()->error("{0} virtual_hid_keyboard_initialize error: {1}",
                                    log_label_,
                                    result.to_string());
      }
    });
  }

  void async_virtual_hid_keyboard_ready() {
    enqueue_to_dispatcher([this] {
      enqueue_to_dispatcher([this,
                             ready = call_ready(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::virtual_hid_keyboard_ready)] {
        set_virtual_hid_keyboard_ready(ready);
      });
    });
  }

  void async_virtual_hid_keyboard_reset() const {
    enqueue_to_dispatcher([this] {
      auto result = call(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::virtual_hid_keyboard_reset);

      if (!result) {
        logger::get_logger()->error("{0} virtual_hid_keyboard_reset error: {1}",
                                    log_label_,
                                    result.to_string());
      }
    });
  }

  void async_virtual_hid_pointing_initialize() const {
    enqueue_to_dispatcher([this] {
      auto result = call(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::virtual_hid_pointing_initialize);

      if (!result) {
        logger::get_logger()->error("{0} virtual_hid_pointing_initialize error: {1}",
                                    log_label_,
                                    result.to_string());
      }
    });
  }

  void async_virtual_hid_pointing_ready() {
    enqueue_to_dispatcher([this] {
      enqueue_to_dispatcher([this,
                             ready = call_ready(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::virtual_hid_pointing_ready)] {
        set_virtual_hid_pointing_ready(ready);
      });
    });
  }

  void async_virtual_hid_pointing_reset() const {
    enqueue_to_dispatcher([this] {
      auto result = call(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::virtual_hid_pointing_reset);

      if (!result) {
        logger::get_logger()->error("{0} virtual_hid_pointing_reset error: {1}",
                                    log_label_,
                                    result.to_string());
      }
    });
  }

  void async_post_report(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                         std::shared_ptr<const std::vector<uint8_t>> report_buffer,
                         size_t report_offset,
                         const char* report_name) const {
    enqueue_to_dispatcher([this, user_client_method, report_buffer, report_offset, report_name] {
      if (!report_buffer ||
          report_offset > report_buffer->size()) {
        logger::get_logger()->error("{0} async_post_report invalid buffer",
                                    log_label_);
        return;
      }

      auto report_size = report_buffer->size() - report_offset;

      auto result = post_report(user_client_method,
                                report_buffer->data() + report_offset,
                                report_size);

      if (!result) {
        logger::get_logger()->error("{0} {1} error: {2}",
                                    log_label_,
                                    report_name,
                                    result.to_string());
      }
    });
  }

private:
  io_service_client(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher, make_parameters parameters)
      : dispatcher_client(std::move(dispatcher)),
        callbacks_(std::make_shared<const handlers>(std::move(parameters.handlers))),
        log_label_(std::move(parameters.log_label)),
        service_name_(std::move(parameters.service_name)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  // Run on the dispatcher before any service notification can be delivered.
  [[nodiscard]] std::expected<void, make_error> start() {
    auto matching_dictionary = pqrs::cf::adopt_cf_ptr(IOServiceNameMatching(service_name_.c_str()));
    if (!matching_dictionary) {
      return std::unexpected(make_error::invalid_matching_dictionary);
    }
    auto result = pqrs::osx::iokit_service_monitor::make({
        .dispatcher = weak_dispatcher_,
        .matching_dictionary = *matching_dictionary,
        .handlers = {
            .service_matched = [this](auto&& registry_entry_id,
                                      auto&& service_ptr) {
              logger::get_logger()->debug("{0} iokit_service_monitor::service_matched",
                                          log_label_);

              matched_services_.insert(registry_entry_id,
                                       service_ptr);

              open_connection();

              enqueue_to_dispatcher([this] {
                notify<&handlers::state_changed>();
              });
            },
            .service_terminated = [this](auto&& registry_entry_id) {
              logger::get_logger()->debug("{0} iokit_service_monitor::service_terminated",
                                          log_label_);

              close_connection(registry_entry_id);

              matched_services_.erase(registry_entry_id);

              // If the alive connection is closed by `close_connection`,
              // we attempt to connect to the next available service.
              open_connection();

              enqueue_to_dispatcher([this] {
                notify<&handlers::state_changed>();
              });
            },
            .error_occurred = [this](auto&& message,
                                     auto&& kern_return) {
              logger::get_logger()->error("{0} iokit_service_monitor {1} {2}",
                                          log_label_,
                                          message,
                                          kern_return);
            },
        },
    });
    if (!result) {
      return std::unexpected(result.error());
    }
    service_monitor_ = std::move(*result);
    return {};
  }

  template <auto Member, typename... Args>
  void notify(Args&&... args) {
    auto callbacks = callbacks_;
    if (const auto& callback = (*callbacks).*Member) {
      callback(std::forward<Args>(args)...);
    }
  }

  const pqrs::not_null_shared_ptr_t<const handlers> callbacks_;

  class matched_service final {
  public:
    matched_service(pqrs::osx::iokit_registry_entry_id::value_t registry_entry_id,
                    pqrs::osx::iokit_object_ptr service)
        : registry_entry_id_(registry_entry_id),
          service_(service) {
    }

    pqrs::osx::iokit_registry_entry_id::value_t get_registry_entry_id() const {
      return registry_entry_id_;
    }

    pqrs::osx::iokit_object_ptr get_service() const {
      return service_;
    }

    bool get_opened() const {
      return opened_;
    }

    void set_opened(bool value) {
      opened_ = value;
    }

    bool get_invalidated() const {
      return invalidated_;
    }

    void set_invalidated(bool value) {
      invalidated_ = value;
    }

  private:
    pqrs::osx::iokit_registry_entry_id::value_t registry_entry_id_;
    pqrs::osx::iokit_object_ptr service_;
    bool opened_{false};
    // `invalidated_` is set to true if the driver version cannot be retrieved.
    bool invalidated_{false};
  };

  class matched_services final {
  public:
    void insert(pqrs::osx::iokit_registry_entry_id::value_t registry_entry_id,
                pqrs::osx::iokit_object_ptr service) {
      if (std::ranges::any_of(services_,
                              [registry_entry_id](const auto& s) {
                                return s->get_registry_entry_id() == registry_entry_id;
                              })) {
        return;
      }

      services_.push_back(std::make_shared<matched_service>(registry_entry_id,
                                                            service));
    }

    void erase(pqrs::osx::iokit_registry_entry_id::value_t registry_entry_id) {
      std::erase_if(services_,
                    [registry_entry_id](const auto& s) {
                      return s->get_registry_entry_id() == registry_entry_id;
                    });
    }

    const std::vector<pqrs::not_null_shared_ptr_t<matched_service>>& get_services() const {
      return services_;
    }

    std::shared_ptr<matched_service> find(pqrs::osx::iokit_registry_entry_id::value_t registry_entry_id) const {
      if (auto it = std::ranges::find_if(services_,
                                         [registry_entry_id](const auto& s) {
                                           return s->get_registry_entry_id() == registry_entry_id;
                                         });
          it != services_.end()) {
        return *it;
      }

      return nullptr;
    }

    std::shared_ptr<matched_service> find_opened() const {
      if (auto it = std::ranges::find_if(services_,
                                         [](const auto& s) {
                                           return s->get_opened();
                                         });
          it != services_.end()) {
        return *it;
      }

      return nullptr;
    }

  private:
    std::vector<pqrs::not_null_shared_ptr_t<matched_service>> services_;
  };

  // This method is executed in the dispatcher thread.
  void set_driver_version(std::optional<pqrs::karabiner::driverkit::driver_version::value_t> value) {
    std::lock_guard<std::mutex> lock(driver_version_mutex_);

    if (driver_version_ != value) {
      driver_version_ = value;

      if (value) {
        logger::get_logger()->debug(
            "{0} driver_version_ is changed: {1}",
            log_label_,
            type_safe::get(*value));
      } else {
        logger::get_logger()->debug(
            "{0} driver_version_ is changed: std::nullopt",
            log_label_);
      }

      enqueue_to_dispatcher([this] {
        notify<&handlers::state_changed>();
      });
    }
  }

  // This method is executed in the dispatcher thread.
  void set_virtual_hid_keyboard_ready(std::optional<bool> value) {
    std::lock_guard<std::mutex> lock(virtual_hid_keyboard_ready_mutex_);

    if (virtual_hid_keyboard_ready_ != value) {
      virtual_hid_keyboard_ready_ = value;

      logger::get_logger()->debug(
          "{0} virtual_hid_keyboard_ready_ is changed: {1}",
          log_label_,
          value ? (*value ? "true" : "false") : "std::nullopt");

      enqueue_to_dispatcher([this] {
        notify<&handlers::state_changed>();
      });
    }
  }

  // This method is executed in the dispatcher thread.
  void set_virtual_hid_pointing_ready(std::optional<bool> value) {
    std::lock_guard<std::mutex> lock(virtual_hid_pointing_ready_mutex_);

    if (virtual_hid_pointing_ready_ != value) {
      virtual_hid_pointing_ready_ = value;

      logger::get_logger()->debug(
          "{0} virtual_hid_pointing_ready_ is changed: {1}",
          log_label_,
          value ? (*value ? "true" : "false") : "std::nullopt");

      enqueue_to_dispatcher([this] {
        notify<&handlers::state_changed>();
      });
    }
  }

  // This method is executed in the dispatcher thread.
  void open_connection() {
    if (connection_) {
      return;
    }

    set_driver_version(std::nullopt);
    set_virtual_hid_keyboard_ready(std::nullopt);
    set_virtual_hid_pointing_ready(std::nullopt);

    for (const auto& matched_service : matched_services_.get_services()) {
      if (matched_service->get_invalidated()) {
        continue;
      }

      io_connect_t new_connection;
      pqrs::osx::iokit_return result = IOServiceOpen(*(matched_service->get_service()),
                                                     mach_task_self(),
                                                     0,
                                                     &new_connection);

      if (!result) {
        logger::get_logger()->error("{0} io_service_client IOServiceOpen error: {1}",
                                    log_label_,
                                    result.to_string());
        continue;
      }

      //
      // Check driver version
      //

      auto driver_version = call_driver_version(new_connection);
      set_driver_version(driver_version);
      if (!driver_version) {
        logger::get_logger()->error("{0} io_service_client failed to get driver_version",
                                    log_label_);
        IOServiceClose(new_connection);
        matched_service->set_invalidated(true);
        continue;
      }

      connection_ = pqrs::osx::iokit_object_ptr(new_connection);
      matched_service->set_opened(true);

      enqueue_to_dispatcher([this] {
        notify<&handlers::opened>(*this);
      });

      break;
    }
  }

  // This method is executed in the dispatcher thread.
  void close_connection(pqrs::osx::iokit_registry_entry_id::value_t registry_entry_id) {
    // If no connection is open for the given registry_entry_id, do nothing.
    auto matched_service = matched_services_.find(registry_entry_id);
    if (!matched_service ||
        !matched_service->get_opened()) {
      return;
    }
    matched_service->set_opened(false);

    if (!connection_) {
      return;
    }

    IOServiceClose(*connection_);
    connection_.reset();

    enqueue_to_dispatcher([this] {
      notify<&handlers::closed>();
    });

    set_driver_version(std::nullopt);
    set_virtual_hid_keyboard_ready(std::nullopt);
    set_virtual_hid_pointing_ready(std::nullopt);
  }

  // This method is executed in the dispatcher thread.
  std::optional<pqrs::karabiner::driverkit::driver_version::value_t> call_driver_version(io_connect_t connection) const {
    if (!connection) {
      return std::nullopt;
    }

    // Do not call `driver_connected()` here.
    // Do not call `driver_version_mismatched()` here.

    uint64_t output[1] = {0};
    uint32_t output_count = 1;
    auto kr = IOConnectCallScalarMethod(connection,
                                        static_cast<uint32_t>(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method::driver_version),
                                        nullptr,
                                        0,
                                        output,
                                        &output_count);

    if (kr != kIOReturnSuccess) {
      return std::nullopt;
    }

    return pqrs::karabiner::driverkit::driver_version::value_t(output[0]);
  }

  // This method is executed in the dispatcher thread.
  pqrs::osx::iokit_return call(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method) const {
    if (!connection_) {
      return kIOReturnNotOpen;
    }

    if (!driver_connected() ||
        driver_version_mismatched()) {
      return kIOReturnError;
    }

    return IOConnectCallStructMethod(*connection_,
                                     static_cast<uint32_t>(user_client_method),
                                     nullptr,
                                     0,
                                     nullptr,
                                     0);
  }

  // This method is executed in the dispatcher thread.
  pqrs::osx::iokit_return call_scalar_method(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                                             const uint64_t* input,
                                             uint32_t input_count) const {
    if (!connection_) {
      return kIOReturnNotOpen;
    }

    if (!driver_connected() ||
        driver_version_mismatched()) {
      return kIOReturnError;
    }

    return IOConnectCallScalarMethod(*connection_,
                                     static_cast<uint32_t>(user_client_method),
                                     input,
                                     input_count,
                                     nullptr,
                                     0);
  }

  // This method is executed in the dispatcher thread.
  std::optional<bool> call_ready(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method) const {
    if (!connection_) {
      return std::nullopt;
    }

    if (!driver_connected() ||
        driver_version_mismatched()) {
      return std::nullopt;
    }

    uint64_t output[1] = {0};
    uint32_t output_count = 1;
    auto kr = IOConnectCallScalarMethod(*connection_,
                                        static_cast<uint32_t>(user_client_method),
                                        nullptr,
                                        0,
                                        output,
                                        &output_count);

    if (kr != kIOReturnSuccess) {
      return std::nullopt;
    }

    return static_cast<bool>(output[0]);
  }

  // This method is executed in the dispatcher thread.
  pqrs::osx::iokit_return post_report(pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                                      const void* report,
                                      size_t report_size) const {
    if (!connection_) {
      return kIOReturnNotOpen;
    }

    if (!driver_connected() ||
        driver_version_mismatched()) {
      return kIOReturnError;
    }

    return IOConnectCallStructMethod(*connection_,
                                     static_cast<uint32_t>(user_client_method),
                                     report,
                                     report_size,
                                     nullptr,
                                     0);
  }

  std::string log_label_;
  std::string service_name_;
  std::unique_ptr<pqrs::osx::iokit_service_monitor> service_monitor_;
  matched_services matched_services_;
  pqrs::osx::iokit_object_ptr connection_;

  mutable std::mutex driver_version_mutex_;
  std::optional<pqrs::karabiner::driverkit::driver_version::value_t> driver_version_;
  // Remember last log message in order to suppress duplicated messages.
  mutable std::string driver_version_mismatched_log_message_;

  mutable std::mutex virtual_hid_keyboard_ready_mutex_;
  std::optional<bool> virtual_hid_keyboard_ready_;

  mutable std::mutex virtual_hid_pointing_ready_mutex_;
  std::optional<bool> virtual_hid_pointing_ready_;
};
