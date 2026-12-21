#include <string.h>
#include <unity.h>

#include "mux_dma.h"

void setUp(void) { mux_dma_init(); }
void tearDown(void) {}

static uint32_t test_get_u32(const uint8_t *data, uint32_t offset) {
  return (uint32_t)data[offset] | ((uint32_t)data[offset + 1u] << 8u) |
         ((uint32_t)data[offset + 2u] << 16u) |
         ((uint32_t)data[offset + 3u] << 24u);
}

// PC1/PC2/PC3 select pins.
static const uint16_t test_pins[3] = {0x0002u, 0x0004u, 0x0008u};

static void test_scr_masks(void) {
  TEST_ASSERT_EQUAL_HEX32(0x000E0000u, mux_dma_scr_word(test_pins, 3u, 0u));
  TEST_ASSERT_EQUAL_HEX32(0x0000000Eu, mux_dma_scr_word(test_pins, 3u, 7u));
  for (uint32_t step = 0u; step < 8u; step++) {
    const uint32_t word = mux_dma_scr_word(test_pins, 3u, step);
    const uint32_t set = word & 0xFFFFu;
    const uint32_t clear = word >> 16u;
    // Only PC1..PC3 are touched, each exactly once.
    TEST_ASSERT_EQUAL_HEX32(0x000Eu, set | clear);
    TEST_ASSERT_EQUAL_HEX32(0u, set & clear);
    TEST_ASSERT_EQUAL_HEX32((step & 7u) << 1u, set);
  }
}

static void test_ring_order_first_frame(void) {
  uint8_t order[MUX_DMA_STEPS];
  mux_dma_ring_order(order);
  // CPU pre-sets step 0; DMA advances 1..7 then back to 0.
  const uint8_t expected[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 0u};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, order, 8u);
}

static void test_adc_clock_validate(void) {
  uint32_t adc_hz = 0u;
  // 216 MHz / 8 = 27 MHz, within 28 MHz and PCLK2.
  TEST_ASSERT_TRUE(mux_dma_adc_clock_validate(216000000u, 108000000u, 6u,
                                              &adc_hz));
  TEST_ASSERT_EQUAL_UINT32(27000000u, adc_hz);
  // Reset field 0 would be HCLK/2 = 108 MHz: rejected.
  TEST_ASSERT_FALSE(mux_dma_adc_clock_validate(216000000u, 108000000u, 0u,
                                               &adc_hz));
  TEST_ASSERT_EQUAL_UINT32(0u, adc_hz);
  // Above PCLK2 even when below 28 MHz.
  TEST_ASSERT_FALSE(
      mux_dma_adc_clock_validate(216000000u, 20000000u, 6u, &adc_hz));
  // Unknown clocks and out-of-range fields.
  TEST_ASSERT_FALSE(mux_dma_adc_clock_validate(0u, 108000000u, 6u, &adc_hz));
  TEST_ASSERT_FALSE(mux_dma_adc_clock_validate(216000000u, 0u, 6u, &adc_hz));
  TEST_ASSERT_FALSE(
      mux_dma_adc_clock_validate(216000000u, 108000000u, 16u, &adc_hz));
}

static void test_timing_safe_side(void) {
  uint32_t n = 0u;
  uint32_t k = 0u;
  // Initial example from the instruction: N=1944, K=540 at 216 MHz.
  TEST_ASSERT_TRUE(mux_dma_timing(216000000u, 1u, 27000000u, 1u, &n, &k));
  TEST_ASSERT_EQUAL_UINT32(1944u, n);
  TEST_ASSERT_EQUAL_UINT32(540u, k);
  TEST_ASSERT_TRUE(mux_dma_timing(216000000u, 2u, 27000000u, 1u, &n, &k));
  TEST_ASSERT_EQUAL_UINT32(1944u, n);
  TEST_ASSERT_EQUAL_UINT32(540u, k);
  // A larger requested delay extends K and N instead of truncating.
  TEST_ASSERT_TRUE(mux_dma_timing(216000000u, 10u, 27000000u, 1u, &n, &k));
  TEST_ASSERT_TRUE(k > 540u);
  TEST_ASSERT_TRUE(n > k);
  // Long sample time extends the tail so conversions never overlap.
  TEST_ASSERT_TRUE(mux_dma_timing(216000000u, 1u, 27000000u, 7u, &n, &k));
  TEST_ASSERT_TRUE(n - k > 1404u);
  TEST_ASSERT_FALSE(mux_dma_timing(0u, 1u, 27000000u, 1u, &n, &k));
  TEST_ASSERT_FALSE(mux_dma_timing(216000000u, 1u, 0u, 1u, &n, &k));
}

