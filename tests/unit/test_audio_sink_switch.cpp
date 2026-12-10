/**
 * @file tests/unit/test_audio_sink_switch.cpp
 * @brief Default playback sink switching at stream start, on runtime host_audio
 *        toggles in both directions, and at stream end (including a restore that waits
 *        for the original device to return), tested with a fake control.
 */
#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <functional>
#include <optional>
#include <thread>
#include <memory>
#include <string>
#include <vector>

#include "src/audio_default_wait.h"
#include "src/audio_sink_switch.h"
#include "src/platform/windows/in_process_audio_route.h"

namespace {
  struct fake_control_t {
    std::string current_default = "Speakers (Realtek)";
    std::optional<std::string> assigned_sink;
    std::optional<std::string> saved_original;
    bool supports_ownership_restore = true;
    bool original_device_available = true;
    int fail_set_sink_calls = 0;

    std::vector<std::string> set_sink_calls;
    std::vector<std::string> restore_calls;

    int
    set_sink(const std::string &sink) {
      set_sink_calls.push_back(sink);
      if (fail_set_sink_calls > 0) {
        --fail_set_sink_calls;
        return -1;
      }
      if (supports_ownership_restore) {
        // Mirrors Windows set_sink_locked(): captures the current default before switching, and a
        // restore still waiting for its device hands over the original it is holding.
        const auto pending_assigned = assigned_sink;
        const auto pending_original = saved_original;
        saved_original = current_default;
        if (pending_assigned && current_default == *pending_assigned && pending_original) {
          saved_original = pending_original;
        }
        assigned_sink = sink;
      }
      current_default = sink;
      return 0;
    }

    bool
    restore_sink_if_assigned(const std::string &sink) {
      restore_calls.push_back(sink);
      if (!supports_ownership_restore) {
        return false;
      }
      if (!assigned_sink) {
        return true;
      }
      if (current_default == *assigned_sink && saved_original && *saved_original != *assigned_sink) {
        if (!original_device_available) {
          // Mirrors Windows restore_locked(): the device is away, the assignment is kept for the retry.
          return true;
        }
        current_default = *saved_original;
      }
      assigned_sink.reset();
      saved_original.reset();
      return true;
    }

    bool
    has_assigned_sink() const {
      return supports_ownership_restore && assigned_sink.has_value();
    }
  };

  constexpr auto kHostSink = "Speakers (Realtek)";
  constexpr auto kVirtualSink = "virtual-Surround 7.1{steam-guid}";
}  // namespace

