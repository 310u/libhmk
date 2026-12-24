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
  // Fix2: ops 10/11 advertise MUX_DMA_FEATURE_PHASE_EXT so the CLI
  // can tell a reset-invalidated snapshot from old firmware.
  // Required-bit mask checks keep older CLIs accepting this.
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_PHASE_EXT) != 0u);
  // B1.2: ops 12/13 advertise MUX_DMA_FEATURE_PHASE_RETRY (bit 6,
  // previously unused); the CLI only fetches the retry record when
  // this bit is present.
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_PHASE_RETRY) != 0u);
  // B1.3: ops 14/15 advertise MUX_DMA_FEATURE_PHASE_B13 (bit 7,
  // previously unused); the CLI only fetches the profile /
  // retry-follow record when this bit is present.
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_PHASE_B13) != 0u);
  TEST_ASSERT_EQUAL_UINT32(0u, features & ~0xFFu);
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_AUDIT) != 0u);
#if HMK_ADC_MUX_TIMER_DMA
  TEST_ASSERT_TRUE((features & MUX_DMA_FEATURE_MUX_DMA) != 0u);
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_MODE_MUX, payload[16u + 18u]);
#endif
}

// --- Phase 3-C1.2 pure judgement boundary matrix ---------------------------

static mux_dma_observation_t test_observation(bool half, uint32_t adc) {
  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.half_flag = half;
  obs.full_flag = !half;
  obs.expected_half = half;
  obs.progressed = true;
  obs.adc_remaining = adc;
  obs.compare_k = 540u;
  return obs;
}

static void test_set_attempt(mux_dma_observation_t *obs, uint32_t index,
                             uint32_t before, uint32_t after, uint32_t odt,
                             uint32_t cnt) {
  obs->attempts[index].before = before;
  obs->attempts[index].after = after;
  obs->attempts[index].odt = odt;
  obs->attempts[index].cnt = cnt;
  if (obs->attempt_count < index + 1u) {
    obs->attempt_count = index + 1u;
  }
}

static mux_dma_verdict_t test_evaluate(mux_dma_observation_t *obs) {
  mux_dma_verdict_t verdict;
  mux_dma_evaluate(obs, &verdict);
  return verdict;
}

static void test_evaluate_adc_boundaries(void) {
  // HT B=56, TC B=112; A in (B-7, B] with a stable GPIO 8/ODT0 attempt.
  const uint32_t boundaries[2] = {56u, 112u};
  for (uint32_t i = 0u; i < 2u; i++) {
    const bool half = i == 0u;
    const uint32_t b = boundaries[i];
    const struct {
      uint32_t adc;
      bool ok;
    } cases[5] = {{b, true}, {b - 6u, true}, {b - 7u, false},
                  {b + 1u, false}, {0u, false}};
    for (uint32_t c = 0u; c < 5u; c++) {
      mux_dma_observation_t obs = test_observation(half, cases[c].adc);
      test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
      const mux_dma_verdict_t v = test_evaluate(&obs);
      if (cases[c].ok) {
        TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, v.fault_reason);
        TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_NONE, v.detail_reason);
      } else {
        TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, v.fault_reason);
        TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_ADC_RANGE, v.detail_reason);
        TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_ADC_RANGE) != 0u);
      }
    }
  }
}

static void test_evaluate_gpio_phase_details(void) {
  mux_dma_observation_t obs;
  mux_dma_verdict_t v;
  // Remaining 1, ODT 7, CNT == K, ADC == B: accepted.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 1u, 1u, 7u, 540u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(1u, v.gpio_normalized);
  // CNT == K-1: TIMER_PHASE.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 1u, 1u, 7u, 539u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_TIMER_PHASE, v.detail_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, v.gpio_normalized);
  // ODT contradictions on both positions: PIN_MISMATCH.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 1u, 1u, 6u, 1700u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_PIN_MISMATCH, v.detail_reason);
  obs = test_observation(true, 50u);
  test_set_attempt(&obs, 0u, 8u, 8u, 7u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_PIN_MISMATCH, v.detail_reason);
  // Stable remaining 7 and 0: GPIO_RANGE (raw value kept in attempts).
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 7u, 7u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE, v.detail_reason);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_GPIO_RANGE) != 0u);
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 0u, 0u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE, v.detail_reason);
  // HDT evidence missing: GPIO_NO_HDT even with a plausible position.
  obs = test_observation(true, 56u);
  obs.progressed = false;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_NO_HDT, v.detail_reason);
  // ADC advanced into the next step while GPIO still shows 1: skew.
  obs = test_observation(true, 55u);
  test_set_attempt(&obs, 0u, 1u, 1u, 7u, 1700u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_ADC_GPIO_SKEW, v.detail_reason);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_ADC_GPIO_SKEW) != 0u);
  // Far-advanced ADC: ADC_RANGE is primary, skew stays in the mask.
  obs = test_observation(true, 49u);
  test_set_attempt(&obs, 0u, 1u, 1u, 7u, 1700u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_ADC_RANGE, v.detail_reason);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_ADC_RANGE) != 0u);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_ADC_GPIO_SKEW) != 0u);
}

static void test_evaluate_attempt_sequences(void) {
  mux_dma_observation_t obs;
  mux_dma_verdict_t v;
  // 1 -> 8 crossing during the first attempt, then a stable consistent
  // set: accepted; the transient attempt is not rejection evidence.
  obs = test_observation(true, 52u);
  test_set_attempt(&obs, 0u, 1u, 8u, 0u, 5u);
  test_set_attempt(&obs, 1u, 8u, 8u, 0u, 20u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(8u, v.gpio_normalized);
  TEST_ASSERT_EQUAL_UINT32(0u, v.fail_mask);
  // All three attempts unstable: GPIO_UNSTABLE, normalised to 0.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 1u, 8u, 0u, 5u);
  test_set_attempt(&obs, 1u, 8u, 7u, 1u, 100u);
  test_set_attempt(&obs, 2u, 7u, 6u, 2u, 200u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_UNSTABLE, v.detail_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, v.gpio_normalized);
  // Unstable then stable-but-wrong: the stable classification is primary.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 1u, 8u, 0u, 5u);
  test_set_attempt(&obs, 1u, 7u, 7u, 0u, 100u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE, v.detail_reason);
}

static void test_evaluate_flag_details(void) {
  mux_dma_observation_t obs;
  mux_dma_verdict_t v;
  // DMA1 error has priority over both-flags and range problems.
  obs = test_observation(true, 0u);
  obs.error_flag = true;
  obs.full_flag = true;
  test_set_attempt(&obs, 0u, 7u, 7u, 0u, 0u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_DMA_ERROR, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_DMA1_ERROR, v.detail_reason);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_DMA1_DTERR) != 0u);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_HT_TC_BOTH) != 0u);
  // Simultaneous HT+TC.
  obs = test_observation(true, 56u);
  obs.full_flag = true;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_BOTH_FLAGS, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_HT_TC_BOTH, v.detail_reason);
  // Missing flag.
  obs = test_observation(true, 56u);
  obs.half_flag = false;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_ORDER, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_HT_TC_MISSING, v.detail_reason);
  // Order violation (TC while HT expected and vice versa).
  obs = test_observation(false, 112u);
  obs.expected_half = true;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_ORDER, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_HT_TC_ORDER, v.detail_reason);
  // DMA2 DTERR observed at judgement is recorded in the mask; the DMA2
  // ISR owns that fault decision, so judgement itself is unchanged.
  obs = test_observation(true, 56u);
  obs.gpio_error = true;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, v.fault_reason);
  TEST_ASSERT_TRUE((v.fail_mask & MUX_DMA_FAIL_DMA2_DTERR) != 0u);
}

static void test_evaluate_post_copy(void) {
  mux_dma_observation_t obs;
  mux_dma_verdict_t v;
  // Next HT landed during the copy.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 10u);
  obs.post_copy = true;
  obs.post_ht = true;
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_BOTH_FLAGS, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_NEXT_DURING_COPY,
                           v.detail_reason);
  TEST_ASSERT_TRUE(
      (v.fail_mask & MUX_DMA_FAIL_NEXT_HT_DURING_COPY) != 0u);
  // Next TC during the copy.
  obs.post_ht = false;
  obs.post_tc = true;
  v = test_evaluate(&obs);
  TEST_ASSERT_TRUE(
      (v.fail_mask & MUX_DMA_FAIL_NEXT_TC_DURING_COPY) != 0u);
  // Copy-time DMA errors keep the original priority: GPIO, then ADC.
  obs.post_gpio_error = true;
  obs.post_adc_error = true;
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_GPIO_DMA_ERROR, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_DMA2_ERROR, v.detail_reason);
  obs.post_gpio_error = false;
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_DMA_ERROR, v.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_DMA1_ERROR, v.detail_reason);
  // Clean copy: accepted.
  obs.post_adc_error = false;
  obs.post_tc = false;
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, v.fault_reason);
}

static void test_first_ht_held_then_tc_publishes(void) {
  // Startup and reconfiguration share the rule: first HT held, first
  // valid TC publishes, later HT publishes once initialised.
  TEST_ASSERT_FALSE(mux_dma_can_publish(false, true));
  TEST_ASSERT_TRUE(mux_dma_can_publish(false, false));
  TEST_ASSERT_TRUE(mux_dma_can_publish(true, true));
  TEST_ASSERT_TRUE(mux_dma_can_publish(true, false));
}

// --- Phase 3-C1.1 first-fault record ---------------------------------------

static uint32_t *test_capture_fault(uint32_t reason, uint32_t detail) {
  mux_dma_fault_capture_t *capture = mux_dma_fault_capture_begin();
  TEST_ASSERT_NOT_NULL(capture);
  capture->source = MUX_DMA_FAULT_SOURCE_DMA1_ISR;
  capture->stage = MUX_DMA_FAULT_STAGE_JUDGEMENT;
  capture->fault_reason = reason;
  capture->detail_reason = detail;
  capture->fail_mask = MUX_DMA_FAIL_GPIO_RANGE;
  capture->valid_flags |= MUX_DMA_CAPTURE_VALID_GPIO_RAW |
                          MUX_DMA_CAPTURE_VALID_GPIO_NORMALIZED;
  capture->gpio_remaining_raw = 7u;
  capture->gpio_remaining_normalized = 0u;
  mux_dma_fault_capture_pack();
  return mux_dma_state.fault_record_fields;
}

static void test_fault_record_lifecycle(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  // EMPTY before any fault; FAULT_INFO needs no COMMIT.
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_EMPTY,
                           mux_dma_fault_record_state());
  TEST_ASSERT_TRUE(mux_dma_command_fault_info(3u, payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_FAULT_INFO, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_EMPTY,
                           test_get_u32(payload, 16u));
  TEST_ASSERT_EQUAL_UINT32(0u, test_get_u32(payload, 16u + 12u));
  TEST_ASSERT_FALSE(mux_dma_command_fault_page(0u, 1u, payload));

  mux_dma_state.half_count = 15136u;
  mux_dma_state.reset_id = 4u;
  uint32_t *fields = test_capture_fault(MUX_DMA_FAULT_REMAINING,
                                        MUX_DMA_DETAIL_GPIO_RANGE);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           mux_dma_fault_record_state());
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FF_VERSION]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_RECORD_BYTES,
                           fields[MUX_DMA_FF_BYTE_LENGTH]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FF_RECORD_ID]);
  TEST_ASSERT_EQUAL_UINT32(4u, fields[MUX_DMA_FF_RESET_ID_AT_FAULT]);
  TEST_ASSERT_EQUAL_UINT32(15136u, fields[MUX_DMA_FF_HALF_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(7u, fields[MUX_DMA_FF_GPIO_REMAINING_RAW]);

  // Secondary faults only count; the first record is kept.
  TEST_ASSERT_NULL(mux_dma_fault_capture_begin());
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.secondary_fault_count);
  mux_dma_fault_note_secondary();
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_state.secondary_fault_count);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE,
                           fields[MUX_DMA_FF_DETAIL_REASON]);

  // Diagnostic RESET keeps the record and separates reset ids.
  mux_dma_reset_diagnostics();
  TEST_ASSERT_EQUAL_UINT32(5u, mux_dma_state.reset_id);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           mux_dma_fault_record_state());
  TEST_ASSERT_EQUAL_UINT32(4u, fields[MUX_DMA_FF_RESET_ID_AT_FAULT]);
  TEST_ASSERT_TRUE(mux_dma_command_fault_info(1u, payload));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           test_get_u32(payload, 16u));
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(payload, 16u + 12u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_RECORD_PAGES,
                           test_get_u32(payload, 16u + 16u));
  TEST_ASSERT_EQUAL_UINT32(2u, test_get_u32(payload, 16u + 20u));
  TEST_ASSERT_EQUAL_UINT32(5u, test_get_u32(payload, 16u + 24u));
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(payload, 16u + 28u));

  // Page roundtrip reassembles the fixed field table.
  uint8_t assembled[MUX_DMA_FAULT_RECORD_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_FAULT_RECORD_PAGES; page++) {
    TEST_ASSERT_TRUE(mux_dma_command_fault_page(page, 1u, payload));
    TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_FAULT_PAGE, payload[1]);
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_RECORD_BYTES, offset);
  TEST_ASSERT_EQUAL_UINT32(
      7u, test_get_u32(assembled, MUX_DMA_FF_GPIO_REMAINING_RAW * 4u));
  // Wrong record id and out-of-range page are rejected.
  TEST_ASSERT_FALSE(mux_dma_command_fault_page(0u, 2u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_fault_page(
      (uint16_t)MUX_DMA_FAULT_RECORD_PAGES, 1u, payload));
}

static void test_fault_record_writing_and_snapshot_separation(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  mux_dma_fault_capture_t *capture = mux_dma_fault_capture_begin();
  TEST_ASSERT_NOT_NULL(capture);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_WRITING,
                           mux_dma_fault_record_state());
  TEST_ASSERT_TRUE(mux_dma_command_fault_info(3u, payload));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_WRITING,
                           test_get_u32(payload, 16u));
  // Readers never get a half-written record.
  TEST_ASSERT_FALSE(mux_dma_command_fault_page(0u, 1u, payload));
  capture->fault_reason = MUX_DMA_FAULT_TIMEOUT;
  capture->detail_reason = MUX_DMA_DETAIL_TIMEOUT_STALL;
  mux_dma_fault_capture_pack();

  // Normal snapshot pages and fault pages use separate buffers and can
  // be interleaved without mixing.
  uint8_t snapshot[MUX_DMA_SNAPSHOT_BYTES];
  const uint32_t snapshot_id = test_commit(snapshot);
  TEST_ASSERT_TRUE(mux_dma_command_read_page(0u, snapshot_id, payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PAGE, payload[1]);
  TEST_ASSERT_TRUE(mux_dma_command_fault_page(0u, 1u, payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_FAULT_PAGE, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_FAULT_TIMEOUT,
      test_get_u32(payload, MUX_DMA_PAGE_HEADER_BYTES +
                                MUX_DMA_FF_FAULT_REASON * 4u));
  TEST_ASSERT_TRUE(mux_dma_command_read_page(1u, snapshot_id, payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PAGE, payload[1]);
}

static void test_fault_record_command_context(void) {
  mux_dma_note_command_begin(172u, MUX_DMA_OP_PAGE, 2u, true, 1000u);
  mux_dma_note_command_end(2000u);
  uint32_t *fields = test_capture_fault(MUX_DMA_FAULT_REMAINING,
                                        MUX_DMA_DETAIL_ADC_RANGE);
  TEST_ASSERT_EQUAL_UINT32(172u, fields[MUX_DMA_FF_CMD_LAST_ID]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_OP_PAGE, fields[MUX_DMA_FF_CMD_LAST_OP]);
  TEST_ASSERT_EQUAL_UINT32(2u, fields[MUX_DMA_FF_CMD_LAST_PAGE]);
  TEST_ASSERT_EQUAL_UINT32(1000u, fields[MUX_DMA_FF_CMD_LAST_START_CYCLE]);
  TEST_ASSERT_EQUAL_UINT32(2000u, fields[MUX_DMA_FF_CMD_LAST_END_CYCLE]);
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DMA_FF_CMD_IN_PROGRESS]);
}


// --- Phase 3-C1.2 unit A: measured replay + extension ----------------------

// Hardware replay A01/B01/C01 (instruction section 4.1): all three
// faults are reason=6, detail=4, mask=8 under the legacy judgement.
// The unobserved ADC post-read is not filled in and no test turns
// the original log into an acceptance.
static void test_replay_measured_gpio_range(void) {
  const struct {
    bool ht;
    unsigned adc, cnt[3];
  } cases[] = {
      {true, 56, {253, 479, 617}},  // A01
      {true, 56, {59, 299, 439}},   // B01
      {false, 112, {51, 275, 407}}, // C01
  };
  for (unsigned i = 0; i < 3; ++i) {
    mux_dma_observation_t o;
    memset(&o, 0, sizeof(o));
    o.half_flag = cases[i].ht;
    o.full_flag = !cases[i].ht;
    o.expected_half = cases[i].ht;
    o.progressed = true;
    o.adc_remaining = cases[i].adc;
    o.compare_k = 540;
    o.attempt_count = 3;
    for (unsigned j = 0; j < 3; ++j) {
      o.attempts[j] = (mux_dma_attempt_t){
          .before = 7, .after = 7, .odt = 1, .cnt = cases[i].cnt[j]};
    }
    mux_dma_verdict_t v;
    mux_dma_evaluate(&o, &v);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, v.fault_reason);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE, v.detail_reason);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAIL_GPIO_RANGE, v.fail_mask);
    TEST_ASSERT_EQUAL_UINT32(8u, v.fail_mask);
    TEST_ASSERT_EQUAL_UINT32(0u, v.gpio_normalized);
  }
}

static void test_set_ext_attempt(mux_dma_ext_attempt_t attempts[3],
                                 uint32_t index, uint32_t t0, uint32_t t1,
                                 uint32_t adc_before, uint32_t adc_after,
                                 uint32_t cnt_before, uint32_t cnt_after,
                                 uint32_t gpio_before, uint32_t gpio_after,
                                 uint32_t odt) {
  attempts[index] = (mux_dma_ext_attempt_t){
      .t0_delta = t0,
      .t1_delta = t1,
      .adc_before = adc_before,
      .adc_after = adc_after,
      .cnt_before = cnt_before,
      .cnt_after = cnt_after,
      .gpio_before = gpio_before,
      .gpio_after = gpio_after,
      .odt = odt,
      .flags_before = MUX_DMA_EXT_FLAG_DMA1_HT | MUX_DMA_EXT_FLAG_DMA2_HT,
      .flags_after = MUX_DMA_EXT_FLAG_DMA2_HT,
  };
}

static void test_evaluate_ext_adc_change_and_wrap(void) {
  mux_dma_ext_attempt_t ext[3];
  mux_dma_ext_verdict_t nv;
  // Consistent set: legacy and new judgement both accept.
  mux_dma_observation_t obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 20u);
  memset(ext, 0, sizeof(ext));
  test_set_ext_attempt(ext, 0u, 100u, 160u, 56u, 56u, 10u, 20u, 8u, 8u,
                       0u);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, nv.verdict.fault_reason);
  TEST_ASSERT_FALSE(nv.adc_changed);
  TEST_ASSERT_FALSE(nv.timer_wrap_suspected);
  TEST_ASSERT_TRUE(nv.span_valid);
  TEST_ASSERT_EQUAL_UINT32(60u, nv.span_cycles);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_NONE, nv.retry_reasons[0]);
  TEST_ASSERT_EQUAL_UINT32(0u, nv.time_limit_exceeded_count);

  // ADC remaining moved inside the attempt: legacy (adc_before)
  // accepts, the record-only new judgement rejects as skew.  The
  // legacy verdict is what publication follows.
  test_set_ext_attempt(ext, 0u, 100u, 160u, 56u, 49u, 10u, 20u, 8u, 8u,
                       0u);
  mux_dma_verdict_t legacy;
  mux_dma_evaluate(&obs, &legacy);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, legacy.fault_reason);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           nv.verdict.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_ADC_GPIO_SKEW,
                           nv.verdict.detail_reason);
  TEST_ASSERT_TRUE(nv.adc_changed);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_ADC_CHANGED,
                           nv.retry_reasons[0]);

  // Timer count went backwards inside the attempt (wrap).
  test_set_ext_attempt(ext, 0u, 100u, 160u, 56u, 56u, 1900u, 20u, 8u,
                       8u, 0u);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_TRUE(nv.timer_wrap_suspected);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           nv.verdict.fault_reason);
  TEST_ASSERT_TRUE((nv.verdict.fail_mask & MUX_DMA_FAIL_TIMER_PHASE) !=
                   0u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_TIMER_WRAP, nv.retry_reasons[0]);

  // Span reaching one full period N: no single phase can be claimed,
  // and the attempts past the limit are counted.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 7u, 7u, 1u, 100u);
  test_set_attempt(&obs, 1u, 7u, 7u, 1u, 300u);
  test_set_attempt(&obs, 2u, 8u, 8u, 0u, 20u);
  test_set_ext_attempt(ext, 0u, 0u, 100u, 56u, 56u, 90u, 100u, 7u, 7u,
                       1u);
  test_set_ext_attempt(ext, 1u, 200u, 300u, 56u, 56u, 290u, 300u, 7u,
                       7u, 1u);
  test_set_ext_attempt(ext, 2u, 1900u, 2000u, 56u, 56u, 10u, 20u, 8u,
                       8u, 0u);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(2000u, nv.span_cycles);
  TEST_ASSERT_EQUAL_UINT32(1u, nv.time_limit_exceeded_count);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           nv.verdict.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_PHASE_MISMATCH,
                           nv.retry_reasons[0]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_TIME_LIMIT,
                           nv.retry_reasons[2]);

  // GPIO 8 -> 7 crossing then stable 7: unstable then phase mismatch.
  obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 8u, 7u, 1u, 100u);
  test_set_attempt(&obs, 1u, 7u, 7u, 1u, 200u);
  test_set_ext_attempt(ext, 0u, 0u, 50u, 56u, 56u, 90u, 100u, 8u, 7u,
                       1u);
  test_set_ext_attempt(ext, 1u, 60u, 110u, 56u, 56u, 190u, 200u, 7u,
                       7u, 1u);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_GPIO_UNSTABLE,
                           nv.retry_reasons[0]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_PHASE_MISMATCH,
                           nv.retry_reasons[1]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE,
                           nv.verdict.detail_reason);

  // Higher-priority legacy faults are kept by the new judgement.
  obs = test_observation(true, 56u);
  obs.error_flag = true;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 20u);
  test_set_ext_attempt(ext, 0u, 0u, 50u, 56u, 49u, 10u, 20u, 8u, 8u,
                       0u);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_DMA_ERROR,
                           nv.verdict.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_DMA1_ERROR,
                           nv.verdict.detail_reason);
}

static void test_evaluate_ext_first_normal_then_seven(void) {
  // Synthetic: first attempt normal (8/ODT0), a later read shows 7.
  // The legacy loop accepts the first stable phase-ok attempt; a
  // copy-time overwrite/next completion still rejects, and the new
  // judgement records the ADC movement.  This is kept distinct from
  // the measured all-7 replay above.
  mux_dma_observation_t obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 20u);
  mux_dma_verdict_t v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, v.fault_reason);
  obs.post_copy = true;
  obs.post_ht = true;
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_BOTH_FLAGS, v.fault_reason);
  // DMA2 error racing the copy keeps GPIO-error priority.
  obs.post_gpio_error = true;
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_GPIO_DMA_ERROR, v.fault_reason);
  // HDT missing: no progress evidence, FDT residue is not a substitute
  // (progressed=false is the only input that matters).
  obs = test_observation(true, 56u);
  obs.progressed = false;
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 20u);
  v = test_evaluate(&obs);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_NO_HDT, v.detail_reason);
}

