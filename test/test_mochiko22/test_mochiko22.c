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

typedef enum {
  M22_PIN_RIGHT_EN = 0,
  M22_PIN_LEFT_EN,
} m22_pin;

typedef struct {
  uint32_t at;
  m22_pin pin;
  bool level;
} m22_pin_event;

typedef struct {
  m22_pin_event events[16];
  uint8_t count;
  bool right_en;
  bool left_en;
} m22_gpio_history;

static void history_append_event(m22_gpio_history *history, uint32_t now,
                                 m22_pin pin, bool level) {
  const uint8_t capacity =
      (uint8_t)(sizeof(history->events) / sizeof(history->events[0]));

  TEST_ASSERT_LESS_THAN_UINT8(capacity, history->count);
  history->events[history->count].at = now;
  history->events[history->count].pin = pin;
  history->events[history->count].level = level;
  history->count = (uint8_t)(history->count + 1u);
}

static void history_apply_stage(m22_gpio_history *history, enum m22_stage stage,
                                uint32_t now) {
  const bool right_en = stage != M22_OFF;
  const bool left_en = (stage == M22_BOTH) || (stage == M22_READY);

  if (right_en != history->right_en) {
    history_append_event(history, now, M22_PIN_RIGHT_EN, right_en);
    history->right_en = right_en;
  }
  if (left_en != history->left_en) {
    history_append_event(history, now, M22_PIN_LEFT_EN, left_en);
    history->left_en = left_en;
  }
}

static enum m22_stage history_tick(m22_gpio_history *history, m22_power *power,
                                   bool allowed, uint32_t now,
                                   bool stop_ready) {
  const enum m22_stage stage = m22_tick(power, allowed, now, stop_ready);

  history_apply_stage(history, stage, now);
  return stage;
}

static void assert_pin_event(const m22_gpio_history *history, uint8_t index,
                             uint32_t at, m22_pin pin, bool level) {
  TEST_ASSERT_EQUAL_UINT32(at, history->events[index].at);
  TEST_ASSERT_EQUAL_INT(pin, history->events[index].pin);
  TEST_ASSERT_EQUAL_INT(level, history->events[index].level);
}

void test_m22_wait_decide_priorities(void) {
  TEST_ASSERT_EQUAL_INT(M22_WAIT_PENDING,
                        m22_wait_decide(false, false, true, 109u, 100u, 10u));
  TEST_ASSERT_EQUAL_INT(M22_WAIT_TIMEOUT,
                        m22_wait_decide(false, false, true, 110u, 100u, 10u));
  TEST_ASSERT_EQUAL_INT(M22_WAIT_DONE,
                        m22_wait_decide(true, false, true, 110u, 100u, 10u));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_USB_ABORT,
      m22_wait_decide(true, false, false, 110u, 100u, 10u));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_USB_ABORT,
      m22_wait_decide(false, false, false, 110u, 100u, 10u));
  TEST_ASSERT_EQUAL_INT(M22_WAIT_ERROR,
                        m22_wait_decide(true, true, true, 110u, 100u, 10u));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_USB_ABORT,
      m22_wait_decide(true, true, false, 110u, 100u, 10u));
}

void test_m22_wait_decide_wraparound(void) {
  const uint32_t start = UINT32_MAX - 4u;
  const uint32_t timeout = 10u;

  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true, 4u, start, timeout));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_TIMEOUT,
      m22_wait_decide(false, false, true, 5u, start, timeout));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_DONE,
      m22_wait_decide(true, false, true, 5u, start, timeout));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_DONE,
      m22_wait_decide(true, false, true, 4u, start, timeout));
}

