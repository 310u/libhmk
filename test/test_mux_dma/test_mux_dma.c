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
  // C1.1 adds no QUERY feature bit, so the old CLI keeps accepting it.
  TEST_ASSERT_EQUAL_UINT32(0u, features & ~0x1Fu);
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
  return UNITY_END();
}
