#include "bed_route.h"
#include <cstdio>
#include <stdexcept>
using audio_route::BedRouteState;
using audio_route::RouteOwner;

static void check(bool okay, const char *message) {
  if (!okay) throw std::runtime_error(message);
}
int wmain(int argc, wchar_t **argv) {
  if (argc == 4 && std::wstring_view(argv[1]) == L"--desktop-audio-route")
    return sonic_live::desktop_audio_route(argv[2], argv[3]);
  if (argc != 1) return 2;
  try {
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
    auto take = [&](RouteOwner owner, const auto &target) { auto s = journal; s.take(owner, target, read, write, save); };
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
        if (role == 1) throw std::runtime_error("simulated device removal");
        write(role, id);
      }, save);
    } catch (const std::runtime_error &) {}
    check(journal.owner == second && defaults[0] == L"USB" && defaults[2] == L"Steam", "Partial handoff setup");
    check(release(first) && release(second) && defaults == original, "Partial handoff could not restore both targets");

    take(first, L"Steam");
    auto s = journal;
    check(!s.release(first, read, [&](size_t role, const auto &id) {
      if (role == 1) throw std::runtime_error("device temporarily unavailable");
      write(role, id);
    }, save, error) && errors == 1 && journal.owner == first, "Failed restoration was discarded");
    defaults[0] = L"Steam"; // The user changed a role that was already released.
    check(release(first) && defaults[0] == L"Steam" && defaults[1] == original[1], "Retried an already released role");
    puts("PASS overlapping route leases, changed endpoints, manual override, partial handoff and retry");
    return 0;
  } catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
