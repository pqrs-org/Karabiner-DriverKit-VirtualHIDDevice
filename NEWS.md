# Changelog

## Karabiner-DriverKit-VirtualHIDDevice 10.0.0

- 📅 Release date
    - Dec 30, 2026
- ⚠️ Breaking changes
    - C++ clients now use `client::make(make_parameters)` with a dispatcher and handlers to connect automatically and return creation errors through `std::expected`. Removed the public constructor, `connect()`, `async_start()`, and `async_stop()`.
    - C++ clients must now be destroyed outside their notification handlers.
- ⚡️ Improvements
    - Improved daemon initialization error handling.
    - Fixed rapid retries when preparing the daemon's socket directory fails.
    - Updated dependent vendor code:
        - pqrs::osx::iokit_service_monitor v12.0.0
        - pqrs::spdlog v7.0.0
        - pqrs::unix_domain_stream v12.0.0

## Karabiner-DriverKit-VirtualHIDDevice 9.2.0

- 📅 Release date
    - Dec 25, 2026
- ⚡️ Improvements
    - Improved client and daemon connection handling and shutdown reliability.
    - Improved driver service monitoring reliability.
    - Updated dependent vendor code:
        - asio 1.40.0
        - pqrs::cf::run_loop_thread v5.0.0
        - pqrs::dispatcher v4.2.0
        - pqrs::osx::iokit_service_monitor v10.0.0
        - pqrs::unix_domain_stream v10.0.0

## Karabiner-DriverKit-VirtualHIDDevice 9.1.0

- 📅 Release date
    - Dec 19, 2026
- ⚡️ Improvements
    - Made C++ client and daemon cleanup more robust by explicitly releasing subscriptions and transports before destroying the members they may access.
    - Updated service monitoring to use the shared run loop thread and handle monitor creation failures.
    - Replaced XcodeGen and CMake projects with `.xcproj` projects for the apps, examples, and tests.
    - Updated dependent vendor code:
        - pqrs::dispatcher v4.1.0
        - pqrs::osx::iokit_service_monitor v9.0.0
        - pqrs::signal_slot v2.0.1
        - pqrs::spdlog v6.0.0
        - pqrs::unix_domain_stream v9.0.0

## Karabiner-DriverKit-VirtualHIDDevice 9.0.0

- 📅 Release date
    - Dec 11, 2026
- ⚠️ Breaking changes
    - The C++ client now registers callbacks through `client::connect(handlers)`.
      Replace individual signal subscriptions with a call to `connect` and keep the returned connection for as long as you need callbacks.
      See the [C++ client example](examples/virtual-hid-device-service-client/src/main.cpp) for the updated usage.
