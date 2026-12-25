#pragma once

// (C) Copyright Takayama Fumihiko 2026.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace pqrs::unix_domain_stream::impl::protocol {

enum class message_type : uint8_t {
  heartbeat,
  user_data,
  health_check,
  health_check_response,
  request,
  response,
};

constexpr size_t header_size = sizeof(uint32_t);
constexpr size_t type_size = sizeof(uint8_t);
constexpr size_t request_id_size = sizeof(uint64_t);

constexpr size_t request_body_prefix_size = type_size + request_id_size;

[[nodiscard]] inline bool fits_outgoing_payload(size_t size, size_t limit, size_t body_prefix_size) noexcept {
  constexpr auto max_body_size = std::min<size_t>(std::numeric_limits<uint32_t>::max(),
                                                  std::numeric_limits<size_t>::max() - header_size);
  return size <= limit && size <= max_body_size - body_prefix_size;
}

inline void encode_uint32(std::array<uint8_t, header_size>& output,
                          uint32_t value) noexcept {
  output[0] = static_cast<uint8_t>((value >> 24) & 0xff);
  output[1] = static_cast<uint8_t>((value >> 16) & 0xff);
  output[2] = static_cast<uint8_t>((value >> 8) & 0xff);
  output[3] = static_cast<uint8_t>(value & 0xff);
}

[[nodiscard]] inline uint32_t decode_uint32(const std::array<uint8_t, header_size>& input) noexcept {
  return (static_cast<uint32_t>(input[0]) << 24) |
         (static_cast<uint32_t>(input[1]) << 16) |
         (static_cast<uint32_t>(input[2]) << 8) |
         static_cast<uint32_t>(input[3]);
}

inline void encode_uint64(std::array<uint8_t, request_id_size>& output,
                          uint64_t value) noexcept {
  output[0] = static_cast<uint8_t>((value >> 56) & 0xff);
  output[1] = static_cast<uint8_t>((value >> 48) & 0xff);
  output[2] = static_cast<uint8_t>((value >> 40) & 0xff);
  output[3] = static_cast<uint8_t>((value >> 32) & 0xff);
  output[4] = static_cast<uint8_t>((value >> 24) & 0xff);
  output[5] = static_cast<uint8_t>((value >> 16) & 0xff);
  output[6] = static_cast<uint8_t>((value >> 8) & 0xff);
  output[7] = static_cast<uint8_t>(value & 0xff);
}

[[nodiscard]] inline uint64_t decode_uint64(const std::vector<uint8_t>& input,
                                            size_t offset) noexcept {
  return (static_cast<uint64_t>(input[offset]) << 56) |
         (static_cast<uint64_t>(input[offset + 1]) << 48) |
         (static_cast<uint64_t>(input[offset + 2]) << 40) |
         (static_cast<uint64_t>(input[offset + 3]) << 32) |
         (static_cast<uint64_t>(input[offset + 4]) << 24) |
         (static_cast<uint64_t>(input[offset + 5]) << 16) |
         (static_cast<uint64_t>(input[offset + 6]) << 8) |
         static_cast<uint64_t>(input[offset + 7]);
}

// All frames share a length header and type byte. Request and response frames
// also carry a request ID before their payload.
[[nodiscard]] inline std::vector<uint8_t> make_frame(message_type type,
                                                     std::span<const uint8_t> data = {},
                                                     std::optional<uint64_t> request_id = std::nullopt) {
  const auto body_size = type_size + (request_id ? request_id_size : 0) + data.size();
  std::array<uint8_t, header_size> header;
  encode_uint32(header, static_cast<uint32_t>(body_size));

  std::vector<uint8_t> frame;
  frame.reserve(header_size + body_size);
  frame.insert(frame.end(), header.begin(), header.end());
  frame.push_back(std::to_underlying(type));
  if (request_id) {
    std::array<uint8_t, request_id_size> encoded_request_id;
    encode_uint64(encoded_request_id, *request_id);
    frame.insert(frame.end(), encoded_request_id.begin(), encoded_request_id.end());
  }
  if (!data.empty()) {
    frame.insert(frame.end(), data.begin(), data.end());
  }
  return frame;
}

[[nodiscard]] inline std::vector<uint8_t> make_user_data_frame(const std::vector<uint8_t>& data) {
  return make_frame(message_type::user_data, data);
}

[[nodiscard]] inline std::vector<uint8_t> make_request_frame(uint64_t request_id,
                                                             const std::vector<uint8_t>& data) {
  return make_frame(message_type::request, data, request_id);
}

[[nodiscard]] inline std::vector<uint8_t> make_response_frame(uint64_t request_id,
                                                              const std::vector<uint8_t>& data) {
  return make_frame(message_type::response, data, request_id);
}

[[nodiscard]] inline std::vector<uint8_t> make_heartbeat_frame() {
  return make_frame(message_type::heartbeat);
}

[[nodiscard]] inline std::vector<uint8_t> make_health_check_frame() {
  return make_frame(message_type::health_check);
}

[[nodiscard]] inline std::vector<uint8_t> make_health_check_response_frame() {
  return make_frame(message_type::health_check_response);
}

} // namespace pqrs::unix_domain_stream::impl::protocol
