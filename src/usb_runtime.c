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

#include "usb_runtime.h"

#include "hardware/board_api.h"
#include "hardware/timer_api.h"
#include "hid.h"
#include "mux_diag1.h"
#include "tusb.h"
#include "xinput.h"

#define USB_RESUME_RECOVERY_THRESHOLD_MS 5000u
#define USB_RESUME_RECOVERY_DISCONNECT_MS 20u

typedef struct {
  bool suspend_observed;
  bool recovery_attempted;
  bool reconnect_pending;
  bool disconnected;
  uint32_t suspend_start_ms;
  uint32_t disconnect_start_ms;
} usb_runtime_state_t;

static usb_runtime_state_t usb_runtime_state;

static void usb_runtime_resync(void) {
  hid_clear_runtime_state();
  xinput_reset_runtime_state();
}

static void usb_runtime_schedule_reconnect_if_needed(void) {
  if (usb_runtime_state.suspend_observed &&
      !usb_runtime_state.recovery_attempted &&
      timer_elapsed(usb_runtime_state.suspend_start_ms) >=
          USB_RESUME_RECOVERY_THRESHOLD_MS) {
    usb_runtime_state.reconnect_pending = true;
    usb_runtime_state.recovery_attempted = true;
  }
}

void usb_runtime_init(void) {
  usb_runtime_state.suspend_observed = false;
  usb_runtime_state.recovery_attempted = false;
  usb_runtime_state.reconnect_pending = false;
  usb_runtime_state.disconnected = false;
}

void usb_runtime_task(void) {
  usb_runtime_schedule_reconnect_if_needed();

  if (usb_runtime_state.suspend_observed && !tud_suspended()) {
    // Some hosts/controllers resume the bus without surfacing TinyUSB's
    // resume callback reliably. Polling the suspended flag lets us recover
    // long-suspend reconnects even when tud_resume_cb() is skipped.
    usb_runtime_resume();
  }

  if (usb_runtime_state.reconnect_pending) {
    usb_runtime_state.reconnect_pending = false;
    usb_runtime_state.disconnected = true;
    usb_runtime_state.disconnect_start_ms = timer_read();

    usb_runtime_resync();
    (void)tud_disconnect();
    return;
  }

  if (!usb_runtime_state.disconnected) {
    return;
  }

  if (timer_elapsed(usb_runtime_state.disconnect_start_ms) <
      USB_RESUME_RECOVERY_DISCONNECT_MS) {
    return;
  }

  usb_runtime_state.disconnected = false;
  (void)tud_connect();
}

void usb_runtime_mount(void) {
#if HMK_MUX_DMA_USB_DIAG
  // Diag1: record the main-loop mount notification time
  // (distinct from bus ENUMDNE/USBRST).  Callback processing
  // below is unchanged.
  mux_diag1_note_transition(MUX_DIAG1_TRANSITION_MOUNT,
                            board_cycle_count(), timer_read(), true);
#endif
  usb_runtime_init();
  usb_runtime_resync();
}

void usb_runtime_suspend(void) {
#if HMK_MUX_DMA_USB_DIAG
  mux_diag1_note_transition(MUX_DIAG1_TRANSITION_SUSPEND,
                            board_cycle_count(), timer_read(), true);
#endif
  usb_runtime_state.suspend_observed = true;
  usb_runtime_state.recovery_attempted = false;
  usb_runtime_state.suspend_start_ms = timer_read();
}

void usb_runtime_resume(void) {
#if HMK_MUX_DMA_USB_DIAG
  mux_diag1_note_transition(MUX_DIAG1_TRANSITION_RESUME,
                            board_cycle_count(), timer_read(), true);
#endif
  usb_runtime_schedule_reconnect_if_needed();

  usb_runtime_state.suspend_observed = false;
  if (!usb_runtime_state.reconnect_pending) {
    usb_runtime_resync();
  }
}

bool usb_runtime_is_suspended(void) {
  return usb_runtime_state.suspend_observed || tud_suspended();
}

//--------------------------------------------------------------------+
// TinyUSB Callbacks
//--------------------------------------------------------------------+

void tud_mount_cb(void) { usb_runtime_mount(); }

void tud_suspend_cb(bool remote_wakeup_en) {
  (void)remote_wakeup_en;

  // Avoid controller-specific link changes inside the suspend callback itself.
  // We only record timing here and defer any recovery action until resume/task.
  usb_runtime_suspend();
}

void tud_resume_cb(void) { usb_runtime_resume(); }
