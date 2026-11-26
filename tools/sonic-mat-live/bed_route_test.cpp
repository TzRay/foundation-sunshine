#include "bed_route.h"
#include "../sunshinesvc_audio_route.h"
#include "../../src/platform/windows/audio_route_recovery.h"
#include "../../src/platform/windows/audio_route_pipe.h"
#include <cstdio>
#include <stdexcept>
#include <atomic>
#include <thread>
using audio_route::BedRouteState;
using audio_route::RouteOwner;

static void check(bool okay, const char *message) {
  if (!okay) throw std::runtime_error(message);
}
static void helper_ack() {
  const auto name = LR"(\\.\pipe\SunshineTestRouteAck-)" + std::to_wstring(GetCurrentProcessId());
  const auto run = [&](bool disconnect) {
    audio_route::Handle server(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4, 4, 0, nullptr));
    check(server.get() != INVALID_HANDLE_VALUE, "isolated ack server");
    audio_route::Handle client(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    check(client.get() != INVALID_HANDLE_VALUE, "connect before server calls ConnectNamedPipe");
    if (disconnect) client.reset();
    else {
      char ack = 1;
      DWORD bytes = 0;
      check(WriteFile(client.get(), &ack, 1, &bytes, nullptr) && bytes == 1, "write ack");
    }
    try {
      audio_route::wait_for_ack(server.get(), GetCurrentProcess(), std::chrono::steady_clock::now() + std::chrono::seconds(1), {});
      check(!disconnect, "accepted disconnected helper");
    } catch (const std::system_error &e) {
      check(disconnect && e.code().value() == ERROR_BROKEN_PIPE, "preserve broken pipe before ack");
    }
  };
  run(false);
  run(true);
}

static void parent_recheck() {
  using audio_route::OwnerStatus;
  const auto own = audio_route::BedRouteJournal::new_owner();
  check(audio_route::BedRouteJournal::status(own) == OwnerStatus::live, "live process identity");
  auto reused = own;
  ++reused.created;
  check(audio_route::BedRouteJournal::status(reused) == OwnerStatus::ended, "PID reuse must compare creation time");
  BedRouteState record {};
  record.owner = {20, 21, 22};
  record.pending = {30, 31, 32};
  for (auto status : {OwnerStatus::live, OwnerStatus::denied, OwnerStatus::ended}) {
    unsigned launches = 0, queries = 0;
    auto result = audio_route::restore_as_parent([&] { return record; }, true, [&](std::wstring args) -> DWORD {
      ++launches;
      if (launches == 1) return audio_route::owner_denied_exit;
      check(args == L"--restore-ended 20 21 22", "parent proof must name the committed lease after rollback");
      return 0;
    }, [&](RouteOwner owner) { ++queries; check(owner == record.owner, "query journal owner"); return status; });
    check(queries == 1 && launches == (status == OwnerStatus::ended ? 2U : 1U) &&
      result == (status == OwnerStatus::denied ? audio_route::owner_denied_exit : 0), "bounded parent recheck");
  }
  for (bool start_with_owner : {false, true}) {
    unsigned reads = 0, launches = 0, queries = 0;
    BedRouteState before {}, after {};
    before.pending = {10, 11, 12};
    if (start_with_owner) before.owner = before.pending;
    after.owner = {30, 31, 32};
    auto result = audio_route::restore_as_parent([&] { return ++reads == 1 ? before : after; }, true,
      [&](std::wstring args) -> DWORD {
        if (++launches == 1) return audio_route::owner_denied_exit;
        check(args == L"--restore-ended 30 31 32", "proof must match refreshed owner");
        return 0;
      }, [&](RouteOwner owner) {
        ++queries;
        check(owner == after.owner, "inspect owner after helper's denied result");
        return OwnerStatus::ended;
      });
    check(!result && reads == 2 && queries == 1 && launches == 2, "bounded parent recheck after owner change");
  }
}

