#include <string.h>
#include <unity.h>

#include "scan_lite.h"

// Controllable cycle counter; firmware provides board_cycle_count() from
// board code, native tests stub it here.
static uint32_t test_cycle_count;

uint32_t board_cycle_count(void) { return test_cycle_count; }

void setUp(void) {
  test_cycle_count = 0u;
  scan_lite_init();
}

void tearDown(void) {}

static uint32_t test_get_u32(const uint8_t *data, uint32_t offset) {
  return (uint32_t)data[offset] | ((uint32_t)data[offset + 1u] << 8u) |
         ((uint32_t)data[offset + 2u] << 16u) |
         ((uint32_t)data[offset + 3u] << 24u);
}

static uint32_t test_commit_snapshot(uint8_t *assembled) {
  scan_lite_snapshot_source_t source;
  memset(&source, 0, sizeof(source));
  source.generation = 32000u;
  source.matrix_scan_count = 16000u;
  source.missed_generation_count = 10u;
  source.matrix_processing_divider = 2u;

  uint8_t payload[SCAN_LITE_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(scan_lite_command_commit(&source, payload));
  TEST_ASSERT_EQUAL_UINT8(1u, payload[0]);
  TEST_ASSERT_EQUAL_UINT8(SCAN_LITE_OP_COMMIT, payload[1]);
  const uint32_t snapshot_id = test_get_u32(payload, 8u);
  TEST_ASSERT_EQUAL_UINT32(SCAN_LITE_SNAPSHOT_BYTES,
                           test_get_u32(payload, 16u + 12u));
  TEST_ASSERT_EQUAL_UINT32(SCAN_LITE_BUILD_MODE_BOTH,
                           (uint32_t)payload[16u + 20u]);
  TEST_ASSERT_EQUAL_UINT32(63u, (uint32_t)payload[16u + 21u]);
  TEST_ASSERT_EQUAL_UINT32(16u, (uint32_t)payload[16u + 22u]);

  memset(assembled, 0, SCAN_LITE_SNAPSHOT_BYTES);
  for (uint16_t page = 0u; page < SCAN_LITE_MAX_PAGES; page++) {
    TEST_ASSERT_TRUE(scan_lite_command_read_page(page, snapshot_id, payload));
    TEST_ASSERT_EQUAL_UINT8(SCAN_LITE_OP_PAGE, payload[1]);
    TEST_ASSERT_EQUAL_UINT32(snapshot_id, test_get_u32(payload, 8u));
    const uint32_t data_bytes =
        (uint32_t)payload[6] | ((uint32_t)payload[7] << 8u);
    memcpy(assembled + (uint32_t)page * SCAN_LITE_PAGE_DATA_BYTES,
           payload + SCAN_LITE_PAGE_DATA_OFFSET, data_bytes);
  }
  // Stale snapshot id and out-of-range page are rejected.
  TEST_ASSERT_FALSE(
      scan_lite_command_read_page(0u, snapshot_id + 1u, payload));
  TEST_ASSERT_FALSE(scan_lite_command_read_page(
      (uint16_t)SCAN_LITE_MAX_PAGES, snapshot_id, payload));
  return snapshot_id;
}

// 63-completion thinning: exactly one sample per 63 normal completions, and
// 504 completions (8 samples) cover each of the 8 mux steps exactly once
// because 63 and 8 are coprime.
static void test_dma_thinning_63_and_step_rotation(void) {
  uint32_t thin_counter = 0u;
  uint32_t samples = 0u;
  for (uint32_t completion = 0u; completion < 504u; completion++) {
    if (scan_lite_dma_sample_due(&thin_counter)) {
      samples++;
      scan_lite_dma_sample(completion % 8u, 500u);
    }
  }
  TEST_ASSERT_EQUAL_UINT32(8u, samples);
  TEST_ASSERT_EQUAL_UINT32(8u, scan_lite_state.dma_sample_count);
  TEST_ASSERT_EQUAL_UINT32(4000u, scan_lite_state.dma_sample_cycles_sum);
  TEST_ASSERT_EQUAL_UINT32(500u, scan_lite_state.dma_sample_max_cycles);
  for (uint32_t step = 0u; step < 8u; step++) {
    TEST_ASSERT_EQUAL_UINT32(1u, scan_lite_state.dma_step_sample_counts[step]);
    TEST_ASSERT_EQUAL_UINT32(
        500u, scan_lite_state.dma_step_sample_cycles_sums[step]);
  }
}

// A different starting phase still rotates through all steps; it only
// changes which completion is sampled first.
static void test_dma_thinning_phase_shift(void) {
  uint32_t thin_counter = 17u;
  for (uint32_t completion = 0u; completion < 504u; completion++) {
    if (scan_lite_dma_sample_due(&thin_counter)) {
      scan_lite_dma_sample(completion % 8u, 400u);
    }
  }
  TEST_ASSERT_EQUAL_UINT32(8u, scan_lite_state.dma_sample_count);
  for (uint32_t step = 0u; step < 8u; step++) {
    TEST_ASSERT_EQUAL_UINT32(1u, scan_lite_state.dma_step_sample_counts[step]);
  }
}

// Abnormal IRQs are counted as anomalies, never as samples.
static void test_dma_anomaly_not_sampled(void) {
  scan_lite_dma_anomaly();
  scan_lite_dma_anomaly();
  TEST_ASSERT_EQUAL_UINT32(2u, scan_lite_state.dma_anomaly_count);
  TEST_ASSERT_EQUAL_UINT32(0u, scan_lite_state.dma_sample_count);

  uint8_t snapshot[SCAN_LITE_SNAPSHOT_BYTES];
  (void)test_commit_snapshot(snapshot);
  TEST_ASSERT_EQUAL_UINT32(
      2u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_DMA_ANOMALY_OFFSET));
  const uint32_t flags =
      test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_STATE_FLAGS_OFFSET);
  TEST_ASSERT_TRUE((flags & SCAN_LITE_FLAG_DMA_ANOMALY) != 0u);
  TEST_ASSERT_TRUE((flags & SCAN_LITE_FLAG_SNAPSHOT_VALID) != 0u);
}

