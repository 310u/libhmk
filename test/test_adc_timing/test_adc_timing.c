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

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_hmk_adc_timer_clock_div1);
  RUN_TEST(test_hmk_adc_timer_clock_div2);
  RUN_TEST(test_hmk_adc_timer_clock_invalid);
  RUN_TEST(test_hmk_adc_hw_trigger_period_216mhz);
  RUN_TEST(test_hmk_adc_hw_trigger_period_ceil_behavior);
  RUN_TEST(test_hmk_adc_hw_trigger_period_rejects_invalid_arguments);
  RUN_TEST(test_hmk_adc_generation_stalled);
  RUN_TEST(test_hmk_adc_generation_stalled_wraps);
  UNITY_END();
  return 0;
}