void test_m22_adc_wait_points_timeout_and_complete(void) {
  const uint32_t timeouts[] = {
      M22_ADC_CAL_PREP_TIMEOUT_MS,
      M22_ADC_CAL_TIMEOUT_MS,
      M22_ADC_SCAN1_TIMEOUT_MS,
      M22_ADC_SCAN2_TIMEOUT_MS,
  };
  const uint8_t stage_count = (uint8_t)(sizeof(timeouts) / sizeof(timeouts[0]));
  uint32_t now = 1000u;

  TEST_ASSERT_EQUAL_UINT32(10u, M22_ADC_CAL_PREP_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_UINT32(10u, M22_ADC_CAL_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_UINT32(20u, M22_ADC_SCAN1_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_UINT32(20u, M22_ADC_SCAN2_TIMEOUT_MS);

  for (uint8_t stage = 0u; stage < stage_count; ++stage) {
    const uint32_t start = now;
    const uint32_t timeout = timeouts[stage];
    const bool done_never_sets = false;

    TEST_ASSERT_EQUAL_INT(
        M22_WAIT_PENDING,
        m22_wait_decide(done_never_sets, false, true, start, start, timeout));
    now = start + timeout - 1u;
    TEST_ASSERT_EQUAL_INT(
        M22_WAIT_PENDING,
        m22_wait_decide(done_never_sets, false, true, now, start, timeout));
    now = start + timeout;
    TEST_ASSERT_EQUAL_INT(
        M22_WAIT_TIMEOUT,
        m22_wait_decide(done_never_sets, false, true, now, start, timeout));
    TEST_ASSERT_EQUAL_INT(
        M22_WAIT_DONE,
        m22_wait_decide(true, false, true, start + timeout - 1u, start,
                        timeout));
    now += 10u;
  }
}

void test_m22_adc_retry_policy(void) {
  m22_adc_policy policy = {.faults = 0u, .latched = false};

  m22_adc_policy_reset(&policy);
  TEST_ASSERT_EQUAL_UINT8(0u, policy.faults);
  TEST_ASSERT_FALSE(policy.latched);

  TEST_ASSERT_EQUAL_INT(M22_ADC_RETRY, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_EQUAL_UINT8(1u, policy.faults);
  TEST_ASSERT_FALSE(policy.latched);

  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_USB_ABORT,
      m22_wait_decide(false, false, false, 110u, 100u, 10u));
  TEST_ASSERT_EQUAL_UINT8(1u, policy.faults);
  TEST_ASSERT_FALSE(policy.latched);

  TEST_ASSERT_EQUAL_INT(M22_ADC_LATCHED, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_EQUAL_UINT8(2u, policy.faults);
  TEST_ASSERT_TRUE(policy.latched);

  TEST_ASSERT_EQUAL_INT(M22_ADC_LATCHED, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_EQUAL_UINT8(3u, policy.faults);
  TEST_ASSERT_TRUE(policy.latched);

  m22_adc_policy_on_success(&policy);
  TEST_ASSERT_EQUAL_UINT8(0u, policy.faults);
  TEST_ASSERT_FALSE(policy.latched);

  TEST_ASSERT_EQUAL_INT(M22_ADC_RETRY, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_EQUAL_INT(M22_ADC_LATCHED, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_TRUE(policy.latched);
  m22_adc_policy_reset(&policy);
  TEST_ASSERT_EQUAL_UINT8(0u, policy.faults);
  TEST_ASSERT_FALSE(policy.latched);
}

void test_m22_off_deadline_behavior_and_wraparound(void) {
  m22_off_deadline deadline = {.active = false, .since = 0u};

  TEST_ASSERT_EQUAL_UINT32(10u, M22_RGB_OFF_TIMEOUT_MS);
  TEST_ASSERT_FALSE(m22_off_deadline_expired(&deadline, 100u));
  m22_off_deadline_start(&deadline, 100u);
  TEST_ASSERT_TRUE(deadline.active);
  TEST_ASSERT_EQUAL_UINT32(100u, deadline.since);
  TEST_ASSERT_FALSE(m22_off_deadline_expired(&deadline, 109u));

  m22_off_deadline_start(&deadline, 105u);
  TEST_ASSERT_EQUAL_UINT32(100u, deadline.since);
  TEST_ASSERT_FALSE(m22_off_deadline_expired(&deadline, 109u));
  TEST_ASSERT_TRUE(m22_off_deadline_expired(&deadline, 110u));

  m22_off_deadline_clear(&deadline);
  TEST_ASSERT_FALSE(deadline.active);
  TEST_ASSERT_FALSE(m22_off_deadline_expired(&deadline, 120u));
  m22_off_deadline_start(&deadline, 200u);
  TEST_ASSERT_TRUE(deadline.active);
  TEST_ASSERT_EQUAL_UINT32(200u, deadline.since);
  TEST_ASSERT_FALSE(m22_off_deadline_expired(&deadline, 209u));
  TEST_ASSERT_TRUE(m22_off_deadline_expired(&deadline, 210u));

  m22_off_deadline_clear(&deadline);
  m22_off_deadline_start(&deadline, UINT32_MAX - 4u);
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX - 4u, deadline.since);
  TEST_ASSERT_FALSE(m22_off_deadline_expired(&deadline, 4u));
  TEST_ASSERT_TRUE(m22_off_deadline_expired(&deadline, 5u));
}

void test_m22_gpio_history_power_retry_and_latch(void) {
  m22_power power = {.state = M22_OFF,
                     .since = 0u,
                     .resume_pending = false};
  m22_adc_policy policy = {.faults = 0u, .latched = false};
  m22_gpio_history history = {0};
  const uint32_t power_up_at = 1000u;

  TEST_ASSERT_EQUAL_INT(
      M22_RIGHT,
      history_tick(&history, &power, true, power_up_at, true));
  TEST_ASSERT_EQUAL_INT(
      M22_RIGHT,
      history_tick(&history, &power, true,
                   power_up_at + M22_STAGGER_MS - 1u, true));
  TEST_ASSERT_EQUAL_INT(
      M22_BOTH,
      history_tick(&history, &power, true,
                   power_up_at + M22_STAGGER_MS, true));
  const uint32_t ready_at = power_up_at + (2u * M22_STAGGER_MS);
  TEST_ASSERT_EQUAL_INT(
      M22_READY, history_tick(&history, &power, true, ready_at, true));

  const uint32_t scan1_start = ready_at;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true,
                      scan1_start + M22_ADC_SCAN1_TIMEOUT_MS - 1u, scan1_start,
                      M22_ADC_SCAN1_TIMEOUT_MS));
  const uint32_t scan1_fault_at = scan1_start + M22_ADC_SCAN1_TIMEOUT_MS;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_TIMEOUT,
      m22_wait_decide(false, false, true, scan1_fault_at, scan1_start,
                      M22_ADC_SCAN1_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_INT(M22_ADC_RETRY, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_EQUAL_UINT8(1u, policy.faults);
  TEST_ASSERT_FALSE(policy.latched);

  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      history_tick(&history, &power, false, scan1_fault_at, true));
  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      history_tick(&history, &power, false,
                   scan1_fault_at + M22_DISCHARGE_MS - 1u, true));
  TEST_ASSERT_EQUAL_INT(
      M22_OFF,
      history_tick(&history, &power, false,
                   scan1_fault_at + M22_DISCHARGE_MS, true));

  const uint32_t retry_wait_start = scan1_fault_at;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true,
                      retry_wait_start + M22_ADC_RETRY_DELAY_MS - 1u,
                      retry_wait_start, M22_ADC_RETRY_DELAY_MS));
  const uint32_t retry_at = retry_wait_start + M22_ADC_RETRY_DELAY_MS;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_TIMEOUT,
      m22_wait_decide(false, false, true, retry_at, retry_wait_start,
                      M22_ADC_RETRY_DELAY_MS));
  TEST_ASSERT_FALSE(policy.latched);
  TEST_ASSERT_EQUAL_INT(
      M22_RIGHT, history_tick(&history, &power, true, retry_at, true));
  TEST_ASSERT_EQUAL_INT(
      M22_BOTH,
      history_tick(&history, &power, true, retry_at + M22_STAGGER_MS, true));
  const uint32_t ready2_at = retry_at + (2u * M22_STAGGER_MS);
  TEST_ASSERT_EQUAL_INT(
      M22_READY, history_tick(&history, &power, true, ready2_at, true));

  const uint32_t scan2_start = ready2_at;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true,
                      scan2_start + M22_ADC_SCAN2_TIMEOUT_MS - 1u, scan2_start,
                      M22_ADC_SCAN2_TIMEOUT_MS));
  const uint32_t scan2_fault_at = scan2_start + M22_ADC_SCAN2_TIMEOUT_MS;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_TIMEOUT,
      m22_wait_decide(false, false, true, scan2_fault_at, scan2_start,
                      M22_ADC_SCAN2_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_INT(M22_ADC_LATCHED, m22_adc_policy_on_fault(&policy));
  TEST_ASSERT_EQUAL_UINT8(2u, policy.faults);
  TEST_ASSERT_TRUE(policy.latched);

  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      history_tick(&history, &power, false, scan2_fault_at, true));
  TEST_ASSERT_EQUAL_INT(
      M22_OFF,
      history_tick(&history, &power, false,
                   scan2_fault_at + M22_DISCHARGE_MS, true));
  TEST_ASSERT_FALSE(history.right_en);
  TEST_ASSERT_FALSE(history.left_en);

  TEST_ASSERT_EQUAL_UINT8(8u, history.count);
  assert_pin_event(&history, 0u, power_up_at, M22_PIN_RIGHT_EN, true);
  assert_pin_event(&history, 1u, power_up_at + M22_STAGGER_MS,
                   M22_PIN_LEFT_EN, true);
  assert_pin_event(&history, 2u, scan1_fault_at, M22_PIN_LEFT_EN, false);
  assert_pin_event(&history, 3u, scan1_fault_at + M22_DISCHARGE_MS,
                   M22_PIN_RIGHT_EN, false);
  assert_pin_event(&history, 4u, retry_at, M22_PIN_RIGHT_EN, true);
  assert_pin_event(&history, 5u, retry_at + M22_STAGGER_MS,
                   M22_PIN_LEFT_EN, true);
  assert_pin_event(&history, 6u, scan2_fault_at, M22_PIN_LEFT_EN, false);
  assert_pin_event(&history, 7u, scan2_fault_at + M22_DISCHARGE_MS,
                   M22_PIN_RIGHT_EN, false);

  TEST_ASSERT_TRUE(history.events[3].at - history.events[2].at >=
                   M22_DISCHARGE_MS);
  TEST_ASSERT_EQUAL_UINT32(M22_ADC_RETRY_DELAY_MS,
                           history.events[4].at - scan1_fault_at);
  TEST_ASSERT_TRUE(history.events[5].at - history.events[4].at >=
                   M22_STAGGER_MS);
  TEST_ASSERT_TRUE(history.events[7].at - history.events[6].at >=
                   M22_DISCHARGE_MS);
}

