// Opt-in real-endpoint check. Plays one second of quiet per-channel test tones,
// then verifies the loopback clock continues for one second without that stream.
#include "bed_source.h"
#include "desktop_pcm_capture.h"
#include <array>
#include <future>

static int tone(const wchar_t *device) {
  try {
    using namespace sonic_live;
    using Microsoft::WRL::ComPtr;
    BedSource source(device);
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> endpoint;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> writer;
    bed_hr(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)), "PROBE_ENUMERATOR");
    bed_hr(enumerator->GetDevice(source.endpoint().c_str(), &endpoint), "PROBE_ENDPOINT");
    bed_hr(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client), "PROBE_CLIENT");
    WAVEFORMATEX *format = nullptr;
    bed_hr(client->GetMixFormat(&format), "PROBE_FORMAT");
    struct FreeFormat {
      WAVEFORMATEX *value;
      ~FreeFormat() { CoTaskMemFree(value); }
    } free_format { format };
    bed_hr(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, format, nullptr), "PROBE_RENDER_OPEN");
    bed_hr(client->GetService(IID_PPV_ARGS(&writer)), "PROBE_RENDER_SERVICE");
    UINT32 capacity = 0;
    bed_hr(client->GetBufferSize(&capacity), "PROBE_RENDER_CAPACITY");
    uint64_t generated = 0;
    // Keep LFE inside its passband. A 770 Hz tone verifies loopback but is
    // correctly attenuated by the native encoder's LFE filter.
    const auto hz = [&](uint32_t lane) {
      return lane == 3 && (source.mask() & SPEAKER_LOW_FREQUENCY) ? 80. : 440. + 110. * lane;
    };
    const auto fill = [&] {
      UINT32 padding = 0;
      bed_hr(client->GetCurrentPadding(&padding), "PROBE_RENDER_PADDING");
      const auto frames = capacity - padding;
      if (!frames) return;
      BYTE *bytes = nullptr;
      bed_hr(writer->GetBuffer(frames, &bytes), "PROBE_RENDER_BUFFER");
      auto *pcm = reinterpret_cast<float *>(bytes);
      for (uint32_t frame = 0; frame < frames; ++frame)
        for (uint32_t lane = 0; lane < source.channels(); ++lane)
          pcm[size_t(frame) * source.channels() + lane] = float(.05 * std::sin(6.283185307179586 * hz(lane) * double(generated + frame) / 48000.));
      generated += frames;
      bed_hr(writer->ReleaseBuffer(frames, 0), "PROBE_RENDER_RELEASE");
    };
    fill();
    bed_hr(client->Start(), "PROBE_RENDER_START");
    const auto began = receiver::qpc(), frequency = receiver::hz();
    BedBlock block;
    std::array<double, 8> re {}, im {};
    uint64_t active_frames = 0, idle_blocks = 0, blocks = 0;
    bool stopped = false;
    while (receiver::qpc() - began < 2 * frequency) {
      const auto elapsed = receiver::qpc() - began;
      if (elapsed < frequency)
        fill();
      else if (!stopped) {
        bed_hr(client->Stop(), "PROBE_RENDER_STOP");
        stopped = true;
      }
      if (!source.next(block)) continue;
      if (elapsed < frequency) {
        for (uint32_t frame = 0; frame < 480; ++frame)
          for (uint32_t lane = 0; lane < source.channels(); ++lane) {
            const auto phase = 6.283185307179586 * hz(lane) * double(active_frames + frame) / 48000.;
            const auto value = block.pcm[size_t(frame) * source.channels() + lane];
            re[lane] += value * std::cos(phase);
            im[lane] += value * std::sin(phase);
          }
        active_frames += 480;
      }
      else if (elapsed > frequency * 12 / 10)
        ++idle_blocks;
      ++blocks;
    }
    source.stop();
    if (active_frames < 24000 || idle_blocks < 40) throw std::runtime_error("Loopback tone/idle coverage incomplete");
    for (uint32_t lane = 0; lane < source.channels(); ++lane) {
      const auto amplitude = 2 * std::hypot(re[lane], im[lane]) / double(active_frames);
      printf("BED_SOURCE_TONE lane=%u hz=%g amplitude=%g\n", lane, hz(lane), amplitude);
      if (amplitude < .002) throw std::runtime_error("Expected per-channel loopback test tone missing");
    }
    printf("BED_SOURCE_PROBE_PASS channels=%u mask=0x%x blocks=%llu idleBlocks=%llu clipped=%llu nativeEncoderTested=0\n",
      source.channels(), source.mask(), blocks, idle_blocks, source.clipped());
    return 0;
  }
  catch (const std::exception &e) {
    fprintf(stderr, "BED_SOURCE_PROBE_FAILED %s\n", e.what());
    return 1;
  }
}