static void test_dma_snapshot_after_repeated_reset(void) {
  uint8_t snapshot[SCAN_LITE_SNAPSHOT_BYTES];
  scan_lite_dma_sample(0u, 999u);
  for (uint32_t i = 0u; i < 2u; ++i) {
    scan_lite_reset_all();
    (void)test_commit_snapshot(snapshot);
    TEST_ASSERT_EQUAL_UINT32(
        0u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_STATE_FLAGS_OFFSET) &
                SCAN_LITE_FLAG_READ_FAILED);
    TEST_ASSERT_EQUAL_UINT32(
        0u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_DMA_SAMPLE_COUNT_OFFSET));

    scan_lite_dma_sample(3u, 500u);
    (void)test_commit_snapshot(snapshot);
    TEST_ASSERT_EQUAL_UINT32(
        1u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_DMA_SAMPLE_COUNT_OFFSET));
    TEST_ASSERT_EQUAL_UINT32(
        500u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_DMA_SAMPLE_SUM_OFFSET));
  }
}

// Consistent DMA read: succeeds normally, fails (bounded) while the
// sequence counter is stuck odd, as if the ISR never finished a sample.
static void test_dma_consistent_read_and_failure(void) {
  scan_lite_dma_sample(3u, 700u);
  uint32_t count = 0u;
  uint32_t sum = 0u;
  uint32_t max = 0u;
  uint32_t step_counts[SCAN_LITE_MUX_STEPS];
  uint32_t step_sums[SCAN_LITE_MUX_STEPS];
  uint32_t anomaly = 0u;
  TEST_ASSERT_TRUE(scan_lite_read_dma_counters(
      &count, &sum, &max, step_counts, step_sums, &anomaly));
  TEST_ASSERT_EQUAL_UINT32(1u, count);
  TEST_ASSERT_EQUAL_UINT32(700u, sum);
  TEST_ASSERT_EQUAL_UINT32(1u, step_counts[3]);

  scan_lite_state.dma_seq |= 1u; // simulate an update that never completes
  TEST_ASSERT_FALSE(scan_lite_read_dma_counters(
      &count, &sum, &max, step_counts, step_sums, &anomaly));
  scan_lite_state.dma_seq &= ~1u;

  // A commit during the stuck update reports read_failed instead of torn
  // counters.
  scan_lite_state.dma_seq |= 1u;
  uint8_t snapshot[SCAN_LITE_SNAPSHOT_BYTES];
  (void)test_commit_snapshot(snapshot);
  const uint32_t flags =
      test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_STATE_FLAGS_OFFSET);
  TEST_ASSERT_TRUE((flags & SCAN_LITE_FLAG_READ_FAILED) != 0u);
  scan_lite_state.dma_seq &= ~1u;
}