void test_m22_gpio_history_usb_abort_resume_restarts_right_first(void) {
  m22_power power = {.state = M22_OFF,
                     .since = 0u,
                     .resume_pending = false};
  m22_adc_policy policy = {.faults = 0u, .latched = false};
  m22_gpio_history history = {0};
  const uint32_t power_up_at = 2000u;

  TEST_ASSERT_EQUAL_INT(
      M22_RIGHT,
      history_tick(&history, &power, true, power_up_at, true));
  TEST_ASSERT_EQUAL_INT(
      M22_BOTH,
      history_tick(&history, &power, true,
                   power_up_at + M22_STAGGER_MS, true));
  const uint32_t ready_at = power_up_at + (2u * M22_STAGGER_MS);
  TEST_ASSERT_EQUAL_INT(
      M22_READY, history_tick(&history, &power, true, ready_at, true));

  const uint32_t scan_start = ready_at;
  const uint32_t abort_at = ready_at + 10u;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_USB_ABORT,
      m22_wait_decide(true, false, false, abort_at, scan_start,
                      M22_ADC_SCAN2_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_UINT8(0u, policy.faults);
  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE, history_tick(&history, &power, false, abort_at, false));
  TEST_ASSERT_EQUAL_UINT8(3u, history.count);
  TEST_ASSERT_TRUE(history.right_en);
  TEST_ASSERT_FALSE(history.left_en);

  const uint32_t abort_in_discharge_at = abort_at + 1u;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_USB_ABORT,
      m22_wait_decide(true, false, false, abort_in_discharge_at, scan_start,
                      M22_ADC_SCAN2_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_UINT8(0u, policy.faults);
  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      history_tick(&history, &power, false, abort_in_discharge_at, false));
  TEST_ASSERT_EQUAL_UINT8(3u, history.count);

  const uint32_t resume_at = abort_at + 2u;
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_DONE,
      m22_wait_decide(true, false, true, resume_at, scan_start,
                      M22_ADC_SCAN2_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      history_tick(&history, &power, true, resume_at, false));
  TEST_ASSERT_TRUE(power.resume_pending);
  TEST_ASSERT_TRUE(history.right_en);
  TEST_ASSERT_FALSE(history.left_en);
  TEST_ASSERT_EQUAL_UINT8(3u, history.count);

  const uint32_t off_at = resume_at + 1u;
  TEST_ASSERT_EQUAL_INT(
      M22_OFF, history_tick(&history, &power, true, off_at, true));
  TEST_ASSERT_FALSE(history.right_en);
  TEST_ASSERT_FALSE(history.left_en);

  const uint32_t restart_at = off_at + 1u;
  TEST_ASSERT_EQUAL_INT(
      M22_RIGHT, history_tick(&history, &power, true, restart_at, true));
  TEST_ASSERT_FALSE(power.resume_pending);
  TEST_ASSERT_TRUE(history.right_en);
  TEST_ASSERT_FALSE(history.left_en);

  const uint32_t left_on_at = restart_at + M22_STAGGER_MS;
  TEST_ASSERT_EQUAL_INT(
      M22_BOTH, history_tick(&history, &power, true, left_on_at, true));
  TEST_ASSERT_TRUE(history.right_en);
  TEST_ASSERT_TRUE(history.left_en);

  TEST_ASSERT_EQUAL_UINT8(6u, history.count);
  assert_pin_event(&history, 0u, power_up_at, M22_PIN_RIGHT_EN, true);
  assert_pin_event(&history, 1u, power_up_at + M22_STAGGER_MS,
                   M22_PIN_LEFT_EN, true);
  assert_pin_event(&history, 2u, abort_at, M22_PIN_LEFT_EN, false);
  assert_pin_event(&history, 3u, off_at, M22_PIN_RIGHT_EN, false);
  assert_pin_event(&history, 4u, restart_at, M22_PIN_RIGHT_EN, true);
  assert_pin_event(&history, 5u, left_on_at, M22_PIN_LEFT_EN, true);

  TEST_ASSERT_TRUE(history.events[3].at - history.events[2].at >=
                   M22_DISCHARGE_MS);
  TEST_ASSERT_TRUE(history.events[4].at < history.events[5].at);
  TEST_ASSERT_TRUE(history.events[5].at - history.events[4].at >=
                   M22_STAGGER_MS);
}

