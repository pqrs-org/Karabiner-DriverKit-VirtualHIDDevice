#pragma once

#include "logger.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <pqrs/dispatcher.hpp>
#include <pqrs/karabiner/driverkit/virtual_hid_device_service.hpp>
#include <pqrs/signal_slot/scoped_connection.hpp>
#include <pqrs/signal_slot/signal.hpp>
#include <pqrs/unix_domain_stream.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

class virtual_hid_device_service_clients_manager final : public pqrs::dispatcher::extra::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::extra::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  pqrs::signal_slot::signal<void(pqrs::unix_domain_stream::peer_id, const std::vector<uint8_t>&)> status_changed;

  virtual_hid_device_service_clients_manager(std::weak_ptr<pqrs::dispatcher::dispatcher> weak_dispatcher,
                                             pqrs::not_null_shared_ptr_t<pqrs::cf::run_loop_thread> run_loop_thread)
      : dispatcher_client(weak_dispatcher),
        run_loop_thread_(run_loop_thread) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  ~virtual_hid_device_service_clients_manager() override {
    detach_from_dispatcher([this] {
      client_entries_.clear();
    });
  }

  // This method needs to be called in the dispatcher thread.
  void create_client(pqrs::unix_domain_stream::peer_id peer_id) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    auto log_label = fmt::format("peer_id:{0}", peer_id);

    if (client_entries_.contains(peer_id)) {
      logger::get_logger()->debug(
          "{0} client already exists",
          log_label);
      return;
    }

    auto entry = std::make_unique<client_entry>(
        weak_dispatcher_,
        run_loop_thread_,
        log_label,
        [this, peer_id](const auto& response) {
          status_changed(peer_id,
                         response);
        });

    client_entries_[peer_id] = std::move(entry);

    logger::get_logger()->debug("{0} virtual_hid_device_service_clients_manager client is added (size: {1})",
                                log_label,
                                client_entries_.size());
  }

  // This method needs to be called in the dispatcher thread.
  void async_check_status_changed(pqrs::unix_domain_stream::peer_id peer_id) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->async_check_status_changed();
    }
  }

  // This method needs to be called in the dispatcher thread.
  void erase_client(pqrs::unix_domain_stream::peer_id peer_id) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    auto log_label = fmt::format("peer_id:{0}", peer_id);

    client_entries_.erase(peer_id);

    logger::get_logger()->debug("{0} virtual_hid_device_service_clients_manager client is removed (size: {1})",
                                log_label,
                                client_entries_.size());
  }

  void initialize_keyboard(pqrs::unix_domain_stream::peer_id peer_id,
                           const pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters& parameters) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->initialize_keyboard(parameters);
    }
  }

  void terminate_keyboard(pqrs::unix_domain_stream::peer_id peer_id) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->terminate_keyboard();
    }
  }

  void initialize_pointing(pqrs::unix_domain_stream::peer_id peer_id) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->initialize_pointing();
    }
  }

  void terminate_pointing(pqrs::unix_domain_stream::peer_id peer_id) {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      it->second->terminate_pointing();
    }
  }

  // This method needs to be called in the dispatcher thread.
  void virtual_hid_keyboard_reset(pqrs::unix_domain_stream::peer_id peer_id) const {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      if (auto client = it->second->get_virtual_hid_keyboard_io_service_client()) {
        client->async_virtual_hid_keyboard_reset();
      }
    }
  }

  // This method needs to be called in the dispatcher thread.
  void virtual_hid_pointing_reset(pqrs::unix_domain_stream::peer_id peer_id) const {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (auto it = client_entries_.find(peer_id);
        it != client_entries_.end()) {
      if (auto client = it->second->get_virtual_hid_pointing_io_service_client()) {
        client->async_virtual_hid_pointing_reset();
      }
    }
  }

  // This method needs to be called in the dispatcher thread.
  std::vector<uint8_t> make_response(pqrs::unix_domain_stream::peer_id peer_id) const {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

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
  class client_entry final : public pqrs::dispatcher::extra::dispatcher_client {
  private:
    // Keep the guard first so member initialization failures also detach.
    pqrs::dispatcher::extra::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

  public:
    client_entry(std::weak_ptr<pqrs::dispatcher::dispatcher> weak_dispatcher,
                 pqrs::not_null_shared_ptr_t<pqrs::cf::run_loop_thread> run_loop_thread,
                 const std::string& log_label,
                 std::function<void(const std::vector<uint8_t>&)> status_handler)
        : dispatcher_client(weak_dispatcher),
          run_loop_thread_(run_loop_thread),
          log_label_(log_label) {
      dispatcher_client_constructor_exception_guard_.initialize(
          [&] {
            status_connection_ = status_changed_.connect(std::move(status_handler));

            no_virtual_devices_io_service_client_ = std::make_shared<io_service_client>(weak_dispatcher_,
                                                                                        run_loop_thread_,
                                                                                        log_label);

            no_virtual_devices_state_connection_ = no_virtual_devices_io_service_client_->state_changed.connect([this] {
              check_status_changed();
            });

            no_virtual_devices_io_service_client_->async_start();

            ready_timer_.start(
                [this] {
                  //
                  // Query `ready` state to driver
                  //

                  if (auto client = virtual_hid_keyboard_io_service_client_.client) {
                    client->async_virtual_hid_keyboard_ready();
                  }
                  if (auto client = virtual_hid_pointing_io_service_client_.client) {
                    client->async_virtual_hid_pointing_ready();
                  }
                },
                std::chrono::milliseconds(1000));
          },
          [this] {
            cleanup();
          });
    }

    ~client_entry() override {
      detach_from_dispatcher([this] {
        cleanup();
      });
    }

    std::shared_ptr<io_service_client> get_virtual_hid_keyboard_io_service_client() const {
      return virtual_hid_keyboard_io_service_client_.client;
    }

    std::shared_ptr<io_service_client> get_virtual_hid_pointing_io_service_client() const {
      return virtual_hid_pointing_io_service_client_.client;
    }

    //
    // virtual_hid_keyboard_io_service_client_
    //

    void initialize_keyboard(const pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters& parameters) {
      enqueue_to_dispatcher([this, parameters] {
        // Destroy virtual_hid_keyboard_io_service_client_ if parameters is changed.
        if (virtual_hid_keyboard_io_service_client_.client &&
            virtual_hid_keyboard_parameters_ != parameters) {
          logger::get_logger()->debug("destroy virtual_hid_keyboard_io_service_client_ due to parameter changes");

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

        ++virtual_hid_keyboard_client_generation_id_;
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

        ++virtual_hid_pointing_client_generation_id_;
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
              std::pair{response::driver_activated, no_virtual_devices_io_service_client_->driver_activated()},
              std::pair{response::driver_connected, no_virtual_devices_io_service_client_->driver_connected()},
              std::pair{response::driver_version_mismatched, no_virtual_devices_io_service_client_->driver_version_mismatched()},
              std::pair{response::virtual_hid_keyboard_ready, virtual_hid_keyboard_ready()},
              std::pair{response::virtual_hid_pointing_ready, virtual_hid_pointing_ready()},
          },
          [this, &buffer](const auto& pair) {
            append_response(buffer,
                            pair.first,
                            pair.second);
          });

      return buffer;
    }

  private:
    struct subscribed_io_service_client final {
      std::shared_ptr<io_service_client> client;
      pqrs::signal_slot::scoped_connection state_connection;
      pqrs::signal_slot::scoped_connection opened_connection;

      void reset() noexcept {
        opened_connection.reset();
        state_connection.reset();
        client.reset();
      }
    };

    // This method is executed in the dispatcher thread after detaching.
    void cleanup() noexcept {
      status_connection_.reset();
      no_virtual_devices_state_connection_.reset();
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
        if (!virtual_hid_keyboard_ready() &&
            !virtual_hid_keyboard_io_service_client_.client) {
          create_virtual_hid_keyboard_client();
        }
      } else {
        virtual_hid_keyboard_io_service_client_.reset();
      }

      //
      // Setup virtual_hid_pointing
      //

      if (virtual_hid_pointing_enabled_) {
        if (!virtual_hid_pointing_ready() &&
            !virtual_hid_pointing_io_service_client_.client) {
          create_virtual_hid_pointing_client();
        }
      } else {
        virtual_hid_pointing_io_service_client_.reset();
      }
    }

    // This method is executed in the dispatcher thread.
    void create_virtual_hid_keyboard_client() {
      create_virtual_hid_client(
          virtual_hid_keyboard_io_service_client_,
          virtual_hid_keyboard_client_generation_id_,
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
          virtual_hid_pointing_client_generation_id_,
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
    void create_virtual_hid_client(subscribed_io_service_client& subscription,
                                   int& client_generation_id,
                                   InitializeClient initialize_client,
                                   IsEnabled is_enabled,
                                   IsReady is_ready,
                                   const char* recreate_log_message) {
      ++client_generation_id;

      auto client = std::make_shared<io_service_client>(weak_dispatcher_,
                                                        run_loop_thread_,
                                                        log_label_);
      auto state_connection = client->state_changed.connect([this] {
        check_status_changed();
      });
      auto opened_connection = client->opened.connect([weak_client = std::weak_ptr<io_service_client>(client),
                                                       initialize_client] {
        if (auto client = weak_client.lock()) {
          initialize_client(client);
        }
      });

      client->async_start();

      subscription.client = std::move(client);
      subscription.state_connection = std::move(state_connection);
      subscription.opened_connection = std::move(opened_connection);

      enqueue_to_dispatcher(
          [this,
           subscription_ptr = &subscription,
           client_generation_id_ptr = &client_generation_id,
           generation_id = client_generation_id,
           is_enabled,
           is_ready,
           recreate_log_message] {
            if (generation_id != *client_generation_id_ptr) {
              return;
            }

            if (is_enabled() &&
                !is_ready()) {
              logger::get_logger()->debug(recreate_log_message);

              subscription_ptr->reset();
              setup_virtual_hid_devices();
            }
          },
          when_now() + std::chrono::milliseconds(5000));
    }

    // This method is executed in the dispatcher thread.
    bool virtual_hid_keyboard_ready() const {
      std::optional<bool> ready;

      if (virtual_hid_keyboard_io_service_client_.client) {
        ready = virtual_hid_keyboard_io_service_client_.client->get_virtual_hid_keyboard_ready();
      }

      return ready.value_or(false);
    }

    // This method is executed in the dispatcher thread.
    bool virtual_hid_pointing_ready() const {
      std::optional<bool> ready;

      if (virtual_hid_pointing_io_service_client_.client) {
        ready = virtual_hid_pointing_io_service_client_.client->get_virtual_hid_pointing_ready();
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
        status_changed_(response);
      }
    }

    pqrs::not_null_shared_ptr_t<pqrs::cf::run_loop_thread> run_loop_thread_;
    std::string log_label_;
    pqrs::signal_slot::signal<void(const std::vector<uint8_t>&)> status_changed_;
    pqrs::signal_slot::scoped_connection status_connection_;

    std::shared_ptr<io_service_client> no_virtual_devices_io_service_client_;
    pqrs::signal_slot::scoped_connection no_virtual_devices_state_connection_;
    subscribed_io_service_client virtual_hid_keyboard_io_service_client_;
    subscribed_io_service_client virtual_hid_pointing_io_service_client_;
    std::optional<std::vector<uint8_t>> last_response_;

    // virtual_hid_keyboard
    int virtual_hid_keyboard_client_generation_id_{0};
    bool virtual_hid_keyboard_enabled_{false};
    pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters virtual_hid_keyboard_parameters_;

    // virtual_hid_pointing
    int virtual_hid_pointing_client_generation_id_{0};
    bool virtual_hid_pointing_enabled_{false};

    // Construct after potentially throwing members; destruction requires detach.
    pqrs::dispatcher::extra::timer ready_timer_{*this};
  };

  template <typename GetIoServiceClient>
  void post_report(pqrs::unix_domain_stream::peer_id peer_id,
                   std::shared_ptr<const std::vector<uint8_t>> buffer,
                   size_t report_offset,
                   pqrs::karabiner::driverkit::virtual_hid_device_driver::user_client_method user_client_method,
                   const char* report_name,
                   size_t expected_size,
                   GetIoServiceClient get_io_service_client) const {
    if (!dispatcher_thread()) {
      throw std::logic_error(fmt::format("{0} is called in wrong thread", __func__));
    }

    if (!buffer ||
        report_offset > buffer->size()) {
      logger::get_logger()->warn(fmt::format("{0}: buffer range error", __func__));
      return;
    }

    auto report_size = buffer->size() - report_offset;
    if (expected_size != report_size) {
      logger::get_logger()->warn(fmt::format("{0}: buffer size error", __func__));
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

  pqrs::not_null_shared_ptr_t<pqrs::cf::run_loop_thread> run_loop_thread_;
  std::unordered_map<pqrs::unix_domain_stream::peer_id, std::unique_ptr<client_entry>> client_entries_;
};