TEST(AudioSinkSwitch, StartWithHostAudioTrueThenMuteAndRestoreOnRuntimeToggle) {
  fake_control_t control;
  bool restore_sink = false;

  // Stream starts with host_audio = true: default stays on host speakers.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_TRUE(control.set_sink_calls.empty());

  // Runtime toggle host_audio -> false: switches default to virtual sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.set_sink_calls, (std::vector<std::string> { kVirtualSink }));

  // Runtime toggle host_audio -> true: restores default back to host speakers.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());

  // Stream ends: nothing left to restore.
  const auto restore_count_before_stop = control.restore_calls.size();
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_EQ(control.restore_calls.size(), restore_count_before_stop);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, StartWithHostAudioTrueMuteMidStreamThenRestoreAtStreamEnd) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Stream ends while host_audio is still false: default must return to host speakers.
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, StartWithHostAudioFalseThenUnmuteAndRemuteAndRestoreAtStreamEnd) {
  fake_control_t control;
  bool restore_sink = false;

  // Stream starts with host_audio = false: switches default to virtual sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Runtime toggle host_audio -> true: restores default to host speakers.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());

  // Runtime toggle host_audio -> false again: switches back to virtual sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Stream ends: restores default to host speakers.
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, KeepSinkDefaultPreservesPreStreamOriginalAcrossToggles) {
  fake_control_t control;
  // Simulate pre-stream default being restored accurately across keep_sink_default transitions.
  control.current_default = kHostSink;
  bool restore_sink = false;

  // Start with host_audio = true and keep_sink_default = true.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.current_default, kHostSink);

  // Toggle -> false: restores prior assignment first so saved_original is kHostSink, not overwritten.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, true, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // Toggle -> true: restores kHostSink, then re-arms keep_sink_default on kHostSink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // Stream ends: restores cleanly to kHostSink without bouncing back to virtual.
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_FALSE(control.has_assigned_sink());
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, FailedVirtualSwitchDoesNotMarkRestoreSink) {
  fake_control_t control;
  control.fail_set_sink_calls = 1;
  bool restore_sink = false;

  EXPECT_FALSE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, RespectsUserDefaultChangeOnRuntimeUnmute) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_EQ(control.current_default, kVirtualSink);

  // User manually switches Windows default away from the virtual sink mid-stream.
  control.current_default = "USB Headphones";

  // Runtime toggle host_audio -> true must not clobber the user's chosen device.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, "USB Headphones");
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, FallbackPlatformWithoutOwnershipRestoreSwitchesBothDirections) {
  fake_control_t control;
  control.supports_ownership_restore = false;
  bool restore_sink = false;

  // Start host_audio = true with keep_sink_default = false.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, false, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_TRUE(control.set_sink_calls.empty());

  // Toggle -> false.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  EXPECT_TRUE(restore_sink);
  EXPECT_EQ(control.current_default, kVirtualSink);

  // Toggle -> true (keep_sink_default = true should not call set_sink twice).
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_EQ(control.set_sink_calls, (std::vector<std::string> { kVirtualSink, kHostSink }));

  // Toggle -> false, then stream end restores via set_sink.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, true, restore_sink));
  EXPECT_EQ(control.current_default, kVirtualSink);
  audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink);
  EXPECT_FALSE(restore_sink);
  EXPECT_EQ(control.current_default, kHostSink);
}

TEST(AudioSinkSwitch, UserLeaseChangesPolicyWithoutReformattingOrReplacingTheOwner) {
  struct Lease {
    bool keeping;
    void keep_default(bool enabled) { keeping = enabled; }
  };
  std::unique_ptr<Lease> route;
  std::string assigned;
  std::vector<std::string> formats;
  auto apply = [&](const std::string &target, bool keep) {
    audio_sink_switch::apply_user_route(route, assigned, kHostSink, target, keep, [&](const auto &sink, bool enforce) {
      formats.push_back(sink);
      if (sink == "missing") throw std::runtime_error("missing device");
      return std::make_unique<Lease>(enforce);
    });
  };
  apply(kHostSink, false);
  EXPECT_FALSE(route);
  apply(kVirtualSink, false);
  auto *original_owner = route.get();
  apply(kVirtualSink, true);
  ASSERT_EQ(original_owner, route.get());
  EXPECT_TRUE(route->keeping);
  apply(kVirtualSink, false);
  EXPECT_FALSE(route->keeping);
  EXPECT_EQ(formats, (std::vector<std::string>{kVirtualSink}));
  EXPECT_THROW(apply("missing", false), std::runtime_error);
  EXPECT_EQ(original_owner, route.get());
  EXPECT_EQ(assigned, kVirtualSink);
  apply(kHostSink, false);
  EXPECT_FALSE(route);
}

TEST(AudioSinkSwitch, SimultaneousHostAndKeepChangesUpdateSharedTarget) {
  using audio_sink_switch::session_update;
  const auto same = [](bool) { return std::string_view("selected"); };
  const auto different = [](bool host) { return host ? std::string_view("host") : std::string_view("virtual"); };
  EXPECT_EQ(audio_sink_switch::classify_session_update(false, true, false, true, same), session_update::policy);
  EXPECT_EQ(audio_sink_switch::classify_session_update(false, true, true, false, different), session_update::target);
  EXPECT_EQ(audio_sink_switch::classify_session_update(true, false, true, true, same), session_update::unchanged);
}

