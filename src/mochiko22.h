/*
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program. If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define M22_STAGGER_MS 10u
#define M22_DISCHARGE_MS 2u
#define M22_LED_SUM_LIMIT 1020u
#define M22_ADC_CAL_PREP_TIMEOUT_MS 10u
#define M22_ADC_CAL_TIMEOUT_MS 10u
#define M22_ADC_SCAN1_TIMEOUT_MS 20u
#define M22_ADC_SCAN2_TIMEOUT_MS 20u
#define M22_RGB_DMA_TIMEOUT_MS 5u
#define M22_RGB_OFF_TIMEOUT_MS 10u
#define M22_ADC_RETRY_DELAY_MS 100u

enum m22_stage {
  M22_OFF = 0,
  M22_RIGHT,
  M22_BOTH,
  M22_READY,
  M22_DISCHARGE,
};

typedef struct {
  enum m22_stage state;
  uint32_t since;
  bool resume_pending;
} m22_power;

static inline enum m22_stage m22_tick(m22_power *power, bool allowed,
                                      uint32_t now, bool stop_ready) {
  switch (power->state) {
  case M22_OFF:
    power->resume_pending = false;
    if (allowed) {
      power->state = M22_RIGHT;
      power->since = now;
    }
    break;
  case M22_RIGHT:
    if (!allowed) {
      power->state = M22_OFF;
    } else if ((uint32_t)(now - power->since) >= M22_STAGGER_MS) {
      power->state = M22_BOTH;
      power->since = now;
    }
    break;
  case M22_BOTH:
    if (!allowed) {
      power->state = M22_DISCHARGE;
      power->since = now;
    } else if ((uint32_t)(now - power->since) >= M22_STAGGER_MS) {
      power->state = M22_READY;
    }
    break;
  case M22_READY:
    if (!allowed) {
      power->state = M22_DISCHARGE;
      power->since = now;
    }
    break;
  case M22_DISCHARGE:
    if (allowed) {
      power->resume_pending = true;
    }
    if (((uint32_t)(now - power->since) >= M22_DISCHARGE_MS) &&
        stop_ready) {
      power->state = M22_OFF;
    }
    break;
  default:
    break;
  }

  return power->state;
}

static inline void m22_limit(uint8_t *data, uint16_t count) {
  uint32_t sum = 0u;

  for (uint16_t index = 0u; index < count; ++index) {
    sum += data[index];
  }

  if (sum <= M22_LED_SUM_LIMIT) {
    return;
  }

  for (uint16_t index = 0u; index < count; ++index) {
    data[index] =
        (uint8_t)(((uint32_t)data[index] * M22_LED_SUM_LIMIT) / sum);
  }
}

enum m22_wait_result {
  M22_WAIT_PENDING = 0,
  M22_WAIT_DONE,
  M22_WAIT_TIMEOUT,
  M22_WAIT_USB_ABORT,
  M22_WAIT_ERROR,
};

static inline enum m22_wait_result
m22_wait_decide(bool done, bool error, bool allowed, uint32_t now,
                uint32_t start, uint32_t timeout_ms) {
  if (!allowed) {
    return M22_WAIT_USB_ABORT;
  }
  if (error) {
    return M22_WAIT_ERROR;
  }
  if (done) {
    return M22_WAIT_DONE;
  }
  if ((uint32_t)(now - start) >= timeout_ms) {
    return M22_WAIT_TIMEOUT;
  }
  return M22_WAIT_PENDING;
}

typedef struct {
  uint8_t faults;
  bool latched;
} m22_adc_policy;

enum m22_adc_action {
  M22_ADC_RETRY = 0,
  M22_ADC_LATCHED,
};

static inline void m22_adc_policy_reset(m22_adc_policy *policy) {
  policy->faults = 0u;
  policy->latched = false;
}

static inline enum m22_adc_action
m22_adc_policy_on_fault(m22_adc_policy *policy) {
  policy->faults = (uint8_t)(policy->faults + 1u);
  if (policy->latched || policy->faults >= 2u) {
    policy->latched = true;
    return M22_ADC_LATCHED;
  }
  return M22_ADC_RETRY;
}

static inline void m22_adc_policy_on_success(m22_adc_policy *policy) {
  policy->faults = 0u;
  policy->latched = false;
}

typedef struct {
  bool active;
  uint32_t since;
} m22_off_deadline;

static inline void m22_off_deadline_start(m22_off_deadline *deadline,
                                          uint32_t now) {
  if (!deadline->active) {
    deadline->active = true;
    deadline->since = now;
  }
}

static inline bool m22_off_deadline_expired(const m22_off_deadline *deadline,
                                            uint32_t now) {
  return deadline->active &&
         (uint32_t)(now - deadline->since) >= M22_RGB_OFF_TIMEOUT_MS;
}

static inline void m22_off_deadline_clear(m22_off_deadline *deadline) {
  deadline->active = false;
}

enum m22_fault_stage {
  M22_FAULT_NONE = 0,
  M22_FAULT_ADC_CAL_PREP,
  M22_FAULT_ADC_CAL,
  M22_FAULT_ADC_SCAN1,
  M22_FAULT_ADC_SCAN2,
  M22_FAULT_RGB_DMA,
  M22_FAULT_RGB_OFF,
};

typedef struct {
  uint32_t adc_fault_count;
  uint32_t rgb_fault_count;
  uint8_t last_stage;
  uint8_t last_result;
  bool rgb_off_unconfirmed;
} m22_diagnostics;

static inline void m22_diag_record_adc(m22_diagnostics *diag,
                                       enum m22_fault_stage stage,
                                       uint8_t result) {
  diag->adc_fault_count++;
  diag->last_stage = (uint8_t)stage;
  diag->last_result = result;
}

static inline void m22_diag_record_rgb(m22_diagnostics *diag,
                                       enum m22_fault_stage stage,
                                       uint8_t result) {
  diag->rgb_fault_count++;
  diag->last_stage = (uint8_t)stage;
  diag->last_result = result;
  if (stage == M22_FAULT_RGB_OFF) {
    diag->rgb_off_unconfirmed = true;
  }
}

static inline void m22_diag_rgb_off_confirmed(m22_diagnostics *diag) {
  diag->rgb_off_unconfirmed = false;
}
