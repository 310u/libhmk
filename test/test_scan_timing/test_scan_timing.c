#include <string.h>
#include <unity.h>

#include "scan_profile.h"
#include "scan_timing.h"

// Controllable cycle counter for scan_profile live tests.  The firmware
// provides board_cycle_count() from board code; native tests stub it here.
static uint32_t test_cycle_count;

uint32_t board_cycle_count(void) { return test_cycle_count; }

static void test_advance_cycles(uint32_t cycles) {
  test_cycle_count += cycles;
}

static uint32_t test_get_u32(const uint8_t *data, uint32_t offset) {
  return (uint32_t)data[offset] | ((uint32_t)data[offset + 1u] << 8u) |
         ((uint32_t)data[offset + 2u] << 16u) |
         ((uint32_t)data[offset + 3u] << 24u);
}

static uint64_t test_get_u64(const uint8_t *data, uint32_t offset) {
  return (uint64_t)test_get_u32(data, offset) |
         ((uint64_t)test_get_u32(data, offset + 4u) << 32u);
}

// Commit a snapshot and reassemble it from Raw HID pages, verifying the
// page headers along the way.  Returns the snapshot_id.
static uint32_t test_commit_snapshot(uint8_t *assembled) {
  scan_profile_snapshot_source_t source;
  memset(&source, 0, sizeof(source));
  source.full_scan_generation = 1000u;
  source.matrix_scan_count = 500u;
  source.missed_generation_count = 10u;
  source.matrix_processing_divider = 2u;

  uint8_t payload[SCAN_PROFILE_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(scan_profile_command_commit(&source, payload));
  TEST_ASSERT_EQUAL_UINT8(1u, payload[0]);
  TEST_ASSERT_EQUAL_UINT8(SCAN_PROFILE_OP_COMMIT, payload[1]);
  const uint32_t snapshot_id = test_get_u32(payload, 8u);
  TEST_ASSERT_EQUAL_UINT32(1112u,
                           test_get_u32(payload, 16u + 12u));
  TEST_ASSERT_EQUAL_UINT32(24u, (uint32_t)payload[16u + 16u] |
                                    ((uint32_t)payload[16u + 17u] << 8u));

  memset(assembled, 0, SCAN_PROFILE_SNAPSHOT_USED_BYTES);
  for (uint16_t page = 0u; page < SCAN_PROFILE_MAX_PAGES; page++) {
    TEST_ASSERT_TRUE(
        scan_profile_command_read_page(page, snapshot_id, payload));
    TEST_ASSERT_EQUAL_UINT8(1u, payload[0]);
    TEST_ASSERT_EQUAL_UINT8(SCAN_PROFILE_OP_PAGE, payload[1]);
    TEST_ASSERT_EQUAL_UINT32(
        page, (uint32_t)payload[2] | ((uint32_t)payload[3] << 8u));
    TEST_ASSERT_EQUAL_UINT32(snapshot_id, test_get_u32(payload, 8u));
    const uint32_t data_bytes =
        (uint32_t)payload[6] | ((uint32_t)payload[7] << 8u);
    memcpy(assembled + (uint32_t)page * SCAN_PROFILE_PAGE_DATA_BYTES,
           payload + SCAN_PROFILE_PAGE_DATA_OFFSET, data_bytes);
  }
  return snapshot_id;
}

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

void test_scan_profile_cycle_delta_and_observe_wraparound(void) {
  TEST_ASSERT_EQUAL_UINT64(7u, scan_profile_cycle_delta(5u, 0xFFFFFFFEu));
  TEST_ASSERT_EQUAL_UINT64(0u, scan_profile_cycle_delta(10u, 10u));

  // 30 s at 216 MHz = 6,480,000,000 cycles, observed in 1 s steps across
  // multiple 32-bit wraps.
  uint64_t elapsed = 0u;
  uint32_t last = 0xFFFFFFF0u;
  uint32_t ambiguous = 0u;
  for (uint32_t i = 1u; i <= 30u; i++) {
    const uint32_t now = 0xFFFFFFF0u + i * 216000000u;
    TEST_ASSERT_EQUAL_UINT64(
        216000000u,
        scan_profile_observe_cycles(&elapsed, &last, now, &ambiguous));
  }
  TEST_ASSERT_EQUAL_UINT64(6480000000ull, elapsed);
  TEST_ASSERT_EQUAL_UINT32(0u, ambiguous);

  // A single gap of half the counter range or more is ambiguous.
  elapsed = 0u;
  last = 0u;
  (void)scan_profile_observe_cycles(&elapsed, &last, 0x80000000u,
                                    &ambiguous);
  TEST_ASSERT_EQUAL_UINT32(1u, ambiguous);
  TEST_ASSERT_EQUAL_UINT64(0x80000000ull, elapsed);
}

void test_scan_profile_threshold_cycles(void) {
  TEST_ASSERT_EQUAL_UINT32(13500u,
                           scan_profile_threshold_cycles(216000000u, 625u));
  TEST_ASSERT_EQUAL_UINT32(27000u,
                           scan_profile_threshold_cycles(216000000u, 1250u));
  TEST_ASSERT_EQUAL_UINT32(54000u,
                           scan_profile_threshold_cycles(216000000u, 2500u));
  TEST_ASSERT_EQUAL_UINT32(0u, scan_profile_threshold_cycles(0u, 625u));
}

void test_scan_profile_task_delay(void) {
  bool ge = true;
  TEST_ASSERT_EQUAL_UINT32(0u, scan_profile_task_delay_us(50u, 100u, &ge));
  TEST_ASSERT_FALSE(ge);
  TEST_ASSERT_EQUAL_UINT32(0u, scan_profile_task_delay_us(100u, 100u, &ge));
  TEST_ASSERT_FALSE(ge);
  TEST_ASSERT_EQUAL_UINT32(5u, scan_profile_task_delay_us(105u, 100u, &ge));
  TEST_ASSERT_FALSE(ge);
  TEST_ASSERT_EQUAL_UINT32(100u,
                           scan_profile_task_delay_us(200u, 100u, &ge));
  TEST_ASSERT_TRUE(ge);
  TEST_ASSERT_EQUAL_UINT32(0u, scan_profile_task_delay_us(500u, 0u, &ge));
  TEST_ASSERT_FALSE(ge);
}

void test_scan_profile_classify_generation_lag(void) {
  uint32_t bin = 99u;
  bool resync = true;

  scan_profile_classify_generation_lag(100u, 100u, 90u, 2u, &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(0u, bin);
  TEST_ASSERT_FALSE(resync);
  scan_profile_classify_generation_lag(101u, 100u, 90u, 2u, &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(0u, bin);
  scan_profile_classify_generation_lag(102u, 100u, 90u, 2u, &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(1u, bin);
  scan_profile_classify_generation_lag(104u, 100u, 90u, 2u, &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(2u, bin);
  scan_profile_classify_generation_lag(106u, 100u, 90u, 2u, &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(3u, bin);
  scan_profile_classify_generation_lag(200u, 100u, 90u, 2u, &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(3u, bin);

  // Genuine 32-bit generation wrap is not a resync.
  scan_profile_classify_generation_lag(2u, 0xFFFFFFFEu, 0xFFFFFFFCu, 2u,
                                       &bin, &resync);
  TEST_ASSERT_EQUAL_UINT32(2u, bin);
  TEST_ASSERT_FALSE(resync);

  // Generation moved backwards: resync, not lag.
  scan_profile_classify_generation_lag(50u, 48u, 100u, 2u, &bin, &resync);
  TEST_ASSERT_TRUE(resync);
  // Planned generation still in the future at Fast start: stale schedule.
  scan_profile_classify_generation_lag(100u, 102u, 100u, 2u, &bin, &resync);
  TEST_ASSERT_TRUE(resync);
}

void test_scan_profile_matrix_deadline_boundaries(void) {
  scan_profile_matrix_deadline_t deadline;

  // Start before the deadline: crossing it during the task counts once.
  scan_profile_matrix_deadline_capture(&deadline, 99u, 100u, 2u);
  TEST_ASSERT_TRUE(deadline.valid);
  TEST_ASSERT_FALSE(deadline.overdue);
  TEST_ASSERT_EQUAL_UINT32(100u, deadline.first_deadline_generation);
  TEST_ASSERT_EQUAL_UINT32(
      0u, scan_profile_matrix_deadline_crossed_count(&deadline, 99u, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_profile_matrix_deadline_crossed_count(&deadline, 100u, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_profile_matrix_deadline_crossed_count(&deadline, 101u, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, scan_profile_matrix_deadline_crossed_count(&deadline, 102u, 2u));

  // Start exactly at the deadline: overdue at start, and the same deadline
  // is not counted again as crossed.
  scan_profile_matrix_deadline_capture(&deadline, 100u, 100u, 2u);
  TEST_ASSERT_TRUE(deadline.overdue);
  TEST_ASSERT_EQUAL_UINT32(102u, deadline.first_deadline_generation);
  TEST_ASSERT_EQUAL_UINT32(
      0u, scan_profile_matrix_deadline_crossed_count(&deadline, 101u, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_profile_matrix_deadline_crossed_count(&deadline, 102u, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, scan_profile_matrix_deadline_crossed_count(&deadline, 104u, 2u));

  // Start several generations overdue: still one overdue flag, next
  // deadline is the next scheduled generation.
  scan_profile_matrix_deadline_capture(&deadline, 103u, 100u, 2u);
  TEST_ASSERT_TRUE(deadline.overdue);
  TEST_ASSERT_EQUAL_UINT32(104u, deadline.first_deadline_generation);
  TEST_ASSERT_EQUAL_UINT32(
      0u, scan_profile_matrix_deadline_crossed_count(&deadline, 103u, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_profile_matrix_deadline_crossed_count(&deadline, 104u, 2u));

  // Wrap around 2^32.
  scan_profile_matrix_deadline_capture(&deadline, 0xFFFFFFFDu,
                                       0xFFFFFFFEu, 2u);
  TEST_ASSERT_FALSE(deadline.overdue);
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_profile_matrix_deadline_crossed_count(&deadline,
                                                     0xFFFFFFFFu, 2u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, scan_profile_matrix_deadline_crossed_count(&deadline, 0u, 2u));
}

void test_scan_profile_breakdown_example(void) {
  // T=1000, IRQ=300, Fast wall 500 (IRQ 150 inside), other wall 500
  // (IRQ 150 inside): IRQ 30%, Fast net 35%, other net 35%.
  scan_profile_breakdown_input_t input;
  memset(&input, 0, sizeof(input));
  input.total_cycles = 1000u;
  input.irq_cycles = 300u;
  input.segment_count = 2u;
  input.segments[0].wall_cycles = 500u;
  input.segments[0].irq_cycles = 150u;
  input.segments[1].wall_cycles = 500u;
  input.segments[1].irq_cycles = 150u;

  scan_profile_breakdown_t output;
  scan_profile_compute_breakdown(&input, &output);
  TEST_ASSERT_EQUAL_UINT32(300u, output.irq_permille);
  TEST_ASSERT_EQUAL_UINT64(350u, output.segment_net_cycles[0]);
  TEST_ASSERT_EQUAL_UINT64(350u, output.segment_net_cycles[1]);
  TEST_ASSERT_EQUAL_UINT32(350u, output.segment_net_permille[0]);
  TEST_ASSERT_EQUAL_UINT32(350u, output.segment_net_permille[1]);
  TEST_ASSERT_EQUAL_UINT64(700u, output.foreground_net_cycles);
  TEST_ASSERT_EQUAL_INT64(0, output.unclassified_cycles);
  TEST_ASSERT_EQUAL_INT32(0, output.unclassified_permille);
  TEST_ASSERT_FALSE(output.unclassified_negative);
  TEST_ASSERT_EQUAL_UINT32(0u, output.anomaly_flags);
}

void test_scan_profile_breakdown_anomalies_and_zero(void) {
  scan_profile_breakdown_input_t input;
  scan_profile_breakdown_t output;

  // Zero window: safe, no division by zero.
  memset(&input, 0, sizeof(input));
  scan_profile_compute_breakdown(&input, &output);
  TEST_ASSERT_EQUAL_UINT32(0u, output.irq_permille);
  TEST_ASSERT_EQUAL_INT64(0, output.unclassified_cycles);
  TEST_ASSERT_FALSE(output.unclassified_negative);
  TEST_ASSERT_TRUE((output.anomaly_flags &
                    SCAN_PROFILE_ANOMALY_TOTAL_ZERO) != 0u);

  // Segments over-cover the window: unclassified goes negative and is
  // reported, not clamped.
  memset(&input, 0, sizeof(input));
  input.total_cycles = 1000u;
  input.irq_cycles = 300u;
  input.segment_count = 1u;
  input.segments[0].wall_cycles = 1200u;
  input.segments[0].irq_cycles = 0u;
  scan_profile_compute_breakdown(&input, &output);
  TEST_ASSERT_EQUAL_INT64(-500, output.unclassified_cycles);
  TEST_ASSERT_EQUAL_INT32(-500, output.unclassified_permille);
  TEST_ASSERT_TRUE(output.unclassified_negative);
  TEST_ASSERT_TRUE((output.anomaly_flags &
                    SCAN_PROFILE_ANOMALY_UNCLASSIFIED_NEGATIVE) != 0u);

  // Nested-IRQ style segment whose IRQ exceeds its wall.
  memset(&input, 0, sizeof(input));
  input.total_cycles = 1000u;
  input.irq_cycles = 150u;
  input.segment_count = 1u;
  input.segments[0].wall_cycles = 100u;
  input.segments[0].irq_cycles = 150u;
  scan_profile_compute_breakdown(&input, &output);
  TEST_ASSERT_TRUE((output.anomaly_flags &
                    SCAN_PROFILE_ANOMALY_SEGMENT_IRQ_GT_WALL) != 0u);
  TEST_ASSERT_EQUAL_UINT64(0u, output.segment_net_cycles[0]);
  TEST_ASSERT_EQUAL_INT64(900, output.unclassified_cycles);

  // IRQ total above the whole window.
  memset(&input, 0, sizeof(input));
  input.total_cycles = 100u;
  input.irq_cycles = 200u;
  scan_profile_compute_breakdown(&input, &output);
  TEST_ASSERT_TRUE((output.anomaly_flags &
                    SCAN_PROFILE_ANOMALY_IRQ_GT_TOTAL) != 0u);
  TEST_ASSERT_TRUE(output.unclassified_negative);
}

void test_scan_profile_live_scope_parent_and_snapshot(void) {
  test_cycle_count = 1000u;
  scan_profile_init();

  scan_profile_parent_t parent;
  scan_profile_scope_t child;
  scan_profile_parent_begin(&parent);
  scan_profile_scope_begin(
      &child, (uint8_t)SCAN_PROFILE_TASK_MATRIX_FAST);
  test_advance_cycles(100u);
  // One DMA ISR of 30 cycles inside the child interval.
  const uint32_t isr_start = scan_profile_isr_enter();
  test_advance_cycles(30u);
  scan_profile_dma_isr_exit(isr_start, SCAN_PROFILE_DMA_IRQ_NORMAL);
  test_advance_cycles(70u);
  scan_profile_scope_end(&child); // wall 200, irq 30
  test_advance_cycles(50u);
  scan_profile_parent_end(
      &parent, (uint8_t)SCAN_PROFILE_TASK_MATRIX_OUTSIDE_FAST);
  scan_profile_main_loop(false);

  uint8_t snapshot[SCAN_PROFILE_SNAPSHOT_USED_BYTES];
  const uint32_t snapshot_id = test_commit_snapshot(snapshot);
  TEST_ASSERT_EQUAL_UINT32(1000u, test_get_u32(snapshot, 8u));  // G
  TEST_ASSERT_EQUAL_UINT32(500u, test_get_u32(snapshot, 12u));  // M
  TEST_ASSERT_EQUAL_UINT32(216000000u, test_get_u32(snapshot, 24u));
  TEST_ASSERT_EQUAL_UINT32(snapshot_id, test_get_u32(snapshot, 36u));
  TEST_ASSERT_EQUAL_UINT64(30u, test_get_u64(snapshot, 40u)); // irq outer
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 48u));  // dma total
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 52u));  // dma normal
  TEST_ASSERT_EQUAL_UINT64(30u, test_get_u64(snapshot, 64u)); // dma cycles
  TEST_ASSERT_EQUAL_UINT32(13500u, test_get_u32(snapshot, 260u));
  TEST_ASSERT_EQUAL_UINT64(1u, test_get_u64(snapshot, 240u)); // main loops

  const uint32_t fast_record =
      SCAN_PROFILE_TASK_RECORDS_OFFSET +
      (uint32_t)SCAN_PROFILE_TASK_MATRIX_FAST *
          SCAN_PROFILE_TASK_RECORD_SIZE;
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, fast_record + 0u));
  TEST_ASSERT_EQUAL_UINT64(200u, test_get_u64(snapshot, fast_record + 8u));
  TEST_ASSERT_EQUAL_UINT64(30u, test_get_u64(snapshot, fast_record + 16u));
  TEST_ASSERT_EQUAL_UINT32(200u, test_get_u32(snapshot, fast_record + 24u));
  TEST_ASSERT_EQUAL_UINT32(170u, test_get_u32(snapshot, fast_record + 28u));

  // Parent remainder: 250 total - 200 child = 50 wall, 0 irq.  No double
  // counting between parent remainder and child.
  const uint32_t outside_record =
      SCAN_PROFILE_TASK_RECORDS_OFFSET +
      (uint32_t)SCAN_PROFILE_TASK_MATRIX_OUTSIDE_FAST *
          SCAN_PROFILE_TASK_RECORD_SIZE;
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, outside_record + 0u));
  TEST_ASSERT_EQUAL_UINT64(50u, test_get_u64(snapshot, outside_record + 8u));
  TEST_ASSERT_EQUAL_UINT64(0u, test_get_u64(snapshot, outside_record + 16u));

  // Stale snapshot id and out-of-range page are rejected.
  uint8_t payload[SCAN_PROFILE_PAYLOAD_BYTES];
  TEST_ASSERT_FALSE(
      scan_profile_command_read_page(0u, snapshot_id + 1u, payload));
  TEST_ASSERT_FALSE(scan_profile_command_read_page(
      (uint16_t)SCAN_PROFILE_MAX_PAGES, snapshot_id, payload));
}

void test_scan_profile_live_reset_discards_inflight_scope(void) {
  test_cycle_count = 5000u;
  scan_profile_init();

  scan_profile_scope_t scope;
  scan_profile_scope_begin(
      &scope, (uint8_t)SCAN_PROFILE_TASK_SCHEDULER_USB);
  test_advance_cycles(100u);
  scan_profile_reset_all();
  test_advance_cycles(100u);
  scan_profile_scope_end(&scope); // old epoch: discarded

  uint8_t snapshot[SCAN_PROFILE_SNAPSHOT_USED_BYTES];
  (void)test_commit_snapshot(snapshot);
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 32u)); // reset_id
  const uint32_t usb_record =
      SCAN_PROFILE_TASK_RECORDS_OFFSET +
      (uint32_t)SCAN_PROFILE_TASK_SCHEDULER_USB *
          SCAN_PROFILE_TASK_RECORD_SIZE;
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(snapshot, usb_record + 0u));
  TEST_ASSERT_EQUAL_UINT64(0u, test_get_u64(snapshot, usb_record + 8u));
  // Elapsed restarts at the reset: only the post-reset 100 cycles count.
  TEST_ASSERT_EQUAL_UINT64(100u, test_get_u64(snapshot, 0u));
}

void test_scan_profile_live_fast_gap_period_and_lag(void) {
  test_cycle_count = 0u;
  scan_profile_init();

  scan_profile_matrix_task_call();
  scan_profile_matrix_task_executed();
  scan_profile_fast_begin(100u, 100u, 90u, 2u);
  test_advance_cycles(5000u);
  scan_profile_fast_end();

  // Gap of 10000 cycles with 2000 cycles of DMA IRQ inside it.
  test_advance_cycles(4000u);
  const uint32_t isr_start = scan_profile_isr_enter();
  test_advance_cycles(2000u);
  scan_profile_dma_isr_exit(isr_start, SCAN_PROFILE_DMA_IRQ_NORMAL);
  test_advance_cycles(4000u);

  scan_profile_matrix_task_call();
  scan_profile_matrix_task_executed();
  // Two generations late at divider 2: lag bin 1.
  scan_profile_fast_begin(104u, 102u, 100u, 2u);
  test_advance_cycles(5000u);
  scan_profile_fast_end();

  uint8_t snapshot[SCAN_PROFILE_SNAPSHOT_USED_BYTES];
  (void)test_commit_snapshot(snapshot);
  TEST_ASSERT_EQUAL_UINT32(2u, test_get_u32(snapshot, 104u)); // calls
  TEST_ASSERT_EQUAL_UINT32(2u, test_get_u32(snapshot, 108u)); // executed
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 124u)); // lag0
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 128u)); // lag1
  TEST_ASSERT_EQUAL_UINT32(2u, test_get_u32(snapshot, 140u)); // fast count
  TEST_ASSERT_EQUAL_UINT64(10000u, test_get_u64(snapshot, 144u));
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 168u)); // gap count
  TEST_ASSERT_EQUAL_UINT64(10000u, test_get_u64(snapshot, 172u));
  TEST_ASSERT_EQUAL_UINT64(2000u, test_get_u64(snapshot, 180u)); // gap irq
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 192u)); // period cnt
  // period = duration 5000 + gap 10000 = 15000 (> 62.5 us, < 125 us).
  TEST_ASSERT_EQUAL_UINT64(15000u, test_get_u64(snapshot, 196u));
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, 208u));
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(snapshot, 212u));
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(snapshot, 220u)); // gap gt 62.5
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(snapshot, 100u)); // pair mismatch
}