void test_m22_rgb_wait_decisions(void) {
  const uint32_t start = 3000u;
  bool rgb_busy = true;
  const bool rgb_pending_frame = true;

  TEST_ASSERT_EQUAL_UINT32(5u, M22_RGB_DMA_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true,
                      start + M22_RGB_DMA_TIMEOUT_MS - 1u, start,
                      M22_RGB_DMA_TIMEOUT_MS));
  const enum m22_wait_result pending_frame_result =
      m22_wait_decide(false, false, true,
                      start + M22_RGB_DMA_TIMEOUT_MS, start,
                      M22_RGB_DMA_TIMEOUT_MS);
  TEST_ASSERT_TRUE(rgb_pending_frame);
  TEST_ASSERT_TRUE(rgb_busy);
  TEST_ASSERT_EQUAL_INT(M22_WAIT_TIMEOUT, pending_frame_result);
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_ERROR,
      m22_wait_decide(false, true, true, start + 2u, start,
                      M22_RGB_DMA_TIMEOUT_MS));

  rgb_busy = false;
  const enum m22_wait_result cleared_result =
      m22_wait_decide(!rgb_busy, false, true, start + 3u, start,
                      M22_RGB_DMA_TIMEOUT_MS);
  TEST_ASSERT_EQUAL_INT(M22_WAIT_DONE, cleared_result);
  TEST_ASSERT_TRUE(cleared_result != M22_WAIT_PENDING);
  TEST_ASSERT_FALSE(rgb_busy);
}

