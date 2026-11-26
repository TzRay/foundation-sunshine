/**
 * @file tests/unit/test_stream.cpp
 * @brief Test src/stream.*
 */

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include <src/stream.h>
#include <src/streaming/video_packet_layout.h>

#include "../tests_common.h"

TEST(ConcatAndInsertTests, ConcatNoInsertionTest) {
  std::vector<uint8_t> res;
  streaming::packetize_video_frame(res, 0, 2, "ab", "cde");
  auto expected = std::vector<uint8_t> { 'a', 'b', 'c', 'd', 'e' };
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatLargeStrideTest) {
  std::vector<uint8_t> res;
  streaming::packetize_video_frame(res, 1, 6, "ab", "cde");
  auto expected = std::vector<uint8_t> { 0, 'a', 'b', 'c', 'd', 'e' };
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ConcatSmallStrideTest) {
  std::vector<uint8_t> res;
  streaming::packetize_video_frame(res, 1, 1, "ab", "cde");
  auto expected = std::vector<uint8_t> { 0, 'a', 0, 'b', 0, 'c', 0, 'd', 0, 'e' };
  ASSERT_EQ(res, expected);
}

TEST(ConcatAndInsertTests, ClearsReusedHeadersAcrossFrameSizesAndFormats) {
  std::vector<uint8_t> frame;
  streaming::packetize_video_frame(frame, 2, 3, "abcde", "12345");
  EXPECT_EQ(frame, (std::vector<uint8_t> { 0, 0, 'a', 'b', 'c', 0, 0, 'd', 'e', '1',
                                           0, 0, '2', '3', '4', 0, 0, '5' }));
  const auto *storage = frame.data();
  std::fill(frame.begin(), frame.end(), 0xa5);
  // PyroWave supplies its own framing and can follow a legacy frame on the same sender.
  streaming::packetize_video_frame(frame, 2, 2, {}, "ABCD");
  EXPECT_EQ(frame.data(), storage);
  EXPECT_EQ(frame, (std::vector<uint8_t> { 0, 0, 'A', 'B', 0, 0, 'C', 'D' }));
  streaming::packetize_video_frame(frame, 2, 2, "xyz", {});
  EXPECT_EQ(frame, (std::vector<uint8_t> { 0, 0, 'x', 'y', 0, 0, 'z' }));
  streaming::packetize_video_frame(frame, 2, 2, {}, {});
  EXPECT_TRUE(frame.empty());
}

TEST(VideoRtpTimestampTests, UsesNinetyKilohertzClock) {
  const auto epoch = std::chrono::steady_clock::time_point {};

  EXPECT_EQ(stream::video_rtp_timestamp(epoch + std::chrono::seconds(1), epoch), 90'000u);
  EXPECT_EQ(stream::video_rtp_timestamp(epoch + std::chrono::milliseconds(20), epoch), 1'800u);
}

TEST(VideoRtpTimestampTests, RoundsBeforeApplyingRtpWraparound) {
  const auto epoch = std::chrono::steady_clock::time_point {};

  EXPECT_EQ(stream::video_rtp_timestamp(epoch - std::chrono::microseconds(1), epoch), 0u);
  EXPECT_EQ(
    stream::video_rtp_timestamp(epoch - std::chrono::milliseconds(20), epoch),
    std::numeric_limits<std::uint32_t>::max() - 1'799u);
}

TEST(VideoRtpTimestampTests, WrapsForwardPastUint32Max) {
  using rtp_tick = std::chrono::duration<std::int64_t, std::ratio<1, 90'000>>;
  const auto epoch = std::chrono::steady_clock::time_point {};
  const auto wrap_time = epoch +
                         std::chrono::round<std::chrono::steady_clock::duration>(
                           rtp_tick { std::int64_t { 1 } << 32 });

  EXPECT_EQ(stream::video_rtp_timestamp(wrap_time, epoch), 0u);
}
