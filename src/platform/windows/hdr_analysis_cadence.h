#pragma once
#include <cstdint>

namespace platf::dxgi {
  inline constexpr uint32_t hdr_analysis_interval = 4;

  // Readback is polled before choosing a conversion shader. Always advance the
  // sample clock, even when the previous result is still on the GPU.
  inline bool hdr_snapshot_due(uint64_t &frame, bool readback_pending) {
    const bool due = (frame++ % hdr_analysis_interval) == 0;
    return due && !readback_pending;
  }
}