static void session_endpoints(const wchar_t *first, const wchar_t *second, bool restart_reader) {
  using namespace sonic_live;
  if (!_wcsicmp(first, second)) throw std::runtime_error("Two different render endpoints required");
  auto name = L"Local\\SunshineMatPcmTest-" + std::to_wstring(GetCurrentProcessId());
  spatial_audio::MatDesktopEndpoint host(name, true), reader(name, false);
  auto capture = std::make_unique<DesktopPcmCapture>(L"", &reader);
  host.select(L"{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}");
  capture->next();
  const auto missing = host.reported_error();
  check(missing.rfind("BED_ENDPOINT_MISSING (HRESULT 0x", 0) == 0, "Endpoint failure lost its Windows error");
  printf("SESSION_PCM_MISSING %s\n", missing.c_str());
  for (const wchar_t *selected : {first, second}) {
    auto generation = host.select(selected);
    const auto deadline = GetTickCount64() + 4000;
    while (!host.ready(generation)) {
      // This standalone probe checks the PCM reader without loading an encoder.
      if (auto packet = capture->next()) capture->confirm_output(packet->header.firstQpc);
      if (GetTickCount64() >= deadline) throw std::runtime_error("Silent desktop did not produce PCM");
      Sleep(1);
    }
    for (unsigned attempt = 1; attempt <= 5; ++attempt) {
      const auto before = receiver::qpc();
      const auto buffered_until = capture->captured_until_qpc();
      if (restart_reader) {
        reader.complete(generation, {}, "Test desktop reader disconnected");
        capture = std::make_unique<DesktopPcmCapture>(L"", &reader);
      }
      const auto resumed = restart_reader ? host.retry_reader(generation) : host.select(selected);
      reader.complete(generation, selected);
      check(!host.ready(resumed), "Old connection acknowledged a new audio session");
      const auto until = GetTickCount64() + 1000;
      const receiver::Slot *packet = nullptr;
      while (!host.ready(resumed)) {
        packet = capture->next();
        if (packet) capture->confirm_output(packet->header.firstQpc);
        if (GetTickCount64() >= until) throw std::runtime_error("Fresh PCM did not arrive on resume");
        if (!packet) Sleep(1);
      }
      check(packet && packet->header.firstQpc >= before, "Resume accepted a pre-request WASAPI packet");
      check(packet->header.firstQpc >= buffered_until, "Resume accepted an already buffered WASAPI packet");
      printf("FRESH_PCM endpoint=%ls resume=%u generation=%lu firstQpc=%lld requestedQpc=%lld bufferedUntilQpc=%lld\n",
             selected, attempt, resumed, static_cast<long long>(packet->header.firstQpc),
             static_cast<long long>(before), static_cast<long long>(buffered_until));
      generation = resumed;
    }
    if (restart_reader) continue;
    for (const wchar_t *playing : {first, second}) {
      auto rendered = std::async(std::launch::async, tone, playing);
      unsigned blocks = 0, tone_blocks = 0;
      while (rendered.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        if (auto packet = capture->next()) {
          ++blocks;
          for (unsigned i = 0; i < packet->header.calls; ++i) {
            const auto &channel = packet->calls[i];
            if (channel.type != 2 || channel.flags == 8) continue;
            double real = 0, imaginary = 0;
            for (int k = 0; k < receiver::frames; ++k) {
              const double phase = k * (6.283185307179586 * 440 / 48000);
              real += channel.pcm[k] * std::cos(phase);
              imaginary += channel.pcm[k] * std::sin(phase);
            }
            if (2 * std::hypot(real, imaginary) / receiver::frames > .002) ++tone_blocks;
          }
        } else Sleep(1);
      }
      printf("SESSION_PCM selected=%ls playing=%ls blocks=%u toneBlocks=%u\n", selected, playing, blocks, tone_blocks);
      if (rendered.get() || blocks < 150 || (selected == playing ? tone_blocks < 40 : tone_blocks > 5))
        throw std::runtime_error("Session PCM endpoint isolation failed");
    }
  }
}

int wmain(int argc, wchar_t **argv) {
  if (argc == 3 && std::wstring_view(argv[1]) == L"--endpoint") return tone(argv[2]);
  const bool restart_reader = argc == 4 && std::wstring_view(argv[1]) == L"--restart-reader";
  if (argc == 4 && (restart_reader || std::wstring_view(argv[1]) == L"--session-endpoints")) {
    try { session_endpoints(argv[2], argv[3], restart_reader); return 0; }
    catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
  }
  fputs("bed-source-probe --endpoint ID | --session-endpoints FIRST_ID SECOND_ID | --restart-reader FIRST_ID SECOND_ID\n", stderr);
  return 2;
}