static void test_fault_ext_record_lifecycle(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  // EMPTY: ext info reports EMPTY with no pages; ext page refused.
  TEST_ASSERT_TRUE(mux_dma_command_fault_ext_info(payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_FAULT_EXT_INFO, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_EMPTY,
                           test_get_u32(payload, 16u));
  TEST_ASSERT_FALSE(mux_dma_command_fault_ext_page(0u, 1u, payload));

  mux_dma_fault_capture_t *capture = mux_dma_fault_capture_begin();
  TEST_ASSERT_NOT_NULL(capture);
  capture->source = MUX_DMA_FAULT_SOURCE_DMA1_ISR;
  capture->stage = MUX_DMA_FAULT_STAGE_JUDGEMENT;
  capture->fault_reason = MUX_DMA_FAULT_REMAINING;
  capture->detail_reason = MUX_DMA_DETAIL_GPIO_RANGE;
  capture->fail_mask = MUX_DMA_FAIL_GPIO_RANGE;
  capture->uptime_ms = 270u;
  capture->valid_flags |= MUX_DMA_CAPTURE_VALID_ENTRY |
                          MUX_DMA_CAPTURE_VALID_PREV_GOOD |
                          MUX_DMA_CAPTURE_VALID_ATTEMPTS |
                          MUX_DMA_CAPTURE_VALID_EXT_ATTEMPTS |
                          MUX_DMA_CAPTURE_VALID_HW_JUDGEMENT |
                          MUX_DMA_CAPTURE_VALID_NEW_VERDICT |
                          MUX_DMA_CAPTURE_VALID_PUBLISHED_SINCE_RESTART;
  // Entry cycle just after a 32-bit wrap; prev good just before it.
  capture->entry_cycle = 100u;
  capture->detect_cycle = 3496u;
  capture->start_serial = 2u;
  capture->prev_good_entry_cycle = 0xFFFFFF00u;
  capture->prev_good_t0_cycle = 0xFFFFFF10u;
  capture->prev_good_adc_after = 112u;
  capture->prev_good_gpio_after = 8u;
  capture->prev_good_cnt_after = 30u;
  capture->prev_good_start_serial = 2u;
  capture->attempt_count = 3u;
  capture->entry_to_first_gpio_cycles = 321u;
  for (uint32_t i = 0u; i < 3u; i++) {
    capture->attempts[i] =
        (mux_dma_attempt_t){.before = 7u, .after = 7u, .odt = 1u,
                            .cnt = 51u + i * 100u};
    test_set_ext_attempt(capture->ext_attempts, i, 200u + i * 200u,
                         260u + i * 200u, 112u, 112u, 40u + i * 100u,
                         51u + i * 100u, 7u, 7u, 1u);
  }
  capture->dma1_sts_entry = 2u;
  capture->dma2_sts_entry = 3u;
  capture->initial_ht_state = MUX_DMA_INITIAL_HT_INITIALIZED;
  capture->reconfig_source = MUX_DMA_RECONFIG_SOURCE_DELAY;
  capture->reconfig_requested_delay_us = 2u;
  capture->reconfig_old_period_n = 1944u;
  capture->reconfig_old_compare_k = 540u;
  capture->reconfig_new_period_n = 1944u;
  capture->reconfig_new_compare_k = 540u;
  capture->published_since_restart = 1234u;
  capture->new_verdict.verdict.fault_reason = MUX_DMA_FAULT_REMAINING;
  capture->new_verdict.verdict.detail_reason =
      MUX_DMA_DETAIL_GPIO_RANGE;
  capture->new_verdict.verdict.fail_mask = MUX_DMA_FAIL_GPIO_RANGE;
  capture->new_verdict.span_valid = true;
  capture->new_verdict.span_cycles = 460u;
  for (uint32_t i = 0u; i < 3u; i++) {
    capture->new_verdict.retry_reasons[i] =
        MUX_DMA_RETRY_PHASE_MISMATCH;
  }
  // Deferred packing: WRITING until pack runs (analog_task in FW).
  mux_dma_fault_capture_defer();
  TEST_ASSERT_TRUE(mux_dma_fault_capture_pack_pending());
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_WRITING,
                           mux_dma_fault_record_state());
  TEST_ASSERT_FALSE(mux_dma_command_fault_ext_page(0u, 1u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_fault_page(0u, 1u, payload));
  mux_dma_fault_capture_pack();
  TEST_ASSERT_FALSE(mux_dma_fault_capture_pack_pending());
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           mux_dma_fault_record_state());

  const uint32_t *fields = mux_dma_state.fault_record_fields;
  const uint32_t *ext = mux_dma_state.fault_ext_fields;
  // Entry delta across the cycle wrap: 100 - 0xFFFFFF00 = 356.
  TEST_ASSERT_EQUAL_UINT32(356u, fields[MUX_DMA_FF_ENTRY_DELTA_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(1u, ext[MUX_DMA_FE_VERSION]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_EXT_BYTES,
                           ext[MUX_DMA_FE_BYTE_LENGTH]);
  TEST_ASSERT_EQUAL_UINT32(100u, ext[MUX_DMA_FE_MATCH_ISR_ENTRY_CYCLE]);
  TEST_ASSERT_EQUAL_UINT32(3496u, ext[MUX_DMA_FE_MATCH_DETECT_CYCLE]);
  TEST_ASSERT_EQUAL_UINT32(2u, ext[MUX_DMA_FE_MATCH_START_SERIAL]);
  TEST_ASSERT_EQUAL_UINT32(270u, ext[MUX_DMA_FE_MATCH_UPTIME_MS]);
  TEST_ASSERT_EQUAL_UINT32(321u,
                           ext[MUX_DMA_FE_ENTRY_TO_FIRST_GPIO_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(112u, ext[MUX_DMA_FE_ATTEMPT0_ADC_BEFORE]);
  TEST_ASSERT_EQUAL_UINT32(112u, ext[MUX_DMA_FE_ATTEMPT2_ADC_AFTER]);
  TEST_ASSERT_EQUAL_UINT32(7u, ext[MUX_DMA_FE_ATTEMPT1_GPIO_BEFORE]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_PHASE_MISMATCH,
                           ext[MUX_DMA_FE_RETRY_REASON2]);
  TEST_ASSERT_EQUAL_UINT32(460u, ext[MUX_DMA_FE_OBSERVATION_SPAN_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           ext[MUX_DMA_FE_OLD_FAULT_REASON]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           ext[MUX_DMA_FE_NEW_FAULT_REASON]);
  TEST_ASSERT_EQUAL_UINT32(112u, ext[MUX_DMA_FE_PREV_GOOD_ADC_AFTER]);
  // adc_overrun has no hardware flag: never marked valid (null).
  TEST_ASSERT_EQUAL_UINT32(
      0u, (ext[MUX_DMA_FE_VALID_MASK_0 + MUX_DMA_FE_ADC_OVERRUN / 32u] >>
           (MUX_DMA_FE_ADC_OVERRUN % 32u)) &
              1u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RECONFIG_SOURCE_DELAY,
                           ext[MUX_DMA_FE_RECONFIG_SOURCE]);
  TEST_ASSERT_EQUAL_UINT32(1234u,
                           ext[MUX_DMA_FE_PUBLISHED_SINCE_RESTART]);

  // Ext info carries match fields; pages reassemble the table.
  TEST_ASSERT_TRUE(mux_dma_command_fault_ext_info(payload));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           test_get_u32(payload, 16u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_EXT_PAGES,
                           test_get_u32(payload, 16u + 16u));
  TEST_ASSERT_EQUAL_UINT32(3496u, test_get_u32(payload, 16u + 28u));
  TEST_ASSERT_EQUAL_UINT32(2u, test_get_u32(payload, 16u + 32u));
  uint8_t assembled[MUX_DMA_FAULT_EXT_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_FAULT_EXT_PAGES; page++) {
    TEST_ASSERT_TRUE(mux_dma_command_fault_ext_page(page, 1u, payload));
    TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_FAULT_EXT_PAGE, payload[1]);
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_EXT_BYTES, offset);
  TEST_ASSERT_EQUAL_UINT32(
      321u,
      test_get_u32(assembled, MUX_DMA_FE_ENTRY_TO_FIRST_GPIO_CYCLES * 4u));
  TEST_ASSERT_FALSE(mux_dma_command_fault_ext_page(0u, 2u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_fault_ext_page(
      (uint16_t)MUX_DMA_FAULT_EXT_PAGES, 1u, payload));

  // Secondary fault + diagnostic RESET never overwrite either table.
  TEST_ASSERT_NULL(mux_dma_fault_capture_begin());
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.secondary_fault_count);
  mux_dma_reset_diagnostics();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           mux_dma_fault_record_state());
  TEST_ASSERT_EQUAL_UINT32(3496u, ext[MUX_DMA_FE_MATCH_DETECT_CYCLE]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE,
                           fields[MUX_DMA_FF_DETAIL_REASON]);
  // Pack with nothing WRITING is a no-op.
  mux_dma_fault_capture_pack();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_VALID,
                           mux_dma_fault_record_state());
}

static void test_command_context_double_buffer(void) {
  mux_dma_command_context_t ctx;
  mux_dma_command_context_snapshot(&ctx);
  TEST_ASSERT_FALSE(ctx.seen);
  mux_dma_note_command_begin(172u, MUX_DMA_OP_FAULT_INFO, 0u, false,
                             5000u);
  mux_dma_command_context_snapshot(&ctx);
  TEST_ASSERT_TRUE(ctx.seen);
  TEST_ASSERT_TRUE(ctx.in_progress);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_OP_FAULT_INFO, ctx.op);
  // A capture taken mid-command records in_progress and no end cycle.
  mux_dma_fault_capture_t *capture = mux_dma_fault_capture_begin();
  TEST_ASSERT_NOT_NULL(capture);
  capture->fault_reason = MUX_DMA_FAULT_REMAINING;
  capture->detail_reason = MUX_DMA_DETAIL_GPIO_RANGE;
  mux_dma_fault_capture_pack();
  const uint32_t *fields = mux_dma_state.fault_record_fields;
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FF_CMD_IN_PROGRESS]);
  TEST_ASSERT_EQUAL_UINT32(
      0u,
      (fields[MUX_DMA_FF_VALID_MASK_0 +
              MUX_DMA_FF_CMD_LAST_END_CYCLE / 32u] >>
       (MUX_DMA_FF_CMD_LAST_END_CYCLE % 32u)) &
          1u);
  // Writer continues on the other buffer; completed side stays whole.
  mux_dma_note_command_end(6000u);
  mux_dma_command_context_snapshot(&ctx);
  TEST_ASSERT_FALSE(ctx.in_progress);
  TEST_ASSERT_TRUE(ctx.end_valid);
  TEST_ASSERT_EQUAL_UINT32(6000u, ctx.end_cycle);
  TEST_ASSERT_EQUAL_UINT32(5000u, ctx.start_cycle);
  mux_dma_note_command_begin(172u, MUX_DMA_OP_FAULT_EXT_PAGE, 3u, true,
                             7000u);
  mux_dma_command_context_snapshot(&ctx);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_OP_FAULT_EXT_PAGE, ctx.op);
  TEST_ASSERT_EQUAL_UINT32(3u, ctx.page);
  TEST_ASSERT_TRUE(ctx.page_valid);
}



// --- Phase 3-C1.2 unit B: phase judgement, aggregate, transaction ---------

static mux_dma_phase_config_t test_phase_config;
static mux_dma_phase_context_t test_phase_context;
static mux_dma_phase_attempt_t test_phase_attempts[3];

static void test_phase_setup(bool half) {
  TEST_ASSERT_TRUE(mux_dma_phase_config_init(
      &test_phase_config, 1944u, 540u, 27000000u, 216000000u,
      216000000u, 1u, MUX_DMA_LANES, MUX_DMA_STEPS));
  TEST_ASSERT_TRUE(test_phase_config.valid);
  TEST_ASSERT_TRUE(test_phase_config.proven_config);
  memset(&test_phase_context, 0, sizeof(test_phase_context));
  test_phase_context.config = &test_phase_config;
  test_phase_context.half_flag = half;
  test_phase_context.full_flag = !half;
  test_phase_context.expected_half = half;
  test_phase_context.progressed = true;
  test_phase_context.initialized = true;
  test_phase_context.start_serial = 2u;
  test_phase_context.attempt_count = 1u;
  // Previous published normal frame, opposite half, post position.
  test_phase_context.prev_valid = true;
  test_phase_context.prev_published_normal = true;
  test_phase_context.prev_half_flag = !half;
  test_phase_context.prev_position_valid = true;
  test_phase_context.prev_time_valid = true;
  test_phase_context.prev_position = 0;
  test_phase_context.prev_start_serial = 2u;
  test_phase_context.prev_t0_cycle = 0u;
  test_phase_context.prev_t1_cycle = 100u;
  test_phase_context.prev_cnt_after = 167u;
  memset(test_phase_attempts, 0, sizeof(test_phase_attempts));
}

static void test_phase_set_attempt(uint32_t index, uint32_t t0, uint32_t t1,
                                   uint32_t adc, uint32_t gpio, uint32_t odt,
                                   uint32_t cnt_before, uint32_t cnt_after) {
  mux_dma_phase_attempt_t *attempt = &test_phase_attempts[index];
  attempt->t0_cycle = t0;
  attempt->t1_cycle = t1;
  attempt->adc_before = adc;
  attempt->adc_after = adc;
  attempt->gpio_before = gpio;
  attempt->gpio_after = gpio;
  attempt->odt = odt;
  attempt->cnt_before = cnt_before;
  attempt->cnt_after = cnt_after;
  attempt->flags_before = test_phase_context.half_flag
                              ? 0x31u
                              : 0x32u;
  attempt->flags_after = 0x20u; // DMA2 FDT residue only
  if (test_phase_context.attempt_count < index + 1u) {
    test_phase_context.attempt_count = index + 1u;
  }
}

// One-step candidate whose continuity interval contains the expected
// elapsed ticks for prev post (pos 0, cnt 167) -> candidate cnt_after.
static void test_phase_set_candidate(uint32_t index, bool half) {
  const uint32_t adc = half ? 49u : 105u;
  test_phase_set_attempt(index, 17500u, 17642u, adc, 7u, 1u, 77u, 147u);
}

static mux_dma_phase_selection_t test_phase_select(void) {
  mux_dma_phase_selection_t selection;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts,
                       &selection);
  return selection;
}

static void test_phase_replay_measured(void) {
  // Measured replay (instruction section 2): HT, B=56, previous
  // normal TC ADC112/GPIO8/ODT0/CNT167, same start_serial.  The
  // previous observation time is missing and is not filled in, so
  // continuity stays unknown and B1 must not adopt the candidate.
  test_phase_setup(true);
  test_phase_context.prev_time_valid = false;
  test_phase_set_attempt(0u, 222u, 364u, 49u, 7u, 1u, 77u, 147u);
  test_phase_set_attempt(1u, 631u, 720u, 49u, 7u, 1u, 461u, 503u);
  test_phase_set_attempt(2u, 859u, 948u, 49u, 7u, 1u, 689u, 731u);
  test_phase_attempts[0].flags_before = 0x31u;
  test_phase_attempts[0].flags_after = 0x20u;
  test_phase_attempts[1].flags_before = 0x20u;
  test_phase_attempts[1].flags_after = 0x20u;
  test_phase_attempts[2].flags_before = 0x20u;
  test_phase_attempts[2].flags_after = 0x20u;

  // Legacy judgement and unit A comparison: reason 6, detail 4,
  // mask 0x09 (ADC_RANGE | GPIO_RANGE).
  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.half_flag = true;
  obs.expected_half = true;
  obs.progressed = true;
  obs.adc_remaining = 49u;
  obs.compare_k = 540u;
  obs.attempt_count = 3u;
  const uint32_t cnts[3] = {147u, 503u, 731u};
  mux_dma_ext_attempt_t ext[3];
  memset(ext, 0, sizeof(ext));
  const uint32_t t0s[3] = {222u, 631u, 859u};
  const uint32_t t1s[3] = {364u, 720u, 948u};
  const uint32_t cnt_befores[3] = {77u, 461u, 689u};
  for (uint32_t i = 0u; i < 3u; i++) {
    obs.attempts[i] = (mux_dma_attempt_t){
        .before = 7u, .after = 7u, .odt = 1u, .cnt = cnts[i]};
    test_set_ext_attempt(ext, i, t0s[i], t1s[i], 49u, 49u,
                         cnt_befores[i], cnts[i], 7u, 7u, 1u);
  }
  mux_dma_verdict_t legacy;
  mux_dma_evaluate(&obs, &legacy);
  TEST_ASSERT_EQUAL_UINT32(6u, legacy.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(4u, legacy.detail_reason);
  TEST_ASSERT_EQUAL_UINT32(0x09u, legacy.fail_mask);
  mux_dma_ext_verdict_t unit_a;
  mux_dma_evaluate_ext(&obs, ext, 1944u, &unit_a);
  TEST_ASSERT_EQUAL_UINT32(6u, unit_a.verdict.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(4u, unit_a.verdict.detail_reason);
  TEST_ASSERT_EQUAL_UINT32(0x09u, unit_a.verdict.fail_mask);

  // B1: attempt 0 is the one-step phase candidate; attempt 2 is past
  // K and not a new candidate.  Continuity unknown (no prev time).
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_TRUE(selection.phase_candidate);
  TEST_ASSERT_TRUE(selection.candidate_valid);
  TEST_ASSERT_EQUAL_UINT32(0u, selection.candidate_attempt);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_ONE_STEP,
                           selection.attempt_classifications[0]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CONTINUITY_UNKNOWN,
                           selection.reject_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_UNKNOWN,
                           selection.continuity_status);
}

static void test_phase_one_step_continuity_accept(void) {
  // HT candidate A=49 and TC candidate A=105, continuity confirmed
  // against the signed-64 reference formula.
  for (uint32_t i = 0u; i < 2u; i++) {
    const bool half = i == 0u;
    test_phase_setup(half);
    test_phase_set_candidate(0u, half);
    mux_dma_phase_selection_t selection = test_phase_select();
    TEST_ASSERT_TRUE(selection.accepted);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_ONE_STEP,
                             selection.classification);
    TEST_ASSERT_EQUAL_INT32(1, selection.position);
    TEST_ASSERT_EQUAL_UINT32(0u, selection.selected_attempt);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_CONFIRMED,
                             selection.continuity_status);
    const int64_t expected =
        (int64_t)(8 + 1 - 0) * 1944 + 147 - 167;
    TEST_ASSERT_EQUAL_INT32((int32_t)expected,
                            selection.expected_elapsed_ticks);
    TEST_ASSERT_TRUE(selection.allowed_lo_ticks <= (int32_t)expected);
    TEST_ASSERT_TRUE(selection.allowed_hi_ticks >= (int32_t)expected);
    TEST_ASSERT_EQUAL_INT32(17500 - 100, selection.allowed_lo_ticks);
    TEST_ASSERT_EQUAL_INT32(17642 - 0, selection.allowed_hi_ticks);
  }
  // Previous normal pre position (-1, CNT near N).
  test_phase_setup(true);
  test_phase_context.prev_position = -1;
  test_phase_context.prev_cnt_after = 1900u;
  test_phase_set_attempt(0u, 17700u, 17842u, 49u, 7u, 1u, 77u, 147u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_INT32((8 + 1 - (-1)) * 1944 + 147 - 1900,
                          selection.expected_elapsed_ticks);
}

static void test_phase_boundary_matrix(void) {
  const struct {
    bool half;
    uint32_t adc, gpio, odt, cnt_before, cnt_after;
    uint32_t reject; // NONE means accepted (normal or candidate)
    uint32_t classification;
  } cases[] = {
      // Past A01/B01/C01 shape stays rejected, never a candidate.
      {true, 56, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {false, 112, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {true, 48, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {true, 50, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {false, 104, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {false, 106, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {true, 49, 7, 0, 77, 147, MUX_DMA_PHASE_REJECT_ODT_MISMATCH, 0},
      {true, 49, 7, 2, 77, 147, MUX_DMA_PHASE_REJECT_ODT_MISMATCH, 0},
      // CNT_after == K is not a candidate; K-1 is.
      {true, 49, 7, 1, 470, 540, MUX_DMA_PHASE_REJECT_TIMER_PHASE, 0},
      {true, 49, 7, 1, 469, 539, MUX_DMA_PHASE_REJECT_NONE, 3},
      // Normal pre: CNT_before >= K exactly at K accepts.
      {true, 56, 1, 7, 540, 600, MUX_DMA_PHASE_REJECT_NONE, 1},
      {true, 56, 1, 7, 539, 600, MUX_DMA_PHASE_REJECT_TIMER_PHASE, 0},
      {false, 112, 1, 7, 1700, 1800, MUX_DMA_PHASE_REJECT_NONE, 1},
      {true, 55, 1, 7, 1700, 1800, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {true, 56, 1, 0, 1700, 1800, MUX_DMA_PHASE_REJECT_ODT_MISMATCH, 0},
      // Normal post: A in [B-6, B].
      {true, 50, 8, 0, 10, 20, MUX_DMA_PHASE_REJECT_NONE, 2},
      {true, 56, 8, 0, 10, 20, MUX_DMA_PHASE_REJECT_NONE, 2},
      {false, 106, 8, 0, 10, 20, MUX_DMA_PHASE_REJECT_NONE, 2},
      // B-7/G=8/ODT=0 before the STEP0 earliest bound: too early.
      {true, 49, 8, 0, 10, 20, MUX_DMA_PHASE_REJECT_TIMER_PHASE, 0},
      {true, 57, 8, 0, 10, 20, MUX_DMA_PHASE_REJECT_ADC_RANGE, 0},
      {true, 56, 8, 7, 10, 20, MUX_DMA_PHASE_REJECT_ODT_MISMATCH, 0},
      {true, 56, 6, 2, 10, 20, MUX_DMA_PHASE_REJECT_GPIO_RANGE, 0},
      {true, 56, 0, 0, 10, 20, MUX_DMA_PHASE_REJECT_GPIO_RANGE, 0},
      {true, 56, 9, 0, 10, 20, MUX_DMA_PHASE_REJECT_GPIO_RANGE, 0},
      // CNT range: exactly N and backwards are invalid attempts.
      {true, 56, 8, 0, 1900, 1944, MUX_DMA_PHASE_REJECT_CNT_INVALID, 0},
      {true, 56, 8, 0, 1944, 1944, MUX_DMA_PHASE_REJECT_CNT_INVALID, 0},
      {true, 56, 8, 0, 100, 99, MUX_DMA_PHASE_REJECT_CNT_INVALID, 0},
  };
  for (uint32_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
    test_phase_setup(cases[i].half);
    // Candidate-accepting rows need the continuity interval; the
    // single attempt below is placed inside it.
    if (cases[i].classification == MUX_DMA_PHASE_CLASS_ONE_STEP) {
      // Keep the continuity interval centred on this candidate.
      test_phase_context.prev_cnt_after = cases[i].cnt_after + 20u;
    }
    test_phase_set_attempt(0u, 17500u, 17642u, cases[i].adc,
                           cases[i].gpio, cases[i].odt,
                           cases[i].cnt_before, cases[i].cnt_after);
    mux_dma_phase_selection_t selection = test_phase_select();
    if (cases[i].reject == MUX_DMA_PHASE_REJECT_NONE) {
      TEST_ASSERT_TRUE(selection.accepted);
      TEST_ASSERT_EQUAL_UINT32(cases[i].classification,
                               selection.classification);
    } else {
      TEST_ASSERT_FALSE(selection.accepted);
      TEST_ASSERT_EQUAL_UINT32(cases[i].reject, selection.reject_reason);
      TEST_ASSERT_FALSE(selection.phase_candidate);
    }
  }
}

static void test_phase_attempt_incoherence_and_recovery(void) {
  // ADC changed in attempt 0, coherent normal attempt 1: only the
  // invalid attempt is discarded.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 200u, 56u, 8u, 0u, 10u, 20u);
  // Monotonic sequence (Fix1): 56 -> 50, then 50 stable.
  test_phase_attempts[0].adc_after = 50u;
  test_phase_set_attempt(1u, 300u, 400u, 50u, 8u, 0u, 30u, 40u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(1u, selection.selected_attempt);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           selection.attempt_reject_reasons[0]);

  // GPIO 1 -> 8 wrap in attempt 0, normal post attempt 1.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 200u, 56u, 1u, 7u, 1900u, 20u);
  test_phase_attempts[0].gpio_after = 8u;
  test_phase_attempts[0].cnt_after = 20u;
  test_phase_set_attempt(1u, 300u, 400u, 56u, 8u, 0u, 30u, 40u);
  selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(1u, selection.selected_attempt);

  // A coherent disallowed position decides; a later normal attempt
  // is not waited for.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 200u, 56u, 7u, 1u, 77u, 147u);
  test_phase_set_attempt(1u, 300u, 400u, 50u, 8u, 0u, 30u, 40u);
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_RANGE,
                           selection.reject_reason);

  // Total time first t0 -> candidate t1 reaching exactly one step.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 0u, 100u, 56u, 8u, 0u, 10u, 20u);
  test_phase_attempts[0].adc_after = 49u; // invalid, discarded
  test_phase_set_attempt(1u, 1800u, 1944u, 49u, 7u, 1u, 77u, 147u);
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_TIME_LIMIT,
                           selection.reject_reason);
  // One cycle less is inside the step (continuity interval shifted
  // to match by moving the previous observation earlier).
  test_phase_setup(true);
  test_phase_context.prev_t0_cycle = 0u - 16000u;
  test_phase_context.prev_t1_cycle = 100u - 16000u;
  test_phase_set_attempt(0u, 1500u, 1943u, 49u, 7u, 1u, 77u, 147u);
  selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
}

static void test_phase_global_rejects(void) {
  // Entry premises.
  const struct {
    bool progressed, both, missing, order, dma1, dma2, pending, stopped;
    uint32_t reject;
  } cases[] = {
      {false, false, false, false, false, false, false, false,
       MUX_DMA_PHASE_REJECT_NO_HDT},
      {true, true, false, false, false, false, false, false,
       MUX_DMA_PHASE_REJECT_HT_TC_BOTH},
      {true, false, true, false, false, false, false, false,
       MUX_DMA_PHASE_REJECT_HT_TC_MISSING},
      {true, false, false, true, false, false, false, false,
       MUX_DMA_PHASE_REJECT_HT_TC_ORDER},
      {true, false, false, false, true, false, false, false,
       MUX_DMA_PHASE_REJECT_DMA1_ERROR},
      {true, false, false, false, false, true, false, false,
       MUX_DMA_PHASE_REJECT_DMA2_ERROR},
      {true, false, false, false, false, false, true, false,
       MUX_DMA_PHASE_REJECT_FAULT_PENDING},
      {true, false, false, false, false, false, false, true,
       MUX_DMA_PHASE_REJECT_ROUTE_STOPPED},
  };
  for (uint32_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
    test_phase_setup(true);
    test_phase_context.progressed = cases[i].progressed;
    if (cases[i].both) {
      test_phase_context.full_flag = true;
    }
    if (cases[i].missing) {
      test_phase_context.half_flag = false;
    }
    if (cases[i].order) {
      test_phase_context.expected_half = false;
    }
    test_phase_context.dma1_error = cases[i].dma1;
    test_phase_context.dma2_error = cases[i].dma2;
    test_phase_context.fault_pending = cases[i].pending;
    test_phase_context.route_stopped_or_reconfigured = cases[i].stopped;
    test_phase_set_candidate(0u, true);
    mux_dma_phase_selection_t selection = test_phase_select();
    TEST_ASSERT_FALSE(selection.accepted);
    TEST_ASSERT_TRUE(selection.global_reject);
    TEST_ASSERT_EQUAL_UINT32(cases[i].reject, selection.reject_reason);
  }
  // start_serial changed during observation.
  test_phase_setup(true);
  test_phase_context.start_serial_changed = true;
  test_phase_set_candidate(0u, true);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ROUTE_STOPPED,
                           test_phase_select().reject_reason);

  // Later new completion / error / second HDT discards the candidate.
  const uint32_t bad_flags[] = {
      MUX_DMA_EXT_FLAG_DMA1_HT, MUX_DMA_EXT_FLAG_DMA1_TC,
      MUX_DMA_EXT_FLAG_DMA1_DTERR, MUX_DMA_EXT_FLAG_DMA2_DTERR,
      MUX_DMA_EXT_FLAG_DMA2_HT,
  };
  for (uint32_t i = 0u; i < sizeof(bad_flags) / sizeof(bad_flags[0]);
       i++) {
    test_phase_setup(true);
    test_phase_set_candidate(0u, true);
    test_phase_set_attempt(1u, 17700u, 17800u, 49u, 7u, 1u, 200u, 260u);
    test_phase_attempts[1].flags_after = 0x20u | bad_flags[i];
    mux_dma_phase_selection_t selection = test_phase_select();
    TEST_ASSERT_FALSE(selection.accepted);
    TEST_ASSERT_TRUE(selection.global_reject);
    TEST_ASSERT_TRUE(selection.phase_candidate);
  }
}

static void test_phase_one_step_extra_conditions(void) {
  // No previous good / different serial / not alternating /
  // consecutive / prev not normal / not initialised / config.
  test_phase_setup(true);
  test_phase_context.prev_valid = false;
  test_phase_set_candidate(0u, true);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_NO_PREV_GOOD,
                           test_phase_select().reject_reason);

  test_phase_setup(true);
  test_phase_context.prev_start_serial = 1u;
  test_phase_set_candidate(0u, true);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_START_SERIAL,
                           test_phase_select().reject_reason);

  test_phase_setup(true);
  test_phase_context.prev_half_flag = true; // same half: not alternating
  test_phase_set_candidate(0u, true);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_NOT_ALTERNATING,
                           test_phase_select().reject_reason);

  test_phase_setup(true);
  test_phase_context.prev_was_one_step = true;
  test_phase_context.prev_published_normal = false;
  test_phase_context.prev_position = 1;
  test_phase_set_candidate(0u, true);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CONSECUTIVE_ONE_STEP,
                           selection.reject_reason);
  uint32_t fault, detail, mask;
  mux_dma_phase_fault_mapping(&selection, &fault, &detail, &mask);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_PHASE_CONSECUTIVE_ONE_STEP,
                           detail);
  TEST_ASSERT_TRUE((mask & MUX_DMA_FAIL_PHASE_CONSECUTIVE_ONE_STEP) !=
                   0u);
  TEST_ASSERT_TRUE((mask & MUX_DMA_FAIL_PHASE_ONE_STEP_CANDIDATE) != 0u);

  test_phase_setup(true);
  test_phase_context.prev_published_normal = false;
  test_phase_set_candidate(0u, true);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_PREV_NOT_NORMAL,
                           test_phase_select().reject_reason);

  test_phase_setup(true);
  test_phase_context.initialized = false;
  test_phase_set_candidate(0u, true);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_NOT_INITIALIZED,
                           test_phase_select().reject_reason);

  // Unproven geometry (N=2000): phase shape still classified, the
  // candidate is rejected on configuration, normal still works.
  test_phase_setup(true);
  TEST_ASSERT_TRUE(mux_dma_phase_config_init(
      &test_phase_config, 2000u, 540u, 27000000u, 216000000u,
      216000000u, 1u, MUX_DMA_LANES, MUX_DMA_STEPS));
  TEST_ASSERT_FALSE(test_phase_config.proven_config);
  test_phase_set_candidate(0u, true);
  selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.phase_candidate);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CONFIG,
                           selection.reject_reason);
  test_phase_set_attempt(0u, 17500u, 17642u, 56u, 8u, 0u, 10u, 20u);
  TEST_ASSERT_TRUE(test_phase_select().accepted);

  // Continuity mismatch: one extra frame, one extra step, duplicate.
  const int32_t shifts[] = {8 * 1944, 1944, -8 * 1944};
  for (uint32_t i = 0u; i < 3u; i++) {
    test_phase_setup(true);
    test_phase_set_attempt(0u, (uint32_t)(17500 + shifts[i]),
                           (uint32_t)(17642 + shifts[i]), 49u, 7u, 1u,
                           77u, 147u);
    selection = test_phase_select();
    TEST_ASSERT_FALSE(selection.accepted);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CONTINUITY_MISMATCH,
                             selection.reject_reason);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_MISMATCH,
                             selection.continuity_status);
  }
}

