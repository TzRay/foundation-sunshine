// Own-process byte-pipe test. Generated carrier only; no audiodg or vendor use.
// The test-source descriptor is intentionally rejected by native preparation.
#define NOMINMAX
#include <windows.h>
#include "../../src/spatial_audio/stream_ring_source.h"
#include "../../tools/sonic-mat-live/native_queue.h"
#include "../../tools/sonic-mat-live/desktop_pcm_capture.h"
static void *lastAllocation;
static void *
ObservedAllocation(HANDLE process, void *address, SIZE_T bytes, DWORD type, DWORD protection) {
  return lastAllocation = VirtualAllocEx(process, address, bytes, type, protection);
}
static HANDLE
DeniedThread(HANDLE, LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, void *, DWORD, LPDWORD) {
  SetLastError(ERROR_ACCESS_DENIED);
  return nullptr;
}
#define VirtualAllocEx ObservedAllocation
#define CreateRemoteThread DeniedThread
#include "../../tools/mat-live/publisher.h"
#undef CreateRemoteThread
#undef VirtualAllocEx
#include "../../src/spatial_audio/mat_capture_process.h"
#include "../../src/spatial_audio/mat_capture_reader.h"
#include "../../src/spatial_audio/mat_auto_source.h"
// Keep the production authentication code, but give this test process its own
// discovery name so the fixture never competes with an installed publisher.
namespace spatial_audio {
  inline const std::string mat_test_auto_pipe = "\\\\.\\pipe\\SunshineMatLive-test-auto-" + std::to_string(GetCurrentProcessId());
}
#define mat_auto_pipe mat_test_auto_pipe
#include "../../src/spatial_audio/native_mat_pipe_source.h"
#include "../../src/platform/windows/audio_route_state.h"
#include "../../src/platform/windows/audio_route_pipe.h"
#include "../../src/spatial_transport/mat_audio_recovery.h"
#include "../../tools/sonic-mat-live/native_output_relay.h"
#include "../../tools/sonic-mat-live/automatic_capture.h"
#include <atomic>
#include <iostream>
static void
CheckPipe(bool okay, const char *why) {
  if (!okay) throw std::runtime_error(why);
}
static void
SerialIoReuse() {
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-io-reuse-" + std::to_wstring(GetCurrentProcessId());
  struct Handles {
    HANDLE server = INVALID_HANDLE_VALUE, client = INVALID_HANDLE_VALUE;
    ~Handles() {
      if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
      if (server != INVALID_HANDLE_VALUE) CloseHandle(server);
    }
  } handles;
  handles.server = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, nullptr);
  CheckPipe(handles.server != INVALID_HANDLE_VALUE, "Reusable I/O fixture server");
  handles.client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
  CheckPipe(handles.client != INVALID_HANDLE_VALUE, "Reusable I/O fixture client");
  mat_capture::PipeIo client, server;
  // The first barrier read completes on the pipe. The *next* operation hits
  // the absolute deadline before transfer() runs, as when draining old records.
  mat_capture::Descriptor descriptor { mat_capture::native_object_source, 1, 2, 3, 4, 7, 42, 10000000 };
  uint8_t header[mat_capture::descriptor_bytes];
  mat_capture::encode_descriptor(header, descriptor);
  CheckPipe(server.transfer(handles.server, header, 8, true, 1000), "Queue restart prefix");
  bool can_reprepare = false, consumed_prefix = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  uint64_t sequence = 2, qpc = 77;
  try {
    mat_capture::restart_barrier([&](void *data, size_t size, bool writing) {
      if (consumed_prefix) std::this_thread::sleep_until(deadline);
      const auto remaining = spatial_audio::mat_pipe_time_left(deadline, 2000, false, can_reprepare, "restart timeout");
      CheckPipe(client.transfer(handles.client, data, DWORD(size), writing, remaining), "Read first restart prefix");
      consumed_prefix = true;
    }, sequence, qpc, descriptor);
    throw std::logic_error("Expired barrier accepted");
  } catch (const std::runtime_error &e) {
    CheckPipe(std::string_view(e.what()) == "restart timeout" && consumed_prefix && can_reprepare &&
      sequence == 2 && qpc == 77, "Draining restart deadline incorrectly blocked or reset the old generation");
  }
  try { spatial_audio::mat_pipe_time_left(deadline, 2000, true, can_reprepare, "restart timeout"); }
  catch (const std::runtime_error &) {}
  CheckPipe(!can_reprepare, "Cancellation at the same deadline must not request a replacement");
  uint32_t received = 0;
  CheckPipe(!client.transfer(handles.client, &received, sizeof(received), false, 20) && client.error() == ERROR_TIMEOUT,
    "Pending read must time out before event reuse");
  uint32_t sent = 0x12345678;
  CheckPipe(server.transfer(handles.server, &sent, sizeof(sent), true, 2000) &&
    client.transfer(handles.client, &received, sizeof(received), false, 2000) && received == sent,
    "Timed-out read consumed later data or left a stale event");
  unsigned polls = 0;
  CheckPipe(!client.transfer(handles.client, &received, sizeof(received), false, 2000, [&] { return ++polls > 1; }) &&
    client.error() == ERROR_OPERATION_ABORTED, "Pending read cancellation");
  for (unsigned n = 0; n < 32; ++n) {
    sent = n + 100;
    CheckPipe(server.transfer(handles.server, &sent, sizeof(sent), true, 2000) &&
      client.transfer(handles.client, &received, sizeof(received), false, 2000) && received == sent,
      "Cancelled read or event reuse corrupted the next transfer");
  }
}
static void
SourcePrepareBudget(bool cancel) {
  using namespace std::chrono_literals;
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-prepare-budget-" + std::to_wstring(GetCurrentProcessId()) +
    (cancel ? L"-cancel" : L"-timeout");
  HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, nullptr);
  CheckPipe(pipe != INVALID_HANDLE_VALUE, "Prepare-budget fixture pipe");
  spatial_audio::NativeMatPipeSource source;
  const auto began = std::chrono::steady_clock::now();
  const auto deadline = began + (cancel ? 2s : 80ms);
  source.cancel_when([&] { return cancel && std::chrono::steady_clock::now() >= began + 50ms; });
  std::string error;
  try {
    // The pipe is connected but never returns a descriptor. No real publisher
    // or audio route is used; the explicit producer is this test process.
    source.prepare(fs::path(name).string(), fs::path(native_mat_guard::image(GetCurrentProcess())).string(), true, 2000, deadline);
  } catch (const std::exception &e) { error = e.what(); }
  CloseHandle(pipe);
  const auto elapsed = std::chrono::steady_clock::now() - began;
  CheckPipe(source.state() == spatial_audio::State::fault && error == (cancel ?
      "MAT pipe read: cancelled (Win32 995)" : "MAT pipe read: timed out (Win32 1460)") &&
      elapsed >= (cancel ? 50ms : 80ms) && elapsed < 1s && source.can_reprepare() == !cancel,
    "Preparation deadline/cancellation classification or shared budget");
  std::cout << "PREPARE_BUDGET cancel=" << cancel << " retryable=" << source.can_reprepare()
            << " elapsedMs=" << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << '\n';
}
static void
SourceConnectDiagnostics() {
  using namespace std::chrono_literals;
  const auto pipe_name = L"\\\\.\\pipe\\SunshineMatLive-connect-test-" + std::to_wstring(GetCurrentProcessId());
  const auto verify = [&](const char *expected) {
    spatial_audio::NativeMatPipeSource source;
    std::string message;
    try {
      source.prepare(fs::path(pipe_name).string(), fs::path(native_mat_guard::image(GetCurrentProcess())).string(),
        false, 1000, std::chrono::steady_clock::now() + 40ms);
    } catch (const std::exception &e) { message = e.what(); }
    CheckPipe(source.can_reprepare() && message == expected &&
        spatial_audio::mat_live_status.snapshot().recent_error_stage == "pipe_connect", "Unclassified capture pipe failure");
    std::cout << "SOURCE_CONNECT " << message << "\n";
  };
  verify("MAT pipe open: capture pipe has not been published (Win32 2)");
  HANDLE server = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
    1, 4096, 4096, 0, nullptr);
  CheckPipe(server != INVALID_HANDLE_VALUE, "Create busy test pipe");
  HANDLE owner = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  CheckPipe(owner != INVALID_HANDLE_VALUE, "Lease busy test pipe");
  verify("MAT pipe open: all capture pipe instances are in use (Win32 231)");
  CloseHandle(owner);
  CloseHandle(server);

  server = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
    1, 4096, 4096, 0, nullptr);
  CheckPipe(server != INVALID_HANDLE_VALUE, "Create disconnect test pipe");
  HANDLE connect_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  CheckPipe(connect_event != nullptr, "Create disconnect test event");
  bool received_command = false;
  std::thread peer([&] {
    OVERLAPPED connection {};
    connection.hEvent = connect_event;
    bool connected = ConnectNamedPipe(server, &connection) != FALSE;
    if (!connected) {
      const auto code = GetLastError();
      if (code == ERROR_IO_PENDING) {
        if (WaitForSingleObject(connect_event, 1500) != WAIT_OBJECT_0) CancelIoEx(server, &connection);
        DWORD transferred = 0;
        connected = GetOverlappedResult(server, &connection, &transferred, TRUE) != FALSE;
      } else connected = code == ERROR_PIPE_CONNECTED;
    }
    char command[8] {};
    mat_capture::PipeIo reader;
    received_command = connected && reader.transfer(server, command, sizeof(command), false, 1500) &&
      memcmp(command, "MCAPOPEN", sizeof(command)) == 0;
    CloseHandle(server);
  });
  spatial_audio::NativeMatPipeSource source;
  std::string message;
  try {
    source.prepare(fs::path(pipe_name).string(), fs::path(native_mat_guard::image(GetCurrentProcess())).string());
  } catch (const std::exception &e) { message = e.what(); }
  peer.join();
  CloseHandle(connect_event);
  CheckPipe(received_command && source.can_reprepare() && message.starts_with("MAT pipe read: publisher disconnected (Win32 ") &&
    spatial_audio::mat_live_status.snapshot().recent_error_stage == "pipe_handshake", "Unclassified handshake disconnect");
  std::cout << "SOURCE_HANDSHAKE " << message << '\n';
}
static void
SourceOwnerDiagnostics() {
  const auto image = native_mat_guard::image(GetCurrentProcess());
  const auto name = L"Local\\SunshineMatStartupFailure-" + std::to_wstring(GetCurrentProcessId());
  spatial_audio::MatCaptureLaunch launch;
  launch.desktop = std::make_shared<spatial_audio::MatDesktopEndpoint>(name, true);
  const auto generation = launch.desktop->select(L"test-headphones");
  auto command = L"\"" + image + L"\" --exit-one " + name;
  STARTUPINFOW startup {sizeof(startup)};
  PROCESS_INFORMATION child {};
  CheckPipe(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child),
    "Start diagnostic child");
  CloseHandle(child.hThread);
  const auto exit = WaitForSingleObject(child.hProcess, 3000);
  const auto message = spatial_audio::mat_pipe_owner_error(child.hProcess, child.dwProcessId, "publisher", true);
  const auto query_only = spatial_audio::mat_pipe_owner_error(child.hProcess, child.dwProcessId, "audio engine", false);
  launch.process = child.hProcess;
  const auto terminal = launch.failure();
  CheckPipe(!launch.process && !launch.desktop && launch.last_generation == generation &&
      terminal.message.find("code 1") != std::string::npos &&
      terminal.message.find("Restart Sunshine") != std::string::npos &&
      launch.await_launch(std::chrono::steady_clock::now(), {}).message == terminal.message,
    "Failed capture retained stale process/selection or lost restart instructions");
  CheckPipe(terminal.message.find("test audio source initialization failed") != std::string::npos,
    "A startup failure before endpoint selection lost its first error on process exit");
  CheckPipe(exit == WAIT_OBJECT_0 && message == "publisher PID " + std::to_string(child.dwProcessId) + " exited with code 1" &&
      query_only == "audio engine PID " + std::to_string(child.dwProcessId) + " exited with code 1" &&
      spatial_audio::mat_pipe_owner_error(GetCurrentProcess(), GetCurrentProcessId(), "publisher", true).empty(),
    "Lost process identity or exit code in pipe diagnostics");
  std::cout << "SOURCE_OWNER " << message << '\n';
}

