#pragma once
#include "../../src/spatial_audio/mat_async_log.h"
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <variant>

namespace mat_capture_log {
  struct Reader {
    uint64_t epoch, records, samples, gap, gaps, age, ages, ring, queue, peak, waits, wait_ms, slow_waits;
    bool final;
  };
  struct Pipe {
    unsigned long pid;
    uint64_t epoch, cycles, samples, write, slow, late, wait, age;
    bool final;
  };
  struct Ready { unsigned slot; uint64_t renderer, skipped; };
  struct Play { unsigned long pid; uint64_t encoder; };
  struct Restart { unsigned long pid; uint64_t encoder, cycles; };
  struct End { uint64_t cycles; char sha[65] {}; };
  struct Closed {
    const char *stage, *reason;
    uint64_t cycles, elapsed, depth, oldest_us;
    char detail[192] {};
    unsigned long publisher = 0, reader = 0, win32 = 0;
    uint64_t epoch = 0;
  };
  struct Priority { bool pipe; int priority; unsigned long error; bool mmcss; unsigned long mmcss_error; };
  struct Queue { uint64_t waits, wait_ms, slow, peak; };

  inline void write(const Reader &r) {
    printf("NATIVE_DELIVERY_TIMING sourceEpoch=%llu records=%llu windowSamples=%llu callbackGapMaxUs=%llu callbackGapOver20Ms=%llu ringAgeMaxUs=%llu ringAgeOver60Ms=%llu ringPeak=%llu queue=%llu peakQueue=%llu consumerWaits=%llu consumerWaitMaxMs=%llu consumerWaitOver10Ms=%llu final=%u\n",
      r.epoch, r.records, r.samples, r.gap, r.gaps, r.age, r.ages, r.ring, r.queue, r.peak, r.waits, r.wait_ms, r.slow_waits, unsigned(r.final));
  }
  inline void write(const Pipe &r) {
    printf("LEASE_DELIVERY_TIMING publisher=%lu sourceEpoch=%llu cycles=%llu windowSamples=%llu writeMaxUs=%llu writeOver10Ms=%llu writeOver60Ms=%llu queueWaitMaxUs=%llu sourceAgeMaxUs=%llu final=%u\n",
      r.pid, r.epoch, r.cycles, r.samples, r.write, r.slow, r.late, r.wait, r.age, unsigned(r.final));
  }
  inline void write(const Ready &r) {
    printf("NATIVE_MAT_READY source=system-native-output carrierBytes=61440 endpointSlot=%u renderer=0x%llx skippedPrefix=%llu reencoded=0\n", r.slot, r.renderer, r.skipped);
  }
  inline void write(const Play &r) { printf("LEASE_PLAY publisher=%lu encoder=0x%llx\n", r.pid, r.encoder); }
  inline void write(const Restart &r) { printf("LEASE_RESTART publisher=%lu encoder=0x%llx previousCycles=%llu routeRetained=1\n", r.pid, r.encoder, r.cycles); }
  inline void write(const End &r) { printf("LEASE_END_ACK cycles=%llu sha256=%s\n", r.cycles, r.sha); }
  inline void write(const Closed &r) {
    printf("LEASE_CLOSED %s stage=%s cycles=%llu elapsedMs=%llu reason=%s queue=%llu oldestAgeUs=%llu publisher=%lu reader=%lu sourceEpoch=%llu win32=%lu\n",
      r.detail, r.stage, r.cycles, r.elapsed, r.reason, r.depth, r.oldest_us, r.publisher, r.reader, r.epoch, r.win32);
  }
  inline void write(const Queue &r) { printf("LEASE_QUEUE_STATS waits=%llu maxWaitMs=%llu waitsOver10Ms=%llu peakQueue=%llu\n", r.waits, r.wait_ms, r.slow, r.peak); }

  inline void write(const Priority &r) {
    printf("NATIVE_DELIVERY_THREAD role=%s priority=%d error=%lu mmcss=%u mmcssError=%lu\n",
      r.pipe ? "pipe" : "reader", r.priority, r.error, unsigned(r.mmcss), r.mmcss_error);
  }

  using Record = std::variant<Reader, Pipe, Ready, Play, Restart, End, Closed, Queue, Priority>;
  class Log {
    spatial_audio::MatAsyncLog<Record, std::variant_size_v<Record> + 1> worker_ {
      [](const Record &r) { std::visit([](const auto &v) { write(v); }, r); }
    };
  public:
    void post(Record record) {
      const auto *priority = std::get_if<Priority>(&record);
      worker_.post(record.index() + (priority && priority->pipe), record, std::holds_alternative<Closed>(record));
    }
  };
}