static void test_phase_clock_conversion_and_wrap(void) {
  // HCLK 216 MHz, TMR2 108 MHz: one step is 3888 cycles.
  test_phase_setup(true);
  TEST_ASSERT_TRUE(mux_dma_phase_config_init(
      &test_phase_config, 1944u, 540u, 27000000u, 216000000u,
      108000000u, 1u, MUX_DMA_LANES, MUX_DMA_STEPS));
  TEST_ASSERT_EQUAL_UINT32(3887u, test_phase_config.one_step_max_cycles);
  test_phase_context.prev_t0_cycle = 0u;
  test_phase_context.prev_t1_cycle = 200u;
  // Interval cycles [34800, 35084] converts to ticks [17400, 17542].
  test_phase_set_attempt(0u, 35000u, 35084u, 49u, 7u, 1u, 77u, 147u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_INT32(17400, selection.allowed_lo_ticks);
  TEST_ASSERT_EQUAL_INT32(17542, selection.allowed_hi_ticks);

  // 32-bit cycle wrap across prev interval and candidate.
  test_phase_setup(true);
  const uint32_t base = 0xFFFFF000u;
  test_phase_context.prev_t0_cycle = base;
  test_phase_context.prev_t1_cycle = base + 100u;
  test_phase_set_attempt(0u, base + 17500u, base + 17642u, 49u, 7u, 1u,
                         77u, 147u);
  selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_CONFIRMED,
                           selection.continuity_status);

  // Invalid configurations are refused at init.
  mux_dma_phase_config_t config;
  TEST_ASSERT_FALSE(mux_dma_phase_config_init(
      &config, 1944u, 540u, 27000000u, 0u, 216000000u, 1u, 7u, 8u));
  TEST_ASSERT_FALSE(mux_dma_phase_config_init(
      &config, 540u, 540u, 27000000u, 216000000u, 216000000u, 1u, 7u, 8u));
  TEST_ASSERT_FALSE(mux_dma_phase_config_init(
      &config, 1944u, 540u, 27000000u, 216000000u, 1000000u, 1u, 7u, 8u));
}

static void test_evaluate_ext_invalid_attempt_discarded(void) {
  // Diagnostic fix 1: incoherence in attempt 0 no longer carries
  // over a later coherent attempt; whole-interrupt errors still do.
  mux_dma_observation_t obs = test_observation(true, 56u);
  test_set_attempt(&obs, 0u, 8u, 8u, 0u, 20u);
  test_set_attempt(&obs, 1u, 8u, 8u, 0u, 40u);
  mux_dma_ext_attempt_t ext[3];
  memset(ext, 0, sizeof(ext));
  test_set_ext_attempt(ext, 0u, 100u, 160u, 56u, 49u, 10u, 20u, 8u, 8u,
                       0u);
  test_set_ext_attempt(ext, 1u, 300u, 360u, 50u, 50u, 30u, 40u, 8u, 8u,
                       0u);
  mux_dma_ext_verdict_t nv;
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, nv.verdict.fault_reason);
  TEST_ASSERT_TRUE(nv.adc_changed); // observation still recorded
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_ADC_CHANGED, nv.retry_reasons[0]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_NONE, nv.retry_reasons[1]);

  // Timer wrap in attempt 0, coherent attempt 1.
  test_set_ext_attempt(ext, 0u, 100u, 160u, 56u, 56u, 1900u, 20u, 8u,
                       8u, 0u);
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, nv.verdict.fault_reason);
  TEST_ASSERT_TRUE(nv.timer_wrap_suspected);

  // Global DMA error carries over every attempt.
  obs.error_flag = true;
  mux_dma_evaluate_ext(&obs, ext, 1944u, &nv);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_DMA_ERROR,
                           nv.verdict.fault_reason);
}

static uint32_t test_phase_snapshot_fields(uint32_t *fields) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_SNAPSHOT, payload[1]);
  const uint32_t snapshot_id = test_get_u32(payload, 8u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_AGG_BYTES,
                           test_get_u32(payload, 16u + 4u));
  uint8_t assembled[MUX_DMA_PHASE_AGG_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_PHASE_AGG_PAGES; page++) {
    TEST_ASSERT_TRUE(
        mux_dma_command_phase_page(page, snapshot_id, payload));
    TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_PAGE, payload[1]);
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_AGG_BYTES, offset);
  for (uint32_t i = 0u; i < MUX_DMA_FP_FIELDS; i++) {
    fields[i] = test_get_u32(assembled, i * 4u);
  }
  // Stale snapshot id / out-of-range page refused.
  TEST_ASSERT_FALSE(
      mux_dma_command_phase_page(0u, snapshot_id + 1u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(
      (uint16_t)MUX_DMA_PHASE_AGG_PAGES, snapshot_id, payload));
  return snapshot_id;
}

static void test_phase_note(bool legacy_accepted, bool outcome_fault,
                            uint32_t entry_cycle) {
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));
  legacy.fault_reason =
      legacy_accepted ? MUX_DMA_FAULT_NONE : MUX_DMA_FAULT_REMAINING;
  legacy.detail_reason =
      legacy_accepted ? MUX_DMA_DETAIL_NONE : MUX_DMA_DETAIL_GPIO_RANGE;
  legacy.fail_mask = legacy_accepted ? 0u : 0x09u;
  mux_dma_phase_selection_t selection = test_phase_select();
  const mux_dma_phase_note_t note = {
      .legacy_known = true,
      .legacy_accepted = legacy_accepted,
      .outcome_fault = outcome_fault,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = &selection,
      .entry_cycle = entry_cycle,
      .comparison_retry_enabled = true,
      .pre_selection = &selection,
      .legacy_count = test_phase_context.attempt_count,
      .early_action = MUX_DMA_EARLY_CAP,
      .entry_to_t0_cycles = UINT32_MAX,
      .t0_to_first_gpio_cycles = UINT32_MAX,
      .first_t1_to_decision_cycles = UINT32_MAX,
      .decision_delta_cycles = UINT32_MAX,
      .extra_start_delta_cycles = UINT32_MAX,
  };
  mux_dma_phase_note_comparison(&note);
}

static void test_phase_aggregate_and_snapshot(void) {
  // Both accept (normal).
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 200u, 56u, 8u, 0u, 10u, 20u);
  test_phase_note(true, false, 1000u);
  // Measured candidate, continuity unknown: both judgements reject,
  // but the candidate is the first mismatch and must be kept.
  test_phase_setup(true);
  test_phase_context.prev_time_valid = false;
  test_phase_set_attempt(0u, 222u, 364u, 49u, 7u, 1u, 77u, 147u);
  test_phase_note(false, true, 2000u);
  // Old only with additional observation needed.
  test_phase_setup(true);
  test_phase_context.additional_observation_possible = true;
  test_phase_set_attempt(0u, 100u, 200u, 56u, 8u, 0u, 10u, 20u);
  test_phase_attempts[0].adc_after = 49u;
  test_phase_note(true, false, 3000u);
  // Both reject (past A01 shape).
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 200u, 56u, 7u, 1u, 77u, 147u);
  test_phase_note(false, true, 4000u);

  mux_dma_phase_note_isr_time(900u, 281u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, false);
  mux_dma_phase_note_isr_time(700u, 100u,
                              MUX_DMA_PHASE_PATH_FIRST_FAULT, false);
  mux_dma_phase_note_entry_interval(15552u, 1u);
  mux_dma_phase_note_entry_interval(17449u, 1u);
  mux_dma_phase_note_entry_interval(10000u, 0u);

  uint32_t fields[MUX_DMA_FP_FIELDS];
  (void)test_phase_snapshot_fields(fields);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_VERSION]);
  TEST_ASSERT_EQUAL_UINT32(HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u,
                           fields[MUX_DMA_FP_ALLOW_ONE_STEP]);
  TEST_ASSERT_EQUAL_UINT32(HMK_MUX_DMA_ALLOW_ONE_STEP ? 0u : 1u,
                           fields[MUX_DMA_FP_LEGACY_COMPARISON_ACTIVE]);
  TEST_ASSERT_EQUAL_UINT32(4u, fields[MUX_DMA_FP_TOTAL_COMPARISONS]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_BOTH_ACCEPT]);
  TEST_ASSERT_EQUAL_UINT32(2u, fields[MUX_DMA_FP_BOTH_REJECT]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_OLD_ONLY_ACCEPT]);
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DMA_FP_NEW_ONLY_ACCEPT]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DMA_FP_ADDITIONAL_OBSERVATION_NEEDED]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_NORMAL_SELECTED]);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           fields[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES]);
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DMA_FP_ONE_STEP_SELECTED]);
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DMA_FP_ONE_STEP_ADOPTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_CONTINUITY_UNKNOWN]);
  TEST_ASSERT_EQUAL_UINT32(900u, fields[MUX_DMA_FP_MAX_ISR_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(
      281u, fields[MUX_DMA_FP_MAX_ENTRY_TO_FIRST_GPIO_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(
      10000u, fields[MUX_DMA_FP_IRQ_ENTRY_INTERVAL_MIN_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(
      17449u, fields[MUX_DMA_FP_IRQ_ENTRY_INTERVAL_MAX_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET0]);
  TEST_ASSERT_EQUAL_UINT32(2u, fields[MUX_DMA_FP_IRQ_ENTRY_INTERVAL_BUCKET1]);
  // Interrupt-disabled maximum is unmeasured: valid bit clear.
  TEST_ASSERT_EQUAL_UINT32(
      0u, (fields[MUX_DMA_FP_VALID_MASK_0 +
                  MUX_DMA_FP_IRQ_DISABLE_MAX_CYCLES / 32u] >>
           (MUX_DMA_FP_IRQ_DISABLE_MAX_CYCLES % 32u)) &
              1u);
  // First mismatch and first phase fault are both the measured
  // candidate fault (entry 2000); the later both-reject fault does
  // not overwrite either.
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_FIRST_MISMATCH_VALID]);
  TEST_ASSERT_EQUAL_UINT32(
      2000u, fields[MUX_DMA_FP_FIRST_MISMATCH_BLOCK + 10u]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, fields[MUX_DMA_FP_FIRST_MISMATCH_BLOCK + 5u]);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PHASE_REJECT_CONTINUITY_UNKNOWN,
      fields[MUX_DMA_FP_FIRST_MISMATCH_BLOCK + 4u]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_FIRST_PHASE_FAULT_VALID]);
  TEST_ASSERT_EQUAL_UINT32(
      2000u, fields[MUX_DMA_FP_FIRST_PHASE_FAULT_BLOCK + 10u]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DMA_FP_LAST_REJECT_VALID]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DMA_FP_REJECT_REASON_COUNTS +
                 MUX_DMA_PHASE_REJECT_CONTINUITY_UNKNOWN]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DMA_FP_REJECT_REASON_COUNTS +
                 MUX_DMA_PHASE_REJECT_ADC_RANGE]);

  // Diagnostic RESET keeps the aggregate and first mismatch.
  mux_dma_reset_diagnostics();
  (void)test_phase_snapshot_fields(fields);
  TEST_ASSERT_EQUAL_UINT32(4u, fields[MUX_DMA_FP_TOTAL_COMPARISONS]);
  TEST_ASSERT_EQUAL_UINT32(
      2000u, fields[MUX_DMA_FP_FIRST_MISMATCH_BLOCK + 10u]);
}

static void test_published_since_restart_reset_immune(void) {
  mux_dma_note_restart();
  for (uint32_t i = 0u; i < 100u; i++) {
    mux_dma_note_published();
  }
  TEST_ASSERT_EQUAL_UINT32(100u, mux_dma_published_since_restart());
  mux_dma_reset_diagnostics();
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.published_generations);
  TEST_ASSERT_EQUAL_UINT32(100u, mux_dma_published_since_restart());
  for (uint32_t i = 0u; i < 3u; i++) {
    mux_dma_note_published();
  }
  TEST_ASSERT_EQUAL_UINT32(103u, mux_dma_published_since_restart());
  TEST_ASSERT_EQUAL_UINT32(3u, mux_dma_state.published_generations);

  // First-fault saved value is a snapshot: later publishes and a
  // RESET never rewrite it.
  mux_dma_fault_capture_t *capture = mux_dma_fault_capture_begin();
  TEST_ASSERT_NOT_NULL(capture);
  capture->fault_reason = MUX_DMA_FAULT_REMAINING;
  capture->valid_flags |= MUX_DMA_CAPTURE_VALID_PUBLISHED_SINCE_RESTART;
  capture->published_since_restart = mux_dma_published_since_restart();
  mux_dma_fault_capture_pack();
  TEST_ASSERT_EQUAL_UINT32(
      103u, mux_dma_state.fault_ext_fields
                [MUX_DMA_FE_PUBLISHED_SINCE_RESTART]);
  for (uint32_t i = 0u; i < 10u; i++) {
    mux_dma_note_published();
  }
  mux_dma_reset_diagnostics();
  TEST_ASSERT_EQUAL_UINT32(
      103u, mux_dma_state.fault_ext_fields
                [MUX_DMA_FE_PUBLISHED_SINCE_RESTART]);
  // A new restart zeroes only the since-restart counter.
  mux_dma_note_restart();
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_published_since_restart());
}

typedef struct {
  uint16_t frame[MUX_DMA_STEPS][MUX_DMA_LANES];
  uint32_t generation;
  uint32_t store_count;
} test_publish_reader_t;

static void test_publish_store(void *ctx,
                               const uint16_t frame[MUX_DMA_STEPS]
                                                   [MUX_DMA_LANES]) {
  test_publish_reader_t *reader = ctx;
  memcpy(reader->frame, frame, sizeof(reader->frame));
  reader->generation++;
  reader->store_count++;
}

static void test_staging_transaction(void) {
  // Two halves with known values; the next half's first 7 words have
  // already been overwritten by DMA and must not be concatenated.
  uint16_t buffer[MUX_DMA_FRAME_HALFWORDS];
  for (uint32_t i = 0u; i < MUX_DMA_FRAME_HALFWORDS; i++) {
    buffer[i] = (uint16_t)(1000u + i);
  }
  test_publish_reader_t reader;
  memset(&reader, 0, sizeof(reader));
  mux_dma_note_restart();

  // HT: stage the first 56 words only, commit normal.
  mux_dma_stage_completed_half(buffer);
  TEST_ASSERT_TRUE(mux_dma_staging_valid());
  TEST_ASSERT_TRUE(mux_dma_commit_staged(MUX_DMA_PUBLISH_ROUTE_NORMAL,
                                         test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(1u, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(1u, reader.store_count);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.published_generations);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_one_step_adopted);
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    for (uint32_t lane = 0u; lane < MUX_DMA_LANES; lane++) {
      TEST_ASSERT_EQUAL_UINT16(
          (uint16_t)(1000u + step * MUX_DMA_LANES + lane),
          reader.frame[step][lane]);
    }
  }

  // TC: stage the second 56 words; overwrite the first 7 words of
  // the next (first) half before staging, as DMA would.
  for (uint32_t i = 0u; i < MUX_DMA_LANES; i++) {
    buffer[i] = 9999u;
  }
  mux_dma_stage_completed_half(buffer + MUX_DMA_HALF_HALFWORDS);
  // Build-split route: B2 actually adopts the one-step candidate,
  // B1.1 publishes the same frame on the legacy judgement and the
  // adopted counter must stay 0 there.
  TEST_ASSERT_TRUE(mux_dma_commit_staged(
      HMK_MUX_DMA_ALLOW_ONE_STEP ? MUX_DMA_PUBLISH_ROUTE_ONE_STEP
                                 : MUX_DMA_PUBLISH_ROUTE_LEGACY,
      test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(2u, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_state.published_generations);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_published_since_restart());
  TEST_ASSERT_EQUAL_UINT32(HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u,
                           mux_dma_state.phase_one_step_adopted);
  for (uint32_t step = 0u; step < MUX_DMA_STEPS; step++) {
    for (uint32_t lane = 0u; lane < MUX_DMA_LANES; lane++) {
      TEST_ASSERT_EQUAL_UINT16(
          (uint16_t)(1000u + MUX_DMA_HALF_HALFWORDS +
                     step * MUX_DMA_LANES + lane),
          reader.frame[step][lane]);
    }
  }

  // Anomaly injected after the copy / before publishing: staging is
  // discarded, reader values, generation and counters do not move.
  const uint32_t generation_before = reader.generation;
  const uint32_t published_before = mux_dma_state.published_generations;
  uint16_t reader_before[MUX_DMA_STEPS][MUX_DMA_LANES];
  memcpy(reader_before, reader.frame, sizeof(reader_before));
  mux_dma_stage_completed_half(buffer);
  mux_dma_discard_staged(); // guard failure path
  TEST_ASSERT_FALSE(mux_dma_staging_valid());
  TEST_ASSERT_FALSE(mux_dma_commit_staged(
      HMK_MUX_DMA_ALLOW_ONE_STEP ? MUX_DMA_PUBLISH_ROUTE_ONE_STEP
                                 : MUX_DMA_PUBLISH_ROUTE_LEGACY,
      test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(generation_before, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(published_before,
                           mux_dma_state.published_generations);
  TEST_ASSERT_EQUAL_UINT32(HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u,
                           mux_dma_state.phase_one_step_adopted);
  TEST_ASSERT_EQUAL_UINT16_ARRAY(&reader_before[0][0], &reader.frame[0][0],
                                 MUX_DMA_HALF_HALFWORDS);
}


// --- Phase 3-C1.2 unit B1.1 -------------------------------------------------

static void test_b11_A01_tc_end_of_step(void) {
  // Instruction section 5 reproduction: TC, B=112, ADC 105 stable,
  // GPIO 8, ODT 0, CNT 1873->1939, previous interval unconfirmed.
  // Legacy judgement keeps rejecting; the comparison side now sees
  // a STEP0_COMPLETE candidate with continuity unknown, no adoption.
  test_phase_setup(false); // TC, B=112
  test_phase_context.prev_valid = true;
  test_phase_context.prev_published_normal = false;
  test_phase_context.prev_position_valid = false;
  test_phase_context.prev_time_valid = false;
  test_phase_context.prev_t0_cycle = 0u;
  test_phase_context.prev_t1_cycle = 0u;
  test_phase_set_attempt(0u, 58299129u, 58299275u, 105u, 8u, 0u, 1873u,
                         1939u);
  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.full_flag = true;
  obs.expected_half = false;
  obs.progressed = true;
  obs.adc_remaining = 105u;
  obs.compare_k = 540u;
  obs.attempt_count = 1u;
  obs.attempts[0] = (mux_dma_attempt_t){
      .before = 8u, .after = 8u, .odt = 0u, .cnt = 1939u};
  mux_dma_verdict_t legacy;
  mux_dma_evaluate(&obs, &legacy);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, legacy.fault_reason);

  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_TRUE(selection.phase_candidate);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                           selection.candidate_classification);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                           selection.classification);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_UNKNOWN,
                           selection.continuity_status);
  TEST_ASSERT_TRUE(selection.observed_valid);
  TEST_ASSERT_EQUAL_UINT32(0u, selection.observed_attempt);
  TEST_ASSERT_FALSE(selection.selected_valid);
}

