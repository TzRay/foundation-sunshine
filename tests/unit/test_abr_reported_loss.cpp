/**
 * @file tests/unit/test_abr_reported_loss.cpp
 * @brief Read-only access to the latest client-reported loss kept by the ABR module.
 */
#include <gtest/gtest.h>

#include "src/streaming/abr.h"
#include "src/nvhttp/abr_feedback.h"

namespace {
  abr::config_t
  enabled_config() {
    abr::config_t cfg;
    cfg.enabled = true;
    cfg.min_bitrate_kbps = 2000;
    cfg.max_bitrate_kbps = 50000;
    return cfg;
  }
}  // namespace

TEST(AbrReportedLoss, UnknownClientHasNoValue) {
  EXPECT_FALSE(abr::latest_reported_loss("abr-loss-unknown-client").has_value());
}

TEST(AbrReportedLoss, NoValueBeforeTheFirstReport) {
  const std::string client = "abr-loss-no-report";
  abr::enable(client, enabled_config(), 20000, "Test Game");

  EXPECT_FALSE(abr::latest_reported_loss(client).has_value());

  abr::cleanup(client);
}

TEST(AbrReportedLoss, ReturnsTheLatestReport) {
  const std::string client = "abr-loss-latest";
  abr::enable(client, enabled_config(), 20000, "Test Game");

  abr::process_feedback(client, { .packet_loss = 3.5, .rtt_ms = 10.0, .decode_fps = 60.0, .dropped_frames = 4, .current_bitrate_kbps = 20000 });
  auto first = abr::latest_reported_loss(client);
  ASSERT_TRUE(first.has_value());
  EXPECT_DOUBLE_EQ(first->packet_loss.value(), 3.5);
  EXPECT_EQ(first->dropped_frames, 4);

  abr::process_feedback(client, { .packet_loss = 0.0, .rtt_ms = 10.0, .decode_fps = 60.0, .dropped_frames = 0, .current_bitrate_kbps = 20000 });
  auto second = abr::latest_reported_loss(client);
  ASSERT_TRUE(second.has_value());
  EXPECT_DOUBLE_EQ(second->packet_loss.value(), 0.0);
  EXPECT_EQ(second->dropped_frames, 0);

  abr::cleanup(client);
}

TEST(AbrReportedLoss, ClearedWhenAbrIsEnabledAgainAndOnCleanup) {
  const std::string client = "abr-loss-reset";
  abr::enable(client, enabled_config(), 20000, "Test Game");
  abr::process_feedback(client, { .packet_loss = 1.0, .rtt_ms = 10.0, .decode_fps = 60.0, .dropped_frames = 1, .current_bitrate_kbps = 20000 });
  ASSERT_TRUE(abr::latest_reported_loss(client).has_value());

  abr::enable(client, enabled_config(), 20000, "Test Game");
  EXPECT_FALSE(abr::latest_reported_loss(client).has_value());

  abr::process_feedback(client, { .packet_loss = 1.0, .rtt_ms = 10.0, .decode_fps = 60.0, .dropped_frames = 1, .current_bitrate_kbps = 20000 });
  abr::cleanup(client);
  EXPECT_FALSE(abr::latest_reported_loss(client).has_value());
}

TEST(AbrReportedLoss, OutOfRangeReportIsClamped) {
  const std::string client = "abr-loss-clamp";
  abr::enable(client, enabled_config(), 20000, "Test Game");
  abr::process_feedback(client, { .packet_loss = 250.0, .rtt_ms = 10.0, .decode_fps = 60.0, .dropped_frames = -3, .current_bitrate_kbps = 20000 });

  auto value = abr::latest_reported_loss(client);
  ASSERT_TRUE(value.has_value());
  EXPECT_DOUBLE_EQ(value->packet_loss.value(), 100.0);
  EXPECT_EQ(value->dropped_frames, 0);

  abr::cleanup(client);
}

TEST(AbrFeedbackV2, OldAndNewFeedbackPreserveCoverageAndOnlyCountConfirmedDamage) {
  using namespace std::chrono_literals;
  const auto origin = std::chrono::steady_clock::now();
  const std::string client = "packet-feedback-regression";
  auto restart = [&] { abr::enable(client, enabled_config(), 20000, "Test Game"); };
  auto tick = [&](int seconds, unsigned expected, unsigned missing, unsigned gaps, int dropped) {
    auto sample = nvhttp::abr_api::parse_feedback({
      {"rttMs", 9}, {"decodeFps", expected ? 60 : 0}, {"currentBitrate", 20000},
      {"droppedFrames", dropped}, {"packetSample", {
        {"expected", expected}, {"missing", missing}, {"coverageGaps", gaps},
        {"deliveredFrames", dropped ? 1 : 0}, {"trusted", expected >= 100}, {"resetWindow", false}
      }}
    });
    EXPECT_TRUE(sample.has_value());
    return abr::process_feedback(client, *sample, origin + seconds * 1s);
  };
  restart();
  for (int sec = 0; sec < 25; sec++) {
    EXPECT_EQ(tick(sec, sec % 4 ? 0 : 20, sec % 4 ? 0 : 1, 0, 0).new_bitrate_kbps, 0);
  }
  EXPECT_EQ(tick(25, 10, 1, 0, 0).new_bitrate_kbps, 0);
  EXPECT_EQ(tick(26, 0, 0, 0, 0).new_bitrate_kbps, 0);
  EXPECT_FALSE(abr::latest_reported_loss(client)->packet_loss);
  EXPECT_EQ(tick(27, 100, 10, 0, 0).new_bitrate_kbps, 14000);
  restart();
  EXPECT_EQ(tick(0, 4, 2, 0, 1).new_bitrate_kbps, 0);
  EXPECT_EQ(tick(1, 4, 2, 0, 1).new_bitrate_kbps, 18000);
  EXPECT_EQ(tick(2, 4, 2, 0, 1).new_bitrate_kbps, 0);
  restart();
  EXPECT_EQ(tick(0, 4, 0, 1, 0).new_bitrate_kbps, 0);
  EXPECT_EQ(tick(1, 4, 0, 0, 1).new_bitrate_kbps, 18000);
  restart();
  EXPECT_EQ(tick(0, 0, 0, 0, 1).new_bitrate_kbps, 0);
  EXPECT_EQ(tick(1, 0, 0, 0, 3).new_bitrate_kbps, 18000);
  restart();
  auto legacy = nvhttp::abr_api::parse_feedback({{"packetLoss", 5.0}, {"currentBitrate", 20000}});
  ASSERT_TRUE(legacy && !legacy->packets);
  unsigned legacyDrops = 0;
  for (int sec = 0; sec < 24; sec += 4) {
    auto action = abr::process_feedback(client, *legacy, origin + sec * 1s);
    if (action.new_bitrate_kbps > 0) {
      EXPECT_LT(action.new_bitrate_kbps, legacy->current_bitrate_kbps);
      legacy->current_bitrate_kbps = action.new_bitrate_kbps;
      legacyDrops++;
    }
  }
  EXPECT_EQ(legacyDrops, 6U); // Same sparse trace produced zero decisions above.
  EXPECT_FALSE(nvhttp::abr_api::parse_feedback({{"packetSample", {{"expected", 20}}}}));
  EXPECT_EQ(abr::get_capabilities().version, 2);
  abr::cleanup(client);
}
