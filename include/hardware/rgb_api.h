#pragma once

#include "common.h"

#if defined(RGB_ENABLED)

void rgb_driver_init(void);
void rgb_driver_task(void);
void rgb_driver_write(const uint8_t *grb_data, uint16_t byte_count);
bool rgb_driver_is_busy(void);

#endif

#if defined(MOCHIKO_R22) && defined(RGB_ENABLED)
void rgb_driver_m22_abort(void);
void rgb_driver_m22_abort_off_timeout(void);
void rgb_driver_m22_recover(void);
bool rgb_driver_m22_suppressed(void);
#endif