// 32-bit cycle arithmetic across the wrap, and the 62.5 us threshold.
static void test_cycle_delta_wrap_and_threshold(void) {
  TEST_ASSERT_EQUAL_UINT32(20u, scan_lite_cycle_delta(10u, 0xFFFFFFF6u));
  TEST_ASSERT_EQUAL_UINT32(0u, scan_lite_cycle_delta(5u, 5u));
  TEST_ASSERT_EQUAL_UINT32(13500u,
                           scan_lite_period_threshold_cycles(216000000u));
}

// Fast samples: duration always recorded; period/gap only for adjacent
// pairs; >62.5 us periods counted.
static void test_fast_sample_pairs(void) {
  scan_lite_fast_sample(3000u, false, 0u, 0u); // first Fast: no pair
  TEST_ASSERT_EQUAL_UINT32(1u, scan_lite_state.fast_sample_count);
  TEST_ASSERT_EQUAL_UINT32(0u, scan_lite_state.fast_pair_count);

  scan_lite_fast_sample(3200u, true, 13500u, 10500u); // exactly 62.5 us
  scan_lite_fast_sample(3400u, true, 20000u, 16600u); // over threshold
  TEST_ASSERT_EQUAL_UINT32(3u, scan_lite_state.fast_sample_count);
  TEST_ASSERT_EQUAL_UINT32(9600u, scan_lite_state.fast_duration_cycles_sum);
  TEST_ASSERT_EQUAL_UINT32(3400u, scan_lite_state.fast_duration_max_cycles);
  TEST_ASSERT_EQUAL_UINT32(2u, scan_lite_state.fast_pair_count);
  TEST_ASSERT_EQUAL_UINT32(33500u, scan_lite_state.fast_period_cycles_sum);
  TEST_ASSERT_EQUAL_UINT32(27100u, scan_lite_state.fast_gap_cycles_sum);
  TEST_ASSERT_EQUAL_UINT32(1u, scan_lite_state.fast_period_gt_count);
}