namespace {
  struct ProcessEndpoints {
    audio_route::InProcessAudioRoute route;
    const std::array<std::wstring, 3> original {L"Speakers", L"HDMI", L"Headset"};
    std::array<std::wstring, 3> defaults = original;
    std::vector<std::pair<size_t, std::wstring>> writes;
    std::vector<std::string> formats;
    std::function<void(size_t, const std::wstring &)> before_write;
    std::optional<size_t> unreadable;
    uint64_t generation = 0;

    auto read() {
      return [this](size_t role) {
        if (unreadable == role) throw std::runtime_error("endpoint busy");
        return defaults.at(role);
      };
    }
    auto write() {
      return [this](size_t role, const std::wstring &value) {
        if (before_write) before_write(role, value);
        writes.emplace_back(role, value);
        defaults.at(role) = value;
      };
    }
    static void failed(size_t, const char *) {}
    bool apply(const std::string &target, bool keep = false) {
      return route.apply("Speakers", target, keep, [&] { return audio_route::RouteOwner {1, 2, ++generation}; },
        [&](const std::string &name) -> std::optional<std::wstring> {
          formats.push_back(name);
          if (name == "missing") return {};
          return std::wstring(name.begin(), name.end());
        }, read(), write(), failed);
    }
    bool release() {
      return route.release(read(), write(), failed);
    }
  };
}

TEST(AudioSinkSwitch, ProcessRouteRestoresThreeRolesAndKeepsManualSelection) {
  ProcessEndpoints devices;
  ASSERT_TRUE(devices.apply("Steam"));
  devices.defaults[1] = L"User USB";
  ASSERT_TRUE(devices.release());
  EXPECT_EQ(devices.defaults, (std::array<std::wstring, 3>{L"Speakers", L"User USB", L"Headset"}));
  EXPECT_FALSE(devices.route.outstanding());
  const auto writes = devices.writes;
  EXPECT_TRUE(devices.release());
  EXPECT_EQ(devices.writes, writes);
}

TEST(AudioSinkSwitch, ProcessRouteRetriesOnlyUnfinishedRolesAcrossAudioContexts) {
  ProcessEndpoints devices;
  ASSERT_TRUE(devices.apply("Steam"));
  devices.before_write = [](size_t role, const auto &) {
    if (role == 2) throw std::runtime_error("unavailable");
  };
  ASSERT_FALSE(devices.release());
  EXPECT_EQ(devices.route.original_endpoint(2, devices.defaults[2]), L"Headset");
  EXPECT_EQ(devices.route.original_endpoint(2, L"User USB"), L"User USB");
  EXPECT_TRUE(devices.route.assigned.empty());
  EXPECT_TRUE(devices.route.outstanding());
  EXPECT_EQ(devices.route.roles.original, (std::array<std::wstring, 3>{L"", L"", L"Headset"}));
  audio_route::DeferredAudioRoutes deferred;
  deferred.defer(L"first user", std::move(devices.route));
  EXPECT_FALSE(deferred.take(L"other user").outstanding());

  ProcessEndpoints next;
  next.defaults = devices.defaults;
  next.defaults[0] = L"User USB";
  next.route = deferred.take(L"first user");
  EXPECT_TRUE(deferred.empty());
  EXPECT_TRUE(next.release());
  EXPECT_EQ(next.writes, (std::vector<std::pair<size_t, std::wstring>>{{2, L"Headset"}}));
  EXPECT_EQ(next.defaults[0], L"User USB");
}

TEST(AudioSinkSwitch, UnreadableRoleRemainsPendingAndManualChangeWinsOnRetry) {
  ProcessEndpoints devices;
  ASSERT_TRUE(devices.apply("Steam"));
  devices.unreadable = 2;
  EXPECT_FALSE(devices.release());
  devices.unreadable.reset();
  devices.defaults[2] = L"User Bluetooth";
  devices.writes.clear();
  EXPECT_TRUE(devices.release());
  EXPECT_TRUE(devices.writes.empty());
  EXPECT_EQ(devices.defaults[2], L"User Bluetooth");
}

