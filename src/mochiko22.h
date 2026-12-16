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