void test_m22_rgb_off_deadline_and_adc_fault_during_suspend(void) {
  m22_power power = {.state = M22_OFF,
                     .since = 0u,
                     .resume_pending = false};
  m22_adc_policy policy = {.faults = 0u, .latched = false};
  m22_off_deadline off_deadline = {.active = false, .since = 0u};

  TEST_ASSERT_EQUAL_INT(M22_RIGHT, m22_tick(&power, true, 100u, true));
  TEST_ASSERT_EQUAL_INT(M22_BOTH, m22_tick(&power, true, 110u, true));
  TEST_ASSERT_EQUAL_INT(M22_READY, m22_tick(&power, true, 120u, true));

  const uint32_t adc_start = 180u;
  const uint32_t rgb_start = 195u;
  const uint32_t suspend_at = 200u;

  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true, suspend_at - 1u, adc_start,
                      M22_ADC_SCAN1_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_TIMEOUT,
      m22_wait_decide(false, false, true, suspend_at, adc_start,
                      M22_ADC_SCAN1_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_INT(M22_ADC_RETRY, m22_adc_policy_on_fault(&policy));

  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_PENDING,
      m22_wait_decide(false, false, true, suspend_at - 1u, rgb_start,
                      M22_RGB_DMA_TIMEOUT_MS));
  TEST_ASSERT_EQUAL_INT(
      M22_WAIT_TIMEOUT,
      m22_wait_decide(false, false, true, suspend_at, rgb_start,
                      M22_RGB_DMA_TIMEOUT_MS));

  TEST_ASSERT_EQUAL_INT(M22_DISCHARGE,
                        m22_tick(&power, false, suspend_at, false));
  m22_off_deadline_start(&off_deadline, suspend_at);

  const uint32_t discharge_ready_at = suspend_at + M22_DISCHARGE_MS;
  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      m22_tick(&power, false, discharge_ready_at,
               m22_off_deadline_expired(&off_deadline, discharge_ready_at)));
  TEST_ASSERT_TRUE((uint32_t)(power.since + M22_DISCHARGE_MS) <=
                   discharge_ready_at);

  const uint32_t before_off_deadline =
      suspend_at + M22_RGB_OFF_TIMEOUT_MS - 1u;
  TEST_ASSERT_FALSE(
      m22_off_deadline_expired(&off_deadline, before_off_deadline));
  TEST_ASSERT_EQUAL_INT(
      M22_DISCHARGE,
      m22_tick(&power, false, before_off_deadline,
               m22_off_deadline_expired(&off_deadline,
                                        before_off_deadline)));

  const uint32_t off_deadline_at = suspend_at + M22_RGB_OFF_TIMEOUT_MS;
  TEST_ASSERT_TRUE(
      m22_off_deadline_expired(&off_deadline, off_deadline_at));
  TEST_ASSERT_EQUAL_INT(
      M22_OFF,
      m22_tick(&power, false, off_deadline_at,
               m22_off_deadline_expired(&off_deadline, off_deadline_at)));
}