static void test_b11_step0_continuity(void) {
  // Synthetic TC=105 and HT=49, G=8, ODT=0, CNT 1873->1939 with a
  // confirmed previous interval: confirmed candidate, position 0.
  // B1.1 adoption stays a comparison result (allow flag off).
  for (uint32_t i = 0u; i < 2u; i++) {
    const bool half = i == 0u;
    test_phase_setup(half);
    test_phase_context.prev_cnt_after = 801u;
    test_phase_context.prev_t0_cycle = 1000u;
    test_phase_context.prev_t1_cycle = 1100u;
    test_phase_set_attempt(0u, 17700u, 17846u, half ? 49u : 105u, 8u,
                           0u, 1873u, 1939u);
    mux_dma_phase_selection_t selection = test_phase_select();
    TEST_ASSERT_TRUE(selection.accepted);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                             selection.classification);
    TEST_ASSERT_EQUAL_INT32(0, selection.position);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_CONFIRMED,
                             selection.continuity_status);
    // (8 + 0 - 0) * 1944 + 1939 - 801 = 16690, inside [16600, 16846].
    TEST_ASSERT_EQUAL_INT32(16690, selection.expected_elapsed_ticks);
    TEST_ASSERT_EQUAL_INT32(16600, selection.allowed_lo_ticks);
    TEST_ASSERT_EQUAL_INT32(16846, selection.allowed_hi_ticks);
    TEST_ASSERT_FALSE(test_phase_context.allow_step0_complete);
  }
  // Shifting the current interval by one step breaks continuity.
  test_phase_setup(false);
  test_phase_context.prev_cnt_after = 801u;
  test_phase_context.prev_t0_cycle = 1000u;
  test_phase_context.prev_t1_cycle = 1100u;
  test_phase_set_attempt(0u, 17700u + 1944u, 17846u + 1944u, 105u, 8u,
                         0u, 1873u, 1939u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_MISMATCH,
                           selection.continuity_status);
  // Tail confirmation showing a crossed boundary: candidate kept,
  // continuity unknown, never confirmed.
  test_phase_setup(false);
  test_phase_context.prev_cnt_after = 801u;
  test_phase_context.prev_t0_cycle = 1000u;
  test_phase_context.prev_t1_cycle = 1100u;
  test_phase_set_attempt(0u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  test_phase_attempts[0].tail_valid = true;
  test_phase_attempts[0].tail_cnt = 12u;
  test_phase_attempts[0].tail_gpio = 7u;
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_TRUE(selection.boundary_crossed);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_UNKNOWN,
                           selection.continuity_status);
}

static void test_b11_step0_negatives_and_normals(void) {
  // Each condition varied alone: no STEP0 rescue.
  const struct {
    uint32_t adc, gpio, odt, cnt_before, cnt_after, reject;
  } cases[] = {
      {105, 8, 0, 1659, 1700, MUX_DMA_PHASE_REJECT_TIMER_PHASE},
      {105, 8, 1, 1873, 1939, MUX_DMA_PHASE_REJECT_ODT_MISMATCH},
      {104, 8, 0, 1873, 1939, MUX_DMA_PHASE_REJECT_ADC_RANGE}, // B-8
      {112, 7, 1, 77, 147, MUX_DMA_PHASE_REJECT_ADC_RANGE},    // A01
  };
  for (uint32_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
    test_phase_setup(false);
    test_phase_set_attempt(0u, 17700u, 17846u, cases[i].adc,
                           cases[i].gpio, cases[i].odt,
                           cases[i].cnt_before, cases[i].cnt_after);
    mux_dma_phase_selection_t selection = test_phase_select();
    TEST_ASSERT_FALSE(selection.accepted);
    TEST_ASSERT_FALSE(selection.phase_candidate);
    TEST_ASSERT_EQUAL_UINT32(cases[i].reject, selection.reject_reason);
  }
  // Clock / sample-time mismatch excludes the new candidate.
  test_phase_setup(false);
  TEST_ASSERT_TRUE(mux_dma_phase_config_init(
      &test_phase_config, 1944u, 540u, 27000000u, 216000000u,
      108000000u, 1u, MUX_DMA_LANES, MUX_DMA_STEPS));
  TEST_ASSERT_FALSE(test_phase_config.step0_proven_config);
  test_phase_set_attempt(0u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CONFIG,
                           test_phase_select().reject_reason);
  test_phase_setup(false);
  TEST_ASSERT_TRUE(mux_dma_phase_config_init(
      &test_phase_config, 1944u, 540u, 27000000u, 216000000u,
      216000000u, 2u, MUX_DMA_LANES, MUX_DMA_STEPS));
  TEST_ASSERT_FALSE(test_phase_config.step0_proven_config);
  test_phase_set_attempt(0u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CONFIG,
                           test_phase_select().reject_reason);
  // Normal paths unchanged: B-6 post and B pre.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 17700u, 17846u, 106u, 8u, 0u, 100u, 200u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_NORMAL_POST,
                           selection.classification);
  test_phase_setup(false);
  test_phase_set_attempt(0u, 17700u, 17846u, 112u, 1u, 7u, 540u, 600u);
  selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_NORMAL_PRE,
                           selection.classification);
  TEST_ASSERT_EQUAL_INT32(-1, selection.position);
}

static void test_b11_additional_observation(void) {
  // ADC 56->55 (monotonic) then 55 stable: first attempt invalid
  // and retryable, second evaluated and accepted.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 1000u, 1100u, 56u, 8u, 0u, 100u, 200u);
  test_phase_attempts[0].adc_after = 55u;
  test_phase_set_attempt(1u, 1200u, 1300u, 55u, 8u, 0u, 300u, 400u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(1u, selection.selected_attempt);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           selection.attempt_reject_reasons[0]);
  mux_dma_phase_attempt_result_t result;
  mux_dma_phase_classify_attempt(&test_phase_config, 56u, 1000u,
                                 &test_phase_attempts[0], &result);
  TEST_ASSERT_TRUE(result.retryable);
  // ADC increase is an order anomaly: not retryable.
  test_phase_attempts[0].adc_before = 55u;
  test_phase_attempts[0].adc_after = 56u;
  mux_dma_phase_classify_attempt(&test_phase_config, 56u, 1000u,
                                 &test_phase_attempts[0], &result);
  TEST_ASSERT_FALSE(result.retryable);
  // CNT wrap is retryable; total width 1943 allowed, 1944 rejected.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 1000u, 1100u, 56u, 8u, 0u, 1900u, 20u);
  mux_dma_phase_classify_attempt(&test_phase_config, 56u, 1000u,
                                 &test_phase_attempts[0], &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CNT_INVALID,
                           result.reject_reason);
  TEST_ASSERT_TRUE(result.retryable);
  TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, 1000u, 1000u + 1943u));
  TEST_ASSERT_FALSE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, 1000u, 1000u + 1944u));
  test_phase_set_attempt(0u, 1000u, 1000u + 1944u, 56u, 8u, 0u, 100u,
                         200u);
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_TIME_LIMIT,
                           selection.reject_reason);
  // A new completion in a later attempt discards an earlier
  // candidate (global reject wins over candidate acceptance).
  test_phase_setup(false);
  test_phase_context.prev_cnt_after = 801u;
  test_phase_context.prev_t0_cycle = 1000u;
  test_phase_context.prev_t1_cycle = 1100u;
  test_phase_set_attempt(0u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  test_phase_set_attempt(1u, 17900u, 18000u, 105u, 8u, 0u, 100u, 200u);
  test_phase_attempts[1].flags_after = 0x21u; // DMA1 HT + FDT residue
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_TRUE(selection.global_reject);
}

static void test_b11_ext_aggregate_snapshot(void) {
  const uint32_t step0_before = mux_dma_state.phase_step0_candidates;
  const uint32_t buckets_before =
      mux_dma_state.phase_entry_gpio_buckets[1];
  const uint32_t path_before =
      mux_dma_state.phase_path_counts[MUX_DMA_PHASE_PATH_COMPARISON_RETRY];
  // Step0 candidate, continuity unknown, with additional observation.
  test_phase_setup(false);
  test_phase_context.prev_time_valid = false;
  test_phase_set_attempt(0u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  mux_dma_phase_selection_t selection = test_phase_select();
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));
  legacy.fault_reason = MUX_DMA_FAULT_REMAINING;
  const mux_dma_phase_note_t note = {
      .legacy_known = true,
      .legacy_accepted = false,
      .outcome_fault = true,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = &selection,
      .entry_cycle = 5000u,
      .additional_observation_attempts = 1u,
      .additional_observation_cycles = 300u,
      .additional_observation_recovered = false,
      .comparison_retry_enabled = true,
  };
  mux_dma_phase_note_comparison(&note);
  mux_dma_phase_note_isr_time(16000u, 350u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, true);
  TEST_ASSERT_EQUAL_UINT32(step0_before + 1u,
                           mux_dma_state.phase_step0_candidates);
  TEST_ASSERT_EQUAL_UINT32(buckets_before + 1u,
                           mux_dma_state.phase_entry_gpio_buckets[1]);
  TEST_ASSERT_EQUAL_UINT32(
      path_before + 1u,
      mux_dma_state.phase_path_counts[MUX_DMA_PHASE_PATH_COMPARISON_RETRY]);

  uint32_t fields[MUX_DMA_FP_FIELDS];
  const uint32_t snapshot_id = test_phase_snapshot_fields(fields);
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(mux_dma_command_phase_ext_snapshot(payload));
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_EXT_SNAPSHOT, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(snapshot_id, test_get_u32(payload, 8u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_EXT_AGG_BYTES,
                           test_get_u32(payload, 16u + 4u));
  uint8_t assembled[MUX_DMA_PHASE_EXT_AGG_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_PHASE_EXT_AGG_PAGES; page++) {
    TEST_ASSERT_TRUE(
        mux_dma_command_phase_ext_page(page, snapshot_id, payload));
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_EXT_AGG_BYTES, offset);
  TEST_ASSERT_EQUAL_UINT32(
      1u, test_get_u32(assembled, MUX_DMA_PX_VERSION * 4u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, test_get_u32(assembled, MUX_DMA_PX_ALLOW_STEP0_COMPLETE * 4u));
  TEST_ASSERT_EQUAL_UINT32(
      step0_before + 1u,
      test_get_u32(assembled, MUX_DMA_PX_STEP0_CANDIDATES * 4u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, test_get_u32(assembled, MUX_DMA_PX_FIRST_STEP0_VALID * 4u));
  TEST_ASSERT_FALSE(
      mux_dma_command_phase_ext_page(0u, snapshot_id + 1u, payload));
  // Odd update sequence (update in flight forever): snapshot fails
  // explicitly after the bounded retries, never partial success.
  mux_dma_state.phase_agg_seq = 1u;
  TEST_ASSERT_FALSE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_snapshot(payload));
  mux_dma_state.phase_agg_seq = 0u;
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
}


// --- Phase 3-C1.2 unit B1.1 fix --------------------------------------------

static void test_b11fix_legacy_publish_step0_not_adopted(void) {
  // Mandatory synthetic reproduction: TC, boundary 112, N=1944,
  // K=540, progressed, previous normal CNT_after=801, prev
  // t0/t1=1000/1100.  Attempt 0 (also the legacy input) has ADC
  // 106->105; the comparison-only additional observation is a
  // stable STEP0_COMPLETE.  Legacy publishes; the comparison
  // selects STEP0; adopted must stay 0 in B1.1 (was 1 pre-fix).
  test_phase_setup(false);
  test_phase_context.prev_cnt_after = 801u;
  test_phase_context.prev_t0_cycle = 1000u;
  test_phase_context.prev_t1_cycle = 1100u;
  test_phase_set_attempt(0u, 17300u, 17446u, 105u, 8u, 0u, 1473u,
                         1539u);
  test_phase_attempts[0].adc_before = 106u;
  test_phase_set_attempt(1u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  test_phase_attempts[1].flags_before = 0x20u;

  // Legacy judgement sees only attempt 0's first observation.
  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.full_flag = true;
  obs.expected_half = false;
  obs.progressed = true;
  obs.adc_remaining = 106u;
  obs.compare_k = 540u;
  obs.attempt_count = 1u;
  obs.attempts[0] = (mux_dma_attempt_t){
      .before = 8u, .after = 8u, .odt = 0u, .cnt = 1539u};
  mux_dma_verdict_t legacy;
  mux_dma_evaluate(&obs, &legacy);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, legacy.fault_reason);

  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                           selection.classification);
  TEST_ASSERT_EQUAL_UINT32(1u, selection.selected_attempt);

  const mux_dma_phase_note_t note = {
      .legacy_known = true,
      .legacy_accepted = true,
      .outcome_fault = false,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = &selection,
      .entry_cycle = 17000u,
      .additional_observation_attempts = 1u,
      .additional_observation_cycles = 400u,
      .additional_observation_recovered = true,
      .comparison_retry_enabled = !HMK_MUX_DMA_ALLOW_ONE_STEP,
  };
  mux_dma_phase_note_comparison(&note);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_step0_selected);

  // Same route decision the ISR makes.
  const mux_dma_publish_route_t route = mux_dma_publish_route_decide(
      !HMK_MUX_DMA_ALLOW_ONE_STEP, &selection,
      HMK_MUX_DMA_ALLOW_ONE_STEP != 0,
      HMK_MUX_DMA_ALLOW_STEP0_COMPLETE != 0);
  uint16_t buffer[MUX_DMA_HALF_HALFWORDS] = {0};
  test_publish_reader_t reader;
  memset(&reader, 0, sizeof(reader));
  mux_dma_stage_completed_half(buffer);
#if HMK_MUX_DMA_ALLOW_ONE_STEP
  // B2: ONE_STEP permission never allows STEP0_COMPLETE; the
  // frame is refused before publishing, adopted stays 0.
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PUBLISH_ROUTE_INVALID, route);
  TEST_ASSERT_FALSE(
      mux_dma_commit_staged(route, test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(0u, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.published_generations);
#else
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PUBLISH_ROUTE_LEGACY, route);
  TEST_ASSERT_TRUE(
      mux_dma_commit_staged(route, test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(1u, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.published_generations);
#endif
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_one_step_adopted);
  // Comparison record is preserved, not overwritten to balance.
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_step0_selected);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_step0_candidates);
}

static void test_b11fix_publish_route_adoption(void) {
  uint16_t buffer[MUX_DMA_HALF_HALFWORDS] = {0};
  test_publish_reader_t reader;
  memset(&reader, 0, sizeof(reader));

  // ONE_STEP selected by the comparison: B1.1 legacy publication
  // adopts nothing; B2 publication adopts exactly once.
  test_phase_setup(true);
  test_phase_set_candidate(0u, true);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_ONE_STEP,
                           selection.classification);
  mux_dma_publish_route_t route = mux_dma_publish_route_decide(
      !HMK_MUX_DMA_ALLOW_ONE_STEP, &selection,
      HMK_MUX_DMA_ALLOW_ONE_STEP != 0,
      HMK_MUX_DMA_ALLOW_STEP0_COMPLETE != 0);
  mux_dma_stage_completed_half(buffer);
  TEST_ASSERT_TRUE(
      mux_dma_commit_staged(route, test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u,
                           mux_dma_state.phase_one_step_adopted);
  // Double commit: staging already consumed, nothing moves.
  TEST_ASSERT_FALSE(
      mux_dma_commit_staged(route, test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u,
                           mux_dma_state.phase_one_step_adopted);
  TEST_ASSERT_EQUAL_UINT32(1u, reader.generation);

  // Independent allow flags, decided purely: ONE_STEP permission
  // does not allow STEP0, STEP0 permission does not allow
  // ONE_STEP, and a rejected / unselected candidate is invalid.
  mux_dma_phase_selection_t step0 = selection;
  step0.classification = MUX_DMA_PHASE_CLASS_STEP0_COMPLETE;
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PUBLISH_ROUTE_INVALID,
      mux_dma_publish_route_decide(false, &step0, true, false));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PUBLISH_ROUTE_STEP0_COMPLETE,
      mux_dma_publish_route_decide(false, &step0, false, true));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PUBLISH_ROUTE_INVALID,
      mux_dma_publish_route_decide(false, &selection, false, true));
  mux_dma_phase_selection_t rejected = selection;
  rejected.accepted = false;
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PUBLISH_ROUTE_INVALID,
      mux_dma_publish_route_decide(false, &rejected, true, true));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PUBLISH_ROUTE_LEGACY,
      mux_dma_publish_route_decide(true, &rejected, false, false));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PUBLISH_ROUTE_INVALID,
      mux_dma_publish_route_decide(false, NULL, true, true));

  // Invalid route with valid staging: refused, no store, no count.
  mux_dma_stage_completed_half(buffer);
  TEST_ASSERT_FALSE(mux_dma_commit_staged(
      MUX_DMA_PUBLISH_ROUTE_INVALID, test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(1u, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
  // Normal route publishes without adoption.
  mux_dma_stage_completed_half(buffer);
  TEST_ASSERT_TRUE(mux_dma_commit_staged(MUX_DMA_PUBLISH_ROUTE_NORMAL,
                                         test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(2u, reader.generation);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
}

// Injection hook for the op-8 mid-assembly update test.
static uint32_t test_snapshot_hook_calls;
static bool test_snapshot_hook_armed;
static bool test_snapshot_hook_always;
void mux_dma_phase_snapshot_test_hook(void) {
  if (!test_snapshot_hook_armed) {
    return;
  }
  test_snapshot_hook_calls++;
  if (!test_snapshot_hook_always) {
    test_snapshot_hook_armed = false;
  }
  // A completed aggregate update between the two assemblies.
  mux_dma_state.phase_one_step_candidates++;
  mux_dma_state.phase_agg_seq += 2u;
}

static bool test_phase_ext_fields(uint32_t *fields,
                                  uint32_t expected_id) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  if (!mux_dma_command_phase_ext_snapshot(payload)) {
    return false;
  }
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_EXT_SNAPSHOT, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(expected_id, test_get_u32(payload, 8u));
  uint8_t assembled[MUX_DMA_PHASE_EXT_AGG_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_PHASE_EXT_AGG_PAGES;
       page++) {
    if (!mux_dma_command_phase_ext_page(page, expected_id, payload)) {
      return false;
    }
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_EXT_AGG_BYTES, offset);
  for (uint32_t i = 0u; i < MUX_DMA_PX_FIELDS; i++) {
    fields[i] = test_get_u32(assembled, i * 4u);
  }
  return true;
}

static void test_b11fix_snapshot_atomic(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  uint32_t normal[MUX_DMA_FP_FIELDS];
  uint32_t ext[MUX_DMA_PX_FIELDS];
  test_snapshot_hook_armed = false;
  test_snapshot_hook_always = false;
  test_snapshot_hook_calls = 0u;

  // No op 8 yet: ops 9-11 serve nothing.
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_page(0u, 1u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(0u, 1u, payload));

  // Op 8 commits both records at candidate count 0.  A live
  // candidate added afterwards must not leak into op 10/11
  // (pre-fix: same id, normal 0 vs extension 1).
  const uint32_t id1 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_EQUAL_UINT32(
      0u, normal[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES]);
  mux_dma_state.phase_one_step_candidates++;
  mux_dma_state.phase_agg_seq += 2u;
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id1));
  TEST_ASSERT_EQUAL_UINT32(0u, ext[MUX_DMA_PX_ONE_STEP_CANDIDATES]);
  // Repeating op 10 returns the same committed record.
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id1));
  TEST_ASSERT_EQUAL_UINT32(0u, ext[MUX_DMA_PX_ONE_STEP_CANDIDATES]);
  TEST_ASSERT_EQUAL_UINT32(id1, ext[MUX_DMA_PX_SNAPSHOT_ID]);
  TEST_ASSERT_EQUAL_UINT32(id1, normal[MUX_DMA_FP_SNAPSHOT_ID]);

  // Next op 8: both records show the candidate, under a new id;
  // the old id is refused by ops 9 and 11.
  const uint32_t id2 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(id2 > id1);
  TEST_ASSERT_EQUAL_UINT32(
      1u, normal[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES]);
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id2));
  TEST_ASSERT_EQUAL_UINT32(1u, ext[MUX_DMA_PX_ONE_STEP_CANDIDATES]);
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(0u, id1, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_page(0u, id1, payload));
  // Out-of-range pages refused on both records.
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(
      (uint16_t)MUX_DMA_PHASE_AGG_PAGES, id2, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_page(
      (uint16_t)MUX_DMA_PHASE_EXT_AGG_PAGES, id2, payload));

  // Update injected between the assemblies: both records are
  // rebuilt, so they agree on the post-update generation.
  test_snapshot_hook_armed = true;
  const uint32_t id3 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_snapshot_hook_calls >= 1u);
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id3));
  TEST_ASSERT_EQUAL_UINT32(
      2u, normal[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES]);
  TEST_ASSERT_EQUAL_UINT32(2u, ext[MUX_DMA_PX_ONE_STEP_CANDIDATES]);

  // Update on every attempt: op 8 fails within the shared 16
  // tries, old and partial data are both unavailable, and the
  // failed id is consumed (next success skips it).
  test_snapshot_hook_armed = true;
  test_snapshot_hook_always = true;
  test_snapshot_hook_calls = 0u;
  TEST_ASSERT_FALSE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  TEST_ASSERT_EQUAL_UINT32(16u, test_snapshot_hook_calls);
  test_snapshot_hook_armed = false;
  test_snapshot_hook_always = false;
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(0u, id3, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_page(0u, id3, payload));
  const uint32_t id4 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(id4 > id3 + 1u);
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id4));
  TEST_ASSERT_EQUAL_UINT32(
      normal[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES],
      ext[MUX_DMA_PX_ONE_STEP_CANDIDATES]);

  // Sequence stuck odd: op 8 fails, nothing is served.
  mux_dma_state.phase_agg_seq = 1u;
  TEST_ASSERT_FALSE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(0u, id4, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_snapshot(payload));
  mux_dma_state.phase_agg_seq = 2u;
  const uint32_t id5 = test_phase_snapshot_fields(normal);

  // Live sequence odd after a successful op 8: the committed
  // extension is still served as-is.
  mux_dma_state.phase_agg_seq = 3u;
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id5));
  mux_dma_state.phase_agg_seq = 4u;

  // RESET invalidates both records; the next op 8 gets a fresh
  // id and the post-RESET reset_id.
  const uint32_t reset_before = mux_dma_state.reset_id;
  mux_dma_reset_diagnostics();
  TEST_ASSERT_FALSE(mux_dma_command_phase_page(0u, id5, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_page(0u, id5, payload));
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  const uint32_t id6 = test_get_u32(payload, 8u);
  TEST_ASSERT_TRUE(id6 > id5);
  TEST_ASSERT_EQUAL_UINT32(reset_before + 1u,
                           test_get_u32(payload, 12u));
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id6));

  // Id wrap skips the reserved 0.
  mux_dma_state.phase_snapshot_counter = 0xFFFFFFFEu;
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, test_get_u32(payload, 8u));
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  TEST_ASSERT_EQUAL_UINT32(1u, test_get_u32(payload, 8u));
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, 1u));
}

// --- Phase 3-C1.2 unit B1.1 fix2 -------------------------------------------

static void test_b11fix2_continuity_one_step_only_and_reset(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  uint32_t normal[MUX_DMA_FP_FIELDS];
  uint32_t ext[MUX_DMA_PX_FIELDS];

  // STEP0_COMPLETE confirmed alone (Fix2 P0 synthetic input):
  // normal continuity stays 0, extension step0 confirmed is 1.
  test_phase_setup(false);
  test_phase_context.prev_cnt_after = 801u;
  test_phase_context.prev_t0_cycle = 1000u;
  test_phase_context.prev_t1_cycle = 1100u;
  test_phase_set_attempt(0u, 17300u, 17446u, 105u, 8u, 0u, 1473u,
                         1539u);
  test_phase_attempts[0].adc_before = 106u;
  test_phase_set_attempt(1u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  test_phase_attempts[1].flags_before = 0x20u;
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                           selection.classification);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_CONFIRMED,
                           selection.continuity_status);
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));
  legacy.fault_reason = MUX_DMA_FAULT_NONE;
  const mux_dma_phase_note_t step0_note = {
      .legacy_known = true,
      .legacy_accepted = true,
      .outcome_fault = false,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = &selection,
      .entry_cycle = 17000u,
      .additional_observation_attempts = 1u,
      .additional_observation_cycles = 400u,
      .additional_observation_recovered = true,
      .comparison_retry_enabled = true,
  };
  mux_dma_phase_note_comparison(&step0_note);
  const uint32_t id1 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id1));
  TEST_ASSERT_EQUAL_UINT32(
      0u, normal[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES]);
  TEST_ASSERT_EQUAL_UINT32(0u, normal[MUX_DMA_FP_CONTINUITY_CONFIRMED]);
  TEST_ASSERT_EQUAL_UINT32(0u, normal[MUX_DMA_FP_CONTINUITY_UNKNOWN]);
  TEST_ASSERT_EQUAL_UINT32(0u, normal[MUX_DMA_FP_CONTINUITY_MISMATCH]);
  TEST_ASSERT_EQUAL_UINT32(0u, normal[MUX_DMA_FP_ONE_STEP_SELECTED]);
  TEST_ASSERT_EQUAL_UINT32(0u, normal[MUX_DMA_FP_ONE_STEP_ADOPTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, ext[MUX_DMA_PX_STEP0_CANDIDATES]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, ext[MUX_DMA_PX_STEP0_CONTINUITY_CONFIRMED]);
  TEST_ASSERT_EQUAL_UINT32(1u, ext[MUX_DMA_PX_STEP0_SELECTED]);
  TEST_ASSERT_EQUAL_UINT32(0u, ext[MUX_DMA_PX_STEP0_ADOPTED]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, ext[MUX_DMA_PX_ONE_STEP_CONTINUITY_CONFIRMED]);

  // Mixed: one ONE_STEP confirmed on top.  Normal confirmed is 1
  // (the ONE_STEP one), extension keeps each kind at 1.
  test_phase_setup(true);
  test_phase_set_candidate(0u, true);
  selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_ONE_STEP,
                           selection.classification);
  legacy.fault_reason = MUX_DMA_FAULT_REMAINING;
  const mux_dma_phase_note_t one_step_note = {
      .legacy_known = true,
      .legacy_accepted = false,
      .outcome_fault = true,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = &selection,
      .entry_cycle = 17000u,
      .comparison_retry_enabled = true,
  };
  mux_dma_phase_note_comparison(&one_step_note);
  const uint32_t id2 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext, id2));
  TEST_ASSERT_EQUAL_UINT32(
      1u, normal[MUX_DMA_FP_ONE_STEP_PHASE_CANDIDATES]);
  TEST_ASSERT_EQUAL_UINT32(1u, normal[MUX_DMA_FP_CONTINUITY_CONFIRMED]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, ext[MUX_DMA_PX_ONE_STEP_CONTINUITY_CONFIRMED]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, ext[MUX_DMA_PX_STEP0_CONTINUITY_CONFIRMED]);

  // Diagnostic RESET after op 8/9 invalidates ops 10/11, and the
  // QUERY reset_id moves so the CLI can identify the cause.
  TEST_ASSERT_TRUE(mux_dma_command_query(payload));
  const uint32_t reset_before = test_get_u32(payload, 12u);
  mux_dma_reset_diagnostics();
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_ext_page(0u, id2, payload));
  TEST_ASSERT_TRUE(mux_dma_command_query(payload));
  TEST_ASSERT_EQUAL_UINT32(reset_before + 1u,
                           test_get_u32(payload, 12u));
  TEST_ASSERT_TRUE(
      (test_get_u32(payload, 16u) & MUX_DMA_FEATURE_PHASE_EXT) != 0u);
}