TEST(AudioSinkSwitch, FailedProcessHandoffPreservesTheLiveRouteAndItsOriginalRoles) {
  ProcessEndpoints devices;
  ASSERT_TRUE(devices.apply("Steam"));
  EXPECT_FALSE(devices.apply("missing")); // Virtual format selection failed before changing roles.
  EXPECT_EQ(devices.defaults, (std::array<std::wstring, 3>{L"Steam", L"Steam", L"Steam"}));
  devices.before_write = [](size_t role, const auto &target) {
    if (role == 1 && target == L"USB") throw std::runtime_error("switch failed");
  };
  EXPECT_THROW(devices.apply("USB"), std::runtime_error);
  EXPECT_EQ(devices.defaults, (std::array<std::wstring, 3>{L"Steam", L"Steam", L"Steam"}));
  EXPECT_EQ(devices.route.assigned, "Steam");
  ASSERT_TRUE(devices.release());
  EXPECT_EQ(devices.defaults, devices.original);
}

TEST(AudioSinkSwitch, ProcessRouteCanRetryPartialRollbackOfItsFirstAcquisition) {
  ProcessEndpoints devices;
  devices.before_write = [](size_t role, const auto &target) {
    if ((role == 1 && target == L"Steam") || (role == 0 && target == L"Speakers"))
      throw std::runtime_error("device not ready");
  };
  EXPECT_THROW(devices.apply("Steam"), std::runtime_error);
  EXPECT_EQ(devices.route.original_endpoint(0, devices.defaults[0]), L"Speakers");
  EXPECT_TRUE(devices.route.outstanding());
  EXPECT_TRUE(devices.route.assigned.empty());
  devices.before_write = {};
  EXPECT_TRUE(devices.release());
  EXPECT_EQ(devices.defaults, devices.original);
  EXPECT_FALSE(devices.route.outstanding());
}

TEST(AudioSinkSwitch, ProcessKeepPolicyAcquiresTheHostAndEnforcesAnExistingTargetWithoutReformatting) {
  ProcessEndpoints devices;
  ASSERT_TRUE(devices.apply("Speakers", false));
  EXPECT_TRUE(devices.formats.empty());
  ASSERT_TRUE(devices.apply("Speakers", true));
  ASSERT_TRUE(devices.apply("Steam", false));
  devices.defaults[2] = L"User USB";
  EXPECT_TRUE(devices.apply("Steam", false));
  EXPECT_EQ(devices.defaults[2], L"User USB");
  EXPECT_TRUE(devices.apply("Steam", true));
  EXPECT_EQ(devices.defaults[2], L"Steam");
  EXPECT_EQ(devices.formats, (std::vector<std::string>{"Speakers", "Steam"}));
  EXPECT_TRUE(devices.apply("Speakers", false));
  EXPECT_EQ(devices.defaults, devices.original);
}

TEST(AudioSinkSwitch, HostPlaybackContinuesWhenOnlyANonCaptureRoleCannotRestore) {
  for (size_t role = 0; role < 3; ++role) {
    SCOPED_TRACE(role);
    ProcessEndpoints devices;
    ASSERT_TRUE(devices.apply("Steam"));
    devices.unreadable = role;
    EXPECT_EQ(devices.apply("Speakers"), role != 0);
    ASSERT_TRUE(devices.route.outstanding());
    EXPECT_EQ(devices.route.roles.original[role], devices.original[role]);
    devices.unreadable.reset();
    ASSERT_TRUE(devices.release());
    EXPECT_EQ(devices.defaults, devices.original);
  }
}