- ⚡️ Improvements
    - Bounded the number of queued messages and pending requests on the local connection between the client and daemon.
    - Improved disconnect handling so callbacks from an ended session cannot update the current session's device state.
    - Switched to vendor-package-manager for refreshing vendored dependencies.
      See [Refreshing vendored dependencies](README.md#refreshing-vendored-dependencies).
    - Replaced `nod` with pqrs::signal_slot.
    - Updated dependent vendor code:
        - pqrs::hid v3.6.0
        - pqrs::json v2.0.0
        - pqrs::osx::iokit_service_monitor v7.0.0
        - pqrs::osx::iokit_types v6.5.0
        - pqrs::spdlog v5.0.0
        - pqrs::unix_domain_stream v8.0.0

## Karabiner-DriverKit-VirtualHIDDevice 8.9.0

- 📅 Release date
    - Nov 23, 2026
- ⚡️ Improvements
    - Improved process cleanup during installation and uninstallation by using `SIGKILL`.

## Karabiner-DriverKit-VirtualHIDDevice 8.8.0

- 📅 Release date
    - Nov 8, 2026
- ⚡️ Improvements
    - Improved autorelease pool handling in the virtual HID device service daemon.
    - Migrated the app icon to the Icon Composer format.
    - Updated dependent vendor code:
        - asio 1.39.0
        - pqrs::cf::run_loop_thread v4.0.0
        - pqrs::dispatcher v2.23.0
        - pqrs::hash v2.2.0
        - pqrs::osx::autorelease_pool v1.1.0

## Karabiner-DriverKit-VirtualHIDDevice 8.7.0

- 📅 Release date
    - Oct 24, 2026
- ⚡️ Improvements
    - Improved client behavior during service disconnections by discarding transient input reports and suppressing per-report connection errors.
    - Simplified C++ member initialization by using default member initializers.
    - Updated dependent vendor code:
        - pqrs::cf::cf_ptr v2.4.0
        - pqrs::dispatcher v2.22.0
        - pqrs::hid v3.4.0
        - pqrs::osx::iokit_iterator v1.3.0
        - pqrs::osx::iokit_registry_entry v3.2.0
        - pqrs::osx::iokit_service_monitor v6.5.0
        - pqrs::spdlog v3.4.0
        - pqrs::unix_domain_stream v5.2.0

## Karabiner-DriverKit-VirtualHIDDevice 8.6.0

- 📅 Release date
    - Sep 26, 2026
- ⚡️ Improvements
    - Improved exception safety in the daemon and client library by detaching dispatcher clients when construction fails.
    - Updated the DriverKit deployment target from 20.4 to 22.0 to support building with Xcode 27.
    - Updated dependent vendor code:
        - gsl 5.0.1
        - pqrs::dispatcher v2.19.0
        - pqrs::osx::iokit_service_monitor v6.3.0
        - pqrs::spdlog v3.3.0
        - pqrs::unix_domain_stream v4.2.0

## Karabiner-DriverKit-VirtualHIDDevice 8.5.0

- 📅 Release date
    - Sep 6, 2026
- ⚡️ Improvements
    - Updated dependent vendor code:
        - pqrs::unix_domain_stream v4.1.0

## Karabiner-DriverKit-VirtualHIDDevice 8.4.0

- 📅 Release date
    - Sep 4, 2026
- ⚡️ Improvements
    - Updated dependent vendor code:
        - pqrs::unix_domain_stream v4.0.0

## Karabiner-DriverKit-VirtualHIDDevice 8.3.0

- 📅 Release date
    - Aug 29, 2026
- ⚡️ Improvements
    - Updated dependent vendor code:
        - gsl 5.0.0
        - pqrs::hid v3.2.0
        - pqrs::spdlog v3.2.0
        - pqrs::string v2.3.0

## Karabiner-DriverKit-VirtualHIDDevice 8.2.0

- 📅 Release date
    - Jul 20, 2026
- ⚡️ Improvements
    - Updated dependent vendor code:
        - asio 1.38.2
        - pqrs::unix_domain_stream v3.1.0

## Karabiner-DriverKit-VirtualHIDDevice 8.1.0

- 📅 Release date
    - Jul 19, 2026
- ⚡️ Improvements
    - Relax Unix domain socket timeouts.
    - Updated dependent vendor code:
        - asio 1.38.1

## Karabiner-DriverKit-VirtualHIDDevice 8.0.0

- 📅 Release date
    - Jul 3, 2026
- 💥 Breaking changes
    - Removed `virtual_hid_device_service::request::get_status`, which changes the numeric values of subsequent `request` enum entries.
      Client applications that use `include/pqrs/karabiner/driverkit` must be rebuilt with the updated headers.
    - Removed `virtual_hid_device_service/utility.hpp`.
      Use the corresponding `virtual_hid_device_service::client` signals such as `driver_activated`, `virtual_hid_keyboard_ready`, and `virtual_hid_pointing_ready` instead.
    - Updated `client_protocol_version` from 6 to 7.
- ⚡️ Improvements
    - Reduced verbose log messages.
    - Updated dependent vendor code:
        - pqrs::cf::cf_ptr v2.3.0
        - pqrs::cf::run_loop_thread v3.1.0
        - pqrs::cf::string v2.2.0
        - pqrs::dispatcher v2.16.0
        - pqrs::gsl v1.3.0
        - pqrs::hash v2.1.0
        - pqrs::hid v3.1.0
        - pqrs::json v1.8.0
        - pqrs::osx::iokit_iterator v1.2.0
        - pqrs::osx::iokit_object_ptr v3.2.0
        - pqrs::osx::iokit_service v3.1.0
        - pqrs::osx::iokit_return v1.4.0
        - pqrs::osx::iokit_service_monitor v6.2.0
        - pqrs::osx::iokit_types v6.4.0
        - pqrs::osx::kern_return v1.2.0
        - pqrs::osx::process_info v2.4.0
        - pqrs::spdlog v3.1.0
        - pqrs::string v2.0.0
        - pqrs::thread_wait v2.2.0
        - pqrs::unix_domain_stream v3.0.0

## Karabiner-DriverKit-VirtualHIDDevice 7.3.0

- 📅 Release date
    - Jun 17, 2026
- ⚡️ Improvements
    - Changed the log level of the peer_error_occurred log message to debug.

## Karabiner-DriverKit-VirtualHIDDevice 7.2.0

- 📅 Release date
    - Jun 15, 2026
- ⚡️ Improvements
    - Updated dependent vendor code:
        - pqrs::unix_domain_stream v2.3.0

## Karabiner-DriverKit-VirtualHIDDevice 7.1.0

- 📅 Release date
    - Jun 14, 2026
- ⚡️ Improvements
    - Reduced startup latency by creating virtual HID keyboard and pointing clients immediately when initialization is requested.
    - Improved virtual HID device recreation by checking readiness 5 seconds after client creation instead of using a periodic retry timer.
    - Renamed internal daemon variables for clarity.
    - Updated dependent vendor code:
        - pqrs::unix_domain_stream v2.2.0

## Karabiner-DriverKit-VirtualHIDDevice 7.0.0

- 📅 Release date
    - Jun 13, 2026
- 💥 Breaking changes
    - Changed the IPC backend used by `virtual_hid_device_service` from `pqrs::local_datagram` to `pqrs::unix_domain_stream`.
      If you use `virtual_hid_device_service::client`, update both the daemon and client together.
    - Updated `client_protocol_version` from 5 to 6.
- ⚡️ Improvements
    - Improved `virtual_hid_device_service` communication to use request-response messaging.
    - Consolidated virtual HID device service status responses into a single `get_status` request.
    - Simplified code using C++23 features.
    - Updated dependent vendor code:
        - nemtrif/utf8cpp v4.1.1
        - pqrs::hid v3.0.0
        - pqrs::unix_domain_stream v2.1.0

## Karabiner-DriverKit-VirtualHIDDevice 6.14.0

- 📅 Release date
    - Apr 26, 2026
- ⚡️ Improvements
    - Simplified code using C++23 features.
    - Hardened virtual HID daemon packet handling by improving buffer parsing and avoiding unsafe casts.
    - Updated dependent vendor code.
        - pqrs::cf::run_loop_thread v2.11
        - pqrs::dispatcher v2.15
        - pqrs::local_datagram v10.4
        - pqrs::osx::iokit_service_monitor v6.1.0

## Karabiner-DriverKit-VirtualHIDDevice 6.13.0

- 📅 Release date
    - Apr 24, 2026
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::local_datagram v10.2

## Karabiner-DriverKit-VirtualHIDDevice 6.12.0

- 📅 Release date
    - Mar 26, 2026
- 🐛 Bug Fixes
    - Fixed an issue introduced in v6.11.0 where Karabiner-VirtualHIDDevice-Daemon would crash on macOS 13 with a `Symbol not found: _quick_exit` error.
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::cf::run_loop_thread v2.10

## Karabiner-DriverKit-VirtualHIDDevice 6.11.0

- 📅 Release date
    - Mar 18, 2026
- ⚡️ Improvements
    - Updated dependent vendor code.
        - asio 1.38.0
        - pqrs::cf::run_loop_thread v2.9
        - pqrs::osx::iokit_types v6.3

## Karabiner-DriverKit-VirtualHIDDevice 6.10.0

- 📅 Release date
    - Feb 9, 2026
- ⚡️ Improvements
    - Built with C++23.
    - Updated dependent vendor code.
        - pqrs::dispatcher v2.14
        - pqrs::spdlog v2.4

## Karabiner-DriverKit-VirtualHIDDevice 6.9.0

- 📅 Release date
    - Feb 6, 2026
- ⚡️ Improvements
    - In Karabiner-VirtualHIDDevice-Daemon, if a fatal error prevents the CFRunLoop from starting, the process now exits with EXIT_FAILURE instead of aborting, to avoid generating a crash report.
    - Updated dependent vendor code.
        - pqrs::cf::run_loop_thread v2.8

## Karabiner-DriverKit-VirtualHIDDevice 6.8.0

- 📅 Release date
    - Jan 11, 2026
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::local_datagram v10.1
        - gabime/spdlog v1.17.0
        - nemtrif/utf8cpp v4.0.9

## Karabiner-DriverKit-VirtualHIDDevice 6.7.0

- 📅 Release date
    - Dec 10, 2025
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::hid v2.21.0
        - microsoft/GSL v4.2.1

## Karabiner-DriverKit-VirtualHIDDevice 6.6.0

- 📅 Release date
    - Nov 12, 2025
- ⚡️ Improvements
    - The socket directory used by virtual_hid_device_service will now be automatically recreated if it gets deleted for any reason.

## Karabiner-DriverKit-VirtualHIDDevice 6.5.0

- 📅 Release date
    - Oct 28, 2025
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::local_datagram v10.0
        - spdlog v1.16.0.

## Karabiner-DriverKit-VirtualHIDDevice 6.4.0

- 📅 Release date
    - Oct 11, 2025
- ⚡️ Improvements
    - Updated the icons for macOS 26 Tahoe.
    - When /Applications/.Karabiner-VirtualHIDDevice-Manager.app is launched directly,
      it now opens the Karabiner-Elements settings if available.

## Karabiner-DriverKit-VirtualHIDDevice 6.3.0

- 📅 Release date
    - Sep 27, 2025
- ⚡️ Improvements
    - Used `not_null_shared_ptr_t` in the codebase.
    - Updated dependent vendor code.
        - pqrs::local_datagram v8.0

## Karabiner-DriverKit-VirtualHIDDevice 6.2.0

- 📅 Release date
    - Sep 12, 2025
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::local_datagram v7.0

## Karabiner-DriverKit-VirtualHIDDevice 6.1.0

- 📅 Release date
    - Aug 24, 2025
- ⚡️ Improvements
    - Migrated to Swift 6.

## Karabiner-DriverKit-VirtualHIDDevice 6.0.0

- 📅 Release date
    - May 25, 2025
- 💥 Breaking changes
    - Moved vendor directories as follows.
      If you're referencing the old paths, please update them to point to the new locations.
        - old: `examples/virtual-hid-device-service-client/vendor/include`
        - new: `vendor/vendor/include`
- ⚡️ Improvements
    - Improved the handling of termination notifications in the client for VirtualHIDDeviceRoot.
    - Improved to reuse the existing connection as much as possible,
      rather than refreshing it on every service matched notification in the client for VirtualHIDDeviceRoot.
    - Changed to execute `killall Karabiner-VirtualHIDDevice-Daemon` during the postinstall step.

## Karabiner-DriverKit-VirtualHIDDevice 5.0.0

- 📅 Release date
    - Aug 30, 2024
- 💥 Breaking changes
    - Add `vendor_id` and `product_id` into the `virtual_hid_keyboard_initialize` parameters.
      You need to modify the code as follows.

        ```diff
        - client->async_virtual_hid_keyboard_initialize(pqrs::hid::country_code::us);
        + pqrs::karabiner::driverkit::virtual_hid_device_service::virtual_hid_keyboard_parameters parameters;
        + parameters.set_country_code(pqrs::hid::country_code::us);
        + client->async_virtual_hid_keyboard_initialize(parameters);
        ```

## Karabiner-DriverKit-VirtualHIDDevice 4.3.0

- 📅 Release date
    - May 26, 2024
- 🍰 Minor Changes
    - Fix minor script issues.
    - Improved `examples/SMAppServiceExample`.

## Karabiner-DriverKit-VirtualHIDDevice 4.2.0

- 📅 Release date
    - May 20, 2024
- 🍰 Minor Changes
    - Renamed LaunchDaemons plist name.
        - new: `LaunchDaemons/org.pqrs.service.daemon.Karabiner-VirtualHIDDevice-Daemon.plist`
        - old: `LaunchDaemons/org.pqrs.Karabiner-VirtualHIDDevice-Daemon.plist`

## Karabiner-DriverKit-VirtualHIDDevice 4.1.0

- 📅 Release date
    - May 16, 2024
- ⚡️ Improvements
    - The signing identity during the package build has been changed from hard-coded to using an environment variable.
- 🍰 Minor Changes
    - The provisioning profile for signing the built binary has been updated.

## Karabiner-DriverKit-VirtualHIDDevice 4.0.0

- 📅 Release date
    - May 15, 2024
- 💥 Breaking changes
    - macOS 11 and macOS 12 are no longer supported.
    - The legacy `/Library/LaunchDaemons/org.pqrs.Karabiner-DriverKit-VirtualHIDDeviceClient.plist` is no longer included.
      To automatically launch the service process, please register `Karabiner-VirtualHIDDevice-Daemon.app` with launchd from your application.
      `examples/SMAppServiceExample` is an example application for performing the registration.
    - Removed `/Library/Application Support/org.pqrs/Karabiner-DriverKit-VirtualHIDDevice/bin/cli`.
- 🔔 Compatibility
    - There is binary compatibility for client applications. This means that a client designed for version 3.x.x will also work with version 4.0.0 without needing to rebuild your application.
- 🍰 Minor Changes
    - The name of the daemon process has changed from `Karabiner-DriverKit-VirtualHIDDeviceClient.app` to `Karabiner-VirtualHIDDevice-Daemon.app`.

## Karabiner-DriverKit-VirtualHIDDevice 3.2.0

- 📅 Release date
    - May 10, 2024
- ⚡️ Improvements
    - Changed the registration of the `Karabiner-DriverKit-VirtualHIDDeviceClient.app` in the Launch Services database to occur just once after the package is installed, instead of every time it is launched.
    - Stopped updating the modification time of `/Library/LaunchDaemons/org.pqrs.Karabiner-DriverKit-VirtualHIDDeviceClient.plist` each time `Karabiner-DriverKit-VirtualHIDDeviceClient.app` is launched.
    - Added `/Library/Application Support/org.pqrs/Karabiner-DriverKit-VirtualHIDDevice/bin/cli`.
    - Updated provisionprofile files.
    - Updated dependent vendor code.

## Karabiner-DriverKit-VirtualHIDDevice 3.1.0

- 📅 Release date
    - Sep 17, 2023
- 💥 Breaking changes
    - `virtual_hid_device_service::client` signals are updated:
        - `driver_loaded_response` is changed to `driver_connected`
        - `driver_version_matched_response` is changed to `driver_version_mismatched`
            - Note that the true and false values are reversed.
        - `*_response` is removed from the following signals:
            - `virtual_hid_keyboard_ready_response`
            - `virtual_hid_pointing_ready_response`
    - The following obsoleted methods of `virtual_hid_device_service::client` are removed:
        - `client(const std::filesystem::path& client_socket_file_path)`
        - `async_driver_loaded()`
        - `async_virtual_hid_keyboard_ready()`
        - `async_virtual_hid_pointing_ready()`
- ✨ New Features
    - `driver_activated` signal is added into `virtual_hid_device_service::client`.
- ⚡️ Improvements
    - In the `forceActivate` process, if the same version of the system extension that is being installed is already installed, the request will be explicitly skipped.

## Karabiner-DriverKit-VirtualHIDDevice 2.6.0

- 📅 Release date
    - Sep 10, 2023
- ⚡️ Improvements
    - Updated dependent vendor code.
        - pqrs::osx::process_info v2.3

## Karabiner-DriverKit-VirtualHIDDevice 2.5.0

- 📅 Release date
    - Sep 10, 2023
- ⚡️ Improvements
    - Fix swiftlint warnings.

## Karabiner-DriverKit-VirtualHIDDevice 2.4.0

- 📅 Release date
    - Sep 6, 2023
- ✨ New Features
    - Generic desktop usage page (e.g., D-pad) has been supported.

## Karabiner-DriverKit-VirtualHIDDevice 2.3.0

- 📅 Release date
    - Aug 19, 2023
- ⚡️ Improvements
    - Updated dependent vendor code.
        - asio 1.28.1

## Karabiner-DriverKit-VirtualHIDDevice 2.2.0

- 📅 Release date
    - Jul 17, 2023
- ⚡️ Improvements
    - Updated dependent vendor code.
        - asio 1.28.0
        - spdlog 1.12.0

## Karabiner-DriverKit-VirtualHIDDevice 2.1.0

- 📅 Release date
    - Apr 15, 2023
- 🐛 Bug Fixes
    - Fixed an issue that the virtual keyboard was not recreated with the new country code when the country code was changed after the virtual keyboard was initialized.

## Karabiner-DriverKit-VirtualHIDDevice 2.0.0

- 📅 Release date
    - Jan 5, 2023
- 💥 Breaking changes
    - The following callback in virtual_hid_device_service::client are now called periodically without a request.
        - driver_loaded_response
        - driver_version_matched_response
        - virtual_hid_keyboard_ready_response
        - virtual_hid_pointing_ready_response
- ⚡️ Improvements
    - The virtual device regeneration is no longer performed even when virtual_hid_keyboard_initialize or virtual_hid_pointing_initialize calls are repeated within a short period of time.

## Karabiner-DriverKit-VirtualHIDDevice 1.35.0

- 📅 Release date
    - Jan 3, 2023
- ⚡️ Improvements
    - Fix log messages.
    - Update dependent vendor code.

## Karabiner-DriverKit-VirtualHIDDevice 1.34.0

- 📅 Release date
    - Jan 2, 2023
- ⚡️ Improvements
    - Improved error recovery by refreshing the client socket path for each connection.
    - The keyboard and pointing device now share the same socket for communication.
    - Update dependent vendor code.

## Karabiner-DriverKit-VirtualHIDDevice 1.33.0

- 📅 Release date
    - Dec 29, 2022
- ⚡️ Improvements
    - Update dependent vendor code

## Karabiner-DriverKit-VirtualHIDDevice 1.32.0

- 📅 Release date
    - Dec 28, 2022
- ⚡️ Improvements
    - Update dependent vendor code

## Karabiner-DriverKit-VirtualHIDDevice 1.31.0

- 📅 Release date
    - Dec 27, 2022
- ⚡️ Improvements
    - Added `AssociatedBundleIdentifiers` into `LaunchDaemons/org.pqrs.Karabiner-DriverKit-VirtualHIDDeviceClient.plist`
    - Improved error recovery by enhanced status check of local datagram communication between virtual_hid_device_service_server and virtual_hid_device_service::client.

## Karabiner-DriverKit-VirtualHIDDevice 1.30.0

- 📅 Release date
    - Jun 5, 2022
- ⚡️ Improvements
    - Ignore `async_virtual_hid_keyboard_initialize` and `async_virtual_hid_pointing_initialize` if the device is already initialized.

## Karabiner-DriverKit-VirtualHIDDevice 1.29.0

- 📅 Release date
    - May 6, 2022
- ⚡️ Improvements
    - The duplicated `driver_version_ is mismatched` warning log messages have suppressed.

## Karabiner-DriverKit-VirtualHIDDevice 1.28.0

- 📅 Release date
    - May 5, 2022
- ⚡️ Improvements
    - Remove dependency of deprecated `kIOMasterPortDefault`.

## Karabiner-DriverKit-VirtualHIDDevice 1.27.0

- 📅 Release date
    - Nov 19, 2021
- ⚡️ Improvements
    - Reverted the virtual keyboard usage maximum to 255 to avoid ioreg CPU usage issue on macOS 12 Monterey.
        - Changed the consumer usage maximum to 768.
    - Updated driver version to 1.6.0.

## Karabiner-DriverKit-VirtualHIDDevice 1.26.0

- 📅 Release date
    - Oct 30, 2021
- ⚡️ Improvements
    - Reverted to build with Xcode 13.0 due to Xcode 13.1 generates dext which does not support macOS 11 Big Sur.
    - Updated driver version to 1.5.0 to ignore dext in v1.25.0.

## Karabiner-DriverKit-VirtualHIDDevice 1.25.0

- 📅 Release date
    - Oct 30, 2021
- ⚡️ Improvements
    - Built with Xcode 13.1)

## Karabiner-DriverKit-VirtualHIDDevice 1.24.0

- 📅 Release date
    - Oct 20, 2021
- ⚡️ Improvements
    - Changed the virtual keyboard usage maximum to 65535 from 255.
    - Changed to create virtual devices for each pqrs::karabiner::driverkit::virtual_hid_device_service::client.
    - Updated driver version to 1.4.0.

## Karabiner-DriverKit-VirtualHIDDevice 1.23.0

- 📅 Release date
    - Sep 25, 2021
- ⚡️ Improvements
    - Updated icons of `/Applications/.Karabiner-VirtualHIDDevice-Manager.app`. (Thanks to Kouji TAMURA)