static void test_gpio_progress_and_warmup(void) {
  TEST_ASSERT_TRUE(mux_dma_phase_ok(true, 1u, 7u, 1700u, 540u));
  TEST_ASSERT_TRUE(mux_dma_phase_ok(true, 8u, 0u, 50u, 540u));
  // A frozen DMA can return the same plausible position every frame.
  TEST_ASSERT_FALSE(mux_dma_phase_ok(false, 1u, 7u, 1700u, 540u));
  TEST_ASSERT_FALSE(mux_dma_phase_ok(false, 8u, 0u, 50u, 540u));
  TEST_ASSERT_FALSE(mux_dma_phase_ok(true, 1u, 7u, 50u, 540u));
  TEST_ASSERT_FALSE(mux_dma_phase_ok(true, 8u, 7u, 50u, 540u));
  TEST_ASSERT_FALSE(mux_dma_can_publish(false, true));
  TEST_ASSERT_TRUE(mux_dma_can_publish(false, false));
  TEST_ASSERT_TRUE(mux_dma_can_publish(true, true));
}

static void test_validate_irq(void) {
  // Normal half then full, boundary remaining values.
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_NONE,
      mux_dma_validate_irq(false, true, false, true, 56u, 1u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_NONE,
      mux_dma_validate_irq(false, false, true, false, 112u, 8u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_NONE,
      mux_dma_validate_irq(false, true, false, true, 50u, 8u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_REMAINING,
      mux_dma_validate_irq(false, true, false, true, 50u, 7u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_REMAINING,
      mux_dma_validate_irq(false, true, false, true, 50u, 1u));
  // Error has priority over everything.
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_DMA_ERROR,
      mux_dma_validate_irq(true, true, true, true, 56u, 1u));
  // Simultaneous half+full: a half was overrun.
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_BOTH_FLAGS,
      mux_dma_validate_irq(false, true, true, true, 56u, 1u));
  // Wrong order (full when half expected, and vice versa).
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_ORDER,
      mux_dma_validate_irq(false, false, true, true, 112u, 1u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_ORDER,
      mux_dma_validate_irq(false, true, false, false, 56u, 1u));
  // No flag at all.
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_ORDER,
      mux_dma_validate_irq(false, false, false, true, 56u, 1u));
  // One-sided DMA stop: ADC advanced but GPIO ring did not (remaining 5
  // at a frame boundary), or GPIO advanced without ADC progress.
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_REMAINING,
      mux_dma_validate_irq(false, true, false, true, 56u, 5u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_REMAINING,
      mux_dma_validate_irq(false, true, false, true, 20u, 1u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_REMAINING,
      mux_dma_validate_irq(false, false, true, false, 60u, 1u));
}

static void test_stage_frame_rank_order(void) {
  uint16_t half[MUX_DMA_HALF_HALFWORDS];
  for (uint32_t i = 0u; i < MUX_DMA_HALF_HALFWORDS; i++) {
    half[i] = (uint16_t)(1000u + i);
  }
  uint16_t frame[MUX_DMA_STEPS][MUX_DMA_LANES];
  memset(frame, 0, sizeof(frame));
  mux_dma_stage_frame(frame, half);
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    for (uint32_t lane = 0u; lane < MUX_DMA_LANES; lane++) {
      TEST_ASSERT_EQUAL_UINT16((uint16_t)(1000u + step * 7u + lane),
                               frame[step][lane]);
    }
  }
  // Joystick axes are the last two ranks; step 7 is the published latest.
  TEST_ASSERT_EQUAL_UINT16(1000u + 7u * 7u + 5u, frame[7][5]);
  TEST_ASSERT_EQUAL_UINT16(1000u + 7u * 7u + 6u, frame[7][6]);
}

