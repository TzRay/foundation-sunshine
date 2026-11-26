// Exercise the production carrier reader and consumer-owned ring without device I/O.
#define NOMINMAX
#include "../../src/spatial_audio/stream_ring_source.h"
#include "../../src/spatial_audio/mat_capture_reader.h"
#include "../../tools/sonic-mat-live/native_queue.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>

static thread_local bool counting;
static thread_local size_t allocations;
void *operator new(size_t n) {
  if (counting) ++allocations;
  if (void *p = malloc(n ? n : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }

static void check(bool result, const char *why) {
  if (!result) throw std::runtime_error(why);
}

static void run(bool ring, size_t cycles, bool benchmark) {
  using namespace spatial_audio;
  auto input = std::make_unique<receiver::Shared>();
  auto output = std::make_unique<spatial_stream::Output>();
  const uint64_t nonce[2] {1, 2};
  sonic_live::initialize_native_queue(*input, *output, 42, 7, nonce);
  StreamRingSource source(*output, 7, 42);
  check(source.start(), "start");
  std::vector<uint8_t> carrier(carrier_bytes);
  for (size_t i = 8; i < carrier.size(); ++i) carrier[i] = uint8_t(i);
  memcpy(carrier.data(), "\x72\xf8\x1f\x4e\x16\x00\x02\x00", 8);
  Frame frame;
  std::vector<uint8_t> scratch;
  uint64_t next = 0, last = 0;
  std::vector<int64_t> durations;
  durations.reserve(cycles);
  allocations = 0;
  uint32_t digest = 2166136261u;
  for (size_t i = 0; i < cycles + 2; ++i) {
    carrier[8] = uint8_t(i);
    uint8_t header[mat_capture::record_bytes];
    mat_capture::encode_record(header, mat_capture::cycle_kind, i, i+1, carrier.data(), carrier.size());
    if (ring) {
      for (size_t j = 0; j < 2; ++j) {
        spatial_stream::Block block {};
        block.bytes = process_bytes;
        block.frames = 480;
        block.sampleStart = (2*i+j)*480;
        block.phase = 2;
        block.captureQpc = i+1;
        check(spatial_stream::publish(*output, block, carrier.data()+j*process_bytes), "publish");
      }
    }
    auto io = [&](void *dest, size_t n, bool writing) {
      check(!writing, "unexpected ACK");
      memcpy(dest, n == sizeof(header) ? header : carrier.data(), n);
    };
    counting = i >= 2;
    auto begin = std::chrono::steady_clock::now();
    auto result = ring ? source.read(frame) : mat_capture::read_record(io, next, last, 7, 42, frame, scratch);
    auto elapsed = std::chrono::steady_clock::now()-begin;
    counting = false;
    check(result == Read::frame && frame.sequence == i && frame.epoch == 7 && frame.domain == 42 &&
      frame.sample_start == i*960 && frame.bytes == carrier, "carrier binding or bytes changed");
    if (i >= 2) {
      durations.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
      digest = mat_hash_update(digest, frame.bytes.data(), frame.bytes.size());
    }
  }
  auto previous = frame.bytes;
  if (ring) {
    check(source.read(frame) == Read::pending, "ring pending");
    receiver::put(output->error, 1);
    check(source.read(frame) == Read::failed, "ring failure");
  } else {
    uint8_t header[mat_capture::record_bytes];
    mat_capture::encode_record(header, mat_capture::cycle_kind, next, last+1, carrier.data(), carrier.size());
    auto broken = [&](void *dest, size_t n, bool) {
      if (n == sizeof(header)) memcpy(dest, header, n);
      else { memset(dest, 0, n/2); throw std::runtime_error("short payload"); }
    };
    bool failed = false;
    try { mat_capture::read_record(broken, next, last, 8, 43, frame, scratch); } catch (const std::runtime_error &) { failed = true; }
    check(failed, "truncated payload accepted");
  }
  check(frame.bytes == previous && frame.epoch == 7 && frame.domain == 42 && frame.sequence == cycles+1, "failed read changed prior frame");
  std::sort(durations.begin(), durations.end());
  printf("%s cycles=%zu allocations=%zu medianNs=%lld p99Ns=%lld maxNs=%lld digest=%08x\n", ring ? "ring" : "record",
    cycles, allocations, (long long)durations[cycles/2], (long long)durations[cycles*99/100], (long long)durations.back(), digest);
  if (!benchmark) check(allocations == 0, "steady-state carrier allocation");
}
int main(int argc, char **) {
  try {
    const bool benchmark = argc > 1;
    for (bool ring : {false, true}) run(ring, benchmark ? 3000 : 63, benchmark);
    return 0;
  } catch (const std::exception &error) { fprintf(stderr, "%s\n", error.what()); return 1; }
}