static void helper_context() {
  unsigned queries = 0;
  auto no_user = [&](bool &absent) -> HANDLE { ++queries; absent = true; return nullptr; };
  check(!audio_route::session_helper_user(false, true, no_user) && !queries, "missing helper uses process backend");
  auto interactive = audio_route::session_helper_user(true, false, no_user);
  check(interactive && !*interactive && !queries, "interactive host uses its own identity");
  check(!audio_route::session_helper_user(true, true, no_user) && queries == 1, "login screen uses process backend");
  auto signed_in = audio_route::session_helper_user(true, true, [](bool &) {
    HANDLE token = nullptr;
    check(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) != FALSE, "test account token");
    return token;
  });
  check(signed_in && *signed_in, "pin the selected account token to its helper");
  for (DWORD exit : {DWORD(1), DWORD(2), audio_route::owner_denied_exit}) {
    try {
      audio_route::check_restore_exit(exit);
    } catch (const std::system_error &) { throw std::runtime_error("helper exit classified as Win32"); }
    catch (const std::runtime_error &) { continue; }
    throw std::runtime_error("failed helper reported success");
  }
  try {
    auto denied = audio_route::session_helper_user(true, true, [](bool &) -> HANDLE { return nullptr; });
    (void)denied;
  } catch (const std::runtime_error &) { return; }
  throw std::runtime_error("token query error fell back to process identity");
}

