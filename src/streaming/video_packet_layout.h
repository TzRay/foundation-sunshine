#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace streaming {
  /// Split the frame header and encoded bytes at the negotiated, nonzero payload size.
  /// The sender fills each zeroed packet header in the caller-owned buffer.
  inline void
  packetize_video_frame(std::vector<std::uint8_t> &out, std::size_t packet_header_size, std::size_t payload_size,
                        std::string_view frame_header, std::string_view payload) {
    const auto bytes = frame_header.size() + payload.size();
    const auto packets = bytes / payload_size + (bytes % payload_size != 0);
    out.resize(bytes + packets * packet_header_size);
    auto *dest = out.data();

    // The frame header usually fits in the first packet. Small negotiated payloads can split it.
    while (!frame_header.empty()) {
      std::memset(dest, 0, packet_header_size);
      dest += packet_header_size;
      const auto header_bytes = std::min(frame_header.size(), payload_size);
      std::memcpy(dest, frame_header.data(), header_bytes);
      dest += header_bytes;
      frame_header.remove_prefix(header_bytes);

      const auto body_bytes = std::min(payload.size(), payload_size - header_bytes);
      if (body_bytes) {
        std::memcpy(dest, payload.data(), body_bytes);
        dest += body_bytes;
        payload.remove_prefix(body_bytes);
      }
    }

    while (!payload.empty()) {
      const auto body_bytes = std::min(payload.size(), payload_size);
      std::memset(dest, 0, packet_header_size);
      std::memcpy(dest + packet_header_size, payload.data(), body_bytes);
      dest += packet_header_size + body_bytes;
      payload.remove_prefix(body_bytes);
    }
  }
}  // namespace streaming
