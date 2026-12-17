#include <unity.h>

#include "scan_timing.h"

void setUp(void) {}

void tearDown(void) {}

void test_scan_timing_counter_delta_wraparound(void) {
  TEST_ASSERT_EQUAL_UINT32(7u, scan_timing_counter_delta(5u, 0xFFFFFFFEu));
  TEST_ASSERT_EQUAL_UINT32(0u, scan_timing_counter_delta(10u, 10u));
}

void test_scan_timing_window_undetermined_before_first_complete_window(void) {
  scan_timing_window_t window;

  scan_timing_window_reset(&window);
  TEST_ASSERT_FALSE(
      scan_timing_window_update(&window, 0u, 216000000u, 0u, 0u, 0u));
  TEST_ASSERT_TRUE(window.started);
  TEST_ASSERT_FALSE(window.valid);

  TEST_ASSERT_FALSE(scan_timing_window_update(
      &window, 108000000u, 216000000u, 16000u, 8000u, 0u));
  TEST_ASSERT_TRUE(window.started);
  TEST_ASSERT_FALSE(window.valid);
}

void test_scan_timing_window_completes_at_one_second(void) {
  scan_timing_window_t window;

  scan_timing_window_reset(&window);
  TEST_ASSERT_FALSE(
      scan_timing_window_update(&window, 0u, 216000000u, 0u, 0u, 0u));
  TEST_ASSERT_FALSE(scan_timing_window_update(
      &window, 108000000u, 216000000u, 16000u, 8000u, 0u));
  TEST_ASSERT_TRUE(scan_timing_window_update(
      &window, 216000000u, 216000000u, 32000u, 16000u, 16u));

  TEST_ASSERT_TRUE(window.valid);
  TEST_ASSERT_EQUAL_UINT32(32000u, window.raw_hz);
  TEST_ASSERT_EQUAL_UINT32(16000u, window.matrix_hz);
  TEST_ASSERT_TRUE(window.missed_valid);
  TEST_ASSERT_EQUAL_UINT32(999u, window.missed_rate_ppm);
  TEST_ASSERT_EQUAL_UINT32(216000000u, window.start_cycle);
  TEST_ASSERT_EQUAL_UINT32(32000u, window.start_generation);
  TEST_ASSERT_EQUAL_UINT32(16000u, window.start_matrix_count);
  TEST_ASSERT_EQUAL_UINT32(16u, window.start_missed);
}

void test_scan_timing_window_wraparound_counters(void) {
  scan_timing_window_t window;

  scan_timing_window_reset(&window);
  TEST_ASSERT_FALSE(scan_timing_window_update(
      &window, 0u, 1000000u, 0xFFFFFFF0u, 0xFFFFFFF8u, 0u));
  TEST_ASSERT_TRUE(scan_timing_window_update(&window, 1000000u, 1000000u, 16u,
                                             8u, 0u));

  TEST_ASSERT_TRUE(window.valid);
  TEST_ASSERT_EQUAL_UINT32(32u, window.raw_hz);
  TEST_ASSERT_EQUAL_UINT32(16u, window.matrix_hz);
  TEST_ASSERT_TRUE(window.missed_valid);
  TEST_ASSERT_EQUAL_UINT32(0u, window.missed_rate_ppm);
}

void test_scan_timing_window_missed_denominator_zero(void) {
  scan_timing_window_t window;

  scan_timing_window_reset(&window);
  TEST_ASSERT_FALSE(
      scan_timing_window_update(&window, 0u, 1000u, 0u, 5u, 0u));
  TEST_ASSERT_TRUE(
      scan_timing_window_update(&window, 1000u, 1000u, 10u, 5u, 0u));

  TEST_ASSERT_TRUE(window.valid);
  TEST_ASSERT_EQUAL_UINT32(0u, window.matrix_hz);
  TEST_ASSERT_FALSE(window.missed_valid);
  TEST_ASSERT_EQUAL_UINT32(0u, window.missed_rate_ppm);
}

void test_scan_timing_window_cpu_hz_zero_does_not_start(void) {
  scan_timing_window_t window;

  scan_timing_window_reset(&window);
  TEST_ASSERT_FALSE(
      scan_timing_window_update(&window, 42u, 0u, 10u, 20u, 3u));
  TEST_ASSERT_FALSE(window.started);
  TEST_ASSERT_FALSE(window.valid);
  TEST_ASSERT_EQUAL_UINT32(0u, window.start_cycle);
  TEST_ASSERT_EQUAL_UINT32(0u, window.start_generation);
  TEST_ASSERT_EQUAL_UINT32(0u, window.start_matrix_count);
  TEST_ASSERT_EQUAL_UINT32(0u, window.start_missed);
}