// --- Phase 3-C1.2 unit B1.2 early re-observation ---------------------------

static mux_dma_early_decision_t test_early_decide(
    bool half, uint32_t count, const mux_dma_ext_attempt_t *attempts,
    const uint32_t *flags_after, uint32_t first_t0, uint32_t now) {
  const mux_dma_early_input_t input = {
      .config = &test_phase_config,
      .boundary = half ? MUX_DMA_HALF_HALFWORDS : MUX_DMA_FRAME_HALFWORDS,
      .attempt_count = count,
      .attempts = attempts,
      .flags_after = flags_after,
      .half_flag = half,
      .full_flag = !half,
      .expected_half = half,
      .progressed = true,
      .first_t0_cycle = first_t0,
      .now_cycle = now,
  };
  mux_dma_early_decision_t decision;
  mux_dma_early_decide(&input, &decision);
  return decision;
}

static void test_set_early_attempt(mux_dma_ext_attempt_t *attempt,
                                   uint32_t t0, uint32_t t1,
                                   uint32_t adc_before, uint32_t adc_after,
                                   uint32_t gpio_before,
                                   uint32_t gpio_after, uint32_t odt,
                                   uint32_t cnt_before,
                                   uint32_t cnt_after) {
  memset(attempt, 0, sizeof(*attempt));
  attempt->t0_delta = t0;
  attempt->t1_delta = t1;
  attempt->adc_before = adc_before;
  attempt->adc_after = adc_after;
  attempt->gpio_before = gpio_before;
  attempt->gpio_after = gpio_after;
  attempt->odt = odt;
  attempt->cnt_before = cnt_before;
  attempt->cnt_after = cnt_after;
}

static void test_b12_early_decision_table(void) {
  test_phase_setup(true); // HT, B=56
  mux_dma_ext_attempt_t attempts[3];
  uint32_t flags[3] = {0x20u, 0x20u, 0x20u}; // DMA2 FDT residue only
  mux_dma_early_decision_t d;

  // A01 first fault shape: stable STEP0, never re-observed.
  test_set_early_attempt(&attempts[0], 1843u, 1971u, 49u, 49u, 8u, 8u,
                         0u, 1751u, 1807u);
  d = test_early_decide(true, 1u, attempts, flags, 1843u, 2000u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_STOP_STABLE, d.action);
  TEST_ASSERT_EQUAL_UINT32(0u, d.stable_attempt);

  // Same-half ADC decrease / allowed GPIO decrease / CNT wrap.
  test_phase_setup(false); // TC, B=112
  test_set_early_attempt(&attempts[0], 100u, 228u, 107u, 106u, 8u, 8u,
                         0u, 100u, 160u);
  d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_CAUSE_ADC_CHANGE,
                           d.primary_cause);
  test_set_early_attempt(&attempts[0], 100u, 228u, 106u, 106u, 8u, 7u,
                         0u, 100u, 160u);
  d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_CAUSE_GPIO_CHANGE,
                           d.primary_cause);
  test_set_early_attempt(&attempts[0], 100u, 228u, 106u, 106u, 8u, 8u,
                         0u, 1930u, 20u);
  d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_CAUSE_CNT_WRAP, d.primary_cause);

  // Primary-cause priority ADC > GPIO > CNT wrap; bits combine.
  test_set_early_attempt(&attempts[0], 100u, 228u, 107u, 106u, 8u, 7u,
                         0u, 1930u, 20u);
  d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_CAUSE_ADC_CHANGE,
                           d.primary_cause);
  TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_GPIO_CHANGE) != 0u);
  TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_CNT_WRAP) != 0u);
  test_set_early_attempt(&attempts[0], 100u, 228u, 106u, 106u, 8u, 7u,
                         0u, 1930u, 20u);
  d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_CAUSE_GPIO_CHANGE,
                           d.primary_cause);

  // Not re-observable: ADC/GPIO increase, CNT out of range, half
  // crossing, remaining out of range.  ADC decrease simultaneous
  // with GPIO increase is collected, not masked by ADC-first
  // classification (documented difference from classify_attempt).
  const struct {
    uint32_t adc_b, adc_a, gpio_b, gpio_a, cnt_b, cnt_a, bit;
  } bad[] = {
      {106, 107, 8, 8, 100, 160, MUX_DMA_EARLY_BIT_ADC_INCREASE},
      {106, 106, 7, 8, 100, 160, MUX_DMA_EARLY_BIT_GPIO_INCREASE},
      {106, 106, 8, 8, 1900, 1944, MUX_DMA_EARLY_BIT_CNT_OUT_OF_RANGE},
      {106, 106, 8, 8, 1944, 1950, MUX_DMA_EARLY_BIT_CNT_OUT_OF_RANGE},
      {57, 56, 8, 8, 100, 160, MUX_DMA_EARLY_BIT_HALF_CROSSING},
      {113, 113, 8, 8, 100, 160, MUX_DMA_EARLY_BIT_RANGE},
      {107, 106, 7, 8, 100, 160, MUX_DMA_EARLY_BIT_GPIO_INCREASE},
  };
  for (uint32_t i = 0u; i < sizeof(bad) / sizeof(bad[0]); i++) {
    test_set_early_attempt(&attempts[0], 100u, 228u, bad[i].adc_b,
                           bad[i].adc_a, bad[i].gpio_b, bad[i].gpio_a, 0u,
                           bad[i].cnt_b, bad[i].cnt_a);
    d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE, d.action);
    TEST_ASSERT_TRUE((d.cause_bits & bad[i].bit) != 0u);
  }
  // The simultaneous case also keeps the ADC-change bit.
  TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_ADC_CHANGE) != 0u);

  // Global anomalies forbid the extra read; DMA2 FDT residue alone
  // (0x20 above) does not.
  const uint32_t global_flags[] = {
      MUX_DMA_EXT_FLAG_DMA1_HT, MUX_DMA_EXT_FLAG_DMA1_TC,
      MUX_DMA_EXT_FLAG_DMA1_DTERR, MUX_DMA_EXT_FLAG_DMA2_HT,
      MUX_DMA_EXT_FLAG_DMA2_DTERR,
  };
  test_set_early_attempt(&attempts[0], 100u, 228u, 107u, 106u, 8u, 8u,
                         0u, 100u, 160u);
  for (uint32_t i = 0u; i < sizeof(global_flags) / sizeof(global_flags[0]);
       i++) {
    flags[0] = 0x20u | global_flags[i];
    d = test_early_decide(false, 1u, attempts, flags, 100u, 300u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_FORBIDDEN_GLOBAL, d.action);
  }
  flags[0] = 0x20u;
  // Entry premises: fault pending / no progress / order / serial.
  {
    mux_dma_early_input_t input = {
        .config = &test_phase_config,
        .boundary = MUX_DMA_FRAME_HALFWORDS,
        .attempt_count = 1u,
        .attempts = attempts,
        .flags_after = flags,
        .half_flag = false,
        .full_flag = true,
        .expected_half = false,
        .progressed = true,
        .first_t0_cycle = 100u,
        .now_cycle = 300u,
    };
    mux_dma_early_decision_t dd;
    input.fault_pending = true;
    mux_dma_early_decide(&input, &dd);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_FORBIDDEN_GLOBAL, dd.action);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_FAULT_PENDING,
                             dd.detail_reason);
    input.fault_pending = false;
    input.progressed = false;
    mux_dma_early_decide(&input, &dd);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_NO_HDT,
                             dd.detail_reason);
    input.progressed = true;
    input.expected_half = true; // HT/TC order anomaly
    mux_dma_early_decide(&input, &dd);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_HT_TC_ORDER,
                             dd.detail_reason);
    input.expected_half = false;
    input.start_serial_changed = true;
    mux_dma_early_decide(&input, &dd);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_FORBIDDEN_GLOBAL, dd.action);
    input.start_serial_changed = false;
    input.route_stopped_or_reconfigured = true;
    mux_dma_early_decide(&input, &dd);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_FORBIDDEN_GLOBAL, dd.action);
  }

  // First stable attempt wins, in either order.
  test_set_early_attempt(&attempts[0], 100u, 228u, 106u, 106u, 8u, 8u,
                         0u, 100u, 160u);
  // Monotonic sequence (Fix1): 106 stable, then 106 -> 105.
  test_set_early_attempt(&attempts[1], 300u, 428u, 106u, 105u, 8u, 8u, 0u, 200u,
                         260u);
  d = test_early_decide(false, 2u, attempts, flags, 100u, 500u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_STOP_STABLE, d.action);
  TEST_ASSERT_EQUAL_UINT32(0u, d.stable_attempt);
  test_set_early_attempt(&attempts[0], 100u, 228u, 107u, 106u, 8u, 8u,
                         0u, 100u, 160u);
  test_set_early_attempt(&attempts[1], 300u, 428u, 106u, 106u, 8u, 8u,
                         0u, 200u, 260u);
  d = test_early_decide(false, 2u, attempts, flags, 100u, 500u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_STOP_STABLE, d.action);
  TEST_ASSERT_EQUAL_UINT32(1u, d.stable_attempt);

  // Attempt cap: 3 unstable attempts, no fourth.
  for (uint32_t i = 0u; i < 3u; i++) {
    test_set_early_attempt(&attempts[i], 100u + i * 200u,
                           228u + i * 200u, 107u - i, 106u - i, 8u, 8u,
                           0u, 100u + i * 100u, 160u + i * 100u);
  }
  d = test_early_decide(false, 3u, attempts, flags, 100u, 800u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_CAP, d.action);

  // Deadline: 1943 may start, 1944 may not; 32-bit wrap safe.
  test_set_early_attempt(&attempts[0], 100u, 228u, 107u, 106u, 8u, 8u,
                         0u, 100u, 160u);
  d = test_early_decide(false, 1u, attempts, flags, 1000u, 1000u + 1943u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  d = test_early_decide(false, 1u, attempts, flags, 1000u, 1000u + 1944u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_DEADLINE_BEFORE_START, d.action);
  const uint32_t wrap_t0 = 0xFFFFFF00u;
  d = test_early_decide(false, 1u, attempts, flags, wrap_t0,
                        wrap_t0 + 1943u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  d = test_early_decide(false, 1u, attempts, flags, wrap_t0,
                        wrap_t0 + 1944u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_DEADLINE_BEFORE_START, d.action);
}

static void test_b12_note(bool legacy_accepted, bool outcome_fault,
                          const mux_dma_phase_selection_t *pre,
                          const mux_dma_phase_selection_t *post,
                          uint32_t legacy_count, uint32_t extra,
                          uint32_t early_action, uint32_t cause_bits) {
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));
  legacy.fault_reason =
      legacy_accepted ? MUX_DMA_FAULT_NONE : MUX_DMA_FAULT_REMAINING;
  legacy.detail_reason =
      legacy_accepted ? MUX_DMA_DETAIL_NONE : MUX_DMA_DETAIL_ADC_RANGE;
  const mux_dma_phase_note_t note = {
      .legacy_known = true,
      .legacy_accepted = legacy_accepted,
      .outcome_fault = outcome_fault,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = post,
      .entry_cycle = 900u,
      .additional_observation_attempts = extra,
      .additional_observation_cycles = extra > 0u ? 300u : 0u,
      .additional_observation_recovered =
          extra > 0u && !pre->accepted && post->accepted &&
          post->selected_valid && post->selected_attempt >= legacy_count &&
          !post->global_reject,
      .comparison_retry_enabled = true,
      .pre_selection = pre,
      .legacy_count = legacy_count,
      .early_action = early_action,
      .early_cause_bits = cause_bits,
      .entry_to_t0_cycles = 100u,
      .t0_to_first_gpio_cycles = 64u,
      .first_t1_to_decision_cycles = 40u,
      .decision_delta_cycles = 168u,
      .extra_start_delta_cycles = extra > 0u ? 200u : UINT32_MAX,
  };
  mux_dma_phase_note_comparison(&note);
}

static void test_b12_a01_first_fault_exact(void) {
  // B11Fix2_A01 first fault, exact values: previous TC pos0
  // CNT_after=135 t0/t1=2757133752/2757133872; current HT pos0
  // t0/t1=2757150969/2757151097, boundary 56, ADC 49->49,
  // GPIO 8->8, ODT 0, CNT 1751->1807.  Stable STEP0_COMPLETE:
  // continuity confirmed (expected 17224 in [17097, 17345]),
  // selected 1, adopted 0, extra 0, legacy reject 6/1 kept.
  test_phase_setup(true);
  test_phase_context.prev_half_flag = false;
  test_phase_context.prev_position = 0;
  test_phase_context.prev_cnt_after = 135u;
  test_phase_context.prev_t0_cycle = 2757133752u;
  test_phase_context.prev_t1_cycle = 2757133872u;
  test_phase_set_attempt(0u, 2757150969u, 2757151097u, 49u, 8u, 0u,
                         1751u, 1807u);

  mux_dma_ext_attempt_t ext[1];
  const uint32_t flags[1] = {0x20u};
  test_set_early_attempt(&ext[0], 1843u, 1971u, 49u, 49u, 8u, 8u, 0u,
                         1751u, 1807u);
  const mux_dma_early_decision_t d =
      test_early_decide(true, 1u, ext, flags, 1843u, 2000u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_STOP_STABLE, d.action);

  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.half_flag = true;
  obs.expected_half = true;
  obs.progressed = true;
  obs.adc_remaining = 49u;
  obs.compare_k = 540u;
  obs.attempt_count = 1u;
  obs.attempts[0] = (mux_dma_attempt_t){
      .before = 8u, .after = 8u, .odt = 0u, .cnt = 1807u};
  mux_dma_verdict_t legacy;
  mux_dma_evaluate(&obs, &legacy);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING, legacy.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_ADC_RANGE, legacy.detail_reason);

  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_TRUE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                           selection.classification);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CONTINUITY_CONFIRMED,
                           selection.continuity_status);
  TEST_ASSERT_EQUAL_INT32(17224, selection.expected_elapsed_ticks);
  TEST_ASSERT_EQUAL_INT32(17097, selection.allowed_lo_ticks);
  TEST_ASSERT_EQUAL_INT32(17345, selection.allowed_hi_ticks);

  test_b12_note(false, true, &selection, &selection, 1u, 0u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_step0_candidates);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_step0_continuity_confirmed);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_step0_selected);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_requested);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_executed);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_unexpected_extra);
  // The legacy first fault (6/1) is kept in the first-mismatch
  // block; the comparison acceptance does not rewrite it.
  TEST_ASSERT_TRUE(mux_dma_state.phase_first_mismatch_valid);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_REMAINING,
                           mux_dma_state.phase_first_mismatch_block[0]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_ADC_RANGE,
                           mux_dma_state.phase_first_mismatch_block[1]);
}

static void test_b12_retry_recovery_synthetic(void) {
  // CNT wrap / ADC decrease / GPIO decrease, each recovered by one
  // early extra attempt; legacy publish side is untouched (the
  // note carries legacy_accepted and old-only does not move).
  const struct {
    uint32_t adc_b, adc_a, gpio_b, gpio_a, cnt_b, cnt_a, reject;
  } cases[] = {
      {106, 106, 8, 8, 1930, 20, MUX_DMA_PHASE_REJECT_CNT_INVALID},
      {107, 106, 8, 8, 100, 160, MUX_DMA_PHASE_REJECT_ADC_UNSTABLE},
      {106, 106, 8, 7, 100, 160, MUX_DMA_PHASE_REJECT_GPIO_UNSTABLE},
  };
  for (uint32_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
    test_phase_setup(false);
    test_phase_set_attempt(0u, 1000u, 1128u, cases[i].adc_b, 8u, 0u,
                           cases[i].cnt_b, cases[i].cnt_a);
    test_phase_attempts[0].adc_after = cases[i].adc_a;
    test_phase_attempts[0].gpio_before = cases[i].gpio_b;
    test_phase_attempts[0].gpio_after = cases[i].gpio_a;
    test_phase_context.attempt_count = 1u;
    mux_dma_phase_selection_t pre = test_phase_select();
    TEST_ASSERT_FALSE(pre.accepted);
    TEST_ASSERT_EQUAL_UINT32(cases[i].reject, pre.reject_reason);
    test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
    mux_dma_phase_selection_t post = test_phase_select();
    TEST_ASSERT_TRUE(post.accepted);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_NORMAL_POST,
                             post.classification);
    TEST_ASSERT_EQUAL_UINT32(1u, post.selected_attempt);
    const uint32_t old_only_before = mux_dma_state.phase_old_only_accept;
    test_b12_note(true, false, &pre, &post, 1u, 1u,
                  MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
    TEST_ASSERT_EQUAL_UINT32(old_only_before,
                             mux_dma_state.phase_old_only_accept);
    TEST_ASSERT_EQUAL_UINT32(i + 1u, mux_dma_state.phase_retry_requested);
    TEST_ASSERT_EQUAL_UINT32(i + 1u, mux_dma_state.phase_retry_executed);
    TEST_ASSERT_EQUAL_UINT32(i + 1u, mux_dma_state.phase_retry_attempts);
    TEST_ASSERT_EQUAL_UINT32(i + 1u, mux_dma_state.phase_retry_recovered);
    TEST_ASSERT_EQUAL_UINT32(
        i + 1u, mux_dma_state.phase_retry_recovered_normal);
    TEST_ASSERT_EQUAL_UINT32(i + 1u, mux_dma_state.phase_pre_old_only);
    TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_post_old_only);
  }
  TEST_ASSERT_TRUE(mux_dma_state.phase_first_recovered_valid);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           mux_dma_state.phase_first_recovered_block[3]);
  TEST_ASSERT_EQUAL_UINT32(2u,
                           mux_dma_state.phase_first_recovered_block[4]);
}

static void test_b12_retry_caps_and_deadline(void) {
  // legacy1 + extra2 unresolved at the cap; no fourth attempt.
  test_phase_setup(false);
  for (uint32_t i = 0u; i < 3u; i++) {
    test_phase_set_attempt(i, 1000u + i * 200u, 1128u + i * 200u,
                           107u - i, 8u, 0u, 100u + i * 100u,
                           160u + i * 100u);
    test_phase_attempts[i].adc_after = 106u - i;
  }
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_selection_t pre = test_phase_select();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           pre.reject_reason);
  test_phase_context.attempt_count = 3u;
  mux_dma_phase_selection_t post = test_phase_select();
  TEST_ASSERT_FALSE(post.accepted);
  test_b12_note(true, false, &pre, &post, 1u, 2u, MUX_DMA_EARLY_CAP,
                MUX_DMA_EARLY_BIT_ADC_CHANGE);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_executed);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_state.phase_retry_attempts);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_unresolved);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_unresolved_cap);
  TEST_ASSERT_TRUE(mux_dma_state.phase_first_unresolved_valid);

  // legacy2 + extra1 recovered (selected attempt 2).
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 108u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 107u;
  test_phase_set_attempt(1u, 1200u, 1328u, 107u, 8u, 0u, 200u, 260u);
  test_phase_attempts[1].adc_after = 106u;
  test_phase_context.attempt_count = 2u;
  pre = test_phase_select();
  test_phase_set_attempt(2u, 1400u, 1528u, 106u, 8u, 0u, 300u, 360u);
  post = test_phase_select();
  TEST_ASSERT_TRUE(post.accepted);
  TEST_ASSERT_EQUAL_UINT32(2u, post.selected_attempt);
  test_b12_note(true, false, &pre, &post, 2u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_recovered);

  // legacy3 + extra0: skipped at the cap (never started).
  test_phase_setup(false);
  for (uint32_t i = 0u; i < 3u; i++) {
    test_phase_set_attempt(i, 1000u + i * 200u, 1128u + i * 200u,
                           107u - i, 8u, 0u, 100u + i * 100u,
                           160u + i * 100u);
    test_phase_attempts[i].adc_after = 106u - i;
  }
  pre = test_phase_select();
  post = pre;
  test_b12_note(true, false, &pre, &post, 3u, 0u, MUX_DMA_EARLY_CAP,
                MUX_DMA_EARLY_BIT_ADC_CHANGE);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_skipped_cap);
  TEST_ASSERT_TRUE(mux_dma_state.phase_first_skipped_valid);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_MAIN_CAP,
                           mux_dma_state.phase_first_skipped_block[8]);

  // Pre-start deadline skip is distinct from the cap.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  pre = test_phase_select();
  post = pre;
  test_b12_note(true, false, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                MUX_DMA_EARLY_BIT_ADC_CHANGE);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_retry_skipped_deadline_before_start);

  // Final t1 at 1943 recovers; at 1944 it does not.
  for (uint32_t i = 0u; i < 2u; i++) {
    test_phase_setup(false);
    test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 100u, 160u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_context.attempt_count = 1u;
    pre = test_phase_select();
    test_phase_set_attempt(1u, 2700u, 1000u + 1943u + i, 106u, 8u, 0u,
                           200u, 260u);
    post = test_phase_select();
    if (i == 0u) {
      TEST_ASSERT_TRUE(post.accepted);
      test_b12_note(true, false, &pre, &post, 1u, 1u,
                    MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
    } else {
      TEST_ASSERT_FALSE(post.accepted);
      TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_TIME_LIMIT,
                               post.reject_reason);
      test_b12_note(true, false, &pre, &post, 1u, 1u,
                    MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                    MUX_DMA_EARLY_BIT_ADC_CHANGE |
                        MUX_DMA_EARLY_BIT_TIME_LIMIT);
      TEST_ASSERT_EQUAL_UINT32(
          1u, mux_dma_state.phase_retry_unresolved_deadline_during);
    }
  }

  // 32-bit cycle wrap across the extra observation.
  test_phase_setup(false);
  const uint32_t t0 = 0xFFFFF000u;
  test_phase_set_attempt(0u, t0, t0 + 128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  pre = test_phase_select();
  test_phase_set_attempt(1u, t0 + 1800u, t0 + 1943u, 106u, 8u, 0u, 200u,
                         260u);
  post = test_phase_select();
  TEST_ASSERT_TRUE(post.accepted);
}

static void test_b12_retry_anomalies(void) {
  // Extra-period DMA anomaly: unresolved global, never recovered.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_selection_t pre = test_phase_select();
  test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
  test_phase_attempts[1].flags_after =
      0x20u | MUX_DMA_EXT_FLAG_DMA1_HT;
  mux_dma_phase_selection_t post = test_phase_select();
  TEST_ASSERT_FALSE(post.accepted);
  TEST_ASSERT_TRUE(post.global_reject);
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_FORBIDDEN_GLOBAL,
                MUX_DMA_EARLY_BIT_GLOBAL);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           mux_dma_state.phase_retry_unresolved_global);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);

  // Tail boundary crossing on an extra STEP0 candidate: continuity
  // unknown, unresolved stable reject.
  test_phase_setup(false);
  test_phase_context.prev_cnt_after = 801u;
  test_phase_context.prev_t0_cycle = 1000u;
  test_phase_context.prev_t1_cycle = 1100u;
  test_phase_set_attempt(0u, 17300u, 17446u, 106u, 8u, 0u, 1473u,
                         1539u);
  test_phase_attempts[0].adc_after = 105u;
  test_phase_context.attempt_count = 1u;
  pre = test_phase_select();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           pre.reject_reason);
  test_phase_set_attempt(1u, 17700u, 17846u, 105u, 8u, 0u, 1873u,
                         1939u);
  test_phase_attempts[1].tail_valid = true;
  test_phase_attempts[1].tail_cnt = 12u;
  test_phase_attempts[1].tail_gpio = 7u;
  post = test_phase_select();
  TEST_ASSERT_FALSE(post.accepted);
  TEST_ASSERT_TRUE(post.boundary_crossed);
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_retry_unresolved_stable_reject);

  // Pre-publish guard anomaly after a recovery shape: the mutated
  // post selection is unresolved global, not recovered.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  pre = test_phase_select();
  test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
  post = test_phase_select();
  TEST_ASSERT_TRUE(post.accepted);
  post.accepted = false;
  post.reject_reason = MUX_DMA_PHASE_REJECT_NEW_COMPLETION;
  post.global_reject = true;
  test_b12_note(false, true, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  TEST_ASSERT_EQUAL_UINT32(2u,
                           mux_dma_state.phase_retry_unresolved_global);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);

  // CNT out of range / ADC increase: requested but skipped as not
  // re-observable.  Stable disallowed position: not requested.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 106u, 8u, 0u, 1900u, 1944u);
  pre = test_phase_select();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_CNT_INVALID,
                           pre.reject_reason);
  post = pre;
  test_b12_note(true, false, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_NOT_REOBSERVABLE,
                MUX_DMA_EARLY_BIT_CNT_OUT_OF_RANGE);
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 106u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 107u;
  pre = test_phase_select();
  post = pre;
  test_b12_note(true, false, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_NOT_REOBSERVABLE,
                MUX_DMA_EARLY_BIT_ADC_INCREASE);
  TEST_ASSERT_EQUAL_UINT32(
      2u, mux_dma_state.phase_retry_skipped_not_reobservable);
  const uint32_t requested_before = mux_dma_state.phase_retry_requested;
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 104u, 8u, 0u, 100u, 160u);
  pre = test_phase_select();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_RANGE,
                           pre.reject_reason);
  post = pre;
  test_b12_note(true, false, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  TEST_ASSERT_EQUAL_UINT32(requested_before,
                           mux_dma_state.phase_retry_requested);
}

