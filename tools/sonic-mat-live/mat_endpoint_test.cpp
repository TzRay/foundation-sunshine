#define NOMINMAX
#include <windows.h>
#include "mat_endpoint.h"
#include "../../src/spatial_audio/mat_desktop_endpoint.h"
#include <chrono>
#include <future>
#include <iostream>
#include <thread>

int main() {
  using sonic_live::choose_mat_endpoint;
  if (!choose_mat_endpoint({}, L"old", L"realtek").empty()) return 1;
  if (choose_mat_endpoint({L"new"}, L"old", L"realtek") != L"new") return 2;
  if (choose_mat_endpoint({L"a", L"b"}, L"b", L"a") != L"b") return 3;
  if (choose_mat_endpoint({L"a", L"b"}, L"removed", L"b") != L"b") return 4;
  if (choose_mat_endpoint({L"b", L"a"}, L"removed", L"realtek") != L"a") return 5;
  WAVEFORMATEXTENSIBLE format {};
  format.Format = { WAVE_FORMAT_EXTENSIBLE, 8, 192000, 3072000, 16, 16, 22 };
  for (const auto &subtype : { KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_MLP,
                              KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_MAT20,
                              KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_MAT21 }) {
    format.SubFormat = subtype;
    if (!sonic_live::is_mat_device_format(format)) return 6;
  }
  format.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
  if (sonic_live::is_mat_device_format(format)) return 7;
  format.SubFormat = KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_MLP;
  format.Format.nChannels = 2;
  if (sonic_live::is_mat_device_format(format)) return 8;
  auto name = L"Local\\SunshineMatResumeTest-" + std::to_wstring(GetCurrentProcessId());
  spatial_audio::MatDesktopEndpoint host(name, true), reader(name, false);
  const auto first = host.select(L"headphones");
  reader.complete(first, L"headphones");
  if (!host.ready(first) || host.retry_reader(first) != first) return 9;
  const auto resumed = host.select(L"headphones");
  reader.complete(first, L"headphones");
  if (first == resumed || host.ready(resumed)) {
    std::cerr << "Resume accepted stale same-endpoint PCM confirmation\n";
    return 10;
  }
  reader.complete(resumed, L"headphones");
  if (!host.ready(resumed)) return 11;
  reader.complete(resumed, {}, "First WASAPI failure");
  reader.complete(resumed, {}, "Later shutdown error");
  reader.complete(resumed, L"headphones");
  if (host.reported_error() != "First WASAPI failure" || !host.active().empty()) return 12;
  const auto replacement = host.retry_reader(resumed);
  if (replacement == resumed || !host.reported_error().empty() || host.ready(replacement) ||
      reader.request().endpoint != L"headphones") return 13;
  try { host.retry_reader(resumed); return 14; } catch (const std::runtime_error &) {}
  if (reader.request().generation != replacement) return 15;
  reader.complete(resumed, L"headphones");
  if (host.ready(replacement)) return 14;
  reader.complete(replacement, L"headphones");
  if (!host.ready(replacement)) return 15;
  const auto mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (name + L"-endpoint-lock").c_str());
  if (!mutex || WaitForSingleObject(mutex, 1000) != WAIT_OBJECT_0) return 21;
  auto query = std::async(std::launch::async, [&] { return host.observe(); });
  const auto completed = query.wait_for(std::chrono::seconds(3));
  ReleaseMutex(mutex);
  CloseHandle(mutex);
  const auto busy = query.get();
  if (completed != std::future_status::ready || busy.error != "WASAPI endpoint selection lock unavailable" ||
      busy.generation || !busy.endpoint.empty()) return 22;
  const auto recovered = host.observe();
  if (!recovered.error.empty() || recovered.endpoint != "headphones" || recovered.generation != replacement) return 23;
  try { host.retry_reader(resumed); return 16; } catch (const std::runtime_error &) {}

  const auto idle_name = name + L"-idle";
  spatial_audio::MatDesktopEndpoint idle_host(idle_name, true), idle_reader(idle_name, false);
  idle_reader.capture_stopped("First collector startup error");
  idle_reader.capture_stopped("Later shutdown error");
  if (idle_host.reported_error() != "First collector startup error" || !idle_host.active().empty()) return 17;
  try { idle_host.select(L"headphones"); return 18; } catch (const std::runtime_error &e) {
    if (std::string(e.what()) != "First collector startup error") return 19;
  }
  reader.complete(replacement, {}, "WASAPI device invalidated");
  reader.capture_stopped("Collector shutdown");
  if (host.reported_error() != "WASAPI device invalidated") return 20;

  // Simulate a truncated string in a private publisher record. The first three
  // ULONG fields hold the generation, ready and failed flags in the shared ABI.
  const auto corrupt_name = name + L"-incomplete";
  spatial_audio::MatDesktopEndpoint incomplete(corrupt_name, true);
  const std::wstring longest_endpoint(127, L'x');
  const auto generation = incomplete.select(longest_endpoint);
  incomplete.complete(generation, longest_endpoint);
  const auto map = OpenFileMappingW(FILE_MAP_WRITE, FALSE, (corrupt_name + L"-endpoint").c_str());
  if (!map) return 24;
  const auto view = static_cast<ULONG *>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0));
  if (!view) return 25;
  auto field = reinterpret_cast<wchar_t *>(view + 3);
  if (std::wstring_view(field, 127) != longest_endpoint || field[127] != 0) return 26;
  field[127] = L'x';
  UnmapViewOfFile(view);
  CloseHandle(map);
  const auto invalid = incomplete.observe();
  if (invalid.error != "Incomplete WASAPI endpoint selection record" || !invalid.endpoint.empty() ||
      invalid.generation) return 27;

  const auto lost_name = name + L"-lost-writer";
  spatial_audio::MatDesktopEndpoint lost(lost_name, true);
  const auto pending = lost.select(L"pending");
  if (const auto pending_status = lost.observe(); pending_status.generation != pending ||
      !pending_status.endpoint.empty() || !pending_status.error.empty()) return 28;
  lost.complete(pending, L"pending");
  const auto lost_mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (lost_name + L"-endpoint-lock").c_str());
  if (!lost_mutex) return 29;
  // The private writer thread exits while it owns the mutex.
  std::thread writer([&] { WaitForSingleObject(lost_mutex, INFINITE); });
  writer.join();
  const auto abandoned = lost.observe();
  CloseHandle(lost_mutex);
  if (abandoned.error != "WASAPI endpoint selection was interrupted" || !abandoned.endpoint.empty() ||
      abandoned.generation) return 30;
  std::cout << "MAT endpoint selection passed\n";
}