static void keep_policy_on_pipe() {
  auto name = LR"(\\.\pipe\SunshineTestKeepPolicy-)" + std::to_wstring(GetCurrentProcessId());
  audio_route::Handle server(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
    PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4, 4, 1000, nullptr));
  check(server.get() != INVALID_HANDLE_VALUE, "isolated policy pipe");
  audio_route::Handle client(CreateFileW(name.c_str(), FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
    0, nullptr, OPEN_EXISTING, 0, nullptr));
  check(client.get() != INVALID_HANDLE_VALUE, "isolated policy client");
  struct Route {
    std::atomic_uint tries {0};
    void enforce() { if (++tries == 1) throw std::runtime_error("unavailable endpoint"); }
  } route;
  std::thread worker([&] { sonic_live::maintain_route_lease(route, client.get(), false); });
  try {
    const auto ack = [&](char expected) {
      audio_route::wait_for_ack(server.get(), GetCurrentProcess(), std::chrono::steady_clock::now() + std::chrono::seconds(2),
        {}, expected);
    };
    const auto command = [&](char c) {
      DWORD n = 0;
      check(WriteFile(server.get(), &c, 1, &n, nullptr) && n == 1, "send keep policy");
      ack(c);
    };
    ack(1);
    command('K');
    auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (route.tries < 2 && std::chrono::steady_clock::now() < limit) Sleep(5);
    check(route.tries >= 2, "K retry retained the helper after transient failure");
    command('U');
  } catch (...) {
    server.reset();
    worker.join();
    throw;
  }
  server.reset();
  worker.join();

}
int wmain(int argc, wchar_t **argv) {
  if (argc == 4 && std::wstring_view(argv[1]) == L"--desktop-audio-route")
    return sonic_live::desktop_audio_route(argv[2], argv[3]);
  if (argc != 1) return 2;
  try {
    helper_context();
    keep_policy_on_pipe();
    sunshinesvc::AudioLoginRecovery login;
    std::vector<DWORD> recovered;
    login.notify(WTS_SESSION_LOCK, 8);
    login.notify(WTS_SESSION_LOGON, 2);
    login.notify(WTS_SESSION_UNLOCK, 2);
    login.notify(WTS_SESSION_UNLOCK, 9);
    login.run([&](DWORD session) {
      recovered.push_back(session);
      if (session == 2) login.notify(WTS_SESSION_UNLOCK, session);
      if (session == 9) login.stop();
    });
    check(recovered == std::vector<DWORD>({2, 9}), "same session login/unlock recovery coalesces per user session");
    helper_ack();
    parent_recheck();
    const std::array<std::wstring, 3> original {L"headphones", L"monitor", L"communications"};
    const RouteOwner first {17, 100, 1}, second {17, 100, 2};
    auto defaults = original;
    BedRouteState journal;
    auto read = [&](size_t role) { return defaults[role]; };
    auto write = [&](size_t role, const auto &value) { defaults[role] = value; };
    auto save = [&](const auto &record) { journal = record; };
    unsigned errors = 0;
    auto error = [&](size_t, const char *) { ++errors; };
    // Each helper reloads the shared record. Give the old helper a late release.
    journal = audio_route::BedRouteJournal::decode(LR"(17 100 1 "Steam" "headphones" "monitor" "communications" "" "" "")");
    defaults.fill(L"Steam");
    auto legacy = journal;
    check(legacy.release(first, read, write, save, error) && defaults == original && !journal.owner.pid,
      "restore an existing unversioned lease");
    auto take = [&](RouteOwner owner, const auto &target) { auto s = journal; s.take(owner, target, read, write, save, error); };
    auto release = [&](RouteOwner owner) { auto s = journal; return s.release(owner, read, write, save, error); };

    take(first, L"Steam");
    take(second, L"Steam");
    check(release(first) && defaults[1] == L"Steam" && journal.owner == second, "Old release took over the new route");
    check(release(second) && defaults == original && !journal.owner.pid, "Original roles lost during handoff");

    take(first, L"Steam");
    defaults[2] = L"user communications";
    take(second, L"USB");
    check(release(first) && defaults[1] == L"USB", "Stale release after retarget");
    defaults[0] = L"user headphones";
    check(release(second) && defaults[0] == L"user headphones" && defaults[1] == original[1] &&
      defaults[2] == L"user communications", "Manual defaults lost across retarget");

    defaults = original;
    take(first, L"Steam");
    try {
      auto s = journal;
      s.take(second, L"USB", read, [&](size_t role, const auto &id) {
        if (role == 1 && id == L"USB") throw std::runtime_error("simulated device removal");
        write(role, id);
      }, save, error);
    } catch (const std::runtime_error &) {}
    check(journal.owner == first && !journal.pending.pid && defaults == std::array<std::wstring, 3>{L"Steam", L"Steam", L"Steam"},
      "Failed handoff must immediately restore the still-live previous route");
    check(release(second) && defaults[0] == L"Steam" && release(first) && defaults == original, "Stale release after partial handoff");

    // Simulate a crash after the first write, with another role changed in Windows.
    take(first, L"Steam");
    journal.pending = second;
    journal.target = L"USB";
    journal.before = defaults;
    defaults[0] = L"USB";
    defaults[2] = L"user communications";
    auto interrupted = audio_route::BedRouteJournal::decode(audio_route::BedRouteJournal::encode(journal));
    interrupted.rollback(read, write, save, error);
    check(defaults[0] == L"Steam" && defaults[2] == L"user communications" && journal.owner == first, "Interrupted handoff rollback");
    interrupted.enforce(second, read, write);
    check(defaults[2] == L"user communications", "A stale owner cannot reassert a route");
    defaults[0] = L"temporary";
    try {
      interrupted.enforce(first, [&](size_t role) {
        if (role == 0) throw std::runtime_error("console query temporarily failed");
        return read(role);
      }, write);
    } catch (const std::runtime_error &) {}
    check(defaults[0] == L"temporary" && defaults[2] == L"Steam", "unavailable role did not block enforcement of others");
    interrupted.enforce(first, read, write);
    check(defaults[2] == L"Steam" && release(first) && defaults == original, "Only the active owner can keep the route selected");

    defaults[1] = L"Steam";
    take(first, L"Steam");
    check(release(first) && defaults[1] == L"Steam", "A user's original Steam endpoint must remain selected");
    defaults = original;

    take(first, L"Steam");
    auto s = journal;
    check(!s.release(first, read, [&](size_t role, const auto &id) {
      if (role == 1) throw std::runtime_error("device temporarily unavailable");
      write(role, id);
    }, save, error) && errors == 1 && journal.owner == first, "Failed restoration was discarded");
    defaults[0] = L"Steam"; // The user changed a role that was already released.
    check(release(first) && defaults[0] == L"Steam" && defaults[1] == original[1], "Retried an already released role");
    defaults = original;
    take(first, L"Steam");
    journal.pending = second;
    journal.target = L"USB";
    journal.before = defaults;
    defaults = {L"USB", L"USB", L"USB"};
    auto partial = journal;
    auto disconnected = [&](size_t role, const auto &id) {
      if (role == 0 && id == L"Steam") throw std::runtime_error("old console endpoint temporarily absent");
      write(role, id);
    };
    check(!partial.release(first, read, disconnected, save, error), "partial rollback remained pending");
    check(defaults[0] == L"USB" && defaults[1] == original[1] && defaults[2] == original[2] &&
      journal.pending == second && journal.before[0] == L"Steam" && journal.before[1].empty() &&
      journal.original[1].empty(), "other roles rolled back and released independently");
    defaults[1] = L"manual later selection";
    check(release(first) && defaults[0] == original[0] && defaults[1] == L"manual later selection" &&
      !journal.owner.pid && !journal.pending.pid, "retry affects only the outstanding role");
    puts("PASS overlapping route leases, changed endpoints, manual override, partial handoff and retry");
    return 0;
  } catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
