// Offline comparison fixture. Build against either host checkout, then send to
// audio_client --paced-cycles on loopback. No display or audio device is opened.
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include "thread_safe.h"
#include "spatial_transport/mat_live_session.h"
#include "spatial_transport/mat_send_progress.h"
#if __has_include("spatial_transport/mat_send_buffers.h")
#include "spatial_transport/mat_send_buffers.h"
#define HAS_MAT_BUFFER_POOL 1
#endif
#include <rs.h>
#include "paced_carrier.h"

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using spatial_audio::require;

class TestTimer {
  HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
public:
  TestTimer() { require(handle != nullptr, "waitable timer"); }
  ~TestTimer() { CloseHandle(handle); }
  void wait(Clock::duration delay) const {
    if (delay <= Clock::duration::zero()) return;
    LARGE_INTEGER due;
    due.QuadPart = -(std::max)(1LL, (long long)std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count() / 100);
    require(SetWaitableTimer(handle, &due, 0, nullptr, nullptr, FALSE) && WaitForSingleObject(handle, INFINITE) == WAIT_OBJECT_0, "timer wait");
  }
};

struct GeneratedSource final : spatial_audio::EncodedAudioSource {
  unsigned total, next = 0;
  TestTimer &timer;
  Clock::time_point origin;
  GeneratedSource(unsigned count, TestTimer &t): total(count), timer(t) {}
  spatial_audio::Descriptor descriptor() const override { return {}; }
  bool start() override { origin = Clock::now(); return true; }
  spatial_audio::Read read(spatial_audio::Frame &frame) override {
    if (next == total) return spatial_audio::Read::ended;
    timer.wait(origin + next * 20ms - Clock::now());
    frame.sequence = next;
    frame.sample_start = uint64_t(next) * 960;
    frame.bytes.resize(MAT_WIRE_CYCLE);
    paced_carrier(frame.bytes.data(), frame.bytes.size(), next++);
    return spatial_audio::Read::frame;
  }
  void stop() override {}
  spatial_audio::State state() const override { return spatial_audio::State::running; }
  std::string error() const override { return {}; }
};

struct MeasuredBuffer : util::buffer_t<uint8_t> {
  inline static unsigned allocations = 0;
  MeasuredBuffer() = default;
  explicit MeasuredBuffer(size_t n): buffer_t(n) { ++allocations; }
  MeasuredBuffer(MeasuredBuffer &&) = default;
  MeasuredBuffer &operator=(MeasuredBuffer &&) = default;
};

static void put16(uint8_t *p, uint16_t v) { v = htons(v); memcpy(p, &v, 2); }
static void put32(uint8_t *p, uint32_t v) { v = htonl(v); memcpy(p, &v, 4); }