void test_scan_profile_live_elapsed_across_wrap(void) {
  test_cycle_count = 0xFFFF0000u;
  scan_profile_init();
  // Poll in steps across the wrap; elapsed must keep accumulating.
  for (uint32_t i = 0u; i < 4u; i++) {
    test_advance_cycles(216000000u);
    scan_profile_main_loop(i == 3u);
  }
  // Diagnostic mode recorded by main_loop shows in QUERY state flags.
  uint8_t payload[SCAN_PROFILE_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(scan_profile_command_query(payload));
  const uint32_t query_flags = test_get_u32(payload, 16u + 8u);
  TEST_ASSERT_TRUE((query_flags & SCAN_PROFILE_FLAG_DIAGNOSTIC_MODE) != 0u);
  TEST_ASSERT_TRUE((query_flags & SCAN_PROFILE_FLAG_CLOCK_VALID) != 0u);

  uint8_t snapshot[SCAN_PROFILE_SNAPSHOT_USED_BYTES];
  (void)test_commit_snapshot(snapshot);
  TEST_ASSERT_EQUAL_UINT64(864000000u, test_get_u64(snapshot, 0u));
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(snapshot, 264u)); // ambiguous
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
  RUN_TEST(test_scan_profile_cycle_delta_and_observe_wraparound);
  RUN_TEST(test_scan_profile_threshold_cycles);
  RUN_TEST(test_scan_profile_task_delay);
  RUN_TEST(test_scan_profile_classify_generation_lag);
  RUN_TEST(test_scan_profile_matrix_deadline_boundaries);
  RUN_TEST(test_scan_profile_breakdown_example);
  RUN_TEST(test_scan_profile_breakdown_anomalies_and_zero);
  RUN_TEST(test_scan_profile_live_scope_parent_and_snapshot);
  RUN_TEST(test_scan_profile_live_reset_discards_inflight_scope);
  RUN_TEST(test_scan_profile_live_fast_gap_period_and_lag);
  RUN_TEST(test_scan_profile_live_elapsed_across_wrap);
  UNITY_END();
  return 0;
}
