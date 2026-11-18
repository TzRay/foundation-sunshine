#pragma once
#include <array>
#include <cstddef>
#include <utility>

namespace spatial_transport {
  // The existing four-fragment send credit orders access to these slots.
  // A queued packet owns its storage until the sender returns it before finish().
  template<class Buffer>
  struct MatSendBuffers {
    static constexpr std::size_t count = 4;
    std::array<Buffer, count> slots;

    void prepare(std::size_t bytes) {
      for (auto &slot : slots) slot = Buffer(bytes);
    }
    Buffer take(std::size_t sequence) {
      return std::move(slots[sequence % count]);
    }
    void give_back(std::size_t sequence, Buffer &&packet) {
      slots[sequence % count] = std::move(packet);
    }
  };
}