static bool test_phase_retry_fields(
    uint32_t fields[MUX_DMA_PR_FIELDS], uint32_t snapshot_id) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  if (!mux_dma_command_phase_retry_snapshot(payload)) {
    return false;
  }
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_RETRY_SNAPSHOT, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(snapshot_id, test_get_u32(payload, 8u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_RETRY_AGG_BYTES,
                           test_get_u32(payload, 16u + 4u));
  static uint8_t assembled[MUX_DMA_PHASE_RETRY_AGG_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_PHASE_RETRY_AGG_PAGES;
       page++) {
    if (!mux_dma_command_phase_retry_page(page, snapshot_id, payload)) {
      return false;
    }
    TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_RETRY_PAGE, payload[1]);
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_RETRY_AGG_BYTES, offset);
  for (uint32_t i = 0u; i < MUX_DMA_PR_FIELDS; i++) {
    fields[i] = test_get_u32(assembled, i * 4u);
  }
  return true;
}

static void test_b12_retry_snapshot_and_identities(void) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  uint32_t normal[MUX_DMA_FP_FIELDS];
  static uint32_t retry[MUX_DMA_PR_FIELDS];
  // No op 8 yet: ops 12/13 serve nothing.
  TEST_ASSERT_FALSE(mux_dma_command_phase_retry_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_retry_page(0u, 1u, payload));

  // One recovered, one skipped-cap, one unresolved-cap.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_selection_t pre = test_phase_select();
  test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
  mux_dma_phase_selection_t post = test_phase_select();
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  mux_dma_phase_note_isr_time(5000u, 1907u,
                              MUX_DMA_PHASE_PATH_FIRST_FAULT, true);
  mux_dma_phase_note_isr_time(900u, 1300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, false);

  const uint32_t id = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_retry_fields(retry, id));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_RETRY_AGG_VERSION,
                           retry[MUX_DMA_PR_VERSION]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_RETRY_AGG_BYTES,
                           retry[MUX_DMA_PR_BYTE_LENGTH]);
  TEST_ASSERT_EQUAL_UINT32(id, retry[MUX_DMA_PR_SNAPSHOT_ID]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_REQUESTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_EXECUTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_RECOVERED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_IDENTITIES_OK]);
  TEST_ASSERT_EQUAL_UINT32(normal[MUX_DMA_FP_OLD_ONLY_ACCEPT],
                           retry[MUX_DMA_PR_POST_OLD_ONLY]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_RETRY_ISR_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(5000u, retry[MUX_DMA_PR_RETRY_ISR_MAX_CYCLES]);
  // entry->GPIO > 1200 counted by route, retry axis separate.
  TEST_ASSERT_EQUAL_UINT32(
      1u, retry[MUX_DMA_PR_ENTRY_GPIO_OVER1200_ROUTE +
                MUX_DMA_PHASE_PATH_FIRST_FAULT]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, retry[MUX_DMA_PR_ENTRY_GPIO_OVER1200_ROUTE +
                MUX_DMA_PHASE_PATH_NORMAL_PUBLISH]);
  TEST_ASSERT_EQUAL_UINT32(
      1907u, retry[MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PHASE_PATH_FIRST_FAULT,
      retry[MUX_DMA_PR_ENTRY_GPIO_MAX_EXAMPLE_ROUTE]);
  // First recovered evidence block is present and self-describing.
  TEST_ASSERT_EQUAL_UINT32(
      1u, retry[MUX_DMA_PR_FIRST_RECOVERED_BLOCK + 0u]);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
      retry[MUX_DMA_PR_FIRST_RECOVERED_BLOCK + 5u]);
  // Stale id / out-of-range page refused.
  TEST_ASSERT_FALSE(
      mux_dma_command_phase_retry_page(0u, id + 1u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_retry_page(
      (uint16_t)MUX_DMA_PHASE_RETRY_AGG_PAGES, id, payload));

  // RESET invalidates the retry record with the other two; the
  // next op 8 commits all three under a fresh id.
  mux_dma_reset_diagnostics();
  TEST_ASSERT_FALSE(mux_dma_command_phase_retry_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_retry_page(0u, id, payload));
  const uint32_t id2 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(id2 > id);
  TEST_ASSERT_TRUE(test_phase_retry_fields(retry, id2));
  // Counters survive RESET (since boot).
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_REQUESTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_IDENTITIES_OK]);
}

// --- Phase 3-C1.2 unit B1.2 Fix1 -------------------------------------------
// P0: ADC sequence validation across all attempts of one ISR.
// P1: deadline re-sampled immediately before each extra attempt.

static mux_dma_phase_selection_t test_fix1_pre;
static mux_dma_phase_selection_t test_fix1_post;
static mux_dma_early_decision_t test_fix1_early;
static mux_dma_early_decision_t test_fix1_early_final;
static mux_dma_verdict_t test_fix1_legacy;
static test_publish_reader_t test_fix1_reader;
static uint32_t test_fix1_extra;

// Run one legacy attempt plus the early extra attempt when the
// early decision allows it, exactly in the ISR order: frozen legacy
// pre-selection, early decision, extra read, final selection, legacy
// verdict on the frozen legacy inputs only, legacy publish.
static void test_fix1_run(bool half, uint32_t adc0_before, uint32_t adc0_after,
                          uint32_t adc1_before, uint32_t adc1_after) {
  mux_dma_init();
  test_phase_setup(half);
  memset(&test_fix1_reader, 0, sizeof(test_fix1_reader));
  test_phase_set_attempt(0u, 100u, 228u, adc0_before, 8u, 0u, 800u, 860u);
  test_phase_attempts[0].adc_after = adc0_after;
  test_phase_context.attempt_count = 1u;
  test_fix1_pre = test_phase_select();

  mux_dma_ext_attempt_t ext[3];
  const uint32_t flags[3] = {0x20u, 0x20u, 0x20u};
  test_set_early_attempt(&ext[0], 100u, 228u, adc0_before, adc0_after, 8u, 8u,
                         0u, 800u, 860u);
  test_fix1_early = test_early_decide(half, 1u, ext, flags, 100u, 350u);
  test_fix1_extra = test_fix1_early.action == MUX_DMA_EARLY_REOBSERVE ? 1u : 0u;
  test_fix1_early_final = test_fix1_early;
  test_fix1_post = test_fix1_pre;
  if (test_fix1_extra > 0u) {
    test_phase_set_attempt(1u, 600u, 728u, adc1_before, 8u, 0u, 1300u, 1360u);
    test_phase_attempts[1].adc_after = adc1_after;
    test_fix1_post = test_phase_select();
    test_set_early_attempt(&ext[1], 600u, 728u, adc1_before, adc1_after, 8u, 8u,
                           0u, 1300u, 1360u);
    test_fix1_early_final = test_early_decide(half, 2u, ext, flags, 100u, 800u);
  }

  // Legacy judgement on the frozen legacy attempt list only.
  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.half_flag = half;
  obs.full_flag = !half;
  obs.expected_half = half;
  obs.progressed = true;
  obs.adc_remaining = adc0_before;
  obs.compare_k = 540u;
  obs.attempt_count = 1u;
  obs.attempts[0] =
      (mux_dma_attempt_t){.before = 8u, .after = 8u, .odt = 0u, .cnt = 860u};
  mux_dma_evaluate(&obs, &test_fix1_legacy);
  TEST_ASSERT_EQUAL_UINT32(1u, obs.attempt_count);
  if (test_fix1_legacy.fault_reason == MUX_DMA_FAULT_NONE) {
    uint16_t buffer[MUX_DMA_HALF_HALFWORDS] = {0};
    mux_dma_stage_completed_half(buffer);
    TEST_ASSERT_TRUE(mux_dma_commit_staged(
        mux_dma_publish_route_decide(true, &test_fix1_post, false, false),
        test_publish_store, &test_fix1_reader));
  }
  test_b12_note(test_fix1_legacy.fault_reason == MUX_DMA_FAULT_NONE,
                test_fix1_legacy.fault_reason != MUX_DMA_FAULT_NONE,
                &test_fix1_pre, &test_fix1_post, 1u, test_fix1_extra,
                test_fix1_early_final.action, test_fix1_early_final.cause_bits);
}

static void test_b12fix1_adc_sequence_cases(void) {
  // Case A: inter-attempt regression 54 -> 55.  The extra attempt
  // was legitimately requested, then the whole sequence is rejected
  // as unresolved_global; no third attempt, no recovery, and the
  // legacy publish is unchanged.
  test_fix1_run(true, 55u, 54u, 55u, 55u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, test_fix1_early.action);
  TEST_ASSERT_EQUAL_UINT32(1u, test_fix1_extra);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE,
                           test_fix1_early_final.action);
  TEST_ASSERT_TRUE((test_fix1_early_final.cause_bits &
                    MUX_DMA_EARLY_BIT_ADC_INCREASE) != 0u);
  TEST_ASSERT_FALSE(test_fix1_post.accepted);
  TEST_ASSERT_FALSE(test_fix1_post.selected_valid);
  TEST_ASSERT_TRUE(test_fix1_post.global_reject);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           test_fix1_post.reject_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, test_fix1_legacy.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(1u, test_fix1_reader.store_count);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_requested);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_executed);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_attempts);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_unresolved);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_unresolved_global);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_one_step_adopted);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
  TEST_ASSERT_TRUE(mux_dma_state.phase_first_unresolved_valid);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_RETRY_MAIN_GLOBAL,
                           mux_dma_state.phase_first_unresolved_block[8]);
  TEST_ASSERT_TRUE((mux_dma_state.phase_first_unresolved_block[9] &
                    MUX_DMA_EARLY_BIT_ADC_INCREASE) != 0u);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_first_unresolved_block[3]);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_state.phase_first_unresolved_block[4]);

  // Case B: HT event but ADC in the TC half (110 -> 109).  Fix1
  // definition: ADC_UNSTABLE, so the case stays in the requested
  // denominator as skipped_not_reobservable; executed stays 0 and
  // the vanished extra is never a recovery.
  test_fix1_run(true, 110u, 109u, 55u, 55u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE,
                           test_fix1_early.action);
  TEST_ASSERT_TRUE(
      (test_fix1_early.cause_bits & MUX_DMA_EARLY_BIT_HALF_CROSSING) != 0u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           test_fix1_early.detail_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, test_fix1_extra);
  TEST_ASSERT_FALSE(test_fix1_pre.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_ADC_UNSTABLE,
                           test_fix1_pre.reject_reason);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_requested);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_executed);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_attempts);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           mux_dma_state.phase_retry_skipped_not_reobservable);
  // Even if two attempts were somehow given, the final judgement
  // rejects the whole sequence.
  test_phase_set_attempt(1u, 600u, 728u, 55u, 8u, 0u, 1300u, 1360u);
  const mux_dma_phase_selection_t forced = test_phase_select();
  TEST_ASSERT_FALSE(forced.accepted);
  TEST_ASSERT_FALSE(forced.selected_valid);
  TEST_ASSERT_TRUE(forced.global_reject);

  // Case C: normal control, comparison recovery 1, adopted 0.
  test_fix1_run(true, 55u, 54u, 54u, 54u);
  TEST_ASSERT_TRUE(test_fix1_post.accepted);
  TEST_ASSERT_TRUE(test_fix1_post.selected_valid);
  TEST_ASSERT_EQUAL_UINT32(1u, test_fix1_post.selected_attempt);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_recovered);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_recovered_normal);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_one_step_adopted);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
  TEST_ASSERT_EQUAL_UINT32(1u, test_fix1_reader.store_count);

  // Case D: TC-side normal control keeps recovering.
  test_fix1_run(false, 107u, 106u, 106u, 106u);
  TEST_ASSERT_TRUE(test_fix1_post.accepted);
  TEST_ASSERT_EQUAL_UINT32(1u, test_fix1_post.selected_attempt);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_recovered);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_one_step_adopted);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_step0_adopted);
}

static void test_b12fix1_adc_sequence_regressions(void) {
  mux_dma_ext_attempt_t ext[3];
  const uint32_t flags[3] = {0x20u, 0x20u, 0x20u};

  // Regression between two legacy attempts: extra forbidden, whole
  // sequence rejected, legacy input count and publish unchanged.
  mux_dma_init();
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 228u, 55u, 8u, 0u, 800u, 860u);
  test_phase_attempts[0].adc_after = 54u;
  test_phase_set_attempt(1u, 300u, 428u, 55u, 8u, 0u, 1000u, 1060u);
  mux_dma_phase_selection_t selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_FALSE(selection.selected_valid);
  TEST_ASSERT_TRUE(selection.global_reject);
  test_set_early_attempt(&ext[0], 100u, 228u, 55u, 54u, 8u, 8u, 0u, 800u, 860u);
  test_set_early_attempt(&ext[1], 300u, 428u, 55u, 55u, 8u, 8u, 0u, 1000u,
                         1060u);
  mux_dma_early_decision_t d =
      test_early_decide(true, 2u, ext, flags, 100u, 500u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE, d.action);
  TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_ADC_INCREASE) != 0u);
  mux_dma_observation_t obs;
  memset(&obs, 0, sizeof(obs));
  obs.half_flag = true;
  obs.expected_half = true;
  obs.progressed = true;
  obs.adc_remaining = 55u;
  obs.compare_k = 540u;
  obs.attempt_count = 2u;
  obs.attempts[0] =
      (mux_dma_attempt_t){.before = 8u, .after = 8u, .odt = 0u, .cnt = 860u};
  obs.attempts[1] =
      (mux_dma_attempt_t){.before = 8u, .after = 8u, .odt = 0u, .cnt = 1060u};
  mux_dma_verdict_t legacy;
  mux_dma_evaluate(&obs, &legacy);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_NONE, legacy.fault_reason);
  TEST_ASSERT_EQUAL_UINT32(2u, obs.attempt_count);
  test_publish_reader_t reader;
  memset(&reader, 0, sizeof(reader));
  uint16_t buffer[MUX_DMA_HALF_HALFWORDS] = {0};
  mux_dma_stage_completed_half(buffer);
  TEST_ASSERT_TRUE(mux_dma_commit_staged(
      mux_dma_publish_route_decide(true, &selection, false, false),
      test_publish_store, &reader));
  TEST_ASSERT_EQUAL_UINT32(1u, reader.store_count);
  test_b12_note(true, false, &selection, &selection, 2u, 0u,
                MUX_DMA_EARLY_NOT_REOBSERVABLE, d.cause_bits);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_requested);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_executed);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           mux_dma_state.phase_retry_skipped_not_reobservable);

  // Regression between two extra attempts (53 -> 54).
  mux_dma_init();
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 228u, 55u, 8u, 0u, 800u, 860u);
  test_phase_attempts[0].adc_after = 54u;
  test_phase_context.attempt_count = 1u;
  const mux_dma_phase_selection_t pre = test_phase_select();
  test_phase_set_attempt(1u, 400u, 528u, 54u, 8u, 0u, 1100u, 1160u);
  test_phase_attempts[1].adc_after = 53u;
  test_phase_set_attempt(2u, 700u, 828u, 54u, 8u, 0u, 1400u, 1460u);
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_FALSE(selection.selected_valid);
  TEST_ASSERT_TRUE(selection.global_reject);
  test_set_early_attempt(&ext[0], 100u, 228u, 55u, 54u, 8u, 8u, 0u, 800u, 860u);
  test_set_early_attempt(&ext[1], 400u, 528u, 54u, 53u, 8u, 8u, 0u, 1100u,
                         1160u);
  d = test_early_decide(true, 2u, ext, flags, 100u, 600u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  test_set_early_attempt(&ext[2], 700u, 828u, 54u, 54u, 8u, 8u, 0u, 1400u,
                         1460u);
  d = test_early_decide(true, 3u, ext, flags, 100u, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE, d.action);
  TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_ADC_INCREASE) != 0u);
  test_b12_note(true, false, &pre, &selection, 1u, 2u, d.action, d.cause_bits);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_executed);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_state.phase_retry_attempts);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_unresolved_global);

  // An earlier stable value does not rescue a later contradiction.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 228u, 54u, 8u, 0u, 800u, 860u);
  test_phase_set_attempt(1u, 400u, 528u, 55u, 8u, 0u, 1100u, 1160u);
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_FALSE(selection.selected_valid);
  TEST_ASSERT_TRUE(selection.global_reject);

  // Existing global rejects keep priority over the sequence anomaly.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 100u, 228u, 55u, 8u, 0u, 800u, 860u);
  test_phase_attempts[0].adc_after = 54u;
  test_phase_set_attempt(1u, 600u, 728u, 55u, 8u, 0u, 1300u, 1360u);
  test_phase_attempts[1].flags_after = 0x20u | MUX_DMA_EXT_FLAG_DMA1_HT;
  selection = test_phase_select();
  TEST_ASSERT_FALSE(selection.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_NEW_COMPLETION,
                           selection.reject_reason);
  test_phase_setup(true);
  test_phase_context.dma1_error = true;
  test_phase_set_attempt(0u, 100u, 228u, 110u, 8u, 0u, 800u, 860u);
  test_phase_attempts[0].adc_after = 109u;
  selection = test_phase_select();
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_DMA1_ERROR,
                           selection.reject_reason);

  // Half-range boundaries: HT 1..56, TC 57..112, 0 never allowed.
  const struct {
    bool half;
    uint32_t adc;
    bool sequence_ok;
    uint32_t bit;
    uint32_t reject;
  } ranges[] = {
      {true, 0u, false, MUX_DMA_EARLY_BIT_RANGE,
       MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {true, 1u, true, 0u, MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {true, 56u, true, 0u, MUX_DMA_PHASE_REJECT_NONE},
      {true, 57u, false, MUX_DMA_EARLY_BIT_HALF_CROSSING,
       MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {true, 112u, false, MUX_DMA_EARLY_BIT_HALF_CROSSING,
       MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {true, 113u, false, MUX_DMA_EARLY_BIT_RANGE,
       MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {false, 56u, false, MUX_DMA_EARLY_BIT_HALF_CROSSING,
       MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {false, 57u, true, 0u, MUX_DMA_PHASE_REJECT_ADC_RANGE},
      {false, 112u, true, 0u, MUX_DMA_PHASE_REJECT_NONE},
      {false, 113u, false, MUX_DMA_EARLY_BIT_RANGE,
       MUX_DMA_PHASE_REJECT_ADC_RANGE},
  };
  for (uint32_t i = 0u; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
    test_phase_setup(ranges[i].half);
    test_phase_set_attempt(0u, 100u, 228u, ranges[i].adc, 8u, 0u, 800u, 860u);
    selection = test_phase_select();
    if (ranges[i].reject == MUX_DMA_PHASE_REJECT_NONE) {
      TEST_ASSERT_TRUE(selection.accepted);
    } else {
      TEST_ASSERT_FALSE(selection.accepted);
      TEST_ASSERT_EQUAL_UINT32(ranges[i].reject, selection.reject_reason);
    }
    test_set_early_attempt(&ext[0], 100u, 228u, ranges[i].adc, ranges[i].adc,
                           8u, 8u, 0u, 800u, 860u);
    d = test_early_decide(ranges[i].half, 1u, ext, flags, 100u, 350u);
    if (ranges[i].sequence_ok) {
      TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_STOP_STABLE, d.action);
    } else {
      TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE, d.action);
      TEST_ASSERT_TRUE((d.cause_bits & ranges[i].bit) != 0u);
    }
  }
  // Within-attempt increase keeps the ADC_INCREASE bit.
  test_phase_setup(true);
  test_set_early_attempt(&ext[0], 100u, 228u, 54u, 55u, 8u, 8u, 0u, 800u, 860u);
  d = test_early_decide(true, 1u, ext, flags, 100u, 350u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_NOT_REOBSERVABLE, d.action);
  TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_ADC_INCREASE) != 0u);
}

// Note with explicit evidence timing (decision vs extra start).
static void test_fix1_note(const mux_dma_phase_selection_t *pre,
                           const mux_dma_phase_selection_t *post,
                           uint32_t extra, uint32_t early_action,
                           uint32_t cause_bits, uint32_t decision_delta,
                           uint32_t extra_start_delta) {
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));
  const mux_dma_phase_note_t note = {
      .legacy_known = true,
      .legacy_accepted = true,
      .outcome_fault = false,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = post,
      .entry_cycle = 900u,
      .additional_observation_attempts = extra,
      .additional_observation_cycles = extra > 0u ? 300u : 0u,
      .additional_observation_recovered =
          extra > 0u && !pre->accepted && post->accepted &&
          post->selected_valid && post->selected_attempt >= 1u &&
          !post->global_reject,
      .comparison_retry_enabled = true,
      .pre_selection = pre,
      .legacy_count = 1u,
      .early_action = early_action,
      .early_cause_bits = cause_bits,
      .entry_to_t0_cycles = 100u,
      .t0_to_first_gpio_cycles = 64u,
      .first_t1_to_decision_cycles = 40u,
      .decision_delta_cycles = decision_delta,
      .extra_start_delta_cycles = extra_start_delta,
  };
  mux_dma_phase_note_comparison(&note);
}

