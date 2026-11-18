// Build against either revision's sonic-mat-live include directory. Count only
// explicit relay payload copies, excluding input generation and compiler moves.
#include "native_output_protocol.h"
#include "../mat-live/publisher.h"
#include "mat_retry.h"
#include <optional>
#include <cstdio>
static uint64_t copied_bytes;
static void *measured_copy(void *dst, const void *src, size_t size) {
  copied_bytes += size;
  return std::memcpy(dst, src, size);
}
#define memcpy measured_copy
#include "native_output_relay.h"
#undef memcpy

int main() {
  std::array<BYTE, spatial_audio::carrier_bytes> bytes {0x72, 0xf8, 0x1f, 0x4e, 0x16, 0, 0x62, 0xed};
  std::span<const BYTE> data(bytes);
  Shared pipe;
  NativeOutputRelay relay;
  native_output::Record record { 0, 100, 123, 456, 480, 30720, 30720, S_OK, 1, 3 };
  constexpr size_t cycles = 3000;
  for (unsigned i = 0; i < cycles; ++i) {
    if (relay.accept(record, data.first(spatial_audio::process_bytes))) return 1;
    ++record.sequence; ++record.qpc;
    const auto complete = relay.accept(record, data.last(spatial_audio::process_bytes));
    if (!complete) return 1;
    relay.publish(pipe, *complete);
    ++record.sequence; ++record.qpc;
  }
  std::printf("IDLE cycles=%zu relayCopiedBytes=%llu queued=%zu\n",
    cycles, static_cast<unsigned long long>(copied_bytes), pipe.queue.size());
  return pipe.cycles == cycles && pipe.queue.empty() ? 0 : 1;
}