// Foreground thinning is 1/16; task calls/samples/budget breaks separate;
// a sample from before a reset (stale epoch) is discarded.
static void test_task_sample_epoch_and_reset(void) {
  uint32_t thin_counter = 0u;
  uint32_t due = 0u;
  for (uint32_t i = 0u; i < 160u; i++) {
    if (scan_lite_fg_sample_due(&thin_counter)) {
      due++;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(10u, due);

  const uint32_t epoch = scan_lite_epoch();
  scan_lite_task_call(SCAN_LITE_TASK_SCHEDULER_USB);
  scan_lite_task_call(SCAN_LITE_TASK_SCHEDULER_USB);
  scan_lite_task_sample(SCAN_LITE_TASK_SCHEDULER_USB, 900u, epoch);
  scan_lite_task_budget_break(SCAN_LITE_TASK_SCHEDULER_USB);
  TEST_ASSERT_EQUAL_UINT32(
      2u, scan_lite_state.tasks[SCAN_LITE_TASK_SCHEDULER_USB].calls);
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_lite_state.tasks[SCAN_LITE_TASK_SCHEDULER_USB].sample_count);

  const uint32_t reset_id_before = scan_lite_state.reset_id;
  scan_lite_reset_all();
  TEST_ASSERT_EQUAL_UINT32(reset_id_before + 1u, scan_lite_state.reset_id);
  TEST_ASSERT_EQUAL_UINT32(
      0u, scan_lite_state.tasks[SCAN_LITE_TASK_SCHEDULER_USB].calls);
  // In-progress measurement from before the reset must not be recorded.
  scan_lite_task_sample(SCAN_LITE_TASK_SCHEDULER_USB, 900u, epoch);
  TEST_ASSERT_EQUAL_UINT32(
      0u, scan_lite_state.tasks[SCAN_LITE_TASK_SCHEDULER_USB].sample_count);
  scan_lite_task_sample(SCAN_LITE_TASK_SCHEDULER_USB, 800u, scan_lite_epoch());
  TEST_ASSERT_EQUAL_UINT32(
      1u, scan_lite_state.tasks[SCAN_LITE_TASK_SCHEDULER_USB].sample_count);
}

// Snapshot carries G/M/L, DMA/Fast/task values and measured flags; the
// "other" task record is present but unmeasured.
static void test_snapshot_layout_and_flags(void) {
  test_cycle_count = 216000000u;
  scan_lite_dma_sample(0u, 500u);
  scan_lite_fast_sample(3000u, true, 20000u, 17000u);
  scan_lite_task_call(SCAN_LITE_TASK_MAIN_USB_DIRECT);
  scan_lite_task_sample(SCAN_LITE_TASK_MAIN_USB_DIRECT, 600u,
                        scan_lite_epoch());

  uint8_t snapshot[SCAN_LITE_SNAPSHOT_BYTES];
  (void)test_commit_snapshot(snapshot);
  TEST_ASSERT_EQUAL_UINT32(
      216000000u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_CYCLE_OFFSET));
  TEST_ASSERT_EQUAL_UINT32(
      32000u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_GENERATION_OFFSET));
  TEST_ASSERT_EQUAL_UINT32(
      16000u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_MATRIX_COUNT_OFFSET));
  TEST_ASSERT_EQUAL_UINT32(
      1u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_DMA_SAMPLE_COUNT_OFFSET));
  TEST_ASSERT_EQUAL_UINT32(
      1u, test_get_u32(snapshot, SCAN_LITE_SNAPSHOT_FAST_PAIR_COUNT_OFFSET));
  const uint32_t main_usb = SCAN_LITE_SNAPSHOT_TASKS_OFFSET +
                            SCAN_LITE_TASK_MAIN_USB_DIRECT *
                                SCAN_LITE_TASK_RECORD_SIZE;
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(snapshot, main_usb + 0u));
  TEST_ASSERT_EQUAL_UINT32(600u, test_get_u32(snapshot, main_usb + 8u));
  TEST_ASSERT_TRUE((test_get_u32(snapshot, main_usb + 20u) &
                    SCAN_LITE_TASK_FLAG_MEASURED) != 0u);
  const uint32_t other = SCAN_LITE_SNAPSHOT_TASKS_OFFSET +
                         SCAN_LITE_TASK_SCHEDULER_OTHER *
                             SCAN_LITE_TASK_RECORD_SIZE;
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(snapshot, other + 20u));
}

// Query reports build mode, strides and feature bits.
static void test_query_control(void) {
  uint8_t payload[SCAN_LITE_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(scan_lite_command_query(payload));
  TEST_ASSERT_EQUAL_UINT8(SCAN_LITE_OP_QUERY, payload[1]);
  const uint32_t features = test_get_u32(payload, 16u + 0u);
  TEST_ASSERT_TRUE((features & SCAN_LITE_FEATURE_IRQ) != 0u);
  TEST_ASSERT_TRUE((features & SCAN_LITE_FEATURE_FG) != 0u);
  TEST_ASSERT_EQUAL_UINT32(SCAN_LITE_BUILD_MODE_BOTH,
                           (uint32_t)payload[16u + 20u]);
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_dma_thinning_63_and_step_rotation);
  RUN_TEST(test_dma_thinning_phase_shift);
  RUN_TEST(test_dma_anomaly_not_sampled);
  RUN_TEST(test_dma_snapshot_after_repeated_reset);
  RUN_TEST(test_dma_consistent_read_and_failure);
  RUN_TEST(test_cycle_delta_wrap_and_threshold);
  RUN_TEST(test_fast_sample_pairs);
  RUN_TEST(test_task_sample_epoch_and_reset);
  RUN_TEST(test_snapshot_layout_and_flags);
  RUN_TEST(test_query_control);
  UNITY_END();
  return 0;
}