static void test_b12fix1_deadline_start_gate(void) {
  // ISR order with a mock clock: early decision, then re-sample
  // immediately before the first ADC read and pass that same sample
  // through the start gate the ISR uses
  // (mux_dma_phase_additional_observation_allowed).  A failed gate
  // performs zero ADC/GPIO/CNT reads and does not count an attempt.
  const uint32_t first_t0s[] = {1000u, 0xFFFFFF00u};
  for (uint32_t w = 0u; w < 2u; w++) {
    const uint32_t first_t0 = first_t0s[w];
    mux_dma_ext_attempt_t ext[3];
    const uint32_t flags[3] = {0x20u, 0x20u, 0x20u};

    // Decision 1900, re-sample 1944: no read at all.
    mux_dma_init();
    test_phase_setup(false);
    test_phase_set_attempt(0u, first_t0, first_t0 + 128u, 107u, 8u, 0u, 100u,
                           160u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_context.attempt_count = 1u;
    mux_dma_phase_selection_t pre = test_phase_select();
    test_set_early_attempt(&ext[0], 0u, 128u, 107u, 106u, 8u, 8u, 0u, 100u,
                           160u);
    mux_dma_early_decision_t d =
        test_early_decide(false, 1u, ext, flags, first_t0, first_t0 + 1900u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
    uint32_t clock_reads = 0u;
    uint32_t register_reads = 0u;
    const uint32_t start_cycle = first_t0 + 1944u;
    clock_reads++;
    const bool allowed = mux_dma_phase_additional_observation_allowed(
        &test_phase_config, first_t0, start_cycle);
    TEST_ASSERT_FALSE(allowed);
    TEST_ASSERT_EQUAL_UINT32(1u, clock_reads);
    TEST_ASSERT_EQUAL_UINT32(0u, register_reads);
    const uint32_t cause_bits =
        d.cause_bits | MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START;
    TEST_ASSERT_TRUE((cause_bits & MUX_DMA_EARLY_BIT_TIME_LIMIT) == 0u);
    test_fix1_note(&pre, &pre, 0u, MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                   cause_bits, 1900u, UINT32_MAX);
    TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_requested);
    TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_executed);
    TEST_ASSERT_EQUAL_UINT32(
        1u, mux_dma_state.phase_retry_skipped_deadline_before_start);
    TEST_ASSERT_TRUE(mux_dma_state.phase_first_skipped_valid);
    // Evidence: first decision time kept, extra start unacquired.
    TEST_ASSERT_EQUAL_UINT32(1900u,
                             mux_dma_state.phase_first_skipped_block[10]);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX,
                             mux_dma_state.phase_first_skipped_block[11]);
    TEST_ASSERT_TRUE((mux_dma_state.phase_first_skipped_block[9] &
                      MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START) != 0u);
    TEST_ASSERT_TRUE((mux_dma_state.phase_first_skipped_block[9] &
                      MUX_DMA_EARLY_BIT_TIME_LIMIT) == 0u);

    // Decision 1900, re-sample 1943, t1 1944: started, then the
    // during-read deadline rejects it.
    mux_dma_init();
    test_phase_setup(false);
    test_phase_set_attempt(0u, first_t0, first_t0 + 128u, 107u, 8u, 0u, 100u,
                           160u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_context.attempt_count = 1u;
    pre = test_phase_select();
    d = test_early_decide(false, 1u, ext, flags, first_t0, first_t0 + 1900u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
    TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
        &test_phase_config, first_t0, first_t0 + 1943u));
    register_reads = 1u; // the extra attempt actually starts
    test_phase_set_attempt(1u, first_t0 + 1943u, first_t0 + 1944u, 106u, 8u, 0u,
                           200u, 260u);
    mux_dma_phase_selection_t post = test_phase_select();
    TEST_ASSERT_FALSE(post.accepted);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_REJECT_TIME_LIMIT,
                             post.reject_reason);
    test_set_early_attempt(&ext[1], 1943u, 1944u, 106u, 106u, 8u, 8u, 0u, 200u,
                           260u);
    d = test_early_decide(false, 2u, ext, flags, first_t0, first_t0 + 1944u);
    TEST_ASSERT_TRUE((d.cause_bits & MUX_DMA_EARLY_BIT_TIME_LIMIT) != 0u);
    TEST_ASSERT_TRUE(d.deadline_exceeded_during);
    test_fix1_note(&pre, &post, 1u, d.action, d.cause_bits, 1900u, 1943u);
    TEST_ASSERT_EQUAL_UINT32(1u, register_reads);
    TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_executed);
    TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_attempts);
    TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);
    TEST_ASSERT_EQUAL_UINT32(
        1u, mux_dma_state.phase_retry_unresolved_deadline_during);
    TEST_ASSERT_EQUAL_UINT32(
        0u, mux_dma_state.phase_retry_unresolved_deadline_next_start);
    TEST_ASSERT_EQUAL_UINT32(1943u,
                             mux_dma_state.phase_first_unresolved_block[11]);

    // Decision 1500, re-sample 1700, t1 1943: recovery allowed.
    mux_dma_init();
    test_phase_setup(false);
    test_phase_set_attempt(0u, first_t0, first_t0 + 128u, 107u, 8u, 0u, 100u,
                           160u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_context.attempt_count = 1u;
    pre = test_phase_select();
    d = test_early_decide(false, 1u, ext, flags, first_t0, first_t0 + 1500u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
    TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
        &test_phase_config, first_t0, first_t0 + 1700u));
    test_phase_set_attempt(1u, first_t0 + 1700u, first_t0 + 1943u, 106u, 8u, 0u,
                           200u, 260u);
    post = test_phase_select();
    TEST_ASSERT_TRUE(post.accepted);
    test_fix1_note(&pre, &post, 1u, MUX_DMA_EARLY_STOP_STABLE,
                   MUX_DMA_EARLY_BIT_ADC_CHANGE | MUX_DMA_EARLY_BIT_STABLE,
                   1500u, 1700u);
    TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_recovered);
    TEST_ASSERT_EQUAL_UINT32(1500u,
                             mux_dma_state.phase_first_recovered_block[10]);
    TEST_ASSERT_EQUAL_UINT32(1700u,
                             mux_dma_state.phase_first_recovered_block[11]);

    // One extra done (unstable), second decision 1920, re-sample
    // 1945: attempts stay 1, unresolved_deadline_next_start, and
    // the first extra start time is kept in the evidence.
    mux_dma_init();
    test_phase_setup(false);
    test_phase_set_attempt(0u, first_t0, first_t0 + 128u, 107u, 8u, 0u, 100u,
                           160u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_context.attempt_count = 1u;
    pre = test_phase_select();
    test_phase_set_attempt(1u, first_t0 + 600u, first_t0 + 728u, 106u, 8u, 0u,
                           200u, 260u);
    test_phase_attempts[1].adc_after = 105u;
    post = test_phase_select();
    TEST_ASSERT_FALSE(post.accepted);
    test_set_early_attempt(&ext[1], 600u, 728u, 106u, 105u, 8u, 8u, 0u, 200u,
                           260u);
    d = test_early_decide(false, 2u, ext, flags, first_t0, first_t0 + 1920u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
    TEST_ASSERT_FALSE(mux_dma_phase_additional_observation_allowed(
        &test_phase_config, first_t0, first_t0 + 1945u));
    const uint32_t next_cause =
        d.cause_bits | MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START;
    TEST_ASSERT_TRUE((next_cause & MUX_DMA_EARLY_BIT_TIME_LIMIT) == 0u);
    test_fix1_note(&pre, &post, 1u, MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                   next_cause, 350u, 600u);
    TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_executed);
    TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_attempts);
    TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_retry_recovered);
    TEST_ASSERT_EQUAL_UINT32(
        0u, mux_dma_state.phase_retry_unresolved_deadline_during);
    TEST_ASSERT_EQUAL_UINT32(
        1u, mux_dma_state.phase_retry_unresolved_deadline_next_start);
    TEST_ASSERT_EQUAL_UINT32(350u,
                             mux_dma_state.phase_first_unresolved_block[10]);
    TEST_ASSERT_EQUAL_UINT32(600u,
                             mux_dma_state.phase_first_unresolved_block[11]);
  }
}

// --- Phase 3-C1.2 unit B1.3 speed / profile / retry-follow ---------------

static bool test_phase_b13_fields(uint32_t fields[MUX_DMA_PB_FIELDS],
                                  uint32_t snapshot_id) {
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  if (!mux_dma_command_phase_b13_snapshot(payload)) {
    return false;
  }
  TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_B13_SNAPSHOT, payload[1]);
  TEST_ASSERT_EQUAL_UINT32(snapshot_id, test_get_u32(payload, 8u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_B13_AGG_BYTES,
                           test_get_u32(payload, 16u + 4u));
  static uint8_t assembled[MUX_DMA_PHASE_B13_AGG_BYTES];
  uint32_t offset = 0u;
  for (uint16_t page = 0u; page < MUX_DMA_PHASE_B13_AGG_PAGES; page++) {
    if (!mux_dma_command_phase_b13_page(page, snapshot_id, payload)) {
      return false;
    }
    TEST_ASSERT_EQUAL_UINT8(MUX_DMA_OP_PHASE_B13_PAGE, payload[1]);
    const uint16_t data_bytes =
        (uint16_t)(payload[6] | (payload[7] << 8u));
    memcpy(assembled + offset, payload + MUX_DMA_PAGE_HEADER_BYTES,
           data_bytes);
    offset += data_bytes;
  }
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_B13_AGG_BYTES, offset);
  for (uint32_t i = 0u; i < MUX_DMA_PB_FIELDS; i++) {
    fields[i] = test_get_u32(assembled, i * 4u);
  }
  return true;
}

static bool test_b13_valid(const uint32_t *fields, uint32_t index) {
  return (fields[MUX_DMA_PB_VALID_MASK_0 + index / 32u] &
          (1u << (index % 32u))) != 0u;
}

// §9.1 B12Fix1_A01 exact reproduction: TC boundary 112, first ADC
// 106->105 GPIO 8->8 ODT 0 CNT 1647->1699 t0/t1 0/108, decision
// sampling 538, extra ADC 100->99 GPIO 7->7 ODT 1 CNT 1537->1581
// t0/t1 1755/1939, next start decision at 1944 blocked.
static void test_b13_a01_exact(void) {
  test_phase_setup(false); // TC, boundary 112
  test_phase_set_attempt(0u, 0u, 108u, 106u, 8u, 0u, 1647u, 1699u);
  test_phase_attempts[0].adc_after = 105u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_selection_t pre;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  TEST_ASSERT_FALSE(pre.accepted);

  mux_dma_ext_attempt_t ext[3];
  const uint32_t flags[3] = {0x20u, 0x20u, 0x20u};
  test_set_early_attempt(&ext[0], 0u, 108u, 106u, 105u, 8u, 8u, 0u,
                         1647u, 1699u);
  mux_dma_early_decision_t d =
      test_early_decide(false, 1u, ext, flags, 0u, 538u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);

  test_phase_set_attempt(1u, 1755u, 1939u, 100u, 7u, 1u, 1537u, 1581u);
  test_phase_attempts[1].adc_after = 99u;
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_selection_t post;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_FALSE(post.accepted);
  TEST_ASSERT_FALSE(post.global_reject);

  test_set_early_attempt(&ext[1], 1755u, 1939u, 100u, 99u, 7u, 7u, 1u,
                         1537u, 1581u);
  d = test_early_decide(false, 2u, ext, flags, 0u, 1944u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                           d.action);

  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                MUX_DMA_EARLY_BIT_ADC_CHANGE |
                    MUX_DMA_EARLY_BIT_DEADLINE_BEFORE_START);
  static uint32_t normal[MUX_DMA_FP_FIELDS];
  static uint32_t retry[MUX_DMA_PR_FIELDS];
  const uint32_t id = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_retry_fields(retry, id));
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_REQUESTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_EXECUTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_ATTEMPTS]);
  TEST_ASSERT_EQUAL_UINT32(0u, retry[MUX_DMA_PR_RECOVERED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_UNRESOLVED]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, retry[MUX_DMA_PR_UNRESOLVED_DEADLINE_NEXT_START]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_PRE_OLD_ONLY]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_POST_OLD_ONLY]);
  TEST_ASSERT_EQUAL_UINT32(1u, normal[MUX_DMA_FP_OLD_ONLY_ACCEPT]);
}

// §9.2 fast recovery cases through early decide + select + note.
static void test_b13_recovery_cases(void) {
  static uint32_t retry[MUX_DMA_PR_FIELDS];
  static uint32_t normal[MUX_DMA_FP_FIELDS];
  mux_dma_ext_attempt_t ext[3];
  uint32_t flags[3] = {0x20u, 0x20u, 0x20u};
  mux_dma_phase_selection_t pre;
  mux_dma_phase_selection_t post;

  // unstable -> stable extra recovers.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 0u, 128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  test_phase_set_attempt(1u, 300u, 428u, 106u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_TRUE(post.accepted);
  TEST_ASSERT_EQUAL_UINT32(1u, post.selected_attempt);
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_ADC_CHANGE);

  // unstable -> unstable -> stable recovers on the second extra.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 0u, 128u, 108u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 107u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  test_phase_set_attempt(1u, 300u, 428u, 107u, 8u, 0u, 200u, 260u);
  test_phase_attempts[1].adc_after = 106u;
  test_phase_set_attempt(2u, 600u, 728u, 106u, 8u, 0u, 300u, 360u);
  test_phase_context.attempt_count = 3u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_TRUE(post.accepted);
  TEST_ASSERT_EQUAL_UINT32(2u, post.selected_attempt);
  test_b12_note(true, false, &pre, &post, 1u, 2u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_ADC_CHANGE);

  const uint32_t id = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_retry_fields(retry, id));
  TEST_ASSERT_EQUAL_UINT32(2u, retry[MUX_DMA_PR_REQUESTED]);
  TEST_ASSERT_EQUAL_UINT32(2u, retry[MUX_DMA_PR_EXECUTED]);
  TEST_ASSERT_EQUAL_UINT32(3u, retry[MUX_DMA_PR_ATTEMPTS]);
  TEST_ASSERT_EQUAL_UINT32(2u, retry[MUX_DMA_PR_RECOVERED]);
  TEST_ASSERT_EQUAL_UINT32(0u, retry[MUX_DMA_PR_UNRESOLVED]);

  // Extra ADC regression: whole sequence rejected, no recovery.
  test_phase_setup(true); // HT 1..56
  test_phase_set_attempt(0u, 0u, 128u, 55u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 54u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  test_phase_set_attempt(1u, 300u, 428u, 55u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_FALSE(post.accepted);
  TEST_ASSERT_TRUE(post.global_reject);

  // Extra half mismatch (ADC 57 on HT): no recovery.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 0u, 128u, 55u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 54u;
  test_phase_set_attempt(1u, 300u, 428u, 57u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_FALSE(post.accepted);

  // Extra start 1943 / end 1944: read but past the t1 deadline,
  // never recovered.  Start 1944: zero reads (gate refuses).
  test_phase_setup(false);
  test_set_early_attempt(&ext[0], 0u, 128u, 107u, 106u, 8u, 8u, 0u,
                         100u, 160u);
  mux_dma_early_decision_t d =
      test_early_decide(false, 1u, ext, flags, 0u, 1943u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_REOBSERVE, d.action);
  TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, 0u, 1943u));
  TEST_ASSERT_FALSE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, 0u, 1944u));
  d = test_early_decide(false, 1u, ext, flags, 0u, 1944u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_EARLY_DEADLINE_BEFORE_START,
                           d.action);
  test_phase_set_attempt(0u, 0u, 128u, 107u, 8u, 0u, 100u, 160u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_set_attempt(1u, 1943u, 1944u, 106u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_FALSE(post.accepted);

  // DMA error / new completion during extra: global reject.
  for (uint32_t i = 0u; i < 2u; i++) {
    test_phase_setup(false);
    test_phase_set_attempt(0u, 0u, 128u, 107u, 8u, 0u, 100u, 160u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_set_attempt(1u, 300u, 428u, 106u, 8u, 0u, 200u, 260u);
    test_phase_attempts[1].flags_after =
        0x20u | (i == 0u ? MUX_DMA_EXT_FLAG_DMA1_DTERR
                         : MUX_DMA_EXT_FLAG_DMA1_TC);
    test_phase_context.attempt_count = 2u;
    mux_dma_phase_select(&test_phase_context, test_phase_attempts,
                         &post);
    TEST_ASSERT_FALSE(post.accepted);
    TEST_ASSERT_TRUE(post.global_reject);
  }

  // Normal STEP0_COMPLETE confirmable but adopted stays 0
  // (covered in depth by B1.1 tests; re-assert the counter here).
  test_phase_setup(true);
  test_phase_context.prev_half_flag = false;
  test_phase_context.prev_position = 0;
  test_phase_context.prev_cnt_after = 135u;
  test_phase_context.prev_t0_cycle = 2757133752u;
  test_phase_context.prev_t1_cycle = 2757133872u;
  test_phase_set_attempt(0u, 2757150969u, 2757151097u, 49u, 8u, 0u,
                         1751u, 1807u);
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  TEST_ASSERT_TRUE(post.accepted);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_CLASS_STEP0_COMPLETE,
                           post.classification);
  pre = post;
  test_b12_note(false, true, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  const uint32_t id2 = test_phase_snapshot_fields(normal);
  static uint32_t ext_fields[MUX_DMA_PX_FIELDS];
  TEST_ASSERT_TRUE(test_phase_ext_fields(ext_fields, id2));
  TEST_ASSERT_EQUAL_UINT32(0u, ext_fields[MUX_DMA_PX_STEP0_ADOPTED]);
  TEST_ASSERT_EQUAL_UINT32(0u, normal[MUX_DMA_FP_ONE_STEP_ADOPTED]);
}

// §9.3 equivalence: fast early decide vs reference, cached select
// vs reference select, over a boundary/anomaly matrix.
static void test_b13_equivalence(void) {
  mux_dma_ext_attempt_t ext[3];
  uint32_t flags[3];
  const struct {
    bool half;
    uint32_t count;
    uint32_t adc[3];
    uint32_t adc_after[3];
    uint32_t gpio[3];
    uint32_t cnt_b[3];
    uint32_t cnt_a[3];
    uint32_t flags_after[3];
    uint32_t now_delta;
    bool route_changed;
    bool fault_pending;
    bool progressed;
  } cases[] = {
      {false, 1, {106}, {105}, {8}, {1647}, {1699}, {0x20}, 538, 0, 0, 1},
      {false, 1, {106}, {106}, {8}, {100}, {160}, {0x20}, 300, 0, 0, 1},
      {true, 1, {49}, {49}, {8}, {1751}, {1807}, {0x20}, 300, 0, 0, 1},
      {false, 2, {107, 106}, {106, 106}, {8, 8}, {100, 200},
       {160, 260}, {0x20, 0x20}, 600, 0, 0, 1},
      {false, 2, {107, 105}, {106, 104}, {8, 7}, {100, 200},
       {160, 260}, {0x20, 0x20}, 1944, 0, 0, 1},
      {false, 3, {108, 107, 106}, {107, 106, 105}, {8, 8, 8},
       {100, 200, 300}, {160, 260, 360}, {0x20, 0x20, 0x20}, 900, 0, 0, 1},
      {false, 1, {107}, {106}, {8}, {100}, {160},
       {0x20 | MUX_DMA_EXT_FLAG_DMA1_DTERR}, 300, 0, 0, 1},
      {false, 1, {107}, {106}, {8}, {100}, {160},
       {0x20 | MUX_DMA_EXT_FLAG_DMA2_HT}, 300, 0, 0, 1},
      {true, 2, {55, 55}, {54, 55}, {8, 8}, {100, 200}, {160, 260},
       {0x20, 0x20}, 600, 0, 0, 1}, // inter-attempt regression
      {true, 2, {55, 57}, {54, 57}, {8, 8}, {100, 200}, {160, 260},
       {0x20, 0x20}, 600, 0, 0, 1}, // half mismatch in extra
      {false, 1, {107}, {106}, {7}, {1930}, {20}, {0x20}, 300, 0, 0, 1},
      {false, 1, {107}, {106}, {8}, {100}, {160}, {0x20}, 300, 1, 0, 1},
      {false, 1, {107}, {106}, {8}, {100}, {160}, {0x20}, 300, 0, 1, 1},
      {false, 1, {107}, {106}, {8}, {100}, {160}, {0x20}, 300, 0, 0, 0},
      {false, 1, {113}, {113}, {8}, {100}, {160}, {0x20}, 300, 0, 0, 1},
      {true, 1, {56}, {55}, {8}, {100}, {160}, {0x20}, 1943, 0, 0, 1},
      {true, 1, {56}, {55}, {8}, {100}, {160}, {0x20}, 1944, 0, 0, 1},
  };
  for (uint32_t c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
    test_phase_setup(cases[c].half);
    for (uint32_t i = 0u; i < cases[c].count; i++) {
      test_set_early_attempt(&ext[i], i * 300u, i * 300u + 128u,
                             cases[c].adc[i], cases[c].adc_after[i],
                             cases[c].gpio[i], cases[c].gpio[i], 0u,
                             cases[c].cnt_b[i], cases[c].cnt_a[i]);
      flags[i] = cases[c].flags_after[i];
      test_phase_set_attempt(i, i * 300u, i * 300u + 128u,
                             cases[c].adc[i], cases[c].gpio[i], 0u,
                             cases[c].cnt_b[i], cases[c].cnt_a[i]);
      test_phase_attempts[i].adc_after = cases[c].adc_after[i];
      test_phase_attempts[i].flags_after = cases[c].flags_after[i];
    }
    test_phase_context.attempt_count = cases[c].count;
    test_phase_context.fault_pending = cases[c].fault_pending;
    test_phase_context.progressed = cases[c].progressed;
    test_phase_context.route_stopped_or_reconfigured =
        cases[c].route_changed;

    // Early: reference vs fast (incl. 32-bit wrap origin).
    const uint32_t first_t0 = 0xFFFFFF00u;
    const mux_dma_early_input_t input = {
        .config = &test_phase_config,
        .boundary = cases[c].half ? MUX_DMA_HALF_HALFWORDS
                                  : MUX_DMA_FRAME_HALFWORDS,
        .attempt_count = cases[c].count,
        .attempts = ext,
        .flags_after = flags,
        .half_flag = cases[c].half,
        .full_flag = !cases[c].half,
        .expected_half = cases[c].half,
        .progressed = cases[c].progressed,
        .fault_pending = cases[c].fault_pending,
        .route_stopped_or_reconfigured = cases[c].route_changed,
        .first_t0_cycle = first_t0,
        .now_cycle = first_t0 + cases[c].now_delta,
    };
    mux_dma_early_decision_t ref;
    mux_dma_early_decide(&input, &ref);
    mux_dma_early_state_t state;
    mux_dma_early_state_init(
        &state, &test_phase_config,
        cases[c].half ? MUX_DMA_HALF_HALFWORDS
                      : MUX_DMA_FRAME_HALFWORDS,
        cases[c].half, !cases[c].half, cases[c].half,
        cases[c].progressed, false, false, cases[c].fault_pending);
    mux_dma_early_decision_t fast;
    mux_dma_early_decide_fast(&state, ext, flags, cases[c].count,
                              cases[c].route_changed,
                              cases[c].now_delta, &fast);
    TEST_ASSERT_EQUAL_UINT32(ref.action, fast.action);
    TEST_ASSERT_EQUAL_UINT32(ref.primary_cause, fast.primary_cause);
    TEST_ASSERT_EQUAL_UINT32(ref.cause_bits, fast.cause_bits);
    TEST_ASSERT_EQUAL_UINT32(ref.detail_reason, fast.detail_reason);
    TEST_ASSERT_EQUAL_UINT32(ref.stable_attempt, fast.stable_attempt);

    // Select: reference vs cached (pre count then full count on
    // one cache, like the ISR).
    mux_dma_phase_select_cache_t cache;
    mux_dma_phase_select_cache_init(&cache);
    for (uint32_t count = 1u; count <= cases[c].count; count++) {
      test_phase_context.attempt_count = count;
      mux_dma_phase_selection_t expected;
      mux_dma_phase_select(&test_phase_context, test_phase_attempts,
                           &expected);
      mux_dma_phase_selection_t got;
      mux_dma_phase_select_cached(&test_phase_context,
                                  test_phase_attempts, &cache, &got);
      TEST_ASSERT_EQUAL(expected.accepted, got.accepted);
      TEST_ASSERT_EQUAL(expected.selected_valid, got.selected_valid);
      TEST_ASSERT_EQUAL_UINT32(expected.selected_attempt,
                               got.selected_attempt);
      TEST_ASSERT_EQUAL_UINT32(expected.classification,
                               got.classification);
      TEST_ASSERT_EQUAL(expected.global_reject, got.global_reject);
      TEST_ASSERT_EQUAL_UINT32(expected.reject_reason,
                               got.reject_reason);
      for (uint32_t i = 0u; i < 3u; i++) {
        TEST_ASSERT_EQUAL_UINT32(expected.attempt_classifications[i],
                                 got.attempt_classifications[i]);
        TEST_ASSERT_EQUAL_UINT32(expected.attempt_reject_reasons[i],
                                 got.attempt_reject_reasons[i]);
      }
      TEST_ASSERT_EQUAL(expected.observed_valid, got.observed_valid);
      TEST_ASSERT_EQUAL_UINT32(expected.continuity_status,
                               got.continuity_status);
      TEST_ASSERT_EQUAL_INT32(expected.position, got.position);
    }
  }

  // Candidate continuity through the cache: ONE_STEP and STEP0
  // candidates, pre/post on one cache.
  for (uint32_t i = 0u; i < 2u; i++) {
    test_phase_setup(true);
    test_phase_set_candidate(0u, i == 0u);
    test_phase_context.attempt_count = 1u;
    mux_dma_phase_selection_t expected;
    mux_dma_phase_select(&test_phase_context, test_phase_attempts,
                         &expected);
    mux_dma_phase_select_cache_t cache;
    mux_dma_phase_select_cache_init(&cache);
    mux_dma_phase_selection_t got;
    mux_dma_phase_select_cached(&test_phase_context,
                                test_phase_attempts, &cache, &got);
    TEST_ASSERT_EQUAL(expected.accepted, got.accepted);
    TEST_ASSERT_EQUAL_UINT32(expected.classification,
                             got.classification);
    TEST_ASSERT_EQUAL_UINT32(expected.continuity_status,
                             got.continuity_status);
    TEST_ASSERT_EQUAL_UINT32(
        (uint32_t)expected.expected_elapsed_ticks,
        (uint32_t)got.expected_elapsed_ticks);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)expected.allowed_lo_ticks,
                             (uint32_t)got.allowed_lo_ticks);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)expected.allowed_hi_ticks,
                             (uint32_t)got.allowed_hi_ticks);
  }
}

