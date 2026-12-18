#include <unity.h>

#include "hmk_adc_timing.h"

void setUp(void) {}

void tearDown(void) {}

void test_hmk_adc_timer_clock_div1(void) {
  TEST_ASSERT_EQUAL_UINT32(216000000u,
                           hmk_adc_timer_clock_hz(216000000u, 216000000u));
}

void test_hmk_adc_timer_clock_div2(void) {
  TEST_ASSERT_EQUAL_UINT32(216000000u,
                           hmk_adc_timer_clock_hz(216000000u, 108000000u));
  TEST_ASSERT_EQUAL_UINT32(120000000u,
                           hmk_adc_timer_clock_hz(120000000u, 60000000u));
}

void test_hmk_adc_timer_clock_invalid(void) {
  TEST_ASSERT_EQUAL_UINT32(0u, hmk_adc_timer_clock_hz(0u, 108000000u));
  TEST_ASSERT_EQUAL_UINT32(0u, hmk_adc_timer_clock_hz(216000000u, 0u));
  TEST_ASSERT_EQUAL_UINT32(0u, hmk_adc_timer_clock_hz(108000000u, 216000000u));
}

void test_hmk_adc_hw_trigger_period_216mhz(void) {
  uint32_t period = 0u;

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(216000000u, 1u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(215u, period);

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(216000000u, 2u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(431u, period);

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(216000000u, 50u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(10799u, period);

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(216000000u, 1u, 1u, &period));
  TEST_ASSERT_EQUAL_UINT32(107u, period);
}

void test_hmk_adc_hw_trigger_period_ceil_behavior(void) {
  uint32_t period = 0u;

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(100000000u, 1u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(99u, period);

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(108000000u, 1u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(107u, period);

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(216000001u, 1u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(216u, period);

  TEST_ASSERT_TRUE(hmk_adc_hw_trigger_period(1u, 1u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(0u, period);
}

void test_hmk_adc_hw_trigger_period_rejects_invalid_arguments(void) {
  uint32_t period = 1234u;

  TEST_ASSERT_FALSE(hmk_adc_hw_trigger_period(216000000u, 0u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(1234u, period);

  TEST_ASSERT_FALSE(hmk_adc_hw_trigger_period(216000000u, 51u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(1234u, period);

  TEST_ASSERT_FALSE(hmk_adc_hw_trigger_period(0u, 1u, 0u, &period));
  TEST_ASSERT_EQUAL_UINT32(1234u, period);

  TEST_ASSERT_FALSE(hmk_adc_hw_trigger_period(216000000u, 1u, 0u, 0));
}

void test_hmk_adc_generation_stalled(void) {
  TEST_ASSERT_FALSE(hmk_adc_generation_stalled(1000u, 1000u, 100u));
  TEST_ASSERT_FALSE(hmk_adc_generation_stalled(1099u, 1000u, 100u));
  TEST_ASSERT_TRUE(hmk_adc_generation_stalled(1100u, 1000u, 100u));
  TEST_ASSERT_TRUE(hmk_adc_generation_stalled(1101u, 1000u, 100u));
}

void test_hmk_adc_generation_stalled_wraps(void) {
  TEST_ASSERT_FALSE(hmk_adc_generation_stalled(0x00000010u, 0xFFFFFFF0u, 33u));
  TEST_ASSERT_TRUE(hmk_adc_generation_stalled(0x00000010u, 0xFFFFFFF0u, 32u));
  TEST_ASSERT_TRUE(hmk_adc_generation_stalled(0u, UINT32_MAX, 1u));
  TEST_ASSERT_FALSE(hmk_adc_generation_stalled(0u, UINT32_MAX, 2u));
}

static volatile bool hw_active;
static bool complete_scan;

static bool mock_init(bool use_hw) {
  // DMA must see TMR2 at the very first step, before init can return.
  return use_hw && hw_active && complete_scan;
}

void test_hw_route_is_live_during_first_scan(void) {
  hw_active = false;
  complete_scan = true;
  TEST_ASSERT_TRUE(hmk_adc_try_hw(&hw_active, mock_init));
  TEST_ASSERT_TRUE(hw_active);
}

void test_hw_failure_clears_route_before_fallback(void) {
  hw_active = false;
  complete_scan = false;
  TEST_ASSERT_FALSE(hmk_adc_try_hw(&hw_active, mock_init));
  TEST_ASSERT_FALSE(hw_active);
}

void test_adc_wait_deadlines_and_latched_fault(void) {
  TEST_ASSERT_FALSE(hmk_adc_wait_failed(119u, 100u, 20u, false));
  TEST_ASSERT_TRUE(hmk_adc_wait_failed(120u, 100u, 20u, false));
  TEST_ASSERT_TRUE(hmk_adc_wait_failed(100u, 100u, 100u, true));
  TEST_ASSERT_FALSE(hmk_adc_wait_failed(98u, UINT32_MAX, 100u, false));
  TEST_ASSERT_TRUE(hmk_adc_wait_failed(99u, UINT32_MAX, 100u, false));
}

void test_adc_snapshot_stage_and_error_priority(void) {
  TEST_ASSERT_EQUAL_UINT32(60u, sizeof(hmk_adc_failure_t));
  TEST_ASSERT_EQUAL_UINT32(4u, hmk_adc_failure_reason(HMK_ADC_FIRST_SCAN_TIMEOUT, false));
  TEST_ASSERT_EQUAL_UINT32(5u, hmk_adc_failure_reason(HMK_ADC_FIRST_SCAN_TIMEOUT, true));
  TEST_ASSERT_EQUAL_UINT32(6u, hmk_adc_failure_reason(HMK_ADC_RUNTIME_STALL, false));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_adc_snapshot_stage_and_error_priority);
  RUN_TEST(test_hw_route_is_live_during_first_scan);
  RUN_TEST(test_hw_failure_clears_route_before_fallback);
  RUN_TEST(test_adc_wait_deadlines_and_latched_fault);
  RUN_TEST(test_hmk_adc_timer_clock_div1);
  RUN_TEST(test_hmk_adc_timer_clock_div2);
  RUN_TEST(test_hmk_adc_timer_clock_invalid);
  RUN_TEST(test_hmk_adc_hw_trigger_period_216mhz);
  RUN_TEST(test_hmk_adc_hw_trigger_period_ceil_behavior);
  RUN_TEST(test_hmk_adc_hw_trigger_period_rejects_invalid_arguments);
  RUN_TEST(test_hmk_adc_generation_stalled);
  RUN_TEST(test_hmk_adc_generation_stalled_wraps);
  return UNITY_END();
}
