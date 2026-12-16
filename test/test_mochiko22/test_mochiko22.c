#include <unity.h>

#include "mochiko22.h"

void setUp(void) {}

void tearDown(void) {}

static uint32_t byte_sum(const uint8_t *data, uint16_t count) {
  uint32_t sum = 0u;

  for (uint16_t index = 0u; index < count; ++index) {
    sum += data[index];
  }

  return sum;
}

void test_m22_off_stays_off_when_disallowed(void) {
  m22_power power = {.state = M22_OFF,
                     .since = 0u,
                     .resume_pending = true};

  TEST_ASSERT_EQUAL_INT(M22_OFF, m22_tick(&power, false, 100u, true));
  TEST_ASSERT_EQUAL_INT(M22_OFF, power.state);
  TEST_ASSERT_FALSE(power.resume_pending);
}

void test_m22_right_both_ready_stagger(void) {
  m22_power power = {.state = M22_OFF,
                     .since = 0u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 100u, true));
  TEST_ASSERT_EQUAL_UINT32(100u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 109u, true));
  TEST_ASSERT_EQUAL_INT(M22_BOTH, m22_tick(&power, true, 110u, true));
  TEST_ASSERT_EQUAL_UINT32(110u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_BOTH, m22_tick(&power, true, 119u, true));
  TEST_ASSERT_EQUAL_INT(M22_READY, m22_tick(&power, true, 120u, true));
}

void test_m22_stagger_wraparound(void) {
  m22_power power = {.state = M22_RIGHT,
                     .since = UINT32_MAX - 4u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 4u, true));
  TEST_ASSERT_EQUAL_INT(M22_BOTH, m22_tick(&power, true, 5u, true));
  TEST_ASSERT_EQUAL_UINT32(5u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_BOTH, m22_tick(&power, true, 14u, true));
  TEST_ASSERT_EQUAL_INT(M22_READY, m22_tick(&power, true, 15u, true));
}

void test_m22_right_only_stop_goes_directly_off(void) {
  m22_power power = {.state = M22_RIGHT,
                     .since = 100u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_OFF, m22_tick(&power, false, 105u, false));
  TEST_ASSERT_EQUAL_INT(M22_OFF, power.state);
  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 106u, true));
  TEST_ASSERT_EQUAL_UINT32(106u, power.since);
}

void test_m22_both_disallow_discharges_until_time_and_stop_ready(void) {
  m22_power power = {.state = M22_BOTH,
                     .since = 0u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 100u, false));
  TEST_ASSERT_EQUAL_UINT32(100u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 101u, true));
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 102u, false));
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 105u, false));
  TEST_ASSERT_EQUAL_INT(M22_OFF, m22_tick(&power, false, 105u, true));
}

void test_m22_ready_disallow_enters_discharge(void) {
  m22_power power = {.state = M22_READY,
                     .since = 0u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 200u, true));
  TEST_ASSERT_EQUAL_UINT32(200u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 201u, true));
  TEST_ASSERT_EQUAL_INT(M22_OFF, m22_tick(&power, false, 202u, true));
}

void test_m22_resume_requested_during_discharge_restarts_right_first(void) {
  m22_power power = {.state = M22_DISCHARGE,
                     .since = 100u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, true, 101u, false));
  TEST_ASSERT_TRUE(power.resume_pending);
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, true, 102u, false));
  TEST_ASSERT_TRUE(power.resume_pending);
  TEST_ASSERT_EQUAL_INT(M22_OFF, m22_tick(&power, true, 103u, true));
  TEST_ASSERT_TRUE(power.resume_pending);
  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 104u, true));
  TEST_ASSERT_FALSE(power.resume_pending);
  TEST_ASSERT_EQUAL_UINT32(104u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 113u, true));
  TEST_ASSERT_EQUAL_INT(M22_BOTH, m22_tick(&power, true, 114u, true));
}

void test_m22_discharge_wraparound(void) {
  m22_power power = {.state = M22_BOTH,
                     .since = 0u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, UINT32_MAX - 1u, true));
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX - 1u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 0u, false));
  TEST_ASSERT_EQUAL_INT(M22_OFF, m22_tick(&power, false, 0u, true));
}