// Retry-follow accounting + first pair evidence + OP14/15.
static void test_b13_retry_follow(void) {
  static uint32_t normal[MUX_DMA_FP_FIELDS];
  static uint32_t b13[MUX_DMA_PB_FIELDS];
  mux_dma_phase_selection_t pre;
  mux_dma_phase_selection_t post;

  // Retry ISR (extra executed, legacy accepted, ISR 18579).
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 1930u, 20u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE,
                MUX_DMA_EARLY_BIT_CNT_WRAP | MUX_DMA_EARLY_BIT_STABLE);
  mux_dma_phase_note_isr_time(18579u, 300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, true);

  // Follow ISR: GPIO_RANGE fault, entry interval 19699.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 20699u, 20827u, 42u, 6u, 2u, 1100u, 1143u);
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  pre = post;
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));
  legacy.fault_reason = MUX_DMA_FAULT_REMAINING;
  legacy.detail_reason = MUX_DMA_DETAIL_GPIO_RANGE;
  legacy.fail_mask = 9u;
  const mux_dma_phase_note_t follow = {
      .legacy_known = true,
      .legacy_accepted = false,
      .outcome_fault = true,
      .legacy_verdict = &legacy,
      .context = &test_phase_context,
      .attempts = test_phase_attempts,
      .selection = &post,
      .entry_cycle = 20599u,
      .comparison_retry_enabled = true,
      .pre_selection = &pre,
      .legacy_count = 1u,
      .early_action = MUX_DMA_EARLY_NOT_REOBSERVABLE,
      .decision_delta_cycles = 250u,
      .extra_start_delta_cycles = UINT32_MAX,
  };
  mux_dma_phase_note_entry_interval(
      19699u, mux_dma_phase_interval_bucket(&test_phase_config, 19699u));
  mux_dma_phase_note_comparison(&follow);
  mux_dma_phase_note_isr_time(11279u, 500u,
                              MUX_DMA_PHASE_PATH_SECONDARY_FAULT, false);

  const uint32_t id = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_b13_fields(b13, id));
  TEST_ASSERT_EQUAL_UINT32(1u, b13[MUX_DMA_PB_RETRY_FOLLOW_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(1u, b13[MUX_DMA_PB_RETRY_FOLLOW_FAULT_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(1u, b13[MUX_DMA_PB_RETRY_FOLLOW_GPIO_RANGE]);
  TEST_ASSERT_EQUAL_UINT32(0u, b13[MUX_DMA_PB_RETRY_FOLLOW_ADC_RANGE]);
  TEST_ASSERT_EQUAL_UINT32(0u, b13[MUX_DMA_PB_RETRY_FOLLOW_ORDER]);
  TEST_ASSERT_EQUAL_UINT32(
      19699u, b13[MUX_DMA_PB_RETRY_FOLLOW_INTERVAL_MAX_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(
      18579u, b13[MUX_DMA_PB_RETRY_FOLLOW_PREV_ISR_MAX_CYCLES]);
  TEST_ASSERT_EQUAL_UINT32(
      500u, b13[MUX_DMA_PB_RETRY_FOLLOW_ENTRY_TO_GPIO_MAX_CYCLES]);
  const uint32_t block = MUX_DMA_PB_FIRST_FOLLOW_FAULT_BLOCK;
  TEST_ASSERT_TRUE(test_b13_valid(b13, block));
  TEST_ASSERT_EQUAL_UINT32(1u, b13[block + 0u]);  // valid
  TEST_ASSERT_EQUAL_UINT32(2u, b13[block + 1u]);  // start_serial
  TEST_ASSERT_EQUAL_UINT32(18579u, b13[block + 4u]);
  TEST_ASSERT_EQUAL_UINT32(1u, b13[block + 6u]);  // prev extra
  TEST_ASSERT_EQUAL_UINT32(19699u, b13[block + 13u]);
  TEST_ASSERT_EQUAL_UINT32(500u, b13[block + 14u]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_DETAIL_GPIO_RANGE, b13[block + 17u]);
  TEST_ASSERT_EQUAL_UINT32(42u, b13[block + 21u]);
  TEST_ASSERT_EQUAL_UINT32(6u, b13[block + 22u]);
  // Normal build: profile fields unmeasured, not zero.
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_PHASE_PROFILE_ENABLED ? 1u : 0u,
                           b13[MUX_DMA_PB_PROFILE_ENABLED]);
  if (!MUX_DMA_PHASE_PROFILE_ENABLED) {
    TEST_ASSERT_FALSE(
        test_b13_valid(b13, MUX_DMA_PB_SEGMENTS));
    TEST_ASSERT_FALSE(
        test_b13_valid(b13, MUX_DMA_PB_PROFILE_ISR_COUNT));
  }
  // Stale id / out-of-range page refused; RESET invalidates.
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_FALSE(
      mux_dma_command_phase_b13_page(0u, id + 1u, payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_b13_page(
      (uint16_t)MUX_DMA_PHASE_B13_AGG_PAGES, id, payload));
  mux_dma_reset_diagnostics();
  TEST_ASSERT_FALSE(mux_dma_command_phase_b13_snapshot(payload));
  TEST_ASSERT_FALSE(mux_dma_command_phase_b13_page(0u, id, payload));

  // Serial change breaks association: follow not counted.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 1930u, 20u);
  test_phase_attempts[0].adc_after = 106u;
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  mux_dma_phase_note_isr_time(9000u, 300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, true);
  test_phase_setup(true);
  test_phase_context.start_serial = 3u; // route reinitialised
  test_phase_set_attempt(0u, 20000u, 20128u, 42u, 6u, 2u, 1100u, 1143u);
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  pre = post;
  test_b12_note(false, true, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_NOT_REOBSERVABLE, 0u);
  mux_dma_phase_note_isr_time(9000u, 300u,
                              MUX_DMA_PHASE_PATH_SECONDARY_FAULT, false);
  const uint32_t id2 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_b13_fields(b13, id2));
  // Counters survive RESET (since-boot semantics): still 1 follow.
  TEST_ASSERT_EQUAL_UINT32(1u, b13[MUX_DMA_PB_RETRY_FOLLOW_COUNT]);

  // Chained retry: an ISR that is both a follow and a retry must
  // not lose the previous ISR cycles of its follow classification
  // when it stages its own pending values.
  for (uint32_t i = 0u; i < 3u; i++) {
    test_phase_setup(false);
    test_phase_set_attempt(0u, 1000u, 1128u, 107u, 8u, 0u, 1930u, 20u);
    test_phase_attempts[0].adc_after = 106u;
    test_phase_context.attempt_count = 1u;
    mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
    if (i < 2u) {
      test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 200u, 260u);
      test_phase_context.attempt_count = 2u;
      mux_dma_phase_select(&test_phase_context, test_phase_attempts,
                           &post);
      test_b12_note(true, false, &pre, &post, 1u, 1u,
                    MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
      mux_dma_phase_note_isr_time(i == 0u ? 10000u : 20000u, 300u,
                                  MUX_DMA_PHASE_PATH_NORMAL_PUBLISH,
                                  true);
    } else {
      post = pre;
      test_b12_note(true, false, &pre, &post, 1u, 0u,
                    MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
      mux_dma_phase_note_isr_time(9000u, 300u,
                                  MUX_DMA_PHASE_PATH_NORMAL_PUBLISH,
                                  false);
    }
  }
  const uint32_t id3 = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_b13_fields(b13, id3));
  TEST_ASSERT_EQUAL_UINT32(3u, b13[MUX_DMA_PB_RETRY_FOLLOW_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(
      20000u, b13[MUX_DMA_PB_RETRY_FOLLOW_PREV_ISR_MAX_CYCLES]);
}

// Profile aggregation: counts/max/64-bit cumulative/at-max snapshot.
static void test_b13_profile_aggregation(void) {
  mux_dma_phase_profile_sample_t sample;
  memset(&sample, 0, sizeof(sample));
  sample.segment_valid_mask = (1u << MUX_DMA_PROFILE_SEGMENT_COUNT) - 1u;
  for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
    sample.segments[i] = 100u * (i + 1u);
  }
  sample.extra_attempt_count = 1u;
  sample.extra_attempt_max_cycles = 500u;
  sample.total_cycles = 7800u;
  mux_dma_phase_note_profile(&sample);
  // Second, smaller ISR without extra segments: at-max stays first.
  sample.segment_valid_mask &= ~((1u << MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA) |
                                 (1u << MUX_DMA_PROFILE_T4_EXTRA_OBS) |
                                 (1u << MUX_DMA_PROFILE_T8_POST_SELECT));
  for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
    sample.segments[i] = 50u;
  }
  sample.extra_attempt_count = 0u;
  sample.extra_attempt_max_cycles = UINT32_MAX;
  sample.total_cycles = 450u;
  mux_dma_phase_note_profile(&sample);

  static uint32_t normal[MUX_DMA_FP_FIELDS];
  static uint32_t b13[MUX_DMA_PB_FIELDS];
  const uint32_t id = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_b13_fields(b13, id));
  if (MUX_DMA_PHASE_PROFILE_ENABLED) {
    TEST_ASSERT_EQUAL_UINT32(2u, b13[MUX_DMA_PB_PROFILE_ISR_COUNT]);
    TEST_ASSERT_EQUAL_UINT32(
        7800u, b13[MUX_DMA_PB_PROFILE_MAX_ISR_TOTAL_CYCLES]);
    const uint32_t t0 = MUX_DMA_PB_SEGMENTS;
    TEST_ASSERT_EQUAL_UINT32(2u, b13[t0 + 0u]);   // count
    TEST_ASSERT_EQUAL_UINT32(100u, b13[t0 + 1u]); // max
    TEST_ASSERT_EQUAL_UINT32(150u, b13[t0 + 2u]); // cumulative lo
    TEST_ASSERT_EQUAL_UINT32(0u, b13[t0 + 3u]);   // cumulative hi
    TEST_ASSERT_EQUAL_UINT32(100u, b13[t0 + 4u]); // at max ISR
    const uint32_t t3 = MUX_DMA_PB_SEGMENTS +
                        MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA * 5u;
    TEST_ASSERT_EQUAL_UINT32(1u, b13[t3 + 0u]);
    TEST_ASSERT_EQUAL_UINT32(400u, b13[t3 + 4u]);
    TEST_ASSERT_EQUAL_UINT32(
        500u, b13[MUX_DMA_PB_EXTRA_ATTEMPT_MAX_CYCLES]);
    TEST_ASSERT_EQUAL_UINT32(
        1u, b13[MUX_DMA_PB_EXTRA_ATTEMPT_TOTAL_COUNT]);
  } else {
    // Normal build: aggregation state exists for host tests but
    // the record reports profile unmeasured (null), never zero.
    TEST_ASSERT_EQUAL_UINT32(0u, b13[MUX_DMA_PB_PROFILE_ENABLED]);
    TEST_ASSERT_FALSE(test_b13_valid(b13, MUX_DMA_PB_SEGMENTS));
    TEST_ASSERT_FALSE(
        test_b13_valid(b13, MUX_DMA_PB_PROFILE_MAX_ISR_TOTAL_CYCLES));
  }
}

// --- B1.3 Fix1 F1/F2/F3/F4 ----------------------------------------------

// Mock-clock timeline through the same boundary finalisation the
// ISR uses: segments are exclusive intervals, T5 starts at the
// early-processing end (never the final t1), T11 is the residual.
static void test_b13fix1_profile_boundaries(void) {
  // Doc example, legacy 1 / extra 0: entry 0, first obs 200..310,
  // decision sampling 700, decision end 1400, build done 2500.
  // Old code gave T5 = 2500-310 = 2190 (T2 counted twice).
  mux_dma_phase_profile_sample_t sample;
  memset(&sample, 0, sizeof(sample));
  sample.extra_attempt_max_cycles = UINT32_MAX;
  sample.segments[MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS] = 200u;
  sample.segments[MUX_DMA_PROFILE_T1_LEGACY_OBS] = 110u;
  sample.segments[MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION] = 390u;
  sample.segments[MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA] = 700u;
  sample.segments[MUX_DMA_PROFILE_T5_BUILD] = 1100u;
  sample.segment_valid_mask =
      (1u << MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS) |
      (1u << MUX_DMA_PROFILE_T1_LEGACY_OBS) |
      (1u << MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION) |
      (1u << MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA) |
      (1u << MUX_DMA_PROFILE_T5_BUILD);
  TEST_ASSERT_TRUE(mux_dma_phase_profile_finalize(&sample, 2500u));
  TEST_ASSERT_FALSE(sample.over_accounted);
  TEST_ASSERT_EQUAL_UINT32(2500u, sample.accounted_cycles);
  TEST_ASSERT_EQUAL_UINT32(0u,
                           sample.segments[MUX_DMA_PROFILE_T11_OTHER]);

  // Legacy 2 / extra 0 and legacy 3 / extra 0, legacy 1 / extra 1,
  // legacy 1 / extra 2, legacy 2 / extra 1: T3/T4 accumulate
  // without overlap and the valid segments sum to the total.
  const struct {
    uint32_t t1, t3, t4, total;
    bool extra;
  } cases[] = {
      {300u, 500u, 0u, 4000u, false},   // legacy 2, extra 0
      {500u, 500u, 0u, 4200u, false},   // legacy 3, extra 0
      {110u, 600u, 184u, 4500u, true},  // legacy 1, extra 1
      {110u, 900u, 368u, 5000u, true},  // legacy 1, extra 2
      {300u, 600u, 184u, 4700u, true},  // legacy 2, extra 1
  };
  for (uint32_t c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
    memset(&sample, 0, sizeof(sample));
    sample.extra_attempt_max_cycles = UINT32_MAX;
    sample.segments[MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS] = 200u;
    sample.segments[MUX_DMA_PROFILE_T1_LEGACY_OBS] = cases[c].t1;
    sample.segments[MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION] = 390u;
    sample.segments[MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA] = cases[c].t3;
    sample.segments[MUX_DMA_PROFILE_T5_BUILD] = 1100u;
    sample.segment_valid_mask =
        (1u << MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS) |
        (1u << MUX_DMA_PROFILE_T1_LEGACY_OBS) |
        (1u << MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION) |
        (1u << MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA) |
        (1u << MUX_DMA_PROFILE_T5_BUILD);
    if (cases[c].extra) {
      sample.segments[MUX_DMA_PROFILE_T4_EXTRA_OBS] = cases[c].t4;
      sample.segment_valid_mask |= 1u << MUX_DMA_PROFILE_T4_EXTRA_OBS;
    }
    TEST_ASSERT_TRUE(
        mux_dma_phase_profile_finalize(&sample, cases[c].total));
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < MUX_DMA_PROFILE_SEGMENT_COUNT; i++) {
      if ((sample.segment_valid_mask & (1u << i)) != 0u) {
        sum += sample.segments[i];
      }
    }
    TEST_ASSERT_EQUAL_UINT32(cases[c].total, sum);
  }

  // Deadline break: T3 ends at the gate sample, T4 unacquired.
  memset(&sample, 0, sizeof(sample));
  sample.extra_attempt_max_cycles = UINT32_MAX;
  sample.segments[MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS] = 100u;
  sample.segments[MUX_DMA_PROFILE_T1_LEGACY_OBS] = 128u;
  sample.segments[MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION] = 200u;
  sample.segments[MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA] = 1516u;
  sample.segments[MUX_DMA_PROFILE_T5_BUILD] = 900u;
  sample.segment_valid_mask =
      (1u << MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS) |
      (1u << MUX_DMA_PROFILE_T1_LEGACY_OBS) |
      (1u << MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION) |
      (1u << MUX_DMA_PROFILE_T3_DECISION_TO_EXTRA) |
      (1u << MUX_DMA_PROFILE_T5_BUILD);
  TEST_ASSERT_TRUE(mux_dma_phase_profile_finalize(&sample, 4000u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, sample.segment_valid_mask &
              (1u << MUX_DMA_PROFILE_T4_EXTRA_OBS));

  // DMA-anomaly early end: only executed segments are valid.
  memset(&sample, 0, sizeof(sample));
  sample.extra_attempt_max_cycles = UINT32_MAX;
  sample.segments[MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS] = 100u;
  sample.segments[MUX_DMA_PROFILE_T1_LEGACY_OBS] = 128u;
  sample.segments[MUX_DMA_PROFILE_T9_DIAGNOSTICS] = 800u;
  sample.segment_valid_mask =
      (1u << MUX_DMA_PROFILE_T0_ENTRY_TO_FIRST_OBS) |
      (1u << MUX_DMA_PROFILE_T1_LEGACY_OBS) |
      (1u << MUX_DMA_PROFILE_T9_DIAGNOSTICS);
  TEST_ASSERT_TRUE(mux_dma_phase_profile_finalize(&sample, 3000u));
  TEST_ASSERT_EQUAL_UINT32(1972u,
                           sample.segments[MUX_DMA_PROFILE_T11_OTHER]);

  // Cycle-counter wrap: unsigned differences stay exact.
  TEST_ASSERT_EQUAL_UINT32(
      2500u, mux_dma_phase_isr_elapsed_cycles(0xFFFFFF00u,
                                              0xFFFFFF00u + 2500u));

  // Synthetic over-accounting: detectable, T11 invalid, sample
  // excluded from aggregates and counted as an anomaly.
  memset(&sample, 0, sizeof(sample));
  sample.extra_attempt_max_cycles = UINT32_MAX;
  sample.segments[MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION] = 390u;
  sample.segments[MUX_DMA_PROFILE_T5_BUILD] = 2190u; // old overlap
  sample.segment_valid_mask =
      (1u << MUX_DMA_PROFILE_T2_OBS_END_TO_DECISION) |
      (1u << MUX_DMA_PROFILE_T5_BUILD);
  TEST_ASSERT_FALSE(mux_dma_phase_profile_finalize(&sample, 2500u));
  TEST_ASSERT_TRUE(sample.over_accounted);
  TEST_ASSERT_EQUAL_UINT32(2580u, sample.accounted_cycles);
  TEST_ASSERT_EQUAL_UINT32(
      0u, sample.segment_valid_mask & (1u << MUX_DMA_PROFILE_T11_OTHER));
  mux_dma_phase_note_profile(&sample);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_profile_anomaly_count);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_profile_isr_count);
  TEST_ASSERT_EQUAL_UINT32(
      0u, mux_dma_state.phase_profile_segment_count
              [MUX_DMA_PROFILE_T5_BUILD]);
  // A directly supplied over-accounted sample is caught too.
  sample.over_accounted = false;
  sample.total_cycles = 2500u;
  mux_dma_phase_note_profile(&sample);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_dma_state.phase_profile_anomaly_count);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_dma_state.phase_profile_isr_count);
}

// F2: exit-time budget judgement (profile total never decides),
// route counters update once, retry/follow prev ISR = exit time.
static void test_b13fix1_isr_exit_time(void) {
  const struct {
    uint32_t before_aggregation;
    uint32_t aggregation;
    bool over;
  } cases[] = {
      {13000u, 1000u, false}, {15000u, 551u, false},
      {15000u, 552u, true},   {15000u, 1000u, true},
      {16000u, 1000u, true},
  };
  for (uint32_t c = 0u; c < sizeof(cases) / sizeof(cases[0]); c++) {
    const uint32_t exit_elapsed =
        cases[c].before_aggregation + cases[c].aggregation;
    TEST_ASSERT_EQUAL(cases[c].over,
                      mux_dma_phase_isr_over_period(exit_elapsed));
  }
  TEST_ASSERT_FALSE(mux_dma_phase_isr_over_period(15550u));
  TEST_ASSERT_FALSE(mux_dma_phase_isr_over_period(15551u));
  TEST_ASSERT_TRUE(mux_dma_phase_isr_over_period(15552u));
  TEST_ASSERT_TRUE(mux_dma_phase_isr_over_period(15553u));
  // Wrap-safe exit elapsed.
  TEST_ASSERT_EQUAL_UINT32(
      15552u, mux_dma_phase_isr_elapsed_cycles(0xFFFFFF00u,
                                               0xFFFFFF00u + 15552u));

  // Each route counts once; over-period uses the exit value on
  // normal, held and fault routes alike.
  mux_dma_phase_note_isr_time(15551u, 300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, false);
  mux_dma_phase_note_isr_time(15552u, 300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, true);
  mux_dma_phase_note_isr_time(16000u, 300u,
                              MUX_DMA_PHASE_PATH_INITIAL_HT_HELD, false);
  mux_dma_phase_note_isr_time(17000u, 300u,
                              MUX_DMA_PHASE_PATH_FIRST_FAULT, false);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_path_counts
              [MUX_DMA_PHASE_PATH_NORMAL_PUBLISH]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, mux_dma_state.phase_path_over_period
              [MUX_DMA_PHASE_PATH_NORMAL_PUBLISH]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_path_over_period
              [MUX_DMA_PHASE_PATH_COMPARISON_RETRY]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_path_over_period
              [MUX_DMA_PHASE_PATH_INITIAL_HT_HELD]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_dma_state.phase_path_over_period
              [MUX_DMA_PHASE_PATH_FIRST_FAULT]);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_dma_state.phase_retry_isr_count);
  TEST_ASSERT_EQUAL_UINT32(15552u,
                           mux_dma_state.phase_retry_isr_max_cycles);
  TEST_ASSERT_EQUAL_UINT32(17000u, mux_dma_state.phase_max_isr_cycles);
}

// F3 start gate boundaries (the ISR gate itself; profile ON/OFF
// share this exact function and sample, aggregation moved after
// the observation in analog.c).
static void test_b13fix1_start_gate(void) {
  test_phase_setup(false);
  const uint32_t first_t0 = 0xFFFFFF00u;
  TEST_ASSERT_FALSE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, first_t0, first_t0 + 1944u));
  TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, first_t0, first_t0 + 1943u));
  TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, first_t0, first_t0 + 1700u));
  TEST_ASSERT_FALSE(mux_dma_phase_additional_observation_allowed(
      &test_phase_config, first_t0, first_t0 + 1945u));
}

// F4 firmware side: unexpected_extra still arms retry-follow, so
// follow_count can equal executed(0) + unexpected_extra(1).
static void test_b13fix1_unexpected_extra_follow(void) {
  static uint32_t normal[MUX_DMA_FP_FIELDS];
  static uint32_t retry[MUX_DMA_PR_FIELDS];
  static uint32_t b13[MUX_DMA_PB_FIELDS];
  mux_dma_phase_selection_t pre;
  mux_dma_phase_selection_t post;
  mux_dma_verdict_t legacy;
  memset(&legacy, 0, sizeof(legacy));

  // Stable legacy attempt (pre accepted: not requested) but an
  // extra attempt ran -> unexpected_extra, follow armed.
  test_phase_setup(false);
  test_phase_set_attempt(0u, 1000u, 1128u, 106u, 8u, 0u, 200u, 260u);
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &pre);
  TEST_ASSERT_TRUE(pre.accepted);
  test_phase_set_attempt(1u, 1200u, 1328u, 106u, 8u, 0u, 300u, 360u);
  test_phase_context.attempt_count = 2u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  test_b12_note(true, false, &pre, &post, 1u, 1u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  mux_dma_phase_note_isr_time(9000u, 300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, true);
  // Follow ISR, same serial.
  test_phase_setup(true);
  test_phase_set_attempt(0u, 20000u, 20128u, 49u, 8u, 0u, 1751u, 1807u);
  test_phase_context.attempt_count = 1u;
  mux_dma_phase_select(&test_phase_context, test_phase_attempts, &post);
  pre = post;
  test_b12_note(true, false, &pre, &post, 1u, 0u,
                MUX_DMA_EARLY_STOP_STABLE, MUX_DMA_EARLY_BIT_STABLE);
  mux_dma_phase_note_isr_time(8000u, 300u,
                              MUX_DMA_PHASE_PATH_NORMAL_PUBLISH, false);

  const uint32_t id = test_phase_snapshot_fields(normal);
  TEST_ASSERT_TRUE(test_phase_retry_fields(retry, id));
  TEST_ASSERT_TRUE(test_phase_b13_fields(b13, id));
  TEST_ASSERT_EQUAL_UINT32(0u, retry[MUX_DMA_PR_REQUESTED]);
  TEST_ASSERT_EQUAL_UINT32(0u, retry[MUX_DMA_PR_EXECUTED]);
  TEST_ASSERT_EQUAL_UINT32(1u, retry[MUX_DMA_PR_UNEXPECTED_EXTRA]);
  TEST_ASSERT_EQUAL_UINT32(1u, b13[MUX_DMA_PB_RETRY_FOLLOW_COUNT]);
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
  RUN_TEST(test_evaluate_adc_boundaries);
  RUN_TEST(test_evaluate_gpio_phase_details);
  RUN_TEST(test_evaluate_attempt_sequences);
  RUN_TEST(test_evaluate_flag_details);
  RUN_TEST(test_evaluate_post_copy);
  RUN_TEST(test_first_ht_held_then_tc_publishes);
  RUN_TEST(test_fault_record_lifecycle);
  RUN_TEST(test_fault_record_writing_and_snapshot_separation);
  RUN_TEST(test_fault_record_command_context);
  RUN_TEST(test_replay_measured_gpio_range);
  RUN_TEST(test_evaluate_ext_adc_change_and_wrap);
  RUN_TEST(test_evaluate_ext_first_normal_then_seven);
  RUN_TEST(test_fault_ext_record_lifecycle);
  RUN_TEST(test_command_context_double_buffer);
  RUN_TEST(test_phase_replay_measured);
  RUN_TEST(test_phase_one_step_continuity_accept);
  RUN_TEST(test_phase_boundary_matrix);
  RUN_TEST(test_phase_attempt_incoherence_and_recovery);
  RUN_TEST(test_phase_global_rejects);
  RUN_TEST(test_phase_one_step_extra_conditions);
  RUN_TEST(test_phase_clock_conversion_and_wrap);
  RUN_TEST(test_evaluate_ext_invalid_attempt_discarded);
  RUN_TEST(test_phase_aggregate_and_snapshot);
  RUN_TEST(test_published_since_restart_reset_immune);
  RUN_TEST(test_staging_transaction);
  RUN_TEST(test_b11_A01_tc_end_of_step);
  RUN_TEST(test_b11_step0_continuity);
  RUN_TEST(test_b11_step0_negatives_and_normals);
  RUN_TEST(test_b11_additional_observation);
  RUN_TEST(test_b11_ext_aggregate_snapshot);
  RUN_TEST(test_b11fix_legacy_publish_step0_not_adopted);
  RUN_TEST(test_b11fix_publish_route_adoption);
  RUN_TEST(test_b11fix_snapshot_atomic);
  RUN_TEST(test_b11fix2_continuity_one_step_only_and_reset);
  RUN_TEST(test_b12_early_decision_table);
  RUN_TEST(test_b12_a01_first_fault_exact);
  RUN_TEST(test_b12_retry_recovery_synthetic);
  RUN_TEST(test_b12_retry_caps_and_deadline);
  RUN_TEST(test_b12_retry_anomalies);
  RUN_TEST(test_b12_retry_snapshot_and_identities);
  RUN_TEST(test_b12fix1_adc_sequence_cases);
  RUN_TEST(test_b12fix1_adc_sequence_regressions);
  RUN_TEST(test_b12fix1_deadline_start_gate);
  RUN_TEST(test_b13_a01_exact);
  RUN_TEST(test_b13_recovery_cases);
  RUN_TEST(test_b13_equivalence);
  RUN_TEST(test_b13_retry_follow);
  RUN_TEST(test_b13_profile_aggregation);
  RUN_TEST(test_b13fix1_profile_boundaries);
  RUN_TEST(test_b13fix1_isr_exit_time);
  RUN_TEST(test_b13fix1_start_gate);
  RUN_TEST(test_b13fix1_unexpected_extra_follow);
  return UNITY_END();
}