void test_m22_diagnostics_record_and_confirm_off(void) {
  m22_diagnostics diag = {.adc_fault_count = 0u,
                          .rgb_fault_count = 0u,
                          .last_stage = M22_FAULT_NONE,
                          .last_result = 0u,
                          .rgb_off_unconfirmed = false};

  m22_diag_record_adc(&diag, M22_FAULT_ADC_SCAN2, M22_WAIT_TIMEOUT);
  TEST_ASSERT_EQUAL_UINT32(1u, diag.adc_fault_count);
  TEST_ASSERT_EQUAL_UINT32(0u, diag.rgb_fault_count);
  TEST_ASSERT_EQUAL_UINT8(M22_FAULT_ADC_SCAN2, diag.last_stage);
  TEST_ASSERT_EQUAL_UINT8(M22_WAIT_TIMEOUT, diag.last_result);
  TEST_ASSERT_FALSE(diag.rgb_off_unconfirmed);

  m22_diag_record_rgb(&diag, M22_FAULT_RGB_DMA, M22_WAIT_ERROR);
  TEST_ASSERT_EQUAL_UINT32(1u, diag.adc_fault_count);
  TEST_ASSERT_EQUAL_UINT32(1u, diag.rgb_fault_count);
  TEST_ASSERT_EQUAL_UINT8(M22_FAULT_RGB_DMA, diag.last_stage);
  TEST_ASSERT_EQUAL_UINT8(M22_WAIT_ERROR, diag.last_result);
  TEST_ASSERT_FALSE(diag.rgb_off_unconfirmed);

  m22_diag_record_rgb(&diag, M22_FAULT_RGB_OFF, M22_WAIT_TIMEOUT);
  TEST_ASSERT_EQUAL_UINT32(2u, diag.rgb_fault_count);
  TEST_ASSERT_EQUAL_UINT8(M22_FAULT_RGB_OFF, diag.last_stage);
  TEST_ASSERT_EQUAL_UINT8(M22_WAIT_TIMEOUT, diag.last_result);
  TEST_ASSERT_TRUE(diag.rgb_off_unconfirmed);

  m22_diag_rgb_off_confirmed(&diag);
  TEST_ASSERT_FALSE(diag.rgb_off_unconfirmed);
  TEST_ASSERT_EQUAL_UINT32(2u, diag.rgb_fault_count);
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
  RUN_TEST(test_m22_wait_decide_priorities);
  RUN_TEST(test_m22_wait_decide_wraparound);
  RUN_TEST(test_m22_adc_wait_points_timeout_and_complete);
  RUN_TEST(test_m22_adc_retry_policy);
  RUN_TEST(test_m22_off_deadline_behavior_and_wraparound);
  RUN_TEST(test_m22_gpio_history_power_retry_and_latch);
  RUN_TEST(test_m22_gpio_history_usb_abort_resume_restarts_right_first);
  RUN_TEST(test_m22_rgb_wait_decisions);
  RUN_TEST(test_m22_rgb_off_deadline_and_adc_fault_during_suspend);
  RUN_TEST(test_m22_diagnostics_record_and_confirm_off);
  UNITY_END();
  return 0;
}