static void PendingCaptureLaunch() {
  using namespace std::chrono_literals;
  using Clock = std::chrono::steady_clock;
  spatial_audio::MatCaptureLaunch launch;
  bool cancelled = false, deadline = false;
  try { launch.await_launch(Clock::now() + 1s, [] { return true; }); }
  catch (const std::runtime_error &e) { cancelled = std::string_view(e.what()).find("cancelled") != std::string_view::npos; }
  try { launch.await_launch(Clock::now() + 20ms, {}); }
  catch (const std::runtime_error &e) { deadline = std::string_view(e.what()).find("authorization") != std::string_view::npos; }
  CheckPipe(cancelled && deadline, "Pending authorization ignored preparation cancellation/deadline");
  auto publish = std::thread([&] {
    Sleep(20);
    auto process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentProcessId());
    launch.finish_launch(process, process ? ERROR_SUCCESS : GetLastError());
  });
  const auto result = launch.await_launch(Clock::now() + 1s, {});
  publish.join();
  CheckPipe(result.message.empty() && launch.process, "Preparation outran publication of owner identity");
  spatial_audio::MatCaptureLaunch denied;
  denied.finish_launch(nullptr, ERROR_CANCELLED);
  const auto refusal = denied.await_launch(Clock::now(), {}).message;
  CheckPipe(refusal.find("cancelled") != std::string::npos && refusal.find("Restart Sunshine") != std::string::npos &&
    denied.await_launch(Clock::now() + 1s, {}).message == refusal && !denied.process,
    "A new connection changed an explicit authorization refusal");
  spatial_audio::MatCaptureLaunch standard_user;
  standard_user.desktop = std::make_shared<spatial_audio::MatDesktopEndpoint>(
    L"Local\\SunshineTestMatUnavailable-" + std::to_wstring(GetCurrentProcessId()), true);
  standard_user.finish_launch(nullptr, ERROR_ELEVATION_REQUIRED);
  CheckPipe(standard_user.await_launch(Clock::now(), {}).message.find("same Windows account") != std::string::npos &&
    !standard_user.desktop && !standard_user.process, "An unavailable same-account launch kept a pending endpoint");
}

static void FailedRouteCleanup(bool cancelled) {
  using namespace std::chrono_literals;
  using Clock = std::chrono::steady_clock;
  const auto name = LR"(\\.\pipe\SunshineTestMatCleanup-)" + std::to_wstring(GetCurrentProcessId());
  audio_route::RoutePipeLease lease;
  lease.pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
    PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4, 4, 0, nullptr);
  CheckPipe(lease.pipe != INVALID_HANDLE_VALUE, "Create isolated rollback pipe");
  audio_route::Handle client(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
  CheckPipe(client.get() != INVALID_HANDLE_VALUE, "Open isolated rollback pipe");
  lease.helper.reset(CreateEventW(nullptr, TRUE, TRUE, nullptr));
  const auto deadline = Clock::now() + (cancelled ? 1s : -1s);
  bool rolled_back = false;
  try { audio_route::wait_for_ack(lease.pipe, lease.helper.get(), deadline, [=] { return cancelled; }); }
  catch (const std::runtime_error &) {
    lease.recover_failed_ack([&](auto until) {
      DWORD available = 0;
      const bool peeked = PeekNamedPipe(client.get(), nullptr, 0, nullptr, &available, nullptr);
      const DWORD error = peeked ? ERROR_SUCCESS : GetLastError();
      CheckPipe(error == ERROR_BROKEN_PIPE && !lease.helper && lease.pipe == INVALID_HANDLE_VALUE,
        "Recovery must see EOF and release the failed helper before restoring");
      CheckPipe(until > Clock::now() && until <= Clock::now() + 2s, "Restoration reused expired/cancelled DESCRIBE budget");
      rolled_back = true;
    });
  }
  lease.close();
  CheckPipe(rolled_back, "Failed route selection skipped independent cleanup");
}