void test_m22_advances_at_most_one_stage_per_tick_after_long_delay(void) {
  m22_power power = {.state = M22_OFF,
                     .since = 0u,
                     .resume_pending = false};

  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 1000u, true));
  TEST_ASSERT_EQUAL_INT(M22_BOTH,
                        m22_tick(&power, true, 1000000u, true));
  TEST_ASSERT_EQUAL_UINT32(1000000u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_BOTH,
                        m22_tick(&power, true, 1000000u, true));
  TEST_ASSERT_EQUAL_INT(M22_READY,
                        m22_tick(&power, true, 1000010u, true));
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 2000000u, true));
  TEST_ASSERT_EQUAL_UINT32(2000000u, power.since);
  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, 2000000u, true));
  TEST_ASSERT_EQUAL_INT(M22_OFF,
                        m22_tick(&power, false, 2000010u, true));
}

void test_m22_limit_keeps_sum_at_or_below_limit_unchanged(void) {
  uint8_t exact_limit[] = {255u, 255u, 255u, 255u};
  uint8_t low[] = {10u, 20u, 30u};

  m22_limit(exact_limit, (uint16_t)sizeof(exact_limit));
  TEST_ASSERT_EQUAL_UINT32(1020u,
                           byte_sum(exact_limit, (uint16_t)sizeof(exact_limit)));
  TEST_ASSERT_EACH_EQUAL_UINT8(255u, exact_limit, sizeof(exact_limit));

  m22_limit(low, (uint16_t)sizeof(low));
  TEST_ASSERT_EACH_EQUAL_UINT8(10u, low, 1u);
  TEST_ASSERT_EQUAL_UINT8(20u, low[1]);
  TEST_ASSERT_EQUAL_UINT8(30u, low[2]);
}

void test_m22_limit_scales_truncating_when_over_limit(void) {
  uint8_t data[] = {255u, 255u, 255u, 255u, 1u};

  m22_limit(data, (uint16_t)sizeof(data));

  TEST_ASSERT_EQUAL_UINT8(254u, data[0]);
  TEST_ASSERT_EQUAL_UINT8(254u, data[1]);
  TEST_ASSERT_EQUAL_UINT8(254u, data[2]);
  TEST_ASSERT_EQUAL_UINT8(254u, data[3]);
  TEST_ASSERT_EQUAL_UINT8(0u, data[4]);
  TEST_ASSERT_EQUAL_UINT32(1016u, byte_sum(data, (uint16_t)sizeof(data)));
}

void test_m22_limit_all_white_frame(void) {
  uint8_t data[120];

  for (uint16_t index = 0u; index < (uint16_t)sizeof(data); ++index) {
    data[index] = 255u;
  }

  m22_limit(data, (uint16_t)sizeof(data));

  for (uint16_t index = 0u; index < (uint16_t)sizeof(data); ++index) {
    TEST_ASSERT_EQUAL_UINT8(8u, data[index]);
  }
  TEST_ASSERT_EQUAL_UINT32(960u, byte_sum(data, (uint16_t)sizeof(data)));
}

void test_m22_limit_zero_frame_is_safe(void) {
  uint8_t data[120] = {0};

  m22_limit(data, (uint16_t)sizeof(data));

  for (uint16_t index = 0u; index < (uint16_t)sizeof(data); ++index) {
    TEST_ASSERT_EQUAL_UINT8(0u, data[index]);
  }
}

int main(int argc, char **argv) {
  UNITY_BEGIN();
  RUN_TEST(test_m22_off_stays_off_when_disallowed);
  RUN_TEST(test_m22_right_both_ready_stagger);
  RUN_TEST(test_m22_stagger_wraparound);
  RUN_TEST(test_m22_right_only_stop_goes_directly_off);
  RUN_TEST(test_m22_both_disallow_discharges_until_time_and_stop_ready);
  RUN_TEST(test_m22_ready_disallow_enters_discharge);
  RUN_TEST(test_m22_resume_requested_during_discharge_restarts_right_first);
  RUN_TEST(test_m22_discharge_wraparound);
  RUN_TEST(test_m22_advances_at_most_one_stage_per_tick_after_long_delay);
  RUN_TEST(test_m22_limit_keeps_sum_at_or_below_limit_unchanged);
  RUN_TEST(test_m22_limit_scales_truncating_when_over_limit);
  RUN_TEST(test_m22_limit_all_white_frame);
  RUN_TEST(test_m22_limit_zero_frame_is_safe);
  UNITY_END();
  return 0;
}