static uint32_t test_commit(uint8_t *assembled) {
  mux_dma_snapshot_source_t source;
  memset(&source, 0, sizeof(source));
  source.clock_hz = 216000000u;
  source.full_scan_generation = 12345u;
  source.adc_start_path = 3u;
  source.matrix_scan_count = 6000u;
  source.device_cycle_count = 999u;
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(mux_dma_command_commit(&source, payload));
  TEST_ASSERT_EQUAL_UINT8(1u, payload[0]);
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_COMMIT, payload[1]);
  const uint32_t snapshot_id = test_get_u32(payload, 8u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_SNAPSHOT_BYTES,
                           test_get_u32(payload, 16u + 12u));
  TEST_ASSERT_EQUAL_UINT16(MUX_DMA_MAX_PAGES,
                           (uint16_t)(payload[16u + 16u] |
                                      (payload[16u + 17u] << 8u)));
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_MAX_PAGES; page++) {
    TEST_ASSERT_TRUE(
        mux_dma_command_read_page(page, snapshot_id, payload));
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_SNAPSHOT_BYTES, offset);
  return snapshot_id;
}

static void test_snapshot_roundtrip(void) {
  mux_dma_state.audit.hclk_hz = 216000000u;
  mux_dma_state.audit.adc_hz = 27000000u;
  mux_dma_state.audit.adc_div_field = 6u;
  mux_dma_state.audit.cctrl_after_reset = 0u;
  mux_dma_state.audit.clock_valid = true;
  mux_dma_state.half_count = 10u;
  mux_dma_state.full_count = 9u;
  mux_dma_state.published_generations = 19u;
  uint8_t assembled[MUX_DMA_SNAPSHOT_BYTES];
  const uint32_t snapshot_id = test_commit(assembled);
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(assembled, MUX_DMA_F_VERSION * 4u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_MODE,
                           test_get_u32(assembled, MUX_DMA_F_MODE * 4u));
  TEST_ASSERT_EQUAL_UINT32(snapshot_id,
                           test_get_u32(assembled, MUX_DMA_F_SNAPSHOT_ID * 4u));
  TEST_ASSERT_EQUAL_UINT32(27000000u,
                           test_get_u32(assembled, MUX_DMA_F_ADC_HZ * 4u));
  TEST_ASSERT_EQUAL_UINT32(19u, test_get_u32(
                                    assembled,
                                    MUX_DMA_F_PUBLISHED_GENERATIONS * 4u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, test_get_u32(assembled, MUX_DMA_F_OBSERVED_WAIT_CYCLES * 4u));
  // Stale snapshot id and out-of-range page are rejected.
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_FALSE(
      mux_dma_command_read_page(0u, snapshot_id + 1u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_read_page(
      (uint16_t)MUX_DMA_MAX_PAGES, snapshot_id, payload));
}

static void test_reset_keeps_fault_history(void) {
  mux_dma_note_fault(MUX_DMA_FAULT_REMAINING);
  mux_dma_note_fallback();
  mux_dma_state.half_count = 5u;
  mux_dma_state.published_generations = 5u;
  const uint32_t reset_id = mux_dma_state.reset_id;
  mux_dma_reset_diagnostics();
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.half_count);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.published_generations);
  TEST_ASSERT_EQUAL_UINT32(reset_id + 1u, mux_dma_state.reset_id);
  // Since-boot fault history survives.
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.error_count);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.fallback_count);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           mux_dma_state.fault_reason);
  TEST_ASSERT_TRUE(mux_dma_state.fault_latched);
  // Snapshot still readable after reset.
  uint8_t assembled[MUX_DMA_SNAPSHOT_BYTES];
  (void)test_commit(assembled);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           test_get_u32(assembled, MUX_DMA_F_ERROR_COUNT * 4u));
}

static void test_query_features(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(mux_dma_command_query(payload));
  const uint32_t features = test_get_u32(payload, 16u);
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_SUPPORTED) != 0u);
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_AUDIT) != 0u);
#if HMK_ADC_MUX_TIMER_DMA
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_MUX_DMA) != 0u);
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_MODE_MUX, payload[16u + 18u]);
#endif
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_scr_masks);
  RUN_TEST(test_ring_order_first_frame);
  RUN_TEST(test_adc_clock_validate);
  RUN_TEST(test_timing_safe_side);
  RUN_TEST(test_gpio_progress_and_warmup);
  RUN_TEST(test_validate_irq);
  RUN_TEST(test_stage_frame_rank_order);
  RUN_TEST(test_snapshot_roundtrip);
  RUN_TEST(test_reset_keeps_fault_history);
  RUN_TEST(test_query_features);
  return UNITY_END();
}