int main(int argc, char **argv) {
  if (argc != 3) return 2;
  const auto port = (unsigned)std::stoul(argv[1]), cycles = (unsigned)std::stoul(argv[2]);
  if (!port || port > 65535 || !cycles || cycles > 10000) return 2;
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 2;
  timeBeginPeriod(1);
  const SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in peer {};
  peer.sin_family = AF_INET; peer.sin_port = htons((u_short)port); peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  reed_solomon_init();
  std::unique_ptr<reed_solomon, decltype(&reed_solomon_release)> rs(reed_solomon_new(4, 2), &reed_solomon_release);
  require(sock != INVALID_SOCKET && rs, "loopback sender initialization");
  const uint8_t matrix[] = {0x77,0x40,0x38,0x0e,0xc7,0xa7,0x0d,0x6c};
  memcpy(rs->p, matrix, sizeof(matrix));
  TestTimer timer;
  spatial_transport::LiveSession session;
  session.profile.epoch = session.profile.domain = 1;
  session.source = std::make_unique<GeneratedSource>(cycles, timer);
  spatial_transport::MatSendProgress progress;
  safe::queue_t<MeasuredBuffer> queue;
#if HAS_MAT_BUFFER_POOL
  spatial_transport::MatSendBuffers<MeasuredBuffer> pool;
  pool.prepare(MAT_LIVE_PACKET);
#endif
  std::atomic<bool> failed = false;
  std::thread broadcaster([&] {
    std::array<std::array<uint8_t, MAT_LIVE_PACKET>, 6> shards;
    uint8_t *pointers[6];
    for (int i = 0; i < 6; ++i) pointers[i] = shards[i].data();
    std::array<uint8_t, 24 + MAT_LIVE_PACKET> datagram {};
    const auto send = [&](size_t length) {
      if (sendto(sock, (const char *)datagram.data(), (int)length, 0, (sockaddr *)&peer, sizeof(peer)) != (int)length)
        failed = true;
    };
    for (unsigned i = 0; auto packet = queue.pop(); ++i) {
      const auto slot = i % 4;
      memcpy(pointers[slot], packet->begin(), MAT_LIVE_PACKET);
      datagram[0] = 0x80; datagram[1] = 97;
      put16(&datagram[2], (uint16_t)i); put32(&datagram[4], i); put32(&datagram[8], 1);
      memcpy(&datagram[12], pointers[slot], MAT_LIVE_PACKET);
      send(12 + MAT_LIVE_PACKET);
      if (slot == 3) {
        reed_solomon_encode(rs.get(), pointers, 6, MAT_LIVE_PACKET);
        for (int j = 0; j < 2; ++j) {
          datagram[1] = 127; put16(&datagram[2], (uint16_t)(i + j + 1));
          put32(&datagram[4], 0); datagram[12] = (uint8_t)j; datagram[13] = 97;
          put16(&datagram[14], (uint16_t)(i - 3)); put32(&datagram[16], i - 3); put32(&datagram[20], 1);
          memcpy(&datagram[24], pointers[4+j], MAT_LIVE_PACKET); send(datagram.size());
        }
      }
#if HAS_MAT_BUFFER_POOL
      pool.give_back(i, std::move(*packet));
#endif
      progress.finish(slot == 3 || failed.load());
    }
  });
  uint64_t submitted = 0;
  unsigned warm_allocations = 0;
  std::vector<int64_t> waits;
  waits.reserve(cycles * MAT_WIRE_FRAGMENTS + 8);
  bool passed = false;
  try {
    uint8_t key[16] {};
    const auto cancelled = [&] { return failed.load(); };
    spatial_transport::live_session(session, key, sizeof(key), [&](const uint8_t *bytes, size_t n) {
      if (submitted >= 4) {
        const auto began = Clock::now();
        require(progress.wait(submitted - 3, began + 60ms, cancelled), "broadcast deadline");
        waits.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - began).count());
      }
#if HAS_MAT_BUFFER_POOL
      auto packet = pool.take(submitted);
#else
      MeasuredBuffer packet(n);
#endif
      require(packet.size() == n, "send slot size");
      memcpy(packet.begin(), bytes, n);
      require(queue.try_raise(std::move(packet)), "send queue");
      ++submitted;
      if (submitted == (cycles / 2) * MAT_WIRE_FRAGMENTS + 4) warm_allocations = MeasuredBuffer::allocations;
    }, [&](auto delay) { timer.wait(delay); }, cancelled);
    passed = progress.wait(submitted, Clock::now() + 250ms, cancelled);
  } catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); }
  queue.stop(); broadcaster.join(); closesocket(sock); timeEndPeriod(1); WSACleanup();
  std::sort(waits.begin(), waits.end());
  if (waits.empty()) return 1;
  printf("PACED_HOST success=%d packets=%llu allocations=%u secondHalfAllocations=%u creditP99Us=%.3f creditMaxUs=%.3f\n",
    int(passed), (unsigned long long)submitted, MeasuredBuffer::allocations, MeasuredBuffer::allocations - warm_allocations,
    waits[(waits.size() - 1) * 99 / 100] / 1000.0, waits.back() / 1000.0);
  return passed ? 0 : 1;
}
