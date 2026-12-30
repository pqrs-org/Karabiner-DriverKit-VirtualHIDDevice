#pragma once

#include <IOKit/IOKitLib.h>
#include <atomic>

// Keep native monitor registration and cleanup real, but never open the installed
// driver. Count dictionary requests to observe recreation without exposing internals.
namespace io_service_test {
inline std::atomic<unsigned> matching_requests{0};
inline CFMutableDictionaryRef make_matching_dictionary(const char*) {
  ++matching_requests;
  return IOServiceNameMatching("org.pqrs.test.driverkit.missing");
}
} // namespace io_service_test

#define IOServiceNameMatching io_service_test::make_matching_dictionary
#include "io_service_client.hpp"
#undef IOServiceNameMatching