void test_scan_timing_histogram_percentiles(void) {
  scan_timing_histogram_t histogram;

  scan_timing_histogram_reset(&histogram);
  TEST_ASSERT_EQUAL_UINT32(0u,
                           scan_timing_histogram_percentile(&histogram, 500u));

  scan_timing_histogram_record(&histogram, 8u);
  scan_timing_histogram_record(&histogram, 100u);
  scan_timing_histogram_record(&histogram, 100u);
  scan_timing_histogram_record(&histogram, 100u);
  scan_timing_histogram_record(&histogram, 13500u);

  TEST_ASSERT_EQUAL_UINT32(5u, histogram.count);
  TEST_ASSERT_EQUAL_UINT32(13500u, histogram.max_cycles);
  TEST_ASSERT_EQUAL_UINT32(1u, histogram.buckets[0]);
  TEST_ASSERT_EQUAL_UINT32(3u, histogram.buckets[3]);
  TEST_ASSERT_EQUAL_UINT32(1u, histogram.buckets[10]);
  TEST_ASSERT_EQUAL_UINT32(128u,
                           scan_timing_histogram_percentile(&histogram, 500u));
  TEST_ASSERT_EQUAL_UINT32(13500u,
                           scan_timing_histogram_percentile(&histogram, 1000u));
  TEST_ASSERT_EQUAL_UINT32(13500u,
                           scan_timing_histogram_percentile(&histogram, 990u));
}

void test_scan_timing_histogram_bucket_index_boundaries(void) {
  TEST_ASSERT_EQUAL_UINT32(0u,
                           scan_timing_histogram_bucket_index(0u));
  TEST_ASSERT_EQUAL_UINT32(0u,
                           scan_timing_histogram_bucket_index(15u));
  TEST_ASSERT_EQUAL_UINT32(1u,
                           scan_timing_histogram_bucket_index(16u));
  TEST_ASSERT_EQUAL_UINT32(1u,
                           scan_timing_histogram_bucket_index(31u));
  TEST_ASSERT_EQUAL_UINT32(2u,
                           scan_timing_histogram_bucket_index(32u));
  TEST_ASSERT_EQUAL_UINT32(
      23u, scan_timing_histogram_bucket_index(UINT32_MAX));
}

void test_scan_timing_mux_scr_mask_channels(void) {
  const uint16_t pins[] = {2u, 4u, 8u};

  TEST_ASSERT_EQUAL_UINT32(
      0x000E0000u, scan_timing_mux_scr_mask(pins, 3u, 0u));
  TEST_ASSERT_EQUAL_UINT32(0x0000000Eu,
                           scan_timing_mux_scr_mask(pins, 3u, 7u));
  TEST_ASSERT_EQUAL_UINT32(0x0004000Au,
                           scan_timing_mux_scr_mask(pins, 3u, 5u));
  TEST_ASSERT_EQUAL_UINT32(0x000A0004u,
                           scan_timing_mux_scr_mask(pins, 3u, 2u));

  for (uint32_t channel = 0u; channel < 8u; ++channel) {
    const uint32_t mask = scan_timing_mux_scr_mask(pins, 3u, channel);
    const uint32_t set_bits = mask & 0xFFFFu;
    const uint32_t clear_bits = (mask >> 16u) & 0xFFFFu;

    TEST_ASSERT_EQUAL_UINT32(0x000Eu, set_bits | clear_bits);
    TEST_ASSERT_EQUAL_UINT32(0u, set_bits & clear_bits);
    TEST_ASSERT_EQUAL_UINT32(0u, mask & ~0x000E000Eu);
  }

  TEST_ASSERT_EQUAL_UINT32(0x0000000Eu,
                           scan_timing_mux_scr_mask(pins, 3u, 7u));
  TEST_ASSERT_EQUAL_UINT32(
      0x000E0000u, scan_timing_mux_scr_mask(pins, 3u, 0u));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_scan_timing_counter_delta_wraparound);
  RUN_TEST(test_scan_timing_window_undetermined_before_first_complete_window);
  RUN_TEST(test_scan_timing_window_completes_at_one_second);
  RUN_TEST(test_scan_timing_window_wraparound_counters);
  RUN_TEST(test_scan_timing_window_missed_denominator_zero);
  RUN_TEST(test_scan_timing_window_cpu_hz_zero_does_not_start);
  RUN_TEST(test_scan_timing_histogram_percentiles);
  RUN_TEST(test_scan_timing_histogram_bucket_index_boundaries);
  RUN_TEST(test_scan_timing_mux_scr_mask_channels);
  UNITY_END();
  return 0;
}