static void
StatusIdentityAndFirstError() {
  spatial_audio::MatLiveStatus status;
  status.acquired(12, 100, 34, 200);
  const auto first = status.snapshot();
  CheckPipe(!status.identify_source(12, 101, 34, 200, "native", "wrong", first.lease_generation),
    "Endpoint accepted a reused publisher PID");
  CheckPipe(!status.identify_source(12, 100, 34, 201, "native", "wrong", first.lease_generation),
    "Endpoint accepted a replaced engine");
  CheckPipe(status.identify_source(12, 100, 34, 200, "native", "endpoint-a", first.lease_generation),
    "Authenticated source endpoint");
  status.confirm_endpoint_generation(12, 100, 7);
  status.confirm_endpoint_generation(12, 101, 9);
  status.started();
  status.failed("First pipe fault", "pipe_payload", spatial_audio::MatLiveStatus::PipePosition { 17, 8 });
  status.failed("Secondary session exit", "pacing");
  status.record_timing("pipe_read", 250, 62000, 2, 1);
  const auto failed = status.snapshot();
  CheckPipe(failed.first_error == "First pipe fault" && failed.first_error_stage == "pipe_payload" &&
      failed.first_error_time_ms && failed.error_count == 2 && failed.last_error == "Secondary session exit" &&
      failed.first_error_pipe && failed.first_error_pipe->source_epoch == 17 && failed.first_error_pipe->completed_cycles == 8 &&
      failed.endpoint == "endpoint-a" && std::string(failed.state()) == "streaming" &&
      failed.timings.at("pipe_read").samples == 250 && failed.timings.at("pipe_read").over_60ms == 1,
    "Secondary failure or observer hid the first cause/current source");
  status.released(true);
  CheckPipe(status.snapshot().endpoint_generation == 7, "released lease lost confirmed endpoint generation");
  status.acquired(12, 100, 34, 200);
  CheckPipe(!status.snapshot().endpoint_generation, "reconnect inherited the prior endpoint generation");
  CheckPipe(!status.identify_source(12, 100, 34, 200, "native", "stale", first.lease_generation),
    "A status poll from an old lease identified a reconnected lease");
  const auto reconnected = status.snapshot();
  CheckPipe(reconnected.recent_error == "Secondary session exit" && reconnected.recent_error_stage == "pacing",
    "A successful reconnect hid the latest failure");
  CheckPipe(reconnected.first_error.empty() && reconnected.first_error_stage.empty() && !reconnected.error_count &&
      reconnected.endpoint.empty() && reconnected.timings.empty() && reconnected.lease_generation != first.lease_generation,
    "New lease retained old source/error/timings");
  status.released(false);
}
static void
DrainClock() {
  auto input = std::make_unique<receiver::Shared>();
  auto output = std::make_unique<spatial_stream::Output>();
  const uint64_t nonce[2] { 1, 2 };
  sonic_live::initialize_native_queue(*input, *output, 42, 7, nonce);
  spatial_audio::StreamRingSource source(*output, 7, 42);
  CheckPipe(source.start(), "Drain clock source start");
  std::vector<uint8_t> cycle(spatial_audio::carrier_bytes);
  memcpy(cycle.data(), "\x72\xf8\x1f\x4e\x16\x00\x02\x00", 8);
  const auto captured = receiver::qpc() + receiver::hz();
  for (unsigned n = 0; n < 4; ++n) {
    spatial_stream::Block block {};
    block.bytes = spatial_audio::process_bytes;
    block.frames = 480;
    block.sampleStart = n * 480;
    block.phase = n < 2 ? 2 : 3;
    block.captureQpc = n < 2 ? captured + n * receiver::hz() / 100 : 0;
    block.completedQpc = captured - receiver::hz();
    CheckPipe(spatial_stream::publish(*output, block, cycle.data() + (n % 2) * spatial_audio::process_bytes), "Drain clock publish");
  }
  spatial_audio::Frame frame;
  CheckPipe(source.read(frame) == spatial_audio::Read::frame && source.capture_qpc() == captured, "Source capture timestamp retained");
  CheckPipe(source.read(frame) == spatial_audio::Read::frame && source.phase() == 3 && source.capture_qpc() == captured + receiver::hz() / 50, "Drain switched from capture time to completion time");
  receiver::put(output->completed, 1);
  CheckPipe(source.read(frame) == spatial_audio::Read::ended, "Drain clock source EOS");
}
static void
AutomaticLifetime() {
  struct AclCase { const wchar_t *sddl; bool expected, parent; };
  for (const auto &[sddl, expected, parent] : std::vector<AclCase> {
         { L"O:BAG:BAD:(A;;FA;;;SY)(A;;FA;;;BA)(A;;GRGX;;;BU)", true, true },
         { L"O:BUG:BAD:(A;;FA;;;SY)(A;;FA;;;BA)", false, false },
         { L"O:BAG:BAD:(A;;FA;;;BA)(A;;GW;;;AU)", false, false },
         { L"O:BAG:BAD:(A;;FA;;;BA)(A;;WD;;;BU)", false, false },
         { L"O:BAG:BAD:(A;;FA;;;BA)(A;;0x2;;;BU)", false, true },
         { L"O:BAG:BAD:(A;;FA;;;BA)(A;;0x40;;;BU)", false, false },
         { L"O:BAG:BA", false, false } }) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    CheckPipe(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr), "Test deployment ACL");
    PSID owner = nullptr;
    PACL acl = nullptr;
    BOOL present = FALSE, unused = FALSE;
    CheckPipe(GetSecurityDescriptorOwner(descriptor, &owner, &unused) && GetSecurityDescriptorDacl(descriptor, &present, &acl, &unused), "Read test deployment ACL");
    const bool accepted = spatial_audio::mat_protected_acl(owner, acl);
    const bool parentAccepted = spatial_audio::mat_protected_acl(owner, acl, true);
    LocalFree(descriptor);
    CheckPipe(accepted == expected, "Installed capture ACL policy");
    CheckPipe(parentAccepted == parent, "ProgramData parent ownership and delete protection");
  }
  const auto host = spatial_audio::mat_capture_identity(GetCurrentProcess());
  auto different = host;
  ++different.session;
  CheckPipe(host != different, "same account in another session must be isolated");
  different = host;
  different.sid = L"S-1-0-0";
  CheckPipe(host != different, "another account cannot own automatic MAT capture");
  PSECURITY_DESCRIPTOR endpoint_sd = nullptr;
  CheckPipe(ConvertStringSecurityDescriptorToSecurityDescriptorW(spatial_audio::mat_endpoint_sddl(host).c_str(),
    SDDL_REVISION_1, &endpoint_sd, nullptr), "private endpoint ACL");
  PACL endpoint_dacl = nullptr;
  BOOL has_dacl = FALSE, defaulted = FALSE;
  CheckPipe(GetSecurityDescriptorDacl(endpoint_sd, &has_dacl, &endpoint_dacl, &defaulted) &&
    has_dacl && endpoint_dacl && endpoint_dacl->AceCount == 2, "endpoint only permits host and SYSTEM");
  PSID host_sid = nullptr;
  CheckPipe(ConvertStringSidToSidW(host.sid.c_str(), &host_sid), "host sid");
  for (DWORD n = 0; n < endpoint_dacl->AceCount; ++n) {
    void *entry = nullptr;
    CheckPipe(GetAce(endpoint_dacl, n, &entry), "endpoint ACE");
    const auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(entry);
    CheckPipe(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && (EqualSid((PSID)&ace->SidStart, host_sid) ||
      IsWellKnownSid((PSID)&ace->SidStart, WinLocalSystemSid)), "unexpected endpoint principal");
  }
  SECURITY_ATTRIBUTES endpoint_attributes {sizeof(endpoint_attributes), endpoint_sd, FALSE};
  const auto ename = L"Local\\SunshineTestEndpointAccess-" + std::to_wstring(GetCurrentProcessId());
  spatial_audio::MatDesktopEndpoint parent(ename, true, &endpoint_attributes);
  spatial_audio::MatDesktopEndpoint child(ename, false);
  auto generation = parent.select(L"test");
  child.complete(generation, L"test");
  CheckPipe(parent.ready(generation), "same account can confirm the endpoint");
  LocalFree(host_sid);
  LocalFree(endpoint_sd);
  const auto name = L"Local\\SunshineMatLiveOwner-test-" + std::to_wstring(GetCurrentProcessId());
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  CheckPipe(ConvertStringSecurityDescriptorToSecurityDescriptorW(spatial_audio::mat_capture_stop_sddl, SDDL_REVISION_1, &descriptor, nullptr), "Owner stop ACL");
  PACL acl = nullptr;
  BOOL present = FALSE, unused = FALSE;
  CheckPipe(GetSecurityDescriptorDacl(descriptor, &present, &acl, &unused) && present && acl, "Owner stop DACL");
  bool observerFound = false;
  for (DWORD i = 0; i < acl->AceCount; ++i) {
    void *entry = nullptr;
    CheckPipe(GetAce(acl, i, &entry), "Read owner stop ACL");
    if (static_cast<ACE_HEADER *>(entry)->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
    const auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(entry);
    if (IsWellKnownSid((PSID) &ace->SidStart, WinAuthenticatedUserSid)) {
      CheckPipe(ace->Mask == SYNCHRONIZE, "Observers may wait but must not signal owner stop");
      observerFound = true;
    }
  }
  CheckPipe(observerFound, "Owner stop observer grant missing");
  SECURITY_ATTRIBUTES sa { sizeof(sa), descriptor, FALSE };
  HANDLE stop = CreateEventW(&sa, TRUE, FALSE, name.c_str());
  LocalFree(descriptor);
  CheckPipe(stop && SetEvent(stop) && ResetEvent(stop), "Creator must retain stop control");
  const auto created = native_mat_guard::created(GetCurrentProcess());
  bool rejected = false;
  try {
    sonic_live::CaptureOwner wrong(GetCurrentProcessId(), created + 1, name.c_str());
  }
  catch (...) {
    rejected = true;
  }
  CheckPipe(rejected, "Automatic capture accepted a reused owner PID");
  {
    sonic_live::CaptureOwner owner(GetCurrentProcessId(), created, name.c_str());
    CheckPipe(!owner.cancelled(), "Fresh owner was cancelled");
    owner.monitor(interrupted);
    SetEvent(stop);
    const auto until = GetTickCount64() + 1000;
    while (!interrupted && GetTickCount64() < until) Sleep(1);
    CheckPipe(interrupted && owner.cancelled(), "MAT switch stop did not reach capture");
  }
  InterlockedExchange(&interrupted, 0);
  ResetEvent(stop);
  {
    // A real ordinary child exits; no remote threads, capture or elevation.
    const auto image = native_mat_guard::image(GetCurrentProcess());
    auto command = L"\"" + image + L"\" --owner-child";
    STARTUPINFOW startup { sizeof(startup) };
    PROCESS_INFORMATION child {};
    CheckPipe(CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child), "Start lifecycle test child");
    CloseHandle(child.hThread);
    sonic_live::CaptureOwner owner(child.dwProcessId, native_mat_guard::created(child.hProcess), name.c_str());
    owner.monitor(interrupted);
    CheckPipe(WaitForSingleObject(child.hProcess, 2000) == WAIT_OBJECT_0, "Lifecycle child did not exit");
    CloseHandle(child.hProcess);
    const auto until = GetTickCount64() + 1000;
    while (!interrupted && GetTickCount64() < until) Sleep(1);
    CheckPipe(interrupted, "Owner exit did not stop MAT capture");
  }
  CloseHandle(stop);
  InterlockedExchange(&interrupted, 0);
  CheckPipe(!spatial_audio::mat_installed_image(native_mat_guard::image(GetCurrentProcess())), "Uninstalled test image trusted");
  spatial_audio::MatCaptureProcess missing;
  missing.start();
  CheckPipe(missing.failure().encoder == spatial_audio::MatEncoderFailure::missing,
    "Uninstalled capture did not report the missing encoder capability");
  missing.stop();
}
static void
StartupFailureCleanup() {
  // Real own-process allocation; the OS denies writes on the first handle.
  // The second case injects thread-creation failure before any entry can run.
  for (bool copyFailure : { true, false }) {
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | (copyFailure ? 0 : PROCESS_VM_WRITE), FALSE, GetCurrentProcessId());
    CheckPipe(process != nullptr, "Open restricted own-process handle");
    lastAllocation = nullptr;
    bool rejected = false;
    try {
      if (copyFailure) {
        const int value = 42;
        RemoteCopy(process, &value, sizeof(value));
      }
      else
        LoadTap(process, GetCurrentProcessId(), L"mat-cleanup-test-not-loaded.dll");
    }
    catch (const std::runtime_error &error) {
      rejected = std::string(error.what()) == (copyFailure ? "WriteProcessMemory" : "CreateRemoteThread");
    }
    MEMORY_BASIC_INFORMATION memory {};
    const bool released = lastAllocation && VirtualQueryEx(process, lastAllocation, &memory, sizeof(memory)) == sizeof(memory) && memory.State == MEM_FREE;
    CloseHandle(process);
    CheckPipe(rejected && released, "Startup failure retained remote argument memory");
  }
}
static void
Run(unsigned mode) {
  Shared shared;
  shared.ready = true;
  shared.encoder = 42;
  shared.last_cycle = GetTickCount64();
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-eos-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(mode);
  mat_capture::Descriptor descriptor { mat_capture::test_source, GetCurrentProcessId(), GetCurrentProcessId(), 1, 1, 7, 42, 10000000 };
  std::string serverError;
  std::atomic<bool> finished = false;
  HANDLE client = INVALID_HANDLE_VALUE;
  std::thread server([&] {try{Serve(shared,name,descriptor);}catch(const std::exception& e){serverError=e.what();}finished=true; });
  std::exception_ptr failure;
  try {
    auto until = GetTickCount64() + 2000;
    while (client == INVALID_HANDLE_VALUE && GetTickCount64() < until) {
      client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
      if (client == INVALID_HANDLE_VALUE) Sleep(1);
    }
    CheckPipe(client != INVALID_HANDLE_VALUE, "Connect own-process pipe");
    char command[8];
    memcpy(command, "MCAPOPEN", 8);
    CheckPipe(Io(client, command, 8, true, 2000), "OPEN");
    uint8_t header[mat_capture::descriptor_bytes];
    CheckPipe(Io(client, header, sizeof(header), false, 2000), "Descriptor");
    mat_capture::Descriptor decoded;
    CheckPipe(!mat_capture::decode_descriptor(header, decoded), "Generated fixture must stay forbidden as native input");
    memcpy(command, "MCAPPLAY", 8);
    CheckPipe(Io(client, command, 8, true, 2000), "PLAY");
    until = GetTickCount64() + 2000;
    for (;;) {
      bool playing = false;
      {
        std::lock_guard lock(shared.mutex);
        playing = shared.playing;
      }
      if (playing) break;
      CheckPipe(GetTickCount64() < until, "PLAY admission");
      Sleep(1);
    }
    Cycle cycle {};
    memcpy(cycle.bytes.data(), "\x72\xf8\x1f\x4e\x16\x00\x02\x00", 8);
    cycle.qpc = Qpc() + (mode == 0 ? descriptor.qpc_hz : 0);
    {
      std::lock_guard lock(shared.mutex);
      shared.queue.push_back(cycle);
      shared.last_cycle = GetTickCount64();
      shared.ended = true;
      shared.changed.notify_all();
    }
    // Make the producer finish writing before consuming the tail. A write
    // completing into a pipe buffer does not mean the client consumed it.
    Sleep(100);
    uint64_t next = 0, last = 0;
    spatial_audio::Frame frame;
    std::vector<uint8_t> scratch;
    bool ackAttempted = false, ended = false;
    auto io = [&](void *data, size_t n, bool writing) {
      if (writing) {
        ackAttempted = true;
        if (mode == 2) throw std::runtime_error("Simulated acknowledgement cancellation");
        if (mode == 1) mat_put64(static_cast<uint8_t *>(data) + 8, 999);
      }
      CheckPipe(Io(client, data, (DWORD) n, writing, 2000), "Tail pipe I/O");
    };
    CheckPipe(mat_capture::read_record(io, next, last, 7, 42, frame, scratch) == spatial_audio::Read::frame && next == 1 && frame.epoch == 7 && frame.domain == 42 && std::equal(frame.bytes.begin(), frame.bytes.end(), cycle.bytes.begin()), "Production reader final cycle");
    try {
      ended = mat_capture::read_record(io, next, last, 7, 42, frame, scratch) == spatial_audio::Read::ended;
    }
    catch (...) {
      if (mode != 2) throw;
    }
    CheckPipe(ackAttempted && (ended == (mode != 2)), "Unacknowledged EOS must not become clean end");
    if (mode == 2) {
      auto began = GetTickCount64();
      while (!finished && GetTickCount64() - began < 3000) Sleep(1);
      CheckPipe(finished, "Missing acknowledgement must be bounded");
    }
    CloseHandle(client);
    client = INVALID_HANDLE_VALUE;
    server.join();
    CheckPipe(serverError.empty(), "Server exception");
    CheckPipe(shared.acknowledged_leases == (mode == 0 ? 1u : 0u), "Wrong/missing end acknowledgement accepted");
    CheckPipe(mode == 0 ? shared.delivered_sha256 == "b51894f456731ba3171663abe5305090f366ee778eb56cece1009e90005f4898" : shared.delivered_sha256.empty(), "Producer stream SHA oracle / failed lease publication");
  }
  catch (...) {
    failure = std::current_exception();
  }
  if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
  if (server.joinable()) {
    Broken(shared, "Test cleanup");
    server.join();
  }
  if (failure) std::rethrow_exception(failure);
}
static void
ColdSourceReady(bool cancel) {
  Shared shared;
  shared.encoder = 42;
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-cold-ready-" + std::to_wstring(GetCurrentProcessId()) + (cancel ? L"-cancel" : L"-ready");
  LARGE_INTEGER hz {};
  QueryPerformanceFrequency(&hz);
  mat_capture::Descriptor descriptor { mat_capture::test_source, GetCurrentProcessId(), GetCurrentProcessId(), 1, 1, 7, 42, uint64_t(hz.QuadPart) };
  std::string serverError;
  std::thread server([&] { try { Serve(shared, name, descriptor); } catch (const std::exception &e) { serverError = e.what(); } });
  std::thread producer;
  if (!cancel) producer = std::thread([&] {
    Sleep(150);
    std::lock_guard lock(shared.mutex);
    shared.ready = true;
    shared.last_cycle = GetTickCount64();
    shared.changed.notify_all();
  });
  const auto began = GetTickCount64();
  spatial_audio::NativeMatPipeSource source;
  source.cancel_when([&] { return cancel && GetTickCount64() - began >= 50; });
  std::string error;
  try {
    // This uses production preparation, including descriptor rejection. Test
    // bytes must reach that rejection only after readiness, without OPN3 fallback.
    source.prepare(fs::path(name).string(), fs::path(native_mat_guard::image(GetCurrentProcess())).string(), true, 2000);
  } catch (const std::exception &e) { error = e.what(); }
  const auto elapsed = GetTickCount64() - began;
  bool readyAtReturn;
  { std::lock_guard lock(shared.mutex); readyAtReturn = shared.ready; }
  Broken(shared, "Cold-ready fixture cleanup");
  if (producer.joinable()) producer.join();
  server.join();
  CheckPipe(serverError.empty(), "Cold-ready server failed");
  if (cancel) {
    CheckPipe(!readyAtReturn && elapsed < 1000 && error == "MAT pipe cancelled", "Cancel while waiting for initial source readiness");
  } else {
    CheckPipe(readyAtReturn && elapsed >= 100 && elapsed < 2000 && source.supports_restart() &&
      error == "Native MAT descriptor (test/file sources forbidden)", "Cold source failed before readiness, lost recovery negotiation, or bypassed native authentication");
  }
  printf("COLD_SOURCE_READY cancel=%u elapsedMs=%llu readyAtReturn=%u recoveryRetained=%u error=%s\n",
    unsigned(cancel), elapsed, unsigned(readyAtReturn), unsigned(source.supports_restart()), error.c_str());
}
// Only the PCM device is replaced. Production selection, two-block lookahead,
// encoded-cycle confirmation, pipe negotiation and descriptor checks all run.
struct FixturePcmSource {
  std::wstring id;
  unsigned rounds = 0;
  int64_t last = 0;
  explicit FixturePcmSource(const std::wstring &endpoint): id(endpoint) {
    if (id == L"missing") throw std::runtime_error("Fixture endpoint unavailable");
  }
  const std::wstring &endpoint() const { return id; }
  uint32_t mask() const { return 3; }
  int64_t captured_until_qpc() const { return last; }
  bool next(sonic_live::BedBlock &block, DWORD) {
    if (rounds == 4) return false;
    ++rounds;
    block.firstQpc = last ? last + 1 : receiver::qpc() + 1;
    block.lastQpc = block.firstQpc + receiver::hz() / 100 - 1;
    last = block.lastQpc;
    block.pcm.assign(2 * receiver::frames, 0);
    return true;
  }
};
static void AbandonedReaderMapping() {
  const auto name = L"Local\\SunshineMatAbandonedReader-" + std::to_wstring(GetCurrentProcessId());
  spatial_audio::MatDesktopEndpoint host(name, true), reader(name, false);
  sonic_live::DesktopPcmReader<FixturePcmSource> capture(L"", &reader);
  const auto selected = host.select(L"missing");
  CheckPipe(!capture.next() && host.reported_error() == "Fixture endpoint unavailable", "Recoverable WASAPI failure fixture");
  audio_route::Handle mutex(OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, (name + L"-endpoint-lock").c_str()));
  CheckPipe(bool(mutex), "Open isolated endpoint mutex");
  DWORD acquired = WAIT_FAILED;
  std::thread abandoned([&] { acquired = WaitForSingleObject(mutex.get(), 1000); });
  abandoned.join();
  CheckPipe(acquired == WAIT_OBJECT_0, "Fixture did not abandon endpoint record");
  try {
    const auto until = GetTickCount64() + 500;
    while (GetTickCount64() < until) { capture.next(); Sleep(1); }
    throw std::logic_error("Polling continued after record owner exited");
  }
  catch (const std::runtime_error &e) {
    CheckPipe(std::string_view(e.what()) == "WASAPI endpoint selection was interrupted" && host.last_requested() == selected,
      "Abandoned endpoint was mistaken for a retryable WASAPI loss");
  }
}
static void ReselectStaleSource() {
  const auto stem = L"SunshineMatReselect-" + std::to_wstring(GetCurrentProcessId());
  spatial_audio::MatDesktopEndpoint host(L"Local\\" + stem, true), reader(L"Local\\" + stem, false);
  sonic_live::DesktopPcmReader<FixturePcmSource> capture(L"", &reader);
  Shared shared;
  const auto first = host.select(L"first");
  const auto *input = capture.next();
  CheckPipe(input != nullptr, "First device did not produce initial PCM");
  const auto prior = input->header.firstQpc;
  CheckPipe(capture.next() != nullptr, "Second half missing");
  shared.record_encoded_cycle(true, prior, 42, GetTickCount64());
  capture.confirm_output(shared.recent_source_qpc(GetTickCount64()));
  CheckPipe(host.ready(first), "First full source cycle was not confirmed");
  const auto missing = host.select(L"missing");
  const auto lost_until = GetTickCount64() + 500;
  while (capture.has_source() && GetTickCount64() < lost_until) { capture.next(); Sleep(1); }
  CheckPipe(!capture.has_source(), "Invalid endpoint retained the old source");
  try { host.ready(missing); throw std::logic_error("Invalid endpoint was accepted"); }
  catch (const std::runtime_error &e) { CheckPipe(std::string_view(e.what()) == "Fixture endpoint unavailable", "Lost endpoint error"); }
  Sleep(2050);
  const auto next = host.select(L"second");
  input = capture.next();
  CheckPipe(input != nullptr, "Reselected device did not supply first half cycle");
  const auto first_qpc = input->header.firstQpc;
  capture.confirm_output(shared.recent_source_qpc(GetTickCount64()));
  CheckPipe(!host.ready(next), "First half confirmed a stale publisher after idle");
  shared.record_encoded_cycle(false, first_qpc, 42, GetTickCount64());
  capture.confirm_output(shared.recent_source_qpc(GetTickCount64()));
  CheckPipe(!host.ready(next), "Warm-up output confirmed current endpoint");
  shared.record_encoded_cycle(true, prior, 42, GetTickCount64());
  capture.confirm_output(shared.recent_source_qpc(GetTickCount64()));
  CheckPipe(!host.ready(next), "Previous endpoint confirmed current selection");
  CheckPipe(capture.next() != nullptr, "Reselected device did not supply second half cycle");
  shared.record_encoded_cycle(true, first_qpc, 42, GetTickCount64());
  capture.confirm_output(shared.recent_source_qpc(GetTickCount64()));
  CheckPipe(host.ready(next) && shared.ready && shared.source_qpc == uint64_t(first_qpc), "Missing current full cycle");

  const auto pipe = LR"(\\.\pipe\SunshineMatLive-reselect-)" + stem;
  mat_capture::Descriptor descriptor { mat_capture::test_source, GetCurrentProcessId(), GetCurrentProcessId(), 1, 1, 7, 42, uint64_t(receiver::hz()) };
  std::string server_error;
  std::thread server([&] { try { Serve(shared, pipe, descriptor); } catch (const std::exception &e) { server_error = e.what(); } });
  spatial_audio::NativeMatPipeSource source;
  std::string error;
  try { source.prepare(fs::path(pipe).string(), fs::path(native_mat_guard::image(GetCurrentProcess())).string(), true, 1000); }
  catch (const std::exception &e) { error = e.what(); }
  Broken(shared, "Reselect test complete");
  server.join();
  CheckPipe(server_error.empty() && source.supports_restart() && error == "Native MAT descriptor (test/file sources forbidden)",
    "New complete cycle failed OPN3 negotiation or bypassed authentication");

  host.capture_stopped("Permanent reader retirement");
  try {
    const auto until = GetTickCount64() + 500;
    while (GetTickCount64() < until) { capture.next(); Sleep(1); }
    throw std::logic_error("Retired mapping remained in PCM polling");
  }
  catch (const std::runtime_error &e) {
    CheckPipe(std::string_view(e.what()) == "Permanent reader retirement" && host.last_requested() == next,
      "Lost selection generation or terminal reader fault");
  }
}
static void
DeliveryLeaseFailure(bool expireWrite = false) {
  Shared shared;
  shared.ready = true;
  shared.encoder = 42;
  shared.last_cycle = GetTickCount64();
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-delivery-failure-" + std::to_wstring(GetCurrentProcessId()) + (expireWrite ? L"-age" : L"-capacity");
  mat_capture::Descriptor descriptor { mat_capture::test_source, GetCurrentProcessId(), GetCurrentProcessId(), 1, 1, 7, 42, 10000000 };
  std::atomic<unsigned> starts {0}, restores {0};
  std::exception_ptr failure;
  HANDLE client = INVALID_HANDLE_VALUE;
  std::thread server([&] {
    try {
      Serve(shared, name, descriptor, [&](bool opening) {
        if (opening) {
          CheckPipe(starts.load() == restores.load(), "New lease opened before old route restoration");
          ++starts;
        } else ++restores;
      });
    } catch (...) { Broken(shared, "Delivery fixture server failed"); }
  });
  const auto open = [&] {
    const auto deadline = GetTickCount64() + 2000;
    do {
      client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
      if (client != INVALID_HANDLE_VALUE) break;
      Sleep(1);
    } while (GetTickCount64() < deadline);
    CheckPipe(client != INVALID_HANDLE_VALUE, "Fresh lease after delivery failure");
    char command[8];
    memcpy(command, "MCAPOPN3", 8);
    uint8_t header[mat_capture::descriptor_bytes];
    CheckPipe(Io(client, command, 8, true, 2000) && Io(client, header, sizeof(header), false, 2000), "Delivery fixture OPEN");
  };
  try {
    open();
    char command[8];
    memcpy(command, "MCAPPLAY", 8);
    CheckPipe(Io(client, command, 8, true, 2000), "Delivery fixture PLAY");
    const auto deadline = GetTickCount64() + 2000;
    for (;;) {
      std::lock_guard lock(shared.mutex);
      if (shared.playing) break;
      CheckPipe(GetTickCount64() < deadline, "Delivery fixture playing");
      // The mutex is released on each iteration.
      std::this_thread::yield();
    }
    {
      std::lock_guard lock(shared.mutex);
      for (unsigned n = 0; n < 10; ++n) {
        Cycle cycle {};
        memcpy(cycle.bytes.data(), "\x72\xf8\x1f\x4e\x16\x00\x02\x00", 8);
        cycle.qpc = Qpc();
        shared.queue.push_back(cycle);
      }
      shared.changed.notify_all();
    }
    Sleep(100); // An unread client fills the 128 KiB pipe and blocks a write.
    {
      std::lock_guard lock(shared.mutex);
      CheckPipe(shared.queue.size() > 0 && shared.queue.size() < 10, "Fixture must have an in-flight blocked write");
      if (expireWrite) {
        // All queued and in-flight cycles are now older than this one-tick
        // budget. The actual production write callback must expire the lease.
        shared.max_cycle_age_ticks = 1;
      } else {
        shared.lease_failed = true;
        shared.playing = false;
      }
      shared.changed.notify_all();
    }
    const auto cancelled = GetTickCount64();
    while (!restores && GetTickCount64() - cancelled < 1000) Sleep(1);
    CheckPipe(restores == 1, "Blocked write was not cancelled before its 2-second timeout");
    if (expireWrite) {
      std::lock_guard lock(shared.mutex);
      CheckPipe(std::string_view(shared.budget_reason) == "pipe_write_age" && shared.budget_age_ticks > 0,
        "Blocked write lost its original diagnostic stage or age");
    }
    CloseHandle(client);
    client = INVALID_HANDLE_VALUE;
    open();
    {
      std::lock_guard lock(shared.mutex);
      CheckPipe(!shared.failed && !shared.lease_failed && shared.ready && shared.queue.empty() && starts == 2,
        "Fresh lease retained old failure/data or lost native source");
    }
    CloseHandle(client);
    client = INVALID_HANDLE_VALUE;
  } catch (...) { failure = std::current_exception(); }
  if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
  Broken(shared, "Delivery test cleanup");
  server.join();
  if (failure) std::rethrow_exception(failure);
  CheckPipe(starts == 2 && restores == 2, "Delivery route ownership was not balanced");
}
static void
Reconnect(bool sourceFailure, std::string_view background = {}) {
  Shared shared;
  shared.ready = true;
  shared.encoder = 42;
  shared.last_cycle = GetTickCount64();
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-reconnect-" + std::to_wstring(GetCurrentProcessId()) + (sourceFailure ? L"-fault" : L"-resume");
  mat_capture::Descriptor descriptor { mat_capture::test_source, GetCurrentProcessId(), GetCurrentProcessId(), 1, 1, 7, 42, 10000000 };
  std::exception_ptr failure;
  std::string serverError;
  HANDLE client = INVALID_HANDLE_VALUE;
  std::thread server([&] {try{Serve(shared,name,descriptor);}catch(const std::exception& e){serverError=e.what();} });
  const auto open = [&] {
    auto until = GetTickCount64() + 2000;
    do {
      client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
      if (client != INVALID_HANDLE_VALUE) break;
      Sleep(1);
    } while (GetTickCount64() < until);
    CheckPipe(client != INVALID_HANDLE_VALUE, "Reconnect exclusive lease");
    char command[8];
    memcpy(command, "MCAPOPEN", 8);
    CheckPipe(Io(client, command, 8, true, 2000), "Reconnect OPEN");
    uint8_t header[mat_capture::descriptor_bytes];
    CheckPipe(Io(client, header, sizeof(header), false, 2000), "Reconnect descriptor");
    mat_capture::Descriptor decoded;
    CheckPipe(!mat_capture::decode_descriptor(header, decoded), "Reconnect fixture must not authenticate as native");
  };
  const auto play = [&] {
    char command[8];
    memcpy(command, "MCAPPLAY", 8);
    CheckPipe(Io(client, command, 8, true, 2000), "Reconnect PLAY");
    auto until = GetTickCount64() + 2000;
    for (;;) {
      {
        std::lock_guard lock(shared.mutex);
        if (shared.playing) break;
      }
      CheckPipe(GetTickCount64() < until, "Reconnect PLAY admission");
      Sleep(1);
    }
  };
  const auto cycle = [](uint8_t tag) {Cycle c{};memcpy(c.bytes.data(),"\x72\xf8\x1f\x4e\x16\x00\x02\x00",8);c.bytes[8]=tag;c.qpc=Qpc();return c; };
  const auto enqueue = [&](const Cycle &c, bool end) {std::lock_guard lock(shared.mutex);shared.queue.push_back(c);shared.last_cycle=GetTickCount64();shared.ended=end;shared.changed.notify_all(); };
  std::vector<uint8_t> scratch;
  const auto read = [&](uint64_t &next, uint64_t &last, spatial_audio::Frame &frame) { return mat_capture::read_record([&](void *p, size_t n, bool writing) { CheckPipe(Io(client, p, (DWORD) n, writing, 2000), "Reconnect record I/O"); }, next, last, 7, 42, frame, scratch); };
  try {
    // An already leased publisher can also belong to a different host process.
    open();
    CheckPipe(spatial_audio::NativeMatPipeSource::busy(name), "DESCRIBE must detect an occupied pipe without taking a lease");
    spatial_audio::NativeMatPipeSource contender;
    const auto began = std::chrono::steady_clock::now();
    try { contender.prepare(std::filesystem::path(name).string(), "unused", true, 2000, began + std::chrono::seconds(2), false); }
    catch (const std::runtime_error &) {}
    CheckPipe(contender.can_reprepare() && std::chrono::steady_clock::now() - began < std::chrono::milliseconds(300), "Busy DESCRIBE must be immediately retryable");
    // DESCRIBE/prepare cancellation must release the single lease before PLAY.
    CloseHandle(client);
    client = INVALID_HANDLE_VALUE;
    open();
    play();
    // No queued data races the disconnect: the publisher's PeekNamedPipe
    // observes this disconnect and records its own Win32 error.
    CloseHandle(client);
    client = INVALID_HANDLE_VALUE;
    open();
    play();
    if (sourceFailure) {
      Broken(shared, "Controlled source failure, no clean EOS");
      uint64_t next = 0, last = 0;
      spatial_audio::Frame frame;
      bool rejected = false;
      try {
        read(next, last, frame);
      }
      catch (...) {
        rejected = true;
      }
      CheckPipe(rejected, "Source failure fabricated EOS");
    }
    else {
      enqueue(cycle(0x11), false);
      uint64_t next = 0, last = 0;
      spatial_audio::Frame frame;
      CheckPipe(read(next, last, frame) == spatial_audio::Read::frame && next == 1 && frame.bytes[8] == 0x11, "First lease data");
      if (background.empty()) {
        CloseHandle(client);
        client = INVALID_HANDLE_VALUE;
        enqueue(cycle(0x22), false);
      } else {
        spatial_transport::MatAudioRecovery recovery;
        recovery.initialize(7, 2, 42);
        MAT_BACKGROUND pause {MAT_BG_SUSPEND, 1, 0, 7};
        CheckPipe(recovery.receive_background(pause), "Background request");
        // Drive the same producer barrier used by audioThread. The source keeps
        // publishing during a pause longer than the publisher's PLAY timeout.
        std::atomic<bool> finished = false, acknowledged = false;
        std::exception_ptr publisherError;
        std::thread publisher([&] {
          try {
            NativeOutputRelay pcm;
            auto nextCycle = std::chrono::steady_clock::now();
            for (unsigned n = 0; n < 1550; ++n) {
              auto c = cycle(0x22);
              if (background == "pcm") {
                std::span<const BYTE> bytes(c.bytes);
                pcm.publish(shared, {c.qpc, bytes.first(spatial_audio::process_bytes), bytes.last(spatial_audio::process_bytes)});
              } else {
                // Model native_session's four-cycle object-source admission.
                std::lock_guard lock(shared.mutex);
                ++shared.cycles;
                shared.last_cycle = GetTickCount64();
                if (shared.playing && c.qpc >= shared.play_qpc) {
                  CheckPipe(shared.queue.size() < 4, "Objects publisher overflow");
                  shared.queue.push_back(std::move(c));
                  shared.changed.notify_all();
                }
              }
              if (auto state = recovery.take_background_reply()) acknowledged = state->verb == MAT_BG_SUSPENDED;
              nextCycle += std::chrono::milliseconds(20);
              std::this_thread::sleep_until(nextCycle);
            }
            std::lock_guard lock(shared.mutex);
            CheckPipe(acknowledged && !shared.playing && !shared.failed && !shared.lease_failed &&
                      shared.cycles >= 1550 && shared.queue.empty(), "Background publisher stalled or collected stale cycles");
          } catch (...) { publisherError = std::current_exception(); }
          MAT_BACKGROUND resume {MAT_BG_RESUME, 2, 0, 7};
          recovery.receive_background(resume);
          finished = true;
        });
        recovery.wait_background([&] {
          CloseHandle(client);
          client = INVALID_HANDLE_VALUE;
        }, [] { return true; }, [&] { return finished.load(); });
        publisher.join();
        if (publisherError) std::rethrow_exception(publisherError);
        // The relay's descriptor identity normally comes from the native
        // records. Restore the synthetic fixture's ID before OPEN.
        { std::lock_guard lock(shared.mutex); shared.encoder = 42; }
      }
      open();
      {
        std::lock_guard lock(shared.mutex);
        CheckPipe(!shared.playing && !shared.failed && shared.queue.empty(), "Disconnected lease retained data/admission");
        shared.queue.push_back(cycle(0x33));
      }
      play();
      {
        std::lock_guard lock(shared.mutex);
        CheckPipe(shared.queue.empty(), "New PLAY retained pre-PLAY data");
      }
      enqueue(cycle(0x44), true);
      next = 0;
      last = 0;
      CheckPipe(read(next, last, frame) == spatial_audio::Read::frame && next == 1 && frame.bytes[8] == 0x44, "Reconnect sequence/cutoff mixed old cycle");
      CheckPipe(read(next, last, frame) == spatial_audio::Read::ended, "Reconnect clean EOS");
    }
    CloseHandle(client);
    client = INVALID_HANDLE_VALUE;
    server.join();
    CheckPipe(serverError.empty() && shared.acknowledged_leases == (sourceFailure ? 0u : 1u), "Reconnect lease/EOS accounting");
    CheckPipe(!shared.playing && shared.queue.empty(), "Reconnect final lease release");
  }
  catch (...) {
    failure = std::current_exception();
  }
  if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
  if (server.joinable()) {
    Broken(shared, "Reconnect test cleanup");
    server.join();
  }
  if (failure) std::rethrow_exception(failure);
}
static void
Restart(unsigned mode) {
  Shared shared;
  shared.ready = true;
  shared.encoder = 42;
  shared.last_cycle = GetTickCount64();
  const auto name = L"\\\\.\\pipe\\SunshineMatLive-restart-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(mode);
  // This descriptor exercises only the byte barrier. NativeMatPipeSource still
  // rejects this process as audiodg; no authenticated native source is mocked.
  mat_capture::Descriptor descriptor { mat_capture::native_object_source, GetCurrentProcessId(), GetCurrentProcessId(), 1, 1, 7, 42, 10000000 };
  std::array<std::wstring, 3> defaults { L"console-original", L"media-original", L"communications-original" };
  const auto original = defaults;
  audio_route::BedRouteState route;
  constexpr audio_route::RouteOwner owner {1, 1, 1};
  std::atomic<unsigned> starts = 0, restores = 0;
  std::string serverError;
  HANDLE client = INVALID_HANDLE_VALUE;
  std::thread server([&] {
    try {
      Serve(shared, name, descriptor, [&](bool opening) {
        const auto read = [&](int role) { return defaults[role]; };
        const auto write = [&](int role, const std::wstring &endpoint) { defaults[role] = endpoint; };
        const auto save = [](const auto &) {};
        if (opening) { route.take(owner, L"capture", read, write, save, [](size_t, const char *error) { throw std::runtime_error(error); }); ++starts; }
        else { route.release(owner, read, write, save, [](int, const char *) {}); ++restores; }
      });
    }
    catch (const std::exception &e) { serverError = e.what(); }
  });
  std::exception_ptr failure;
  try {
    const auto until = GetTickCount64() + 2000;
    do {
      client = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
      if (client == INVALID_HANDLE_VALUE) Sleep(1);
    } while (client == INVALID_HANDLE_VALUE && GetTickCount64() < until);
    CheckPipe(client != INVALID_HANDLE_VALUE, "Restart own-process connection");
    const auto io = [&](void *p, size_t bytes, bool writing) {
      CheckPipe(Io(client, p, DWORD(bytes), writing, 2000), "Restart pipe I/O");
    };
    char command[8];
    memcpy(command, mode == 1 ? "MCAPOPEN" : "MCAPOPN3", 8);
    io(command, sizeof(command), true);
    uint8_t header[mat_capture::descriptor_bytes];
    io(header, sizeof(header), false);
    const auto play = [&] {
      memcpy(command, "MCAPPLAY", 8);
      io(command, sizeof(command), true);
      const auto deadline = GetTickCount64() + 2000;
      for (;;) {
        { std::lock_guard lock(shared.mutex); if (shared.playing) break; }
        CheckPipe(GetTickCount64() < deadline, "Restart PLAY admission");
        Sleep(1);
      }
    };
    const auto enqueue = [&](uint8_t tag) {
      Cycle cycle {};
      memcpy(cycle.bytes.data(), "\x72\xf8\x1f\x4e\x16\x00\x02\x00", 8);
      cycle.bytes[8] = tag;
      cycle.qpc = Qpc();
      std::lock_guard lock(shared.mutex);
      shared.queue.push_back(cycle);
      shared.last_cycle = GetTickCount64();
      shared.changed.notify_all();
    };
    play();
    enqueue(0x11);
    uint64_t next = 0, last = 0;
    spatial_audio::Frame frame;
    std::vector<uint8_t> scratch;
    CheckPipe(mat_capture::read_record(io, next, last, 7, 42, frame, scratch) == spatial_audio::Read::frame && next == 1,
      "Restart initial generation");
    enqueue(0x22); // May already be buffered; the barrier must consume it.
    if (mode == 2) Broken(shared, "Controlled damaged source");
    memcpy(command, "MCAPREST", 8);
    bool restarted = false;
    try {
      io(command, sizeof(command), true);
      mat_capture::restart_barrier(io, next, last, descriptor);
      restarted = true;
    }
    catch (...) { if (mode != 1 && mode != 2) throw; }
    CheckPipe(restarted == (mode != 1 && mode != 2), "Legacy/damaged source accepted restart");
    if (restarted) {
      CheckPipe(next == 0 && last == 0 && starts == 1 && restores == 0, "Restart changed route lease or retained sequence");
      {
        std::lock_guard lock(shared.mutex);
        CheckPipe(!shared.playing && shared.queue.empty(), "Restart retained old source admission/queue");
      }
      if (mode != 3) {
        play();
        enqueue(0x33);
        CheckPipe(mat_capture::read_record(io, next, last, 7, 42, frame, scratch) == spatial_audio::Read::frame &&
            frame.sequence == 0 && next == 1 && frame.bytes[8] == 0x33,
          "Restart crossed generation bytes/counter");
      }
      // Mode 3 cancels while the publisher is awaiting the new PLAY.
    }
  }
  catch (...) { failure = std::current_exception(); }
  if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
  Broken(shared, "Restart fixture stopped");
  server.join();
  if (failure) std::rethrow_exception(failure);
  CheckPipe(serverError.empty() && starts == 1 && restores == 1 && defaults == original && !route.owner.pid,
    "Restart/cancel did not restore the original three-role snapshot exactly once");
}
static void
RestartBarrierRejects() {
  mat_capture::Descriptor expected { mat_capture::native_object_source, 1, 2, 3, 4, 7, 42, 10000000 };
  for (unsigned mode = 0; mode < 4; ++mode) {
    uint8_t header[mat_capture::descriptor_bytes];
    auto received = expected;
    if (mode == 0) ++received.engine_created;
    if (mode == 1) ++received.encoder;
    mat_capture::encode_descriptor(header, received);
    if (mode == 2) mat_capture::encode_record(header, mat_capture::error_kind, 2, 10, nullptr, 0);
    size_t offset = 0;
    uint64_t next = 2, last = 9;
    bool rejected = false;
    try {
      mat_capture::restart_barrier([&](void *p, size_t bytes, bool writing) {
        CheckPipe(!writing && mode != 3 && offset + bytes <= sizeof(header), "Restart barrier cancelled");
        memcpy(p, header + offset, bytes);
        offset += bytes;
      }, next, last, expected);
    }
    catch (...) { rejected = true; }
    CheckPipe(rejected && next == 2 && last == 9, "Failed restart reset identity/counters");
  }
}
static void
RejectNativePeer(unsigned mode) {
  // A mock publisher may exercise rejection/cleanup, but can never pass the
  // production audiodg identity check or supply a native stream to the host.
  const auto name = mode == 3 ? fs::path(spatial_audio::mat_auto_pipe).wstring() : L"\\\\.\\pipe\\SunshineMatLive-reject-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(mode);
  HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, nullptr);
  CheckPipe(pipe != INVALID_HANDLE_VALUE, "Mock publisher pipe");
  std::string peerError;
  std::atomic<bool> disconnected = false;
  std::thread peer([&] {try{
        OVERLAPPED connection{};connection.hEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);CheckPipe(connection.hEvent!=nullptr,"Mock connect event");
        BOOL okay=ConnectNamedPipe(pipe,&connection);DWORD code=okay?0:GetLastError();
        if(code==ERROR_PIPE_CONNECTED)okay=TRUE;
        if(!okay&&code==ERROR_IO_PENDING){
            DWORD n=0;auto waited=WaitForSingleObject(connection.hEvent,2000);
            if(waited!=WAIT_OBJECT_0){CancelIoEx(pipe,&connection);GetOverlappedResult(pipe,&connection,&n,TRUE);CloseHandle(connection.hEvent);throw std::runtime_error("Mock connect timeout");}
            okay=GetOverlappedResult(pipe,&connection,&n,FALSE);
        }
        const auto connectError=okay?0:GetLastError();CloseHandle(connection.hEvent);
        if(mode==3&&!okay&&(connectError==ERROR_NO_DATA||connectError==ERROR_PIPE_NOT_CONNECTED||connectError==ERROR_BROKEN_PIPE)){
            disconnected=true;return; // Rejection can finish before the server observes connect.
        }
        CheckPipe(okay,"Mock source connected");
        if(mode==3){
            char next;auto began=GetTickCount64();disconnected=!Io(pipe,&next,1,false,1000)&&GetTickCount64()-began<1000;
            return; // Automatic discovery must reject us before sending OPEN.
        }
        char open[8];CheckPipe(Io(pipe,open,8,false,2000),"Mock OPEN read");
        if(mode==4){
            CheckPipe(!memcmp(open,"MCAPOPN3",8),"Recovery capability probe");
            DisconnectNamedPipe(pipe); // An old publisher rejects before selecting a route.
            OVERLAPPED reconnect{};reconnect.hEvent=CreateEventW(nullptr,TRUE,FALSE,nullptr);
            CheckPipe(reconnect.hEvent!=nullptr,"Fallback connect event");
            BOOL accepted=ConnectNamedPipe(pipe,&reconnect);DWORD reconnectCode=accepted?0:GetLastError();
            if(reconnectCode==ERROR_PIPE_CONNECTED)accepted=TRUE;
            if(!accepted&&reconnectCode==ERROR_IO_PENDING){
                DWORD n=0;
                if(WaitForSingleObject(reconnect.hEvent,2000)!=WAIT_OBJECT_0){CancelIoEx(pipe,&reconnect);GetOverlappedResult(pipe,&reconnect,&n,TRUE);CloseHandle(reconnect.hEvent);throw std::runtime_error("Fallback connect timeout");}
                accepted=GetOverlappedResult(pipe,&reconnect,&n,FALSE);
            }
            CloseHandle(reconnect.hEvent);
            CheckPipe(accepted&&Io(pipe,open,8,false,2000),"Fallback OPEN read");
        }
        CheckPipe(!memcmp(open,"MCAPOPEN",8),"Mock OPEN");
        mat_capture::Descriptor d{mode==0?mat_capture::test_source:mat_capture::native_object_source,GetCurrentProcessId(),GetCurrentProcessId(),1,1,7,42,10000000};
        if(mode){const auto created=native_mat_guard::created(GetCurrentProcess());d.publisher_created=d.engine_created=created;}
        if(mode==2)++d.publisher_pid;
        uint8_t bytes[mat_capture::descriptor_bytes];mat_capture::encode_descriptor(bytes,d);CheckPipe(Io(pipe,bytes,sizeof(bytes),true,2000),"Mock descriptor");
        // prepare() must close the rejected lease while its source object is
        // still alive, instead of retaining it until launch-ticket destruction.
        char next;auto began=GetTickCount64();disconnected=!Io(pipe,&next,1,false,1000)&&GetTickCount64()-began<1000;
    }catch(const std::exception& e){peerError=e.what();} });
  spatial_audio::NativeMatPipeSource source;
  bool rejected = false;
  try {
    source.prepare(fs::path(name).string(), mode == 3 ? "" : fs::path(native_mat_guard::image(GetCurrentProcess())).string(), mode == 4,
      0, std::chrono::steady_clock::now() + std::chrono::seconds(2));
  }
  catch (...) {
    rejected = true;
  }
  peer.join();
  CloseHandle(pipe);
  if (!(rejected && peerError.empty() && disconnected)) std::cerr << "REJECT_MODE " << mode << " source=" << source.error() << " peer=" << peerError << " closed=" << disconnected << '\n';
  CheckPipe(rejected && peerError.empty() && disconnected, "Rejected native preparation retained the lease");
  CheckPipe(source.state() == spatial_audio::State::fault && !source.error().empty() && !source.start(), "Rejected native source state/diagnostic");
  CheckPipe(!source.can_reprepare(), "Identity/format failure must not become a retryable budget expiry");
  const auto error = source.error();
  CheckPipe(!source.restart() && source.error() == error && (mode != 4 || !source.supports_restart()),
    "Faulted source restarted or old publisher advertised restart support");
  source.stop();
  source.stop();
  CheckPipe(source.state() == spatial_audio::State::fault && source.error() == error, "Stop erased source failure");
  const auto observed = spatial_audio::mat_live_status.snapshot();
  CheckPipe(observed.leases == 0 && observed.running == 0 && observed.last_error == error && std::string(observed.state()) == "error", "Rejected source status retained a lease/lost its error");
}
int
main(int argc, char **argv) {
  if (argc == 3 && std::string_view(argv[1]) == "--exit-one") {
    spatial_audio::MatDesktopEndpoint desktop(fs::path(argv[2]).wstring(), false);
    desktop.capture_stopped("test audio source initialization failed");
    desktop.capture_stopped("test teardown");
    return 1;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--exit-one") return 1;
  if (argc == 2 && std::string(argv[1]) == "--owner-child") {
    Sleep(200);
    return 0;
  }
  try {
    if (argc == 3 && std::string_view(argv[1]) == "--background") {
      Reconnect(false, argv[2]);
      return 0;
    }
    SourceConnectDiagnostics();
    SourceOwnerDiagnostics();
    if (argc == 2 && std::string_view(argv[1]) == "--source-diagnostics") {
      SourcePrepareBudget(false);
      SourcePrepareBudget(true);
      return 0;
    }
    SerialIoReuse();
    PendingCaptureLaunch();
    FailedRouteCleanup(false);
    FailedRouteCleanup(true);
    StatusIdentityAndFirstError();
    DrainClock();
    AutomaticLifetime();
    StartupFailureCleanup();
    const fs::path programs = L"C:\\Program Files";
    const std::string hash(64, 'a');
    const auto installed = programs / L"SunshineSonicMatLive" / hash / L"sunshine-plugin-mat-capture.exe";
    CheckPipe(spatial_audio::mat_auto_image(installed, programs, hash), "Automatic installed capture identity");
    CheckPipe(!spatial_audio::mat_auto_image(installed, programs, std::string(64, 'b')) &&
                !spatial_audio::mat_auto_image(installed.parent_path() / L"other.exe", programs, hash) &&
                !spatial_audio::mat_auto_image(installed, programs / L"other", hash) &&
                !spatial_audio::trusted_mat_auto_publisher(GetCurrentProcess()),
      "Automatic source accepted wrong executable/root/hash/process");
    spatial_audio::MatLiveStatus status;
    CheckPipe(std::string(status.snapshot().state()) == "unobserved", "Configuration is not readiness");
    status.acquired();
    status.started();
    status.failed("Competing lease failed");
    CheckPipe(std::string(status.snapshot().state()) == "streaming", "Failed contender hid active stream");
    std::thread observer([&] {for(unsigned i=0;i<10000;++i){const auto s=status.snapshot();CheckPipe(s.leases==1&&s.running==1,"Status observation changed ownership");} });
    for (unsigned i = 0; i < 10000; ++i) status.failed("Competing lease failed");
    observer.join();
    status.released(true);
    CheckPipe(std::string(status.snapshot().state()) == "error", "Release lost latest failure");
    status.acquired();
    CheckPipe(std::string(status.snapshot().state()) == "ready" && status.snapshot().last_error.empty(), "Reconnect did not clear stale error");
    status.released(false);
    CheckPipe(std::string(status.snapshot().state()) == "idle", "Release falsely advertises readiness");
    for (unsigned mode = 0; mode < 3; ++mode) Run(mode);
    Reconnect(false);
    Reconnect(true);
    ColdSourceReady(false);
    ColdSourceReady(true);
    ReselectStaleSource();
    AbandonedReaderMapping();
    SourcePrepareBudget(false);
    SourcePrepareBudget(true);
    DeliveryLeaseFailure();
    DeliveryLeaseFailure(true);
    for (unsigned mode = 0; mode < 4; ++mode) Restart(mode);
    RestartBarrierRejects();
    for (unsigned mode = 0; mode < 5; ++mode) RejectNativePeer(mode);
    for (unsigned mode = 0; mode < 3; ++mode) {
      uint8_t record[mat_capture::record_bytes];
      uint64_t next = mode == 0 ? 0 : 1, last = 0;
      spatial_audio::Frame frame;
      mat_capture::encode_record(record, mode == 2 ? mat_capture::error_kind : mat_capture::end_kind, next, 1, nullptr, 0);
      if (mode == 1) record[28] ^= 1;
      std::vector<uint8_t> scratch;
      bool wrote = false, failed = false;
      try {
        mat_capture::read_record([&](void *p, size_t n, bool writing) {if(writing)wrote=true;else {CheckPipe(n==sizeof(record),"Control read size");memcpy(p,record,n);} }, next, last, 7, 42, frame, scratch);
      }
      catch (...) {
        failed = true;
      }
      CheckPipe(failed && !wrote, "Invalid/empty/error EOF acknowledged");
    }
    std::cout << "PASS production pipe/reader delayed tail, exact EOS acknowledgement, wrong/missing/cancelled acknowledgement, prepare cancellation, streaming disconnect/reconnect, fresh PLAY cutoff/sequence, source failure without EOS, native peer rejection/release and invalid/empty/error EOF; nativeCapture=0\n";
    return 0;
  }
  catch (const std::exception &e) {
    std::cerr << "FAIL_PIPE_TAIL " << e.what() << " nativeCapture=0\n";
    return 1;
  }
}