TEST(AudioSinkSwitch, KeepPolicyFailsCaptureOnlyIfTheAssignedConsoleCannotBeEnforced) {
  for (size_t role = 0; role < 3; ++role) {
    SCOPED_TRACE(role);
    ProcessEndpoints devices;
    ASSERT_TRUE(devices.apply("Steam"));
    devices.defaults[role] = L"Other";
    devices.before_write = [role](size_t changed, const auto &) {
      if (role == changed) throw std::runtime_error("endpoint temporarily busy");
    };
    EXPECT_EQ(devices.apply("Steam", true), role != 0);
    EXPECT_EQ(devices.defaults[role], L"Other");
    EXPECT_EQ(devices.route.assigned, "Steam");
    devices.before_write = {};
    ASSERT_TRUE(devices.apply("Steam", true));
    EXPECT_EQ(devices.defaults[role], L"Steam");
  }
}

TEST(AudioSinkSwitch, WaitingControlClaimsTheNewlyLoggedInUsersOwnOriginalConsole) {
  struct WaitingControl {
    ProcessEndpoints devices;
    audio_route::DeferredAudioRoutes deferred;
    std::optional<std::wstring> selected;
    std::wstring sid;
    bool present = false;

    bool default_output_missing() const { return !present; }
    void wait_for_default_output(std::chrono::milliseconds) { sid = L"B"; present = true; }
    std::optional<std::wstring> sink_info() {
      deferred.select_for_probe([&] { return sid; }, selected, devices.route);
      if (!devices.release() || !present) return {};
      return devices.route.original_endpoint(0, devices.defaults[0]);
    }
  } control;
  for (const std::wstring sid : {L"A", L"B"}) {
    ProcessEndpoints prior;
    prior.defaults[0] = sid + L" speakers";
    ASSERT_TRUE(prior.apply("Steam"));
    prior.unreadable = 0;
    ASSERT_FALSE(prior.release());
    control.deferred.defer(sid, std::move(prior.route));
  }
  control.devices.defaults[0] = L"Steam";
  EXPECT_FALSE(control.sink_info()); // No user or default device at startup.
  ASSERT_TRUE(control.selected && control.selected->empty());
  EXPECT_TRUE(control.devices.writes.empty());
  unsigned probes = 0;
  const auto result = audio_default_wait::wait_for_sink(control, [&] { return ++probes > 3; });
  ASSERT_EQ(result, L"B speakers");
  EXPECT_EQ(control.devices.writes, (std::vector<std::pair<size_t, std::wstring>>{{0, L"B speakers"}}));
  EXPECT_TRUE(control.deferred.take(L"A").outstanding());
  EXPECT_TRUE(control.deferred.empty());
}

TEST(AudioSinkSwitch, ProbeParksOldUsersCleanupButCannotTransferALiveRoute) {
  ProcessEndpoints a;
  audio_route::DeferredAudioRoutes deferred;
  std::optional<std::wstring> selected = L"A";
  auto b = [] { return std::wstring(L"B"); };
  ASSERT_TRUE(a.apply("Steam"));
  EXPECT_THROW(deferred.select_for_probe(b, selected, a.route), std::runtime_error);
  EXPECT_EQ(selected, L"A");
  a.unreadable = 0;
  ASSERT_FALSE(a.release());
  a.writes.clear();
  deferred.select_for_probe(b, selected, a.route);
  EXPECT_EQ(selected, L"B");
  EXPECT_FALSE(a.route.outstanding());
  EXPECT_TRUE(a.writes.empty());
  EXPECT_TRUE(deferred.take(L"A").outstanding());
}

TEST(AudioSinkSwitch, DeferredProcessRouteHasOneClaimantForOneUser) {
  ProcessEndpoints devices;
  ASSERT_TRUE(devices.apply("Steam"));
  devices.unreadable = 0;
  ASSERT_FALSE(devices.release());
  audio_route::DeferredAudioRoutes deferred;
  deferred.defer(L"same user", std::move(devices.route));
  std::atomic<unsigned> claims {0};
  std::barrier start(3);
  auto take = [&] {
    start.arrive_and_wait();
    if (deferred.take(L"same user").outstanding()) ++claims;
  };
  std::thread first(take), second(take);
  start.arrive_and_wait();
  first.join();
  second.join();
  EXPECT_EQ(claims, 1u);
}

