#pragma once

#include "fec.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace video_fec {
  constexpr unsigned interleave_stripe = 8;

  inline bool
  should_interleave(const frame_t &frame) {
    unsigned before_last_data = 0;
    unsigned early_parity = 0;
    for (std::size_t g = 0; g < frame.count; ++g) {
      const unsigned parity = frame.blocks[g].parity;
      if (g + 1 < frame.count) before_last_data += parity;
      early_parity += std::min(interleave_stripe, parity);
    }
    return !frame.skipped && before_last_data > early_parity;
  }

  // Commit every block's range before either sender can submit its first batch.
  // Keep the full counter for streamPacketIndex; only RTP truncates it to 16 bits.
  template<class Sequence, class InterleavedSender, class BlockSender>
  void send_frame(const frame_t &frame, bool mixed, Sequence &next_sequence,
                  InterleavedSender send_interleaved, BlockSender send_block) {
    std::array<Sequence, max_blocks> bases {};
    auto end = next_sequence;
    for (std::size_t g = 0; g < frame.count; ++g) {
      bases[g] = end;
      end += frame.blocks[g].data + frame.blocks[g].parity;
    }
    next_sequence = end;
    if (mixed) {
      send_interleaved(bases);
    } else {
      for (std::size_t g = 0; g < frame.count; ++g) {
        send_block(g, bases[g]);
      }
    }
  }

  // Each callback receives the canonical block and shard index. The mask allows
  // receivers to use early parity once the sender has sent that block's originals.
  template<class Emit>
  void for_each_interleaved_shard(const frame_t &frame, Emit emit) {
    using counts_t = std::array<unsigned, max_blocks>;
    counts_t data {}, parity {}, half {}, early {}, data_sent {}, parity_sent {};
    for (std::size_t g = 0; g < frame.count; ++g) {
      data[g] = frame.blocks[g].data;
      parity[g] = frame.blocks[g].parity;
      half[g] = data[g] / 2;
      early[g] = std::min(interleave_stripe, parity[g]);
    }
    std::uint8_t finished_data = 0;
    const auto send_rounds = [&](bool repair, counts_t &sent, const counts_t &limit) {
      bool progress;
      do {
        progress = false;
        for (std::size_t g = 0; g < frame.count; ++g) {
          const auto end = std::min(sent[g] + interleave_stripe, limit[g]);
          while (sent[g] < end) {
            const auto index = sent[g]++;
            if (!repair && sent[g] == data[g]) finished_data |= 1U << g;
            emit(g, repair ? data[g] + index : index, finished_data);
            progress = true;
          }
        }
      } while (progress);
    };
    send_rounds(false, data_sent, half);
    send_rounds(true, parity_sent, early);
    send_rounds(false, data_sent, data);
    send_rounds(true, parity_sent, parity);
  }
}  // namespace video_fec
