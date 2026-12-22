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
  uint32_t *fields = mux_dma_fault_reserve();
  TEST_ASSERT_NOT_NULL(fields);
  mux_dma_fault_set(fields, MUX_DMA_FF_SOURCE,
                    MUX_DMA_FAULT_SOURCE_DMA1_ISR);
  mux_dma_fault_set(fields, MUX_DMA_FF_STAGE,
                    MUX_DMA_FAULT_STAGE_JUDGEMENT);
  mux_dma_fault_set(fields, MUX_DMA_FF_FAULT_REASON, reason);
  mux_dma_fault_set(fields, MUX_DMA_FF_DETAIL_REASON, detail);
  mux_dma_fault_set(fields, MUX_DMA_FF_FAIL_MASK,
                    MUX_DMA_FAIL_GPIO_RANGE);
  mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_REMAINING_RAW, 7u);
  mux_dma_fault_set(fields, MUX_DMA_FF_GPIO_REMAINING_NORMALIZED, 0u);
  mux_dma_fault_publish(fields);
  return fields;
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
  TEST_ASSERT_NULL(mux_dma_fault_reserve());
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
  uint32_t *fields = mux_dma_fault_reserve();
  TEST_ASSERT_NOT_NULL(fields);
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_WRITING,
                           mux_dma_fault_record_state());
  TEST_ASSERT_TRUE(mux_dma_command_fault_info(3u, payload));
  TEST_ASSERT_EQUAL_UINT32(MUX_DMA_FAULT_STATE_WRITING,
                           test_get_u32(payload, 16u));
  // Readers never get a half-written record.
  TEST_ASSERT_FALSE(mux_dma_command_fault_page(0u, 1u, payload));
  mux_dma_fault_set(fields, MUX_DMA_FF_FAULT_REASON,
                    MUX_DMA_FAULT_TIMEOUT);
  mux_dma_fault_set(fields, MUX_DMA_FF_DETAIL_REASON,
                    MUX_DMA_DETAIL_TIMEOUT_STALL);
  mux_dma_fault_publish(fields);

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
  return UNITY_END();
}