TEST(AudioSinkSwitch, PendingRestoreKeepsTheAssignmentUntilTheDeviceReturns) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  ASSERT_TRUE(restore_sink);
  ASSERT_EQ(control.current_default, kVirtualSink);

  // The stream ends while the display the host sink is attached to is off: the restore cannot reach the device.
  control.original_device_available = false;
  const auto set_sink_count_before_stop = control.set_sink_calls.size();
  EXPECT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  EXPECT_FALSE(restore_sink);
  // no fallback that would assign the virtual sink again and drop the pending restore
  EXPECT_EQ(control.set_sink_calls.size(), set_sink_count_before_stop);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // The device returns: the retry finishes the restore.
  control.original_device_available = true;
  EXPECT_TRUE(control.restore_sink_if_assigned(kHostSink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());

  // Nothing is left to wait for.
  EXPECT_FALSE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
}

TEST(AudioSinkSwitch, NewStreamTakesOverPendingRestoreAndKeepsTheTrueOriginal) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // The next stream starts while the device is still away, so its host sink reads as the virtual one.
  // The pending restore is tried once more, then the new assignment replaces it: the default that
  // assignment captures is the virtual sink, so the true original has to be inherited.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kVirtualSink, kVirtualSink, true, restore_sink));
  EXPECT_EQ(control.restore_calls.size(), 2u);
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));
  EXPECT_TRUE(control.has_assigned_sink());

  // That stream ends after the device returned: the host speakers come back.
  control.original_device_available = true;
  EXPECT_FALSE(audio_sink_switch::restore_on_stop(control, kVirtualSink, "", restore_sink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, PendingRestoreDoesNotFightAUserChoice) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // The user picks another device while the restore waits: the retry leaves it alone and forgets the assignment.
  control.current_default = "USB Headphones";
  control.original_device_available = true;
  EXPECT_TRUE(control.restore_sink_if_assigned(kHostSink));
  EXPECT_EQ(control.current_default, "USB Headphones");
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, StreamOnThePendingSinkKeepsTheTrueOriginalWithKeepSinkDefaultOff) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // The next stream captures the host sink, which reads as the virtual one, with keep_sink_default off.
  // The waiting assignment is taken over through set_sink() so its original survives and no retry moves
  // the default away from what the stream captures.
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kVirtualSink, kVirtualSink, false, restore_sink));
  EXPECT_EQ(control.set_sink_calls, (std::vector<std::string> { kVirtualSink, kVirtualSink }));
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));
  EXPECT_TRUE(control.has_assigned_sink());

  // That stream ends once the device is back.
  control.original_device_available = true;
  EXPECT_FALSE(audio_sink_switch::restore_on_stop(control, kVirtualSink, "", restore_sink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}

TEST(AudioSinkSwitch, FailedTakeOverKeepsThePendingRestore) {
  fake_control_t control;
  bool restore_sink = false;

  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kVirtualSink, false, restore_sink));
  control.original_device_available = false;
  ASSERT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  ASSERT_TRUE(control.has_assigned_sink());

  // Runtime unmute onto the host sink while its device is away: the take-over set_sink() fails and
  // the caller ignores the error. The pending assignment has to survive for the restore at stream end.
  control.fail_set_sink_calls = 1;
  ASSERT_TRUE(audio_sink_switch::apply_target_sink(control, kHostSink, kHostSink, true, restore_sink));
  EXPECT_EQ(control.current_default, kVirtualSink);
  EXPECT_TRUE(control.has_assigned_sink());
  EXPECT_EQ(control.saved_original, std::optional<std::string>(kHostSink));

  // Stream end with the device still away: still pending, restored once the device is back.
  EXPECT_TRUE(audio_sink_switch::restore_on_stop(control, kHostSink, "", restore_sink));
  control.original_device_available = true;
  EXPECT_TRUE(control.restore_sink_if_assigned(kHostSink));
  EXPECT_EQ(control.current_default, kHostSink);
  EXPECT_FALSE(control.has_assigned_sink());
}
