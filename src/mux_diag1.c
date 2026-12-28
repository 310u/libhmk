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

#include "mux_diag1.h"

#include <stddef.h>
#include <string.h>

// D01 only: in every other build this translation unit is
// empty, so normal C1 / C0 / C1-P / onestep / other boards
// carry no Diag1 sampling, aggregation or buffers.
#if HMK_MUX_DMA_USB_DIAG

typedef struct {
  uint32_t hs_count;
  uint32_t wkup_count;
  uint32_t total_count;
  uint32_t max_cycles;
  uint32_t max_irq_id;
  uint32_t max_pending;
  uint32_t max_gintsts;
  uint64_t cumulative_cycles;
  uint32_t band_count;
  uint32_t cause_count[MUX_DIAG1_CAUSE_COUNT];
  uint32_t first_usbrst_seq;
  uint32_t first_usbrst_cycle;
  uint32_t first_usbrst_ms;
  uint32_t first_enumdne_seq;
  uint32_t first_enumdne_cycle;
  uint32_t first_enumdne_ms;
  uint32_t gint_not_acquired_count;
  uint32_t dma1_active_count;
  uint32_t retto_base_count;
  // F1 occupied/log aggregates (u2-u0 / u2-u1); events with
  // no acquired u2 contribute to neither.
  uint32_t occupied_max_cycles;
  uint32_t log_max_cycles;
  uint64_t occupied_cumulative_cycles;
  uint64_t log_cumulative_cycles;
} mux_diag1_usb_totals_t;

typedef struct {
  uint32_t type;
  uint32_t cycle;
  uint32_t ms;
  uint32_t valid_flags;
} mux_diag1_transition_t;

typedef struct {
  mux_diag1_usb_entry_t entry;
  uint32_t overlap_t0; // handler
  uint32_t overlap_total;
  uint32_t overlap_t0_occupied;
} mux_diag1_evidence_usb_t;

// F4 stored C1 generation configuration (copied at start).
typedef struct {
  bool present;
  uint32_t start_serial;
  uint32_t reset_id;
  uint32_t start_cycle;
  uint32_t start_ms;
  bool ms_valid;
  mux_diag1_config_t config;
} mux_diag1_c1_config_snapshot_t;

// Fix4 raw candidate: fixed-length, self-contained (input,
// generation config copy, captured USB range metadata).
// Raw record is 416 B (input 324 B + 23 words); worst ISR
// copy is input 324 B + 16 USB entries x 40 B = 964 B.
typedef struct {
  mux_diag1_adc_input_t input;
  uint32_t adc_seq;
  uint32_t reason_mask;
  uint32_t usb_first_seq;
  uint32_t usb_latest_seq;
  uint32_t usb_captured_count;
  uint32_t missing;
  uint32_t packed; // bit0 generation_mismatch, bit1 pool_incomplete,
                   // bit2 prev_good_incl_valid, bit3 config_present,
                   // bit4 config_clock_valid, bit5 usb_prio_mismatch,
                   // bit6 priority_consistent, bit7 timing_invalid
                   // (core/post_core/inclusive >= half range; set
                   // in finish, still published READY)
  uint32_t core_cycles;
  uint32_t post_core_cycles;
  uint32_t inclusive_cycles;
  uint32_t capture_cycles;
  uint32_t prev_good_inclusive_cycles;
  uint32_t c1_config_start_cycle;
  uint32_t c1_period_n;
  uint32_t c1_compare_k;
  uint32_t c1_requested_delay_us;
  uint32_t c1_hclk_hz;
  uint32_t c1_pclk1_hz;
  uint32_t c1_pclk2_hz;
  uint32_t c1_tmr2_hz;
  uint32_t c1_adc_hz;
  uint32_t route;
  uint32_t enqueue_cycle;
  volatile uint32_t state; // 0 free, 1 filling, 2 ready, 3 processing
} mux_diag1_raw_t;
#define MUX_DIAG1_RAW_FREE 0u
#define MUX_DIAG1_RAW_FILLING 1u
#define MUX_DIAG1_RAW_READY 2u
#define MUX_DIAG1_RAW_PROCESSING 3u

// Fix6 F6-4 per-path aggregates + same-event records.
// Fix7 F7-2: occurrence count is separate from each
// timing validity; a max value and its seq are pair-valid
// (bool flags, so a valid 0 at seq 0 and count rollover
// both keep validity).  Invalid times never enter a max
// or the over-period count.
typedef struct {
  uint32_t count;
  uint32_t max_inclusive;
  uint32_t max_inclusive_seq;
  bool max_inclusive_valid;
  uint32_t inclusive_valid_count;
  uint32_t inclusive_invalid_count;
  uint32_t max_capture;
  uint32_t max_capture_seq;
  bool max_capture_valid;
  uint32_t capture_valid_count;
  uint32_t capture_invalid_count;
  uint32_t over_count;
} mux_diag1_path_agg_t;
typedef struct {
  bool valid; // occurrence identity present
  bool timing_valid;
  bool capture_valid;
  uint32_t start_serial;
  uint32_t reset_id;
  uint32_t adc_seq;
  uint32_t path;
  uint32_t reason_mask;
  uint32_t disposition;
  uint32_t t0_cycles;
  uint32_t core_cycles;
  uint32_t capture_cycles;
  uint32_t post_core_cycles;
  uint32_t inclusive_cycles;
  uint32_t next_entry_interval;
  uint32_t next_state;
  uint32_t entry_cycle;
} mux_diag1_event_t;

#if HMK_MUX_DIAG1_POST_A2
// Fix7 F7-5 post-a2 aggregates + same-event records.
// Elapsed a3-a2 / a3-a0 may include higher-priority
// interrupt interruption; it is not ADC instruction cost.
typedef struct {
  uint32_t count;
  uint32_t invalid_count;
  uint32_t missing_count;
  uint32_t over_period_count; // entry_to_a3 >= period
  uint32_t max_post_a2;
  uint32_t max_post_a2_seq;
  bool max_post_a2_valid;
  uint32_t max_entry_to_a3;
  uint32_t max_entry_to_a3_seq;
  bool max_entry_to_a3_valid;
} mux_diag1_post_agg_t;
typedef struct {
  bool valid;
  uint32_t reset_id;
  uint32_t start_serial;
  uint32_t adc_seq;
  uint32_t inclusive_cycles;
  uint32_t post_a2_cycles;
  uint32_t entry_to_a3_cycles;
  uint32_t remaining_signed; // period - entry_to_a3, as u32
  uint32_t next_entry_interval;
  bool next_entry_valid;
  uint32_t entry_cycle; // internal, for next-entry closing
} mux_diag1_post_record_t;
typedef struct {
  bool valid;
  uint32_t reset_id;
  uint32_t start_serial;
  uint32_t adc_seq;
  uint32_t path;
  uint32_t entry_cycle;
  uint32_t a2_cycle;
  uint32_t inclusive_cycles;
  bool timing_valid;
  uint32_t generation; // RESET generation at stash time
} mux_diag1_post_pending_t;
#endif

typedef struct {
  // Writer sequence counters: usb_seq is touched only by the
  // USB handlers, adc_seq only by the ADC ISR finalize.  They
  // are deliberately separate (no shared non-nesting counter).
  volatile uint32_t usb_seq;
  volatile uint32_t adc_seq;

  // USB ring (USB writer, ADC + snapshot readers).
  // Fix5: published sequence (1..UINT32_MAX, then 1; 0 is
  // reserved unpublished) is separate from the physical
  // write position.  usb_write_pos is the USB writer's
  // monotonic next slot index; usb_pub_pos is the
  // release-published count of published events, read by
  // the ADC side as a consistent (pub_pos, latest_seq)
  // pair under the usb_seq odd/even bracket.
  mux_diag1_usb_entry_t ring[MUX_DIAG1_RING_ENTRIES];
  uint32_t usb_next_seq; // USB writer only; 0 = none yet
  uint32_t usb_write_pos; // USB writer only
  volatile uint32_t usb_pub_pos;
  volatile uint32_t usb_latest_seq;
  mux_diag1_usb_totals_t usb_totals;
  mux_diag1_usb_totals_t usb_totals_c1;
  uint32_t usb_log_max_cycles;
  mux_diag1_c1_config_snapshot_t c1_config;

  // Board / timebase.
  bool board_init_done;
  bool otghs_clock_enabled;
  bool gint_read_enabled;
  uint32_t crm_ahben1;
  uint32_t crm_apb2en;
  uint32_t boot_cycle;

  // usb_runtime transitions (main-loop writer).
  mux_diag1_transition_t transitions[MUX_DIAG1_TRANSITION_ENTRIES];
  uint32_t transition_total;
  uint32_t mount_count;
  uint32_t suspend_count;
  uint32_t resume_count;
  uint32_t first_mount_cycle;
  uint32_t first_mount_ms;
  bool first_mount_before_diag_init;
  bool first_mount_time_valid;

  // C1 observation period (main-loop writer, USB reader for
  // the during-C1 gate).
  volatile bool c1_active;
  uint32_t c1_start_count;
  uint32_t c1_end_count;
  uint32_t c1_start_cycle;
  uint32_t c1_start_ms;
  bool c1_start_ms_valid;
  uint32_t c1_latest_start_cycle;
  uint32_t c1_latest_start_ms;
  bool c1_latest_start_ms_valid;
  uint32_t c1_end_cycle;
  uint32_t c1_end_ms;
  bool c1_end_ms_valid;
  uint32_t c1_end_reason;

  // NVIC snapshot (main-loop writer, once).
  bool nvic_taken;
  bool priority_consistent_cached; // Fix6: computed once
  mux_diag1_nvic_snapshot_t nvic;
  uint32_t nvic_unexpected_mask;

  // ADC correlation aggregates (ADC writer).
  uint32_t adc_isr_count;
  uint32_t usb_events_overlapping;
  uint32_t adc_isr_with_usb;
  uint32_t adc_isr_unknown;
  uint32_t missing_event_count;
  uint32_t incomplete_event_count;
  uint32_t generation_mismatch_count;
  uint32_t ring_overwrite_count;
  uint32_t read_race_count;
  uint64_t total_overlap_cycles;
  uint64_t unclassified_cycles;
  uint32_t segment_event_count[MUX_DIAG1_SEG_COUNT];
  uint32_t segment_isr_count[MUX_DIAG1_SEG_COUNT];
  uint64_t segment_overlap_cycles[MUX_DIAG1_SEG_COUNT];
  uint32_t t0_group_count[3]; // usb / no_usb / unknown
  uint64_t t0_group_total[3];
  uint32_t t0_group_max[3];
  uint32_t t0_group_over[3];
  uint32_t t0_over_count;
  uint32_t consumed_seq; // last consumed published seq (report)
  uint32_t consumed_pos; // ADC writer; published-count consumed
  bool adc_started;
  uint32_t last_start_serial;
  uint32_t last_reset_id;
  bool generation_break_pending;
  uint32_t last_adc_exit_cycle;
  uint32_t last_adc_uptime_ms;
  bool last_adc_uptime_valid;
  uint32_t adc_finalize_max_cycles;
  uint32_t adc_finalize_last_cycles;
  bool adc_finalize_measured;
  // F5 / F3 aggregates.
  uint32_t contradiction_event_count;
  uint32_t contradiction_adc_isr_count;
  uint32_t t0_raw_overlap_isr_count;
  uint32_t t0_raw_overlap_event_count;
  uint32_t unresolved_deadline_next_start_count;
  uint32_t segment_unknown_count;
  uint32_t adc_timing_invalid_count;
  // F2 inclusive counters (same-ISR core/post_core).
  uint32_t adc_core_max_cycles;
  uint32_t adc_inclusive_max_cycles;
  uint32_t adc_inclusive_over_period_count;
  uint32_t adc_retry_count;
  uint32_t adc_retry_inclusive_max_cycles;
  uint32_t adc_retry_inclusive_over_period_count;
  uint32_t adc_inclusive_max_adc_seq;
  uint32_t adc_inclusive_max_core_cycles;
  uint32_t adc_inclusive_max_post_core_cycles;
  uint32_t adc_inclusive_max_route;
  uint32_t route_count[MUX_DIAG1_ROUTE_COUNT];
  uint32_t route_over_period_count[MUX_DIAG1_ROUTE_COUNT];
  uint32_t route_inclusive_max_cycles[MUX_DIAG1_ROUTE_COUNT];
  // Previous good ISR inclusive time (F2), generation-tagged;
  // fault ISRs never overwrite it.
  bool prev_good_inclusive_valid;
  uint32_t prev_good_inclusive_cycles;
  uint32_t prev_good_inclusive_start_serial;
  uint32_t prev_good_inclusive_reset_id;

  // Evidence blocks as wire field tables (ADC writer).
  uint32_t evidence[MUX_DIAG1_EVIDENCE_COUNT]
                   [MUX_DIAG1_EVIDENCE_BLOCK_FIELDS];
  bool evidence_valid[MUX_DIAG1_EVIDENCE_COUNT];
  uint32_t evidence_t0[MUX_DIAG1_EVIDENCE_COUNT];

  // Correlation scratch (ADC ISR only; USB handlers never
  // call the overlap/finalize code, and the DMA ISR cannot
  // re-enter itself).  Static storage keeps the ISR stack
  // frame inside the 320-byte budget instead of holding the
  // interval arrays on the stack.
  mux_diag1_interval_t overlap_clipped[16];
  mux_diag1_interval_t overlap_pieces[16 * MUX_DIAG1_SEG_COUNT];
  mux_diag1_interval_t overlap_seg_pieces[16];
  mux_diag1_interval_t finalize_segments[MUX_DIAG1_SEG_INTERVAL_MAX];
  mux_diag1_interval_t finalize_usb[MUX_DIAG1_RING_ENTRIES];
  mux_diag1_interval_t finalize_usb_occupied[MUX_DIAG1_RING_ENTRIES];
  mux_diag1_evidence_usb_t
      finalize_evidence[MUX_DIAG1_EVIDENCE_USB_MAX];
  mux_diag1_overlap_result_t finalize_overlap;
  mux_diag1_overlap_result_t finalize_occupied_overlap;
  mux_diag1_overlap_result_t finalize_one_overlap;

  // Fix4 deferred queue (ADC producer, main-loop consumer).
  mux_diag1_raw_t queue[MUX_DIAG1_QUEUE_ENTRIES];
  mux_diag1_usb_entry_t usb_pool[MUX_DIAG1_USB_POOL_ENTRIES];
  // Fix5: monotonic ownership counters, atomic access only
  // (never mixed with plain async access).  Producer
  // acquire-loads tail/pool_tail; consumer release-stores
  // them last, after FREE + pool return.
  volatile uint32_t pool_head; // ADC writer
  volatile uint32_t pool_tail; // main writer
  volatile uint32_t queue_head; // ADC writer
  volatile uint32_t queue_tail; // main writer
  mux_diag1_raw_t dedicated_ht;
  mux_diag1_usb_entry_t dedicated_ht_usb[MUX_DIAG1_RING_ENTRIES];
  mux_diag1_raw_t dedicated_fault;
  mux_diag1_usb_entry_t dedicated_fault_usb[MUX_DIAG1_RING_ENTRIES];
  bool ht_claimed;
  bool fault_claimed;
  bool first_t0_over_claimed;
  bool first_deadline_claimed;
  uint32_t isr_max_t0_seen;
  // Fix5: USB-less comparison max, ADC-ISR single writer.
  // Valid only for the generation (start_serial/reset_id)
  // that captured it: a RESET-expired unprocessed candidate
  // must not suppress later candidates of a new generation
  // with an unsaved high value, while dedicated evidence
  // retention is unchanged.
  uint32_t isr_max_no_usb_fast_seen;
  uint32_t isr_max_no_usb_fast_start_serial;
  uint32_t isr_max_no_usb_fast_reset_id;
  bool isr_max_no_usb_fast_valid;
  uint32_t cutoff_start_seq;
  // Disposition counters (ISR writer).
  uint32_t disp_fast_no;
  uint32_t disp_prio_unknown;
  uint32_t disp_cutoff;
  uint32_t disp_dropped;
  uint32_t disp_enqueued;
  uint32_t pool_incomplete_count;
  uint32_t queue_max_depth;
  uint32_t capture_max_cycles;
  uint32_t capture_last_cycles;
  // Fast-path sub-aggregates (ISR writer; merged at assemble).
  uint32_t fast_no_total_lo;
  uint32_t fast_no_total_hi; // carry out of fast_no_total_lo
  uint32_t fast_no_max;
  uint32_t fast_no_over;
  uint32_t prio_unknown_total_lo;
  uint32_t prio_unknown_total_hi;
  uint32_t prio_unknown_max;
  uint32_t prio_unknown_over;
  // Deferred counters (main writer).
  volatile uint32_t deferred_seq;
  uint32_t deferred_processed;
  uint32_t deferred_expired;
  uint32_t deferred_calls;
  uint32_t deferred_budget_exhausted;
  uint32_t deferred_max_cycles;
  uint32_t deferred_last_cycles;
  uint64_t deferred_total_cycles;
  uint32_t deferred_max_residence_cycles;
  uint32_t deferred_max_residence_seq_diff;
  uint32_t processed_through_seq;
  // First-HT immediate section (ISR writer; class/deferred
  // fields completed by deferred, main writer).
  bool first_ht_valid;
  uint32_t first_ht_adc_seq;
  uint32_t first_ht_reset_id;
  uint32_t first_ht_start_serial;
  uint32_t first_ht_entry_cycle;
  uint32_t first_ht_first_t0_cycle;
  uint32_t first_ht_exit_cycle;
  uint32_t first_ht_t0_cycles;
  uint32_t first_ht_core_cycles;
  uint32_t first_ht_post_core_cycles;
  uint32_t first_ht_inclusive_cycles;
  uint32_t first_ht_outcome;
  uint32_t first_ht_route;
  uint32_t first_ht_reason_mask;
  uint32_t first_ht_capture_cycles;
  uint32_t first_ht_period_n;
  uint32_t first_ht_compare_k;
  uint32_t first_ht_requested_delay_us;
  uint32_t first_ht_prev_good_inclusive;
  bool first_ht_prev_good_valid;
  bool first_ht_timing_invalid;
  bool first_ht_processed;
  uint32_t first_ht_usb_class;
  uint32_t first_ht_deferred_cycles;
  // Evidence extension (deferred writer).
  uint32_t evidence_capture_cycles[MUX_DIAG1_EVIDENCE_COUNT];
  uint32_t evidence_deferred_cycles[MUX_DIAG1_EVIDENCE_COUNT];
  uint32_t evidence_reason_mask[MUX_DIAG1_EVIDENCE_COUNT];
  uint32_t evidence_usb_captured[MUX_DIAG1_EVIDENCE_COUNT];
  mux_diag1_adc_result_t last_deferred_result;

  // Fix6 F6-4 (ADC ISR writer, finish/finalize only).
  mux_diag1_path_agg_t path_agg[MUX_DIAG1_PATH_COUNT];
  mux_diag1_event_t events[MUX_DIAG1_EVENT_COUNT];
  // Fix7 dedicated occurrence slots + primary relation.
  mux_diag1_event_t occ_events[MUX_DIAG1_OCC_COUNT];
  mux_diag1_event_t last_normal;
  mux_diag1_event_t prev_event;
  bool primary_fixed;
  uint32_t primary_relation_state;
  uint32_t primary_relation_intervening;
  bool primary_relation_intervening_valid;
  uint32_t primary_relation_generation_change;
  bool primary_relation_generation_valid;
  mux_diag1_event_t primary_relation_prev;
  bool primary_relation_prev_valid;
  uint32_t restart_ht_replacements;
  bool ht_seen;
  uint32_t ht_last_start_serial;
  bool prev_adc_valid;
  uint32_t prev_adc_seq;
  uint32_t prev_adc_reset_id;
  uint32_t prev_adc_start_serial;
  uint32_t prev_adc_entry_cycle;
  uint32_t prev_next_seq;
  uint32_t prev_next_reset_id;
  uint32_t prev_next_start_serial;
  uint32_t prev_next_entry_cycle;
  uint32_t prev_next_interval;
  uint32_t prev_next_state;
  bool adc_inclusive_max_valid;
#if HMK_MUX_DIAG1_POST_A2
  // Fix7 F7-5 (ADC ISR writer; post_seq odd while the
  // separate post-a2 record is being written in
  // mux_diag1_post_a2_finish, so OP8 never freezes a
  // half-written aggregate).
  volatile uint32_t post_seq;
  uint32_t post_generation;
  mux_diag1_post_agg_t post_agg[MUX_DIAG1_PATH_COUNT];
  mux_diag1_post_record_t
      post_records[MUX_DIAG1_PATH_COUNT]
                  [MUX_DIAG1_POST_RECORD_COUNT];
  mux_diag1_post_pending_t post_pending;
  bool prev_post_valid;
  uint32_t prev_post_seq;
  uint32_t prev_post_path;
  uint32_t prev_post_entry_cycle;
#endif

  // OP8-committed snapshot (main-loop writer/reader).
  uint32_t snapshot_fields[MUX_DIAG1_FIELDS];
  uint32_t snapshot_id;
  uint32_t snapshot_reset_id;
  bool snapshot_valid;
} mux_diag1_state_t;

static mux_diag1_state_t diag1;
#if defined(MUX_DIAG1_TEST_HOOKS)
static mux_diag1_test_hook_fn mux_diag1_test_hook;
#define MUX_DIAG1_TEST_HOOK(point)                                     \
  do {                                                                 \
    if (mux_diag1_test_hook != NULL) {                                 \
      mux_diag1_test_hook(point);                                      \
    }                                                                  \
  } while (0)
#else
#define MUX_DIAG1_TEST_HOOK(point) ((void)0)
#endif

static uint32_t mux_diag1_load_acquire(volatile uint32_t *ptr) {
  return __atomic_load_n((uint32_t *)ptr, __ATOMIC_ACQUIRE);
}
static void mux_diag1_store_release(volatile uint32_t *ptr,
                                    uint32_t value) {
  __atomic_store_n((uint32_t *)ptr, value, __ATOMIC_RELEASE);
}

static void mux_diag1_usb_begin(void) {
  (void)__atomic_fetch_add((uint32_t *)&diag1.usb_seq, 1u,
                           __ATOMIC_ACQ_REL);
}
static void mux_diag1_usb_end(void) {
  (void)__atomic_fetch_add((uint32_t *)&diag1.usb_seq, 1u,
                           __ATOMIC_RELEASE);
}
static void mux_diag1_adc_begin(void) {
  (void)__atomic_fetch_add((uint32_t *)&diag1.adc_seq, 1u,
                           __ATOMIC_ACQ_REL);
}
static void mux_diag1_adc_end(void) {
  (void)__atomic_fetch_add((uint32_t *)&diag1.adc_seq, 1u,
                           __ATOMIC_RELEASE);
}

// Fix5 sequence arithmetic in the 1..UINT32_MAX cycle
// (0 reserved).  Never plain integer comparison.
static uint32_t mux_diag1_seq_next(uint32_t seq) {
  return seq >= UINT32_MAX ? 1u : seq + 1u;
}
static uint32_t mux_diag1_seq_prev(uint32_t seq) {
  return seq <= 1u ? UINT32_MAX : seq - 1u;
}
// Sequence of the event at published position pos
// (0-indexed), given latest_seq at pub_pos - 1.
static uint32_t mux_diag1_seq_at(uint32_t latest_seq,
                                 uint32_t pub_pos, uint32_t pos) {
  const uint32_t back = (pub_pos - 1u) - pos;
  uint32_t seq = latest_seq;
  // back < RING_ENTRIES at every call site (bounded scan).
  for (uint32_t i = 0u; i < back; i++) {
    seq = mux_diag1_seq_prev(seq);
  }
  return seq;
}
// Consistent (pub_pos, latest_seq) pair; false on a
// publish race (usb_seq odd or changed).  Never waits.
static bool mux_diag1_usb_snapshot(uint32_t *pub_pos,
                                   uint32_t *latest_seq) {
  const uint32_t before =
      __atomic_load_n((uint32_t *)&diag1.usb_seq, __ATOMIC_ACQUIRE);
  *pub_pos = mux_diag1_load_acquire(&diag1.usb_pub_pos);
  *latest_seq = mux_diag1_load_acquire(&diag1.usb_latest_seq);
  const uint32_t after =
      __atomic_load_n((uint32_t *)&diag1.usb_seq, __ATOMIC_ACQUIRE);
  return before == after && (before & 1u) == 0u;
}

// ---------------------------------------------------------------------------
// Pure interval overlap (ISR + host tests share this)
// ---------------------------------------------------------------------------

#define MUX_DIAG1_OVERLAP_MAX_USB 16u

static int32_t mux_diag1_clip_lo(int32_t value, int32_t lo) {
  return value < lo ? lo : value;
}
static int32_t mux_diag1_clip_hi(int32_t value, int32_t hi) {
  return value > hi ? hi : value;
}

// Union length of clipped intervals[0..count).
static uint32_t mux_diag1_union_length(mux_diag1_interval_t *intervals,
                                       uint32_t count) {
  if (count == 0u) {
    return 0u;
  }
  // Insertion sort by start (count is tiny and bounded).
  for (uint32_t i = 1u; i < count; i++) {
    const mux_diag1_interval_t key = intervals[i];
    uint32_t j = i;
    while (j > 0u && intervals[j - 1u].start > key.start) {
      intervals[j] = intervals[j - 1u];
      j--;
    }
    intervals[j] = key;
  }
  uint64_t total = 0u;
  int32_t cur_start = intervals[0].start;
  int32_t cur_end = intervals[0].end;
  for (uint32_t i = 1u; i < count; i++) {
    if (intervals[i].start > cur_end) {
      total += (uint64_t)(uint32_t)(cur_end - cur_start);
      cur_start = intervals[i].start;
      cur_end = intervals[i].end;
    } else if (intervals[i].end > cur_end) {
      cur_end = intervals[i].end;
    }
  }
  total += (uint64_t)(uint32_t)(cur_end - cur_start);
  return total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;
}

void mux_diag1_overlap(const mux_diag1_interval_t *segment_intervals,
                       uint32_t segment_interval_count,
                       const mux_diag1_interval_t *usb_intervals,
                       uint32_t usb_interval_count, int32_t window_end,
                       mux_diag1_overlap_result_t *result) {
  memset(result, 0, sizeof(*result));
  if (usb_interval_count > MUX_DIAG1_OVERLAP_MAX_USB) {
    usb_interval_count = MUX_DIAG1_OVERLAP_MAX_USB;
  }
  // Window union and per-event window overlap.
  mux_diag1_interval_t *clipped = diag1.overlap_clipped;
  uint32_t clipped_count = 0u;
  for (uint32_t i = 0u; i < usb_interval_count; i++) {
    const int32_t start = mux_diag1_clip_lo(usb_intervals[i].start, 0);
    const int32_t end = mux_diag1_clip_hi(usb_intervals[i].end, window_end);
    if (end > start) {
      clipped[clipped_count].start = start;
      clipped[clipped_count].end = end;
      clipped[clipped_count].segment = 0u;
      clipped_count++;
      result->total_event_count++;
    }
  }
  result->window_overlap_cycles =
      mux_diag1_union_length(clipped, clipped_count);

  // Per-segment unions; collect every segment-clipped piece
  // for the total (cross-segment) union.
  mux_diag1_interval_t *pieces = diag1.overlap_pieces;
  uint32_t piece_count = 0u;
  for (uint32_t seg = 0u; seg < MUX_DIAG1_SEG_COUNT; seg++) {
    mux_diag1_interval_t *seg_pieces = diag1.overlap_seg_pieces;
    uint32_t seg_piece_count = 0u;
    for (uint32_t i = 0u; i < usb_interval_count; i++) {
      bool event_in_segment = false;
      for (uint32_t s = 0u; s < segment_interval_count; s++) {
        if (segment_intervals[s].segment != seg) {
          continue;
        }
        const int32_t lo = mux_diag1_clip_lo(segment_intervals[s].start, 0);
        const int32_t hi =
            mux_diag1_clip_hi(segment_intervals[s].end, window_end);
        const int32_t start = mux_diag1_clip_lo(usb_intervals[i].start, lo);
        const int32_t end = mux_diag1_clip_hi(usb_intervals[i].end, hi);
        if (end > start) {
          event_in_segment = true;
          if (seg_piece_count < MUX_DIAG1_OVERLAP_MAX_USB) {
            seg_pieces[seg_piece_count].start = start;
            seg_pieces[seg_piece_count].end = end;
            seg_pieces[seg_piece_count].segment = seg;
            seg_piece_count++;
          }
          if (piece_count < MUX_DIAG1_OVERLAP_MAX_USB *
                                MUX_DIAG1_SEG_COUNT) {
            pieces[piece_count].start = start;
            pieces[piece_count].end = end;
            pieces[piece_count].segment = seg;
            piece_count++;
          }
        }
      }
      if (event_in_segment) {
        result->segment_event_count[seg]++;
        result->segment_has_usb[seg] = true;
      }
    }
    result->segment_overlap_cycles[seg] =
        mux_diag1_union_length(seg_pieces, seg_piece_count);
  }
  result->total_overlap_cycles =
      mux_diag1_union_length(pieces, piece_count);
  result->unclassified_cycles =
      result->window_overlap_cycles > result->total_overlap_cycles
          ? result->window_overlap_cycles - result->total_overlap_cycles
          : 0u;
}

static void mux_diag1_add_segment(mux_diag1_interval_t *intervals,
                                  uint32_t *count, uint32_t segment,
                                  int32_t start, int32_t end) {
  if (end <= start || *count >= MUX_DIAG1_SEG_INTERVAL_MAX) {
    return;
  }
  intervals[*count].start = start;
  intervals[*count].end = end;
  intervals[*count].segment = segment;
  (*count)++;
}

uint32_t mux_diag1_build_segments_ex(const mux_diag1_adc_input_t *input,
                                     mux_diag1_interval_t *intervals,
                                     bool *segment_unknown) {
  uint32_t count = 0u;
  if (segment_unknown != NULL) {
    *segment_unknown = false;
  }
  const int32_t first_t0 =
      (int32_t)(input->first_t0_cycle - input->entry_cycle);
  const int32_t exit_rel =
      (int32_t)(input->exit_cycle - input->entry_cycle);
  const uint32_t legacy = input->legacy_count < 3u ? input->legacy_count
                                                   : 3u;
  const uint32_t total = input->total_count < 3u ? input->total_count : 3u;
  mux_diag1_add_segment(intervals, &count, MUX_DIAG1_SEG_T0, 0, first_t0);
  int32_t legacy_end = first_t0;
  if (legacy > 0u) {
    legacy_end = (int32_t)input->attempts[legacy - 1u].t1_delta;
    mux_diag1_add_segment(intervals, &count, MUX_DIAG1_SEG_FIRST_OBS,
                          first_t0, legacy_end);
  }
  int32_t observation_end = legacy_end;
  if (total > legacy) {
    mux_diag1_add_segment(
        intervals, &count, MUX_DIAG1_SEG_RETRY_PREP, legacy_end,
        (int32_t)input->attempts[legacy].t0_delta);
    for (uint32_t i = legacy; i < total; i++) {
      if (i > legacy) {
        mux_diag1_add_segment(
            intervals, &count, MUX_DIAG1_SEG_RETRY_PREP,
            (int32_t)input->attempts[i - 1u].t1_delta,
            (int32_t)input->attempts[i].t0_delta);
      }
      mux_diag1_add_segment(intervals, &count, MUX_DIAG1_SEG_EXTRA_OBS,
                            (int32_t)input->attempts[i].t0_delta,
                            (int32_t)input->attempts[i].t1_delta);
    }
    observation_end = (int32_t)input->attempts[total - 1u].t1_delta;
    if (input->deadline_next_start) {
      // F3: the next start expired after an extra attempt:
      // [last t1, judgement_end) is RETRY_PREP and TAIL starts
      // after it.  An unusable end (missing / before last t1 /
      // after a1) leaves the span unclassified (unknown),
      // never silently TAIL.  The unstarted attempt is not
      // activated and EXTRA_OBS / attempt counts do not move.
      const int32_t judgement_end =
          (int32_t)(input->judgement_end_cycle - input->entry_cycle);
      if (input->judgement_end_valid &&
          judgement_end >= observation_end &&
          judgement_end <= exit_rel) {
        mux_diag1_add_segment(intervals, &count,
                              MUX_DIAG1_SEG_RETRY_PREP,
                              observation_end, judgement_end);
        observation_end = judgement_end;
      } else {
        if (segment_unknown != NULL) {
          *segment_unknown = true;
        }
        observation_end = exit_rel; // no TAIL: span unknown
      }
    }
  } else if (input->judgement_end_valid) {
    const int32_t judgement_end =
        (int32_t)(input->judgement_end_cycle - input->entry_cycle);
    mux_diag1_add_segment(intervals, &count, MUX_DIAG1_SEG_RETRY_PREP,
                          legacy_end, judgement_end);
    observation_end = judgement_end;
  }
  mux_diag1_add_segment(intervals, &count, MUX_DIAG1_SEG_TAIL,
                        observation_end, exit_rel);
  return count;
}

uint32_t mux_diag1_build_segments(const mux_diag1_adc_input_t *input,
                                  mux_diag1_interval_t *intervals) {
  return mux_diag1_build_segments_ex(input, intervals, NULL);
}

// ---------------------------------------------------------------------------
// Board / USB writer
// ---------------------------------------------------------------------------

void mux_diag1_board_init(bool otghs_clock_enabled, uint32_t crm_ahben1,
                          uint32_t crm_apb2en, uint32_t cycle) {
  diag1.board_init_done = true;
  diag1.otghs_clock_enabled = otghs_clock_enabled;
  // GINTSTS/GINTMSK are plain read/write registers at SDK
  // offsets 0x14/0x18; reading them clears nothing and does
  // not pop the RX FIFO.  They are read in the HS handler
  // only while the OTGHS peripheral clock is enabled (set in
  // board_usb_init, never disabled in this tree).  The WKUP
  // handler never reads them: the PHY clock state while
  // waking from suspend is not verified, so WKUP causes are
  // recorded as not acquired.
  diag1.gint_read_enabled = otghs_clock_enabled;
  diag1.crm_ahben1 = crm_ahben1;
  diag1.crm_apb2en = crm_apb2en;
  diag1.boot_cycle = cycle;
}

bool mux_diag1_gint_read_enabled(void) { return diag1.gint_read_enabled; }

static void mux_diag1_usb_totals_add(mux_diag1_usb_totals_t *totals,
                                     uint32_t seq, uint32_t irq_id,
                                     uint32_t entry_cycle,
                                     uint32_t duration, uint32_t gintsts,
                                     uint32_t pending, bool gint_valid,
                                     bool dma1_active, bool retto_base,
                                     uint32_t ms_at_exit) {
  if (irq_id == MUX_DIAG1_IRQ_OTGHS_WKUP) {
    totals->wkup_count++;
  } else {
    totals->hs_count++;
  }
  totals->total_count++;
  totals->cumulative_cycles += duration;
  if (duration >= MUX_DIAG1_USB_BAND_LO_CYCLES &&
      duration <= MUX_DIAG1_USB_BAND_HI_CYCLES) {
    totals->band_count++;
  }
  if (totals->total_count == 1u || duration > totals->max_cycles) {
    totals->max_cycles = duration;
    totals->max_irq_id = irq_id;
    totals->max_pending = gint_valid ? pending : 0u;
    totals->max_gintsts = gint_valid ? gintsts : 0u;
  }
  if (!gint_valid) {
    totals->gint_not_acquired_count++;
  } else {
    // Multi-bit pending: every set cause counts; the sum of
    // the categories may exceed the IRQ count.
    if ((pending & MUX_DIAG1_GINT_USBRST) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_USBRST]++;
      if (totals->first_usbrst_seq == 0u) {
        totals->first_usbrst_seq = seq;
        totals->first_usbrst_cycle = entry_cycle;
        totals->first_usbrst_ms = ms_at_exit;
      }
    }
    if ((pending & MUX_DIAG1_GINT_ENUMDNE) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_ENUMDNE]++;
      if (totals->first_enumdne_seq == 0u) {
        totals->first_enumdne_seq = seq;
        totals->first_enumdne_cycle = entry_cycle;
        totals->first_enumdne_ms = ms_at_exit;
      }
    }
    if ((pending & MUX_DIAG1_GINT_RXFLVL) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_RXFLVL]++;
    }
    if ((pending & MUX_DIAG1_GINT_OEPINT) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_OEPINT]++;
    }
    if ((pending & MUX_DIAG1_GINT_IEPINT) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_IEPINT]++;
    }
    if ((pending & MUX_DIAG1_GINT_SOF) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_SOF]++;
    }
    if ((pending & MUX_DIAG1_GINT_USBSUSP) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_USBSUSP]++;
    }
    if ((pending & MUX_DIAG1_GINT_WKUINT) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_WKUINT]++;
    }
    if ((pending & ~MUX_DIAG1_GINT_NAMED_MASK) != 0u) {
      totals->cause_count[MUX_DIAG1_CAUSE_OTHER]++;
    }
  }
  if (dma1_active) {
    totals->dma1_active_count++;
  }
  if (retto_base) {
    totals->retto_base_count++;
  }
}

static void mux_diag1_usb_totals_add_occupied(
    mux_diag1_usb_totals_t *totals, uint32_t occupied,
    uint32_t log_cycles) {
  totals->occupied_cumulative_cycles += occupied;
  totals->log_cumulative_cycles += log_cycles;
  if (occupied > totals->occupied_max_cycles) {
    totals->occupied_max_cycles = occupied;
  }
  if (log_cycles > totals->log_max_cycles) {
    totals->log_max_cycles = log_cycles;
  }
}

uint32_t mux_diag1_usb_publish(const mux_diag1_usb_event_input_t *event) {
  const uint32_t duration = event->exit_cycle - event->entry_cycle;
  const uint32_t pending =
      event->gint_valid ? (event->gintsts & event->gintmsk) : 0u;
  mux_diag1_usb_begin();
  // Fix5: sequence cycles 1..UINT32_MAX then 1 (0 never
  // published); the physical slot comes from the
  // independent monotonic write position, advanced here
  // (before u2) so post-u2 work stays minimal.
  const uint32_t seq =
      diag1.usb_next_seq == 0u ? 1u : diag1.usb_next_seq;
  diag1.usb_next_seq = mux_diag1_seq_next(seq);
  const uint32_t pos = diag1.usb_write_pos;
  diag1.usb_write_pos = pos + 1u;
  mux_diag1_usb_entry_t *entry =
      &diag1.ring[pos & (MUX_DIAG1_RING_ENTRIES - 1u)];
  // F1: invalidate the slot at write start, fill the payload
  // and the existing (handler) totals, sample u2, store it,
  // then release-publish the sequence last and advance the
  // latest sequence.  A published slot is never appended to;
  // a reader racing the write sees seq 0 or a changed seq.
  __atomic_store_n((uint32_t *)&entry->seq, 0u, __ATOMIC_RELEASE);
  entry->irq_id = event->irq_id;
  entry->entry_cycle = event->entry_cycle;
  entry->exit_cycle = event->exit_cycle;
  entry->log_end_cycle = 0u;
  entry->gintsts = event->gint_valid ? event->gintsts : 0u;
  entry->gintmsk = event->gint_valid ? event->gintmsk : 0u;
  entry->pending = pending;
  // Fix2 F2-3: decisions that do not depend on u2 are made
  // before sampling it (c1_active cannot change while this
  // priority-0 handler runs; the log-end flag is set now
  // because the slot sequence is still unpublished).
  mux_diag1_usb_totals_t *const c1_totals =
      diag1.c1_active ? &diag1.usb_totals_c1 : NULL;
  entry->flags =
      (event->clock_fn != NULL ? MUX_DIAG1_USB_FLAG_LOG_END_VALID
                               : 0u) |
      (event->gint_valid ? MUX_DIAG1_USB_FLAG_GINT_VALID : 0u) |
      (event->dma1_active ? MUX_DIAG1_USB_FLAG_DMA1_ACTIVE : 0u) |
      (event->retto_base ? MUX_DIAG1_USB_FLAG_RETTO_BASE : 0u) |
      (event->ms_valid ? MUX_DIAG1_USB_FLAG_MS_VALID : 0u) |
      (event->dma1_valid ? MUX_DIAG1_USB_FLAG_DMA1_VALID : 0u) |
      (event->retto_valid ? MUX_DIAG1_USB_FLAG_RETTO_VALID : 0u) |
      MUX_DIAG1_USB_FLAG_HANDLER_END_VALID;
  entry->ms_at_exit = event->ms_at_exit;
  mux_diag1_usb_totals_add(&diag1.usb_totals, seq, event->irq_id,
                           event->entry_cycle, duration, event->gintsts,
                           pending, event->gint_valid,
                           event->dma1_active, event->retto_base,
                           event->ms_at_exit);
  if (c1_totals != NULL) {
    mux_diag1_usb_totals_add(c1_totals, seq, event->irq_id,
                             event->entry_cycle, duration,
                             event->gintsts, pending, event->gint_valid,
                             event->dma1_active, event->retto_base,
                             event->ms_at_exit);
  }
  // u2: after the log work above, before publication.
  // After u2 only the time-dependent minimum remains: store
  // u2, two differences, the occupied/log aggregate adds
  // (pre-selected totals) and the publication stores.  No
  // waiting, strings, allocation, interrupt masking or
  // recursive measurement of the log statistics.
  if (event->clock_fn != NULL) {
    const uint32_t log_end = event->clock_fn();
    entry->log_end_cycle = log_end;
    const uint32_t log_cycles = log_end - event->exit_cycle;
    const uint32_t occupied = log_end - event->entry_cycle;
    if (log_cycles < 0x80000000u && occupied < 0x80000000u) {
      mux_diag1_usb_totals_add_occupied(&diag1.usb_totals, occupied,
                                        log_cycles);
      if (c1_totals != NULL) {
        mux_diag1_usb_totals_add_occupied(c1_totals, occupied,
                                          log_cycles);
      }
      if (log_cycles > diag1.usb_log_max_cycles) {
        diag1.usb_log_max_cycles = log_cycles;
      }
    }
  }
  __atomic_store_n((uint32_t *)&entry->seq, seq, __ATOMIC_RELEASE);
  mux_diag1_store_release(&diag1.usb_latest_seq, seq);
  // One extra release store after u2 vs Fix4 (pub_pos);
  // everything else post-u2 is unchanged.
  mux_diag1_store_release(&diag1.usb_pub_pos, pos + 1u);
  mux_diag1_usb_end();
  return seq;
}

// ---------------------------------------------------------------------------
// usb_runtime transitions / C1 period / NVIC snapshot / RESET
// ---------------------------------------------------------------------------

void mux_diag1_note_transition(uint32_t type, uint32_t cycle, uint32_t ms,
                               bool time_valid) {
  uint32_t flags = time_valid ? MUX_DIAG1_TRANSITION_TIME_VALID : 0u;
  if (!diag1.board_init_done) {
    flags |= MUX_DIAG1_TRANSITION_BEFORE_DIAG_INIT;
  }
  if (type == MUX_DIAG1_TRANSITION_MOUNT) {
    diag1.mount_count++;
    if (diag1.mount_count == 1u) {
      flags |= MUX_DIAG1_TRANSITION_FIRST_MOUNT;
      diag1.first_mount_cycle = cycle;
      diag1.first_mount_ms = ms;
      diag1.first_mount_before_diag_init = !diag1.board_init_done;
      diag1.first_mount_time_valid = time_valid;
    }
  } else if (type == MUX_DIAG1_TRANSITION_SUSPEND) {
    diag1.suspend_count++;
  } else if (type == MUX_DIAG1_TRANSITION_RESUME) {
    diag1.resume_count++;
  }
  mux_diag1_transition_t *slot =
      &diag1.transitions[diag1.transition_total &
                         (MUX_DIAG1_TRANSITION_ENTRIES - 1u)];
  slot->type = type;
  slot->cycle = cycle;
  slot->ms = ms;
  slot->valid_flags = flags;
  diag1.transition_total++;
}

void mux_diag1_note_c1_start(uint32_t cycle, uint32_t ms, bool ms_valid,
                             uint32_t start_serial, uint32_t reset_id,
                             const mux_diag1_config_t *config) {
  if (diag1.c1_start_count == 0u) {
    diag1.c1_start_cycle = cycle;
    diag1.c1_start_ms = ms;
    diag1.c1_start_ms_valid = ms_valid;
  }
  diag1.c1_latest_start_cycle = cycle;
  diag1.c1_latest_start_ms = ms;
  diag1.c1_latest_start_ms_valid = ms_valid;
  diag1.c1_start_count++;
  diag1.c1_active = true;
  // F4: copy this generation's configuration before the timer
  // starts.  Every start replaces the snapshot (initialisation
  // delay re-setting creates several generations; keeping only
  // the first is not allowed).  C0 fallback and diagnostic
  // fetches never update it.
  diag1.c1_config.present = true;
  diag1.c1_config.start_serial = start_serial;
  diag1.c1_config.reset_id = reset_id;
  diag1.c1_config.start_cycle = cycle;
  diag1.c1_config.start_ms = ms;
  diag1.c1_config.ms_valid = ms_valid;
  if (config != NULL) {
    diag1.c1_config.config = *config;
  } else {
    memset(&diag1.c1_config.config, 0, sizeof(diag1.c1_config.config));
  }
  // Arm the consumed sequence: USB history from before this
  // C1 run is never attributed to its first ISR.  A serial
  // change is still classified unknown at the first finalize
  // (generation break), so this arming cannot fabricate a
  // no-USB verdict.
  uint32_t pub_pos = 0u;
  uint32_t latest_seq = 0u;
  (void)mux_diag1_usb_snapshot(&pub_pos, &latest_seq);
  diag1.consumed_pos = pub_pos;
  diag1.consumed_seq = latest_seq;
}

void mux_diag1_note_c1_end(uint32_t cycle, uint32_t ms, bool ms_valid,
                           uint32_t reason) {
  if (!diag1.c1_active) {
    return;
  }
  diag1.c1_active = false;
  diag1.c1_end_count++;
  diag1.c1_end_cycle = cycle;
  diag1.c1_end_ms = ms;
  diag1.c1_end_ms_valid = ms_valid;
  diag1.c1_end_reason = reason;
}

bool mux_diag1_c1_active(void) { return diag1.c1_active; }

void mux_diag1_update_c1_end_reason(uint32_t reason) {
  if (!diag1.c1_active && diag1.c1_end_count > 0u &&
      diag1.c1_end_count >= diag1.c1_start_count) {
    diag1.c1_end_reason = reason;
  }
}

void mux_diag1_note_nvic_snapshot(
    const mux_diag1_nvic_snapshot_t *snapshot) {
  if (diag1.nvic_taken || snapshot == NULL) {
    return;
  }
  diag1.nvic = *snapshot;
  diag1.nvic_taken = true;
  uint32_t unexpected = 0u;
  if (snapshot->prigroup != 3u) { // NVIC_PRIORITY_GROUP_4
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_PRIGROUP;
  }
  if (snapshot->prio_otghs != 0u) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_OTGHS_PRIO;
  }
  if (snapshot->prio_wkup != 0u) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_WKUP_PRIO;
  }
  if (snapshot->prio_dma1_ch1 != 1u) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_DMA1_PRIO;
  }
  if (snapshot->prio_dma2_ch1 != 1u) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_DMA2_PRIO;
  }
  if (snapshot->prio_systick != 15u) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_SYSTICK_PRIO;
  }
  if (!snapshot->enable_otghs) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_OTGHS_ENABLE;
  }
  if (!snapshot->enable_wkup) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_WKUP_ENABLE;
  }
  if (!snapshot->enable_dma1_ch1) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_DMA1_ENABLE;
  }
  if (!snapshot->enable_dma2_ch1) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_DMA2_ENABLE;
  }
  if (!snapshot->systick_tickint) {
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_SYSTICK_TICKINT;
  }
  if (snapshot->prio_otghs != snapshot->prio_wkup) {
    // The ring's single-writer argument needs HS and WKUP at
    // the same priority (no mutual nesting).
    unexpected |= MUX_DIAG1_NVIC_UNEXPECTED_USB_PRIO_MISMATCH;
  }
  diag1.nvic_unexpected_mask = unexpected;
  diag1.priority_consistent_cached =
      snapshot->prigroup == 3u && snapshot->prio_otghs == 0u &&
      snapshot->prio_wkup == 0u &&
      snapshot->prio_dma1_ch1 == 1u && snapshot->enable_otghs &&
      snapshot->enable_wkup && snapshot->enable_dma1_ch1;
  diag1.crm_ahben1 = snapshot->crm_ahben1;
  diag1.crm_apb2en = snapshot->crm_apb2en;
}

bool mux_diag1_nvic_snapshot_taken(void) { return diag1.nvic_taken; }

void mux_diag1_note_reset(void) {
  diag1.snapshot_valid = false;
  diag1.snapshot_id = 0u;
  diag1.generation_break_pending = true;
  // F4: the stored C1 configuration belongs to the pre-RESET
  // generation and is invalidated; evidence blocks keep the
  // copy fixed at their save time.
  diag1.c1_config.present = false;
  diag1.prev_good_inclusive_valid = false;
  diag1.isr_max_no_usb_fast_valid = false;
  // Fix7: event/relation records are per RESET generation
  // and never carry over (cumulative path/post aggregates
  // and the dedicated first-HT raw section keep their
  // existing since-boot / survive-RESET semantics).
  memset(diag1.events, 0, sizeof(diag1.events));
  memset(diag1.occ_events, 0, sizeof(diag1.occ_events));
  memset(&diag1.last_normal, 0, sizeof(diag1.last_normal));
  memset(&diag1.prev_event, 0, sizeof(diag1.prev_event));
  memset(&diag1.primary_relation_prev, 0,
         sizeof(diag1.primary_relation_prev));
  diag1.primary_fixed = false;
  diag1.primary_relation_state = MUX_DIAG1_PRIMARY_RELATION_NONE;
  diag1.primary_relation_intervening = 0u;
  diag1.primary_relation_intervening_valid = false;
  diag1.primary_relation_generation_change = 0u;
  diag1.primary_relation_generation_valid = false;
  diag1.primary_relation_prev_valid = false;
  diag1.restart_ht_replacements = 0u;
  diag1.ht_seen = false;
  diag1.ht_last_start_serial = 0u;
  diag1.prev_adc_valid = false;
  diag1.prev_next_state = MUX_DIAG1_NEXT_NONE;
#if HMK_MUX_DIAG1_POST_A2
  diag1.post_generation++;
  diag1.post_pending.valid = false;
  diag1.prev_post_valid = false;
#endif
  // Fix4: queued candidates expire (counted, identity kept);
  // dedicated first-HT/first-fault raw survives RESET.
  while (mux_diag1_load_acquire(&diag1.queue_tail) !=
         mux_diag1_load_acquire(&diag1.queue_head)) {
    const uint32_t tail = mux_diag1_load_acquire(&diag1.queue_tail);
    mux_diag1_raw_t *raw =
        &diag1.queue[tail & (MUX_DIAG1_QUEUE_ENTRIES - 1u)];
    const uint32_t captured = raw->usb_captured_count;
    // Same ownership order as deferred: FREE + pool return
    // first, queue_tail release-published last.
    __atomic_store_n(&raw->state, MUX_DIAG1_RAW_FREE,
                     __ATOMIC_RELEASE);
    mux_diag1_store_release(
        &diag1.pool_tail,
        mux_diag1_load_acquire(&diag1.pool_tail) + captured);
    diag1.deferred_expired++;
    mux_diag1_store_release(&diag1.queue_tail, tail + 1u);
  }
}

// ---------------------------------------------------------------------------
// ADC finalize + evidence
// ---------------------------------------------------------------------------

// Evidence block header offsets (see mux_diag1.h layout).
enum {
  EV_VALID = 0,
  EV_ADC_SEQ,
  EV_RESET_ID,
  EV_START_SERIAL,
  EV_ENTRY_CYCLE,
  EV_FIRST_T0_CYCLE,
  EV_FIRST_GPIO_CYCLE,
  EV_EXIT_CYCLE,
  EV_T0_CYCLES,
  EV_ENTRY_TO_GPIO,
  EV_ISR_CYCLES,
  EV_UPTIME_MS,
  EV_PREV_ENTRY,
  EV_PREV_ISR,
  EV_PREV_CNT,
  EV_HALF,
  EV_BOUNDARY,
  EV_LEGACY_COUNT,
  EV_TOTAL_COUNT,
  EV_OLD_FAULT,
  EV_OLD_DETAIL,
  EV_OLD_MASK,
  EV_PHASE_CLASS,
  EV_PHASE_REJECT,
  EV_OUTCOME,
  EV_FIRST_FAULT_REL,
  EV_USB_CLASS,
  EV_OVERLAP_T0,
  EV_OVERLAP_TOTAL,
  EV_UNCLASSIFIED,
  EV_USB_EVENT_COUNT,
  EV_USB_OMITTED,
  EV_MISSING,
  EV_EARLY_ACTION,
  EV_EARLY_BITS,
  EV_DECISION_DELTA,
  EV_EXTRA_START_DELTA,
  EV_VALID_MASK_0,
  EV_VALID_MASK_1,
  EV_T0_HANDLER_OVERLAP,
  EV_T0_OCCUPIED_OVERLAP,
  EV_HANDLER_RESIDUAL_VALID,
  EV_OCCUPIED_RESIDUAL_VALID,
  EV_RESIDUAL_REASON,
  EV_UNKNOWN_REASON,
  EV_CONTRADICTION_EVENTS,
  EV_T0_HANDLER_EVENTS,
  EV_T0_OCCUPIED_EVENTS,
  EV_CORE_CYCLES,
  EV_POST_CORE_CYCLES,
  EV_INCLUSIVE_CYCLES,
  EV_FINALIZE_CYCLES,
  EV_ROUTE,
  EV_RETRY,
  EV_PREV_GOOD_INCLUSIVE,
  EV_UNRESOLVED_DEADLINE_NEXT_START,
  EV_SEGMENT_UNKNOWN,
  EV_C1_CONFIG_SERIAL,
  EV_C1_CONFIG_RESET_ID,
  EV_C1_CONFIG_START_CYCLE,
  EV_C1_CONFIG_HCLK,
  EV_C1_CONFIG_PCLK1,
  EV_C1_CONFIG_PCLK2,
  EV_C1_CONFIG_TMR2,
  EV_C1_CONFIG_ADC,
  EV_C1_CONFIG_PERIOD_N,
  EV_C1_CONFIG_COMPARE_K,
  EV_C1_CONFIG_DELAY,
  EV_C1_CONFIG_VALID,
  EV_VALID_MASK_2,
  // Fix2 v3 (header indices 70..74, covered by mask_2 bits
  // 6..10).
  EV_USB_CANDIDATE_COUNT,
  EV_USB_STORED_COUNT,
  EV_USB_EVIDENCE_OMITTED,
  EV_T0_OCCUPIED_RAW,
  EV_T0_OCCUPIED_COMPLETE,
};

static void mux_diag1_fill_evidence(
    uint32_t kind, const mux_diag1_raw_t *raw,
    const mux_diag1_adc_result_t *result,
    const mux_diag1_evidence_usb_t *usb_events, uint32_t usb_stored) {
  const mux_diag1_adc_input_t *input = &raw->input;
  uint32_t *block = diag1.evidence[kind];
  memset(block, 0, sizeof(diag1.evidence[kind]));
  uint32_t mask0 = 0u;
  uint32_t mask1 = 0u;
  uint32_t mask2 = 0u;
#define EV_SET(index, value)                                                   \
  do {                                                                         \
    block[index] = (value);                                                    \
    if ((index) < 32u) {                                                       \
      mask0 |= 1u << ((index) & 31u);                                                  \
    } else if ((index) < 64u) {                                                \
      mask1 |= 1u << (((index) - 32u) & 31u);                                          \
    } else {                                                                   \
      mask2 |= 1u << (((index) - 64u) & 31u);                                          \
    }                                                                          \
  } while (0)
  EV_SET(EV_VALID, 1u);
  EV_SET(EV_ADC_SEQ, result->adc_seq);
  EV_SET(EV_RESET_ID, input->reset_id);
  EV_SET(EV_START_SERIAL, input->start_serial);
  EV_SET(EV_ENTRY_CYCLE, input->entry_cycle);
  EV_SET(EV_FIRST_T0_CYCLE, input->first_t0_cycle);
  EV_SET(EV_FIRST_GPIO_CYCLE, input->first_gpio_pre_cycle);
  EV_SET(EV_EXIT_CYCLE, input->exit_cycle);
  EV_SET(EV_T0_CYCLES, result->t0_cycles);
  EV_SET(EV_ENTRY_TO_GPIO,
         input->first_gpio_pre_cycle - input->entry_cycle);
  EV_SET(EV_ISR_CYCLES, input->exit_cycle - input->entry_cycle);
  if (input->uptime_valid) {
    EV_SET(EV_UPTIME_MS, input->uptime_ms);
  }
  if (input->prev_good_valid) {
    EV_SET(EV_PREV_ENTRY, input->prev_good_entry_cycle);
    EV_SET(EV_PREV_ISR, input->prev_good_isr_cycles);
    EV_SET(EV_PREV_CNT, input->prev_good_cnt);
  }
  EV_SET(EV_HALF, input->half_flag ? 1u : 0u);
  EV_SET(EV_BOUNDARY, input->boundary);
  EV_SET(EV_LEGACY_COUNT, input->legacy_count);
  EV_SET(EV_TOTAL_COUNT, input->total_count);
  EV_SET(EV_OLD_FAULT, input->old_fault_reason);
  EV_SET(EV_OLD_DETAIL, input->old_detail_reason);
  EV_SET(EV_OLD_MASK, input->old_fail_mask);
  EV_SET(EV_PHASE_CLASS, input->phase_classification);
  EV_SET(EV_PHASE_REJECT, input->phase_reject_reason);
  EV_SET(EV_OUTCOME, input->publish_outcome);
  EV_SET(EV_FIRST_FAULT_REL, input->first_fault_relation);
  EV_SET(EV_USB_CLASS, result->usb_class);
  EV_SET(EV_OVERLAP_T0, result->t0_overlap_cycles);
  EV_SET(EV_OVERLAP_TOTAL, result->total_overlap_cycles);
  EV_SET(EV_UNCLASSIFIED, result->unclassified_cycles);
  EV_SET(EV_USB_EVENT_COUNT, result->usb_event_count);
  EV_SET(EV_USB_OMITTED,
         result->usb_event_count > usb_stored
             ? result->usb_event_count - usb_stored
             : 0u);
  EV_SET(EV_MISSING, result->missing_count);
  EV_SET(EV_EARLY_ACTION, input->early_action);
  EV_SET(EV_EARLY_BITS, input->early_cause_bits);
  if (input->decision_valid) {
    EV_SET(EV_DECISION_DELTA, input->decision_delta_cycles);
  }
  if (input->extra_start_valid) {
    EV_SET(EV_EXTRA_START_DELTA, input->extra_start_delta_cycles);
  }
  EV_SET(EV_T0_HANDLER_OVERLAP, result->t0_handler_overlap_cycles);
  // Fix2: the confirmed occupied overlap is issued only
  // when complete; otherwise its header-mask bit stays
  // clear (null on the host) and the raw union below is
  // the only occupied aggregate.  Never substitute u1.
  if (result->occupied_complete) {
    EV_SET(EV_T0_OCCUPIED_OVERLAP, result->t0_occupied_overlap_cycles);
  }
  EV_SET(EV_USB_CANDIDATE_COUNT,
         result->usb_evidence_candidate_count);
  EV_SET(EV_USB_STORED_COUNT, usb_stored);
  EV_SET(EV_USB_EVIDENCE_OMITTED,
         result->usb_evidence_omitted_count);
  EV_SET(EV_T0_OCCUPIED_RAW, result->t0_occupied_overlap_cycles);
  EV_SET(EV_T0_OCCUPIED_COMPLETE,
         result->occupied_complete ? 1u : 0u);
  EV_SET(EV_HANDLER_RESIDUAL_VALID,
         result->handler_residual_valid ? 1u : 0u);
  EV_SET(EV_OCCUPIED_RESIDUAL_VALID,
         result->occupied_residual_valid ? 1u : 0u);
  EV_SET(EV_RESIDUAL_REASON, result->residual_reason);
  EV_SET(EV_UNKNOWN_REASON, result->unknown_reason);
  EV_SET(EV_CONTRADICTION_EVENTS, result->contradiction_event_count);
  EV_SET(EV_T0_HANDLER_EVENTS, result->t0_handler_event_count);
  EV_SET(EV_T0_OCCUPIED_EVENTS, result->t0_occupied_event_count);
  if ((raw->packed & (1u << 7)) == 0u) {
    EV_SET(EV_CORE_CYCLES, raw->core_cycles);
    EV_SET(EV_POST_CORE_CYCLES, raw->post_core_cycles);
    EV_SET(EV_INCLUSIVE_CYCLES, raw->inclusive_cycles);
  }
  // Timing-invalid: core/post_core/inclusive stay masked
  // (null on the host); the class/residual reasons carry
  // invalid_time, never a half-range span as a measurement.
  // Fix4: EV_FINALIZE_CYCLES stays masked (null): the v3
  // finalize meaning does not exist in v4; capture and
  // deferred times are in the v4 tail evidence extension.
  EV_SET(EV_ROUTE, mux_diag1_route_for(input->publish_outcome,
                                       input->legacy_count,
                                       input->total_count,
                                       input->first_fault_relation));
  EV_SET(EV_RETRY, input->total_count > input->legacy_count ? 1u : 0u);
  if ((raw->packed & (1u << 2)) != 0u) {
    EV_SET(EV_PREV_GOOD_INCLUSIVE, raw->prev_good_inclusive_cycles);
  }
  EV_SET(EV_UNRESOLVED_DEADLINE_NEXT_START,
         input->deadline_next_start ? 1u : 0u);
  EV_SET(EV_SEGMENT_UNKNOWN, result->segment_unknown ? 1u : 0u);
  // F4: fix this event's C1 configuration at save time; a
  // later generation / slot reuse can never re-point it.
  if ((raw->packed & (1u << 3)) != 0u) {
    EV_SET(EV_C1_CONFIG_SERIAL, input->start_serial);
    EV_SET(EV_C1_CONFIG_RESET_ID, input->reset_id);
    EV_SET(EV_C1_CONFIG_START_CYCLE, raw->c1_config_start_cycle);
    EV_SET(EV_C1_CONFIG_VALID, (raw->packed & (1u << 4)) != 0u ? 1u : 0u);
    if ((raw->packed & (1u << 4)) != 0u) {
      EV_SET(EV_C1_CONFIG_HCLK, raw->c1_hclk_hz);
      EV_SET(EV_C1_CONFIG_PCLK1, raw->c1_pclk1_hz);
      EV_SET(EV_C1_CONFIG_PCLK2, raw->c1_pclk2_hz);
      EV_SET(EV_C1_CONFIG_TMR2, raw->c1_tmr2_hz);
      EV_SET(EV_C1_CONFIG_ADC, raw->c1_adc_hz);
      EV_SET(EV_C1_CONFIG_PERIOD_N, raw->c1_period_n);
      EV_SET(EV_C1_CONFIG_COMPARE_K, raw->c1_compare_k);
      EV_SET(EV_C1_CONFIG_DELAY, raw->c1_requested_delay_us);
    }
  }
  block[EV_VALID_MASK_0] = mask0 | (1u << (EV_VALID_MASK_0 & 31u));
  block[EV_VALID_MASK_1] = mask1 | (1u << (EV_VALID_MASK_1 - 32u));
  block[EV_VALID_MASK_2] = mask2 | (1u << (EV_VALID_MASK_2 - 64u));
#undef EV_SET
  const uint32_t total = input->total_count < 3u ? input->total_count : 3u;
  for (uint32_t i = 0u; i < total; i++) {
    const mux_diag1_attempt_t *attempt = &input->attempts[i];
    uint32_t *fields = &block[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
                              i * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
    fields[0] = attempt->t0_delta;
    fields[1] = attempt->t1_delta;
    fields[2] = attempt->adc_before;
    fields[3] = attempt->adc_after;
    fields[4] = attempt->gpio_before;
    fields[5] = attempt->gpio_after;
    fields[6] = attempt->odt;
    fields[7] = attempt->cnt_before;
    fields[8] = attempt->cnt_after;
    fields[9] = attempt->flags_before;
    fields[10] = attempt->flags_after;
    fields[11] = attempt->tail_valid ? 1u : 0u;
    fields[12] = attempt->tail_cnt;
    fields[13] = attempt->tail_gpio;
    fields[14] = attempt->phase_classification;
    fields[15] = attempt->phase_reject_reason;
    fields[16] = attempt->valid_mask |
                 (attempt->tail_valid ? MUX_DIAG1_ATTEMPT_VALID_TAIL : 0u);
  }
  for (uint32_t i = 0u; i < usb_stored; i++) {
    const mux_diag1_usb_entry_t *entry = &usb_events[i].entry;
    uint32_t *fields =
        &block[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
               3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS +
               i * MUX_DIAG1_EVIDENCE_USB_FIELDS];
    fields[0] = entry->seq;
    fields[1] = entry->irq_id;
    fields[2] = entry->entry_cycle;
    fields[3] = entry->exit_cycle;
    fields[4] = entry->gintsts;
    fields[5] = entry->gintmsk;
    fields[6] = entry->pending;
    fields[7] = entry->flags;
    fields[8] = usb_events[i].overlap_t0;
    fields[9] = usb_events[i].overlap_total;
    fields[10] = entry->ms_at_exit;
    fields[11] = entry->log_end_cycle;
    fields[12] = usb_events[i].overlap_t0;
    fields[13] = usb_events[i].overlap_t0_occupied;
  }
  diag1.evidence_valid[kind] = true;
  diag1.evidence_t0[kind] = result->t0_cycles;
}

uint32_t mux_diag1_route_for(uint32_t publish_outcome,
                             uint32_t legacy_count, uint32_t total_count,
                             uint32_t first_fault_relation) {
  switch (publish_outcome) {
  case MUX_DIAG1_OUTCOME_PUBLISHED:
    return total_count > legacy_count ? MUX_DIAG1_ROUTE_RETRY_NORMAL
                                      : MUX_DIAG1_ROUTE_NORMAL;
  case MUX_DIAG1_OUTCOME_HELD:
    return MUX_DIAG1_ROUTE_HT_HOLD;
  case MUX_DIAG1_OUTCOME_FAULT:
    return first_fault_relation == MUX_DIAG1_FIRST_FAULT_THIS
               ? MUX_DIAG1_ROUTE_FIRST_FAULT
               : MUX_DIAG1_ROUTE_SECONDARY_FAULT;
  case MUX_DIAG1_OUTCOME_GUARD_FAULT:
    return MUX_DIAG1_ROUTE_GUARD_ANOMALY;
  case MUX_DIAG1_OUTCOME_COMMIT_FAIL:
    return MUX_DIAG1_ROUTE_COMMIT_FAIL;
  default:
    return MUX_DIAG1_ROUTE_UNKNOWN;
  }
}

static bool mux_diag1_priority_consistent(void) {
  return diag1.nvic_taken && diag1.priority_consistent_cached;
}

static uint32_t mux_diag1_clip_overlap(int32_t start, int32_t end,
                                       int32_t lo, int32_t hi) {
  const int32_t s = start < lo ? lo : start;
  const int32_t e = end > hi ? hi : end;
  return e > s ? (uint32_t)(e - s) : 0u;
}

// Fix4 deferred correlation: the Fix3 finalize body, run in
// the main loop over the captured raw record + USB copies.
// Classification/residual logic unchanged.
static void mux_diag1_correlate(const mux_diag1_raw_t *raw,
                                const mux_diag1_usb_entry_t *captured,
                                mux_diag1_adc_result_t *result) {
  const mux_diag1_adc_input_t *input = &raw->input;
  memset(result, 0, sizeof(*result));
  result->usb_class = MUX_DIAG1_USB_CLASS_UNKNOWN;
  result->adc_seq = raw->adc_seq;
  result->t0_cycles = input->first_t0_cycle - input->entry_cycle;
  const uint32_t exit_rel = input->exit_cycle - input->entry_cycle;
  const int32_t t0_rel = (int32_t)result->t0_cycles;
  bool missing_history = raw->missing > 0u;
  bool invalid_time_possible = false;
  bool log_missing_possible_t0 = false;
  bool log_invalid_t0 = false;
  uint32_t missing = raw->missing;
  if (exit_rel >= 0x80000000u || result->t0_cycles >= 0x80000000u ||
      (raw->packed & (1u << 7)) != 0u) {
    // bit7: finish found core/post_core/inclusive at or
    // past half range (post_core alone can be invalid with
    // a usable [a0,a1) window); the candidate still reaches
    // deferred so it terminates as UNKNOWN / invalid_time
    // with null residuals instead of blocking the queue.
    invalid_time_possible = true;
  }
  const bool usb_prio_mismatch = (raw->packed & (1u << 5)) != 0u;
  const bool priority_consistent = (raw->packed & (1u << 6)) != 0u;
  const bool generation_mismatch = (raw->packed & (1u << 0)) != 0u;
  result->generation_mismatch = generation_mismatch;
  bool segment_unknown = false;
  mux_diag1_interval_t *segments = diag1.finalize_segments;
  const uint32_t segment_count =
      mux_diag1_build_segments_ex(input, segments, &segment_unknown);
  result->segment_unknown = segment_unknown;
  mux_diag1_interval_t *usb_intervals = diag1.finalize_usb;
  mux_diag1_interval_t *occupied_intervals =
      diag1.finalize_usb_occupied;
  mux_diag1_evidence_usb_t *evidence_usb = diag1.finalize_evidence;
  uint32_t evidence_stored = 0u;
  uint32_t evidence_candidates = 0u;
  mux_diag1_overlap_result_t *overlap_ptr = &diag1.finalize_overlap;
  mux_diag1_overlap_result_t *occupied_ptr =
      &diag1.finalize_occupied_overlap;
#define overlap (*overlap_ptr)
#define occupied_overlap (*occupied_ptr)
  memset(overlap_ptr, 0, sizeof(*overlap_ptr));
  memset(occupied_ptr, 0, sizeof(*occupied_ptr));
  uint32_t contradiction_reason = MUX_DIAG1_UNKNOWN_NONE;

  if (!generation_mismatch) {
    uint32_t usb_interval_count = 0u;
    uint32_t occupied_interval_count = 0u;
    for (uint32_t ci = 0u; ci < raw->usb_captured_count; ci++) {
      mux_diag1_usb_entry_t entry = captured[ci];
    const int32_t rel_start =
        (int32_t)(entry.entry_cycle - input->entry_cycle);
    const uint32_t duration = entry.exit_cycle - entry.entry_cycle;
    const bool handler_valid =
        (entry.flags & MUX_DIAG1_USB_FLAG_HANDLER_END_VALID) != 0u &&
        duration < 0x80000000u;
    const int32_t rel_end =
        (int32_t)(entry.exit_cycle - input->entry_cycle);
    const bool log_valid =
        (entry.flags & MUX_DIAG1_USB_FLAG_LOG_END_VALID) != 0u &&
        (entry.log_end_cycle - entry.exit_cycle) < 0x80000000u &&
        (entry.log_end_cycle - entry.entry_cycle) < 0x80000000u;
    const int32_t rel_log_end =
        (int32_t)(entry.log_end_cycle - input->entry_cycle);
    if (!handler_valid) {
      // Raw times are kept in evidence; the interval cannot
      // be placed, so this ISR cannot be confirmed.  Fix2:
      // an in-scope time anomaly is an evidence candidate,
      // counted before the storage cap check.
      invalid_time_possible = true;
      diag1.incomplete_event_count++;
      evidence_candidates++;
      if (evidence_stored < MUX_DIAG1_EVIDENCE_USB_MAX) {
        evidence_usb[evidence_stored].entry = entry;
        evidence_usb[evidence_stored].overlap_t0 = 0u;
        evidence_usb[evidence_stored].overlap_total = 0u;
        evidence_usb[evidence_stored].overlap_t0_occupied = 0u;
        evidence_stored++;
      }
      continue;
    }
    const uint32_t handler_t0 = mux_diag1_clip_overlap(
        rel_start, rel_end, 0, t0_rel);
    const uint32_t occupied_t0 =
        log_valid ? mux_diag1_clip_overlap(rel_start, rel_log_end, 0,
                                           t0_rel)
                  : 0u;
    if (handler_t0 > 0u) {
      result->t0_handler_event_count++;
    }
    if (occupied_t0 > 0u) {
      result->t0_occupied_event_count++;
    }
    bool log_anomaly_candidate = false;
    if (!log_valid && rel_start < t0_rel) {
      // Occupied extent unknown.  Fix2: this accumulates
      // over all events and is never cleared by a later
      // normal event.  When the handler itself overlaps
      // T0 (even if u1 is at/after the T0 end) the class
      // can still be confirmed by u1, but both residuals
      // stay invalid and the confirmed occupied overlap
      // is not issued.  With no handler overlap, an
      // occupied interval that could still reach T0 makes
      // the overlap itself unknown.  Events starting
      // at/after the T0 end cannot affect T0 and are
      // excluded.
      if (handler_t0 > 0u) {
        log_invalid_t0 = true;
        log_anomaly_candidate = true;
      } else if (rel_end < t0_rel) {
        log_missing_possible_t0 = true;
        log_anomaly_candidate = true;
      }
    }
    if (handler_t0 > 0u || occupied_t0 > 0u) {
      // F5 NVIC cross-check for this event.
      uint32_t reason = MUX_DIAG1_UNKNOWN_NONE;
      if ((entry.flags & MUX_DIAG1_USB_FLAG_DMA1_VALID) == 0u ||
          (entry.flags & MUX_DIAG1_USB_FLAG_RETTO_VALID) == 0u ||
          !diag1.nvic_taken) {
        reason = MUX_DIAG1_UNKNOWN_NVIC_STATE_MISSING;
      } else if ((entry.flags & MUX_DIAG1_USB_FLAG_DMA1_ACTIVE) ==
                 0u) {
        reason = MUX_DIAG1_UNKNOWN_DMA1_INACTIVE;
      } else if ((entry.flags & MUX_DIAG1_USB_FLAG_RETTO_BASE) !=
                 0u) {
        reason = MUX_DIAG1_UNKNOWN_RETTO_BASE;
      } else if (!priority_consistent) {
        reason = MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT;
      }
      if (reason != MUX_DIAG1_UNKNOWN_NONE) {
        result->contradiction_event_count++;
        if (contradiction_reason == MUX_DIAG1_UNKNOWN_NONE) {
          contradiction_reason = reason;
        }
      }
    }
    const bool handler_in_window =
        rel_end > 0 && rel_start < (int32_t)exit_rel;
    const bool occupied_in_window =
        log_valid && rel_log_end > 0 &&
        rel_start < (int32_t)exit_rel;
    if (handler_in_window &&
        usb_interval_count < MUX_DIAG1_RING_ENTRIES) {
      usb_intervals[usb_interval_count].start = rel_start;
      usb_intervals[usb_interval_count].end = rel_end;
      usb_intervals[usb_interval_count].segment = 0u;
      usb_interval_count++;
    }
    if (occupied_in_window &&
        occupied_interval_count < MUX_DIAG1_RING_ENTRIES) {
      occupied_intervals[occupied_interval_count].start = rel_start;
      occupied_intervals[occupied_interval_count].end = rel_log_end;
      occupied_intervals[occupied_interval_count].segment = 0u;
      occupied_interval_count++;
    }
    // Fix2 candidate: positive handler overlap with the
    // correlation window [a0,a1), positive occupied-only
    // overlap, or an in-scope time anomaly -- once per
    // serial, counted before the storage cap check.
    // Events beyond the cap still contribute to the
    // unions, contradiction, missing and classification
    // above; the cap alone never invalidates residuals.
    const bool candidate =
        mux_diag1_clip_overlap(rel_start, rel_end, 0,
                               (int32_t)exit_rel) > 0u ||
        (log_valid &&
         mux_diag1_clip_overlap(rel_start, rel_log_end, 0,
                                (int32_t)exit_rel) > 0u) ||
        log_anomaly_candidate;
    if (candidate) {
      evidence_candidates++;
    }
    if (candidate &&
        evidence_stored < MUX_DIAG1_EVIDENCE_USB_MAX) {
      mux_diag1_interval_t one = {rel_start, rel_end, 0u};
      mux_diag1_overlap_result_t *one_result =
          &diag1.finalize_one_overlap;
      mux_diag1_overlap(segments, segment_count, &one, 1u,
                        (int32_t)exit_rel, one_result);
      evidence_usb[evidence_stored].entry = entry;
      evidence_usb[evidence_stored].overlap_t0 = handler_t0;
      evidence_usb[evidence_stored].overlap_total =
          one_result->total_overlap_cycles;
      evidence_usb[evidence_stored].overlap_t0_occupied =
          occupied_t0;
      evidence_stored++;
    }
    }
    mux_diag1_overlap(segments, segment_count, usb_intervals,
                      usb_interval_count, (int32_t)exit_rel,
                      overlap_ptr);
    mux_diag1_overlap(segments, segment_count, occupied_intervals,
                      occupied_interval_count, (int32_t)exit_rel,
                      occupied_ptr);
  }
  result->missing_count = missing;
  result->usb_event_count = overlap.total_event_count;
  result->t0_overlap_cycles =
      overlap.segment_overlap_cycles[MUX_DIAG1_SEG_T0];
  result->t0_handler_overlap_cycles = result->t0_overlap_cycles;
  result->t0_occupied_overlap_cycles =
      occupied_overlap.segment_overlap_cycles[MUX_DIAG1_SEG_T0];
  result->total_overlap_cycles = overlap.total_overlap_cycles;
  result->unclassified_cycles = overlap.unclassified_cycles;
  const bool history_complete = !generation_mismatch &&
                                !missing_history &&
                                !invalid_time_possible &&
                                !usb_prio_mismatch;
  result->history_complete = history_complete;
  result->usb_evidence_candidate_count = evidence_candidates;
  result->usb_stored_count = evidence_stored;
  result->usb_evidence_omitted_count =
      evidence_candidates - evidence_stored;
  // Occupied completeness is separate from residual
  // validity: a contradiction-only UNKNOWN keeps its valid
  // overlaps (complete), while a T0-affecting missing/
  // invalid u2 or incomplete history makes the confirmed
  // occupied overlap unissuable (raw union kept).
  result->route = mux_diag1_route_for(
      input->publish_outcome, input->legacy_count,
      input->total_count, input->first_fault_relation);
  result->retry = input->total_count > input->legacy_count;
  result->occupied_complete = history_complete &&
                              !log_invalid_t0 &&
                              !log_missing_possible_t0 &&
                              !invalid_time_possible;

  // F5 classification: a contradiction anywhere in T0 makes
  // the whole T0 UNKNOWN, ahead of a normal event; a
  // contradiction outside T0 never erases a T0 verdict.
  uint32_t unknown_reason = MUX_DIAG1_UNKNOWN_NONE;
  if (generation_mismatch) {
    unknown_reason = MUX_DIAG1_UNKNOWN_GENERATION_MISMATCH;
  } else if (missing_history) {
    unknown_reason = MUX_DIAG1_UNKNOWN_MISSING_HISTORY;
  } else if (usb_prio_mismatch) {
    unknown_reason = MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT;
  } else if (result->contradiction_event_count > 0u) {
    unknown_reason = contradiction_reason;
  } else if (invalid_time_possible) {
    unknown_reason = MUX_DIAG1_UNKNOWN_INVALID_TIME;
  } else if (result->t0_occupied_overlap_cycles > 0u ||
             result->t0_handler_overlap_cycles > 0u) {
    result->usb_class = MUX_DIAG1_USB_CLASS_YES;
  } else if (log_missing_possible_t0) {
    unknown_reason = MUX_DIAG1_UNKNOWN_LOG_END_MISSING;
  } else {
    result->usb_class = MUX_DIAG1_USB_CLASS_NO;
  }
  if (unknown_reason != MUX_DIAG1_UNKNOWN_NONE) {
    result->usb_class = MUX_DIAG1_USB_CLASS_UNKNOWN;
  }
  result->unknown_reason = unknown_reason;

  // F1 confirmed residuals: only with a definite class,
  // complete history, no contradiction and valid time+log
  // for every T0 event.  Raw overlaps are kept regardless.
  // Fix3 F3-1: classification (can the overlap be decided?)
  // and residuals (can the overlap time be confirmed?) are
  // independent, so the invalid reason comes from the event
  // flags, never from the final unknown_reason alone: a
  // USB priority mismatch with no events is CONTRADICTION
  // even at zero individual contradictions, and a missing
  // u2 that may have reached T0 stays LOG_INVALID even when
  // a later normal event confirms YES.  UNKNOWN_CLASS is
  // unreachable on a normal incomplete path; the v3 CLI
  // keeps rejecting it there as corruption.
  const bool residual_ok =
      result->usb_class != MUX_DIAG1_USB_CLASS_UNKNOWN &&
      history_complete && result->occupied_complete &&
      result->t0_handler_overlap_cycles <= result->t0_cycles &&
      result->t0_occupied_overlap_cycles <= result->t0_cycles &&
      result->t0_occupied_overlap_cycles >=
          result->t0_handler_overlap_cycles;
  result->handler_residual_valid = residual_ok;
  result->occupied_residual_valid = residual_ok;
  if (residual_ok) {
    result->residual_reason = MUX_DIAG1_RESIDUAL_OK;
  } else if (generation_mismatch) {
    result->residual_reason = MUX_DIAG1_RESIDUAL_GENERATION_MISMATCH;
  } else if (missing_history) {
    result->residual_reason = MUX_DIAG1_RESIDUAL_MISSING_HISTORY;
  } else if (usb_prio_mismatch ||
             result->contradiction_event_count > 0u) {
    // Only the dedicated OTGHS/WKUP mutual-mismatch bit:
    // a DMA1-only priority anomaly never lands here, and
    // neither the individual count nor the event list is
    // inflated to carry the reason.
    result->residual_reason = MUX_DIAG1_RESIDUAL_CONTRADICTION;
  } else if (invalid_time_possible) {
    result->residual_reason = MUX_DIAG1_RESIDUAL_INVALID_TIME;
  } else if (log_invalid_t0 || log_missing_possible_t0) {
    result->residual_reason = MUX_DIAG1_RESIDUAL_LOG_INVALID;
  } else if (result->t0_handler_overlap_cycles > result->t0_cycles ||
             result->t0_occupied_overlap_cycles > result->t0_cycles) {
    result->residual_reason = MUX_DIAG1_RESIDUAL_OVERLAP_EXCEEDS_T0;
  } else {
    result->residual_reason = MUX_DIAG1_RESIDUAL_UNKNOWN_CLASS;
  }

  if (result->usb_class == MUX_DIAG1_USB_CLASS_UNKNOWN) {
    diag1.adc_isr_unknown++;
    diag1.missing_event_count += missing;
  }
  if (result->contradiction_event_count > 0u) {
    diag1.contradiction_event_count +=
        result->contradiction_event_count;
    diag1.contradiction_adc_isr_count++;
  }
  if (segment_unknown) {
    diag1.segment_unknown_count++;
  }
  // Raw overlap aggregates only from complete-history ISRs:
  // an incomplete ISR's observed overlap is a lower bound
  // and must not silently undercount as if complete.  A
  // contradiction UNKNOWN with complete history still
  // contributes its raw overlaps.
  if (history_complete) {
    if (overlap.total_event_count > 0u) {
      diag1.adc_isr_with_usb++;
      diag1.usb_events_overlapping += overlap.total_event_count;
    }
    if (result->t0_occupied_overlap_cycles > 0u) {
      diag1.t0_raw_overlap_isr_count++;
      diag1.t0_raw_overlap_event_count +=
          result->t0_occupied_event_count;
    }
    diag1.total_overlap_cycles += overlap.total_overlap_cycles;
    diag1.unclassified_cycles += overlap.unclassified_cycles;
    for (uint32_t seg = 0u; seg < MUX_DIAG1_SEG_COUNT; seg++) {
      diag1.segment_event_count[seg] +=
          overlap.segment_event_count[seg];
      if (overlap.segment_has_usb[seg]) {
        diag1.segment_isr_count[seg]++;
      }
      diag1.segment_overlap_cycles[seg] +=
          overlap.segment_overlap_cycles[seg];
    }
  }
  const uint32_t group = result->usb_class == MUX_DIAG1_USB_CLASS_YES
                             ? 0u
                             : (result->usb_class ==
                                        MUX_DIAG1_USB_CLASS_NO
                                    ? 1u
                                    : 2u);
  diag1.t0_group_count[group]++;
  diag1.t0_group_total[group] += result->t0_cycles;
  if (result->t0_cycles > diag1.t0_group_max[group]) {
    diag1.t0_group_max[group] = result->t0_cycles;
  }
#define D1_FILL(kind)                                                          \
  do {                                                                         \
    mux_diag1_fill_evidence((kind), raw, result, evidence_usb,               \
                            evidence_stored);                                  \
    result->evidence_filled_mask |= 1u << (kind);                              \
  } while (0)
  if (result->t0_cycles > MUX_DIAG1_T0_OVER_CYCLES) {
    diag1.t0_group_over[group]++;
    if (!diag1.evidence_valid[MUX_DIAG1_EVIDENCE_FIRST_T0_OVER]) {
      D1_FILL(MUX_DIAG1_EVIDENCE_FIRST_T0_OVER);
    }
  }
  if (!diag1.evidence_valid[MUX_DIAG1_EVIDENCE_MAX_T0] ||
      result->t0_cycles > diag1.evidence_t0[MUX_DIAG1_EVIDENCE_MAX_T0]) {
    D1_FILL(MUX_DIAG1_EVIDENCE_MAX_T0);
  }
  if (result->usb_class == MUX_DIAG1_USB_CLASS_NO &&
      (!diag1.evidence_valid[MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB] ||
       result->t0_cycles >
           diag1.evidence_t0[MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB])) {
    D1_FILL(MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB);
  }
  const bool outcome_fault =
      input->publish_outcome == MUX_DIAG1_OUTCOME_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_GUARD_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_COMMIT_FAIL;
  if (outcome_fault &&
      !diag1.evidence_valid[MUX_DIAG1_EVIDENCE_FIRST_FAULT]) {
    D1_FILL(MUX_DIAG1_EVIDENCE_FIRST_FAULT);
  }
  const bool deadline_fail =
      input->deadline_next_start ||
      input->early_action == MUX_DMA_EARLY_DEADLINE_BEFORE_START ||
      (input->early_cause_bits & MUX_DMA_EARLY_BIT_TIME_LIMIT) != 0u;
  if (deadline_fail &&
      !diag1.evidence_valid
           [MUX_DIAG1_EVIDENCE_FIRST_RETRY_DEADLINE_FAIL]) {
    D1_FILL(MUX_DIAG1_EVIDENCE_FIRST_RETRY_DEADLINE_FAIL);
  }
#undef D1_FILL
#undef overlap
#undef occupied_overlap
}

// Fix4 ISR capture: disposition + bounded raw/USB copy only.
// No ring-wide correlation, interval union, evidence
// expansion or mask building runs here.
void mux_diag1_adc_finalize(const mux_diag1_adc_input_t *input,
                            mux_diag1_adc_result_t *result) {
  // Fix6: no full result memset in the ISR; every field
  // finish/deferred reads from this hand-off is set below
  // or on the disposition branches.
  result->usb_class = MUX_DIAG1_USB_CLASS_UNKNOWN;
  result->adc_seq = 0u;
  result->record_started = false;
  result->disposition = MUX_DIAG1_DISP_NONE;
  result->slot_index = 0u;
  result->reason_mask = 0u;
  result->generation_mismatch = false;
  result->path = MUX_DIAG1_PATH_NORMAL_DETAILED;
  result->t0_cycles = input->first_t0_cycle - input->entry_cycle;
  if (!diag1.c1_active && diag1.c1_end_count > 0u &&
      diag1.c1_end_count >= diag1.c1_start_count) {
    return; // frozen after C0 fallback / both-stopped
  }
  mux_diag1_adc_begin();
  diag1.adc_isr_count++;
  result->adc_seq = diag1.adc_isr_count;
  result->record_started = true;
  // Fix6 F6-4: next-entry interval for the previous
  // event, applied in finish (same ISR) so finalize
  // stays light.
  diag1.prev_next_seq = diag1.prev_adc_seq;
  diag1.prev_next_reset_id = diag1.prev_adc_reset_id;
  diag1.prev_next_start_serial = diag1.prev_adc_start_serial;
  diag1.prev_next_entry_cycle = diag1.prev_adc_entry_cycle;
  diag1.prev_next_interval =
      input->entry_cycle - diag1.prev_adc_entry_cycle;
  diag1.prev_next_state =
      !diag1.prev_adc_valid ? MUX_DIAG1_NEXT_NONE
      : result->adc_seq == diag1.prev_adc_seq + 1u
          ? MUX_DIAG1_NEXT_IMMEDIATE
          : MUX_DIAG1_NEXT_INTERVENING;
  diag1.prev_adc_valid = true;
  diag1.prev_adc_seq = result->adc_seq;
  diag1.prev_adc_reset_id = input->reset_id;
  diag1.prev_adc_start_serial = input->start_serial;
  diag1.prev_adc_entry_cycle = input->entry_cycle;
#if HMK_MUX_DIAG1_POST_A2
  // Fix7 F7-5: close the previous post-a2 max records'
  // next-entry interval (next a0 - that ISR's a0).  An
  // ambiguous (>= half DWT wrap) interval stays null.
  if (diag1.prev_post_valid &&
      diag1.prev_post_path < MUX_DIAG1_PATH_COUNT) {
    const uint32_t interval =
        input->entry_cycle - diag1.prev_post_entry_cycle;
    if (interval < 0x80000000u) {
      for (uint32_t k = 0u; k < MUX_DIAG1_POST_RECORD_COUNT;
           k++) {
        mux_diag1_post_record_t *rec =
            &diag1.post_records[diag1.prev_post_path][k];
        if (rec->valid &&
            rec->adc_seq == diag1.prev_post_seq &&
            rec->entry_cycle == diag1.prev_post_entry_cycle &&
            !rec->next_entry_valid) {
          rec->next_entry_interval = interval;
          rec->next_entry_valid = true;
        }
      }
    }
  }
#endif
  result->route = mux_diag1_route_for(
      input->publish_outcome, input->legacy_count, input->total_count,
      input->first_fault_relation);
  result->retry = input->total_count > input->legacy_count;
  const bool usb_prio_mismatch =
      (diag1.nvic_unexpected_mask &
       MUX_DIAG1_NVIC_UNEXPECTED_USB_PRIO_MISMATCH) != 0u;
  const bool priority_consistent = mux_diag1_priority_consistent();
  const bool generation_mismatch =
      diag1.generation_break_pending ||
      (diag1.adc_started &&
       (input->start_serial != diag1.last_start_serial ||
        input->reset_id != diag1.last_reset_id));
  result->generation_mismatch = generation_mismatch;
  diag1.generation_break_pending = false;
  if (generation_mismatch) {
    diag1.generation_mismatch_count++;
  }
  if (result->t0_cycles > MUX_DIAG1_T0_OVER_CYCLES) {
    diag1.t0_over_count++;
  }
  if (input->deadline_next_start) {
    diag1.unresolved_deadline_next_start_count++;
  }
  diag1.adc_started = true;
  diag1.last_start_serial = input->start_serial;
  diag1.last_reset_id = input->reset_id;
  diag1.last_adc_exit_cycle = input->exit_cycle;
  diag1.last_adc_uptime_ms = input->uptime_ms;
  diag1.last_adc_uptime_valid = input->uptime_valid;

  // Fix5: fixed published range for this ISR, as a
  // consistent (pub_pos, latest) pair.  A publish race is
  // never waited out and never proves no-USB.
  uint32_t pub_pos = 0u;
  uint32_t latest = 0u;
  const bool usb_snapshot_ok =
      mux_diag1_usb_snapshot(&pub_pos, &latest);
  const uint32_t unconsumed =
      usb_snapshot_ok ? pub_pos - diag1.consumed_pos : 1u;
  const bool outcome_fault =
      input->publish_outcome == MUX_DIAG1_OUTCOME_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_GUARD_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_COMMIT_FAIL;
  const bool deadline_fail =
      input->deadline_next_start ||
      input->early_action == MUX_DMA_EARLY_DEADLINE_BEFORE_START ||
      (input->early_cause_bits & MUX_DMA_EARLY_BIT_TIME_LIMIT) != 0u;
  uint32_t reasons = 0u;
  if (!usb_snapshot_ok || unconsumed != 0u) {
    reasons |= MUX_DIAG1_REASON_USB_UNCONSUMED;
  }
  const bool first_ht = input->publish_outcome == MUX_DIAG1_OUTCOME_HELD &&
                        !diag1.ht_claimed &&
                        mux_diag1_load_acquire(&diag1.dedicated_ht.state) ==
                            MUX_DIAG1_RAW_FREE;
  if (first_ht) {
    reasons |= MUX_DIAG1_REASON_FIRST_HT;
  }
  const bool first_fault = outcome_fault && !diag1.fault_claimed;
  if (first_fault) {
    reasons |= MUX_DIAG1_REASON_FIRST_FAULT;
  }
  if (result->t0_cycles > MUX_DIAG1_T0_OVER_CYCLES &&
      !diag1.first_t0_over_claimed) {
    reasons |= MUX_DIAG1_REASON_FIRST_T0_OVER;
  }
  if (result->t0_cycles > diag1.isr_max_t0_seen) {
    reasons |= MUX_DIAG1_REASON_MAX_T0;
  }
  const bool fast_eligible = !generation_mismatch && priority_consistent &&
                             !usb_prio_mismatch && usb_snapshot_ok &&
                             unconsumed == 0u;
  const uint32_t no_usb_seen =
      (diag1.isr_max_no_usb_fast_valid &&
       diag1.isr_max_no_usb_fast_start_serial ==
           input->start_serial &&
       diag1.isr_max_no_usb_fast_reset_id == input->reset_id)
          ? diag1.isr_max_no_usb_fast_seen
          : 0u;
  if (fast_eligible && result->t0_cycles > no_usb_seen) {
    reasons |= MUX_DIAG1_REASON_MAX_T0_NO_USB;
  }
  if (deadline_fail && !diag1.first_deadline_claimed) {
    reasons |= MUX_DIAG1_REASON_FIRST_DEADLINE_FAIL;
  }
  if (generation_mismatch) {
    reasons |= MUX_DIAG1_REASON_GENERATION_MISMATCH;
  }
  if (usb_prio_mismatch) {
    reasons |= MUX_DIAG1_REASON_PRIO_MISMATCH;
  }
  result->reason_mask = reasons;
  // isr_max_t0_seen is consumed only when the candidate is
  // actually captured below (queued/dedicated): a queue-full
  // drop must not swallow the max reason, so the next-best
  // ISR still earns MAX_T0 and the max evidence stays the
  // max of processed candidates, with the dropped count
  // marking the loss.  First-come ties are kept (strict >).

  // Cutoff: after the first fault is claimed, secondary
  // faults (and later ISRs) get immediate counters only.
  // First-HT / first-fault dedicated capture is exempt.
  if (diag1.fault_claimed && !first_fault && !first_ht &&
      (reasons & (MUX_DIAG1_REASON_FIRST_T0_OVER |
                  MUX_DIAG1_REASON_FIRST_DEADLINE_FAIL |
                  MUX_DIAG1_REASON_MAX_T0)) == 0u) {
    result->disposition = MUX_DIAG1_DISP_CUTOFF;
    diag1.disp_cutoff++;
    if (usb_snapshot_ok) {
      diag1.consumed_pos = pub_pos;
      diag1.consumed_seq = latest;
    }
    return;
  }
  if (reasons == 0u && fast_eligible) {
    // NO proof: USB (prio 0) preempts ADC (prio 1) and
    // publishes before ADC resumes, so any T0-overlapping
    // event would be unconsumed at a1.  None is.
    result->disposition = MUX_DIAG1_DISP_FAST_NO;
    result->usb_class = MUX_DIAG1_USB_CLASS_NO;
    diag1.disp_fast_no++;
    diag1.fast_no_total_lo += result->t0_cycles;
    if (diag1.fast_no_total_lo < result->t0_cycles) {
      diag1.fast_no_total_hi++;
    }
    if (result->t0_cycles > diag1.fast_no_max) {
      diag1.fast_no_max = result->t0_cycles;
    }
    if (result->t0_cycles > MUX_DIAG1_T0_OVER_CYCLES) {
      diag1.fast_no_over++;
    }
    return;
  }
  if (reasons == MUX_DIAG1_REASON_PRIO_MISMATCH) {
    result->disposition = MUX_DIAG1_DISP_PRIO_UNKNOWN;
    diag1.disp_prio_unknown++;
    diag1.prio_unknown_total_lo += result->t0_cycles;
    if (diag1.prio_unknown_total_lo < result->t0_cycles) {
      diag1.prio_unknown_total_hi++;
    }
    if (result->t0_cycles > diag1.prio_unknown_max) {
      diag1.prio_unknown_max = result->t0_cycles;
    }
    if (result->t0_cycles > MUX_DIAG1_T0_OVER_CYCLES) {
      diag1.prio_unknown_over++;
    }
    if (usb_snapshot_ok) {
      diag1.consumed_pos = pub_pos;
      diag1.consumed_seq = latest;
    }
    return;
  }

  // Candidate: dedicated slot or queue.
  mux_diag1_raw_t *raw;
  mux_diag1_usb_entry_t *usb_dst;
  bool use_pool = false;
  if (first_ht) {
    raw = &diag1.dedicated_ht;
    usb_dst = diag1.dedicated_ht_usb;
    result->disposition = MUX_DIAG1_DISP_DEDICATED_HT;
  } else if (first_fault) {
    raw = &diag1.dedicated_fault;
    usb_dst = diag1.dedicated_fault_usb;
    result->disposition = MUX_DIAG1_DISP_DEDICATED_FAULT;
  } else {
    const uint32_t depth =
        mux_diag1_load_acquire(&diag1.queue_head) -
        mux_diag1_load_acquire(&diag1.queue_tail);
    if (depth >= MUX_DIAG1_QUEUE_ENTRIES) {
      result->disposition = MUX_DIAG1_DISP_DROPPED;
      diag1.disp_dropped++;
      return; // consumed not advanced: next candidate recaptures
    }
    result->slot_index = mux_diag1_load_acquire(&diag1.queue_head) &
                         (MUX_DIAG1_QUEUE_ENTRIES - 1u);
    raw = &diag1.queue[result->slot_index];
    usb_dst = NULL;
    use_pool = true;
    result->disposition = MUX_DIAG1_DISP_QUEUED;
    if (depth + 1u > diag1.queue_max_depth) {
      diag1.queue_max_depth = depth + 1u;
    }
  }
  if (first_ht) {
    diag1.ht_claimed = true;
  }
  if (first_fault) {
    diag1.fault_claimed = true;
    diag1.cutoff_start_seq = result->adc_seq;
  }
  if ((reasons & MUX_DIAG1_REASON_FIRST_T0_OVER) != 0u) {
    diag1.first_t0_over_claimed = true;
  }
  if ((reasons & MUX_DIAG1_REASON_FIRST_DEADLINE_FAIL) != 0u) {
    diag1.first_deadline_claimed = true;
  }
  if (result->t0_cycles > diag1.isr_max_t0_seen) {
    diag1.isr_max_t0_seen = result->t0_cycles;
  }
  // Fix5: the USB-less comparison max advances only when
  // this ISR was fast-eligible (no unconsumed USB, history
  // and generation healthy, priority consistent) and its
  // raw record storage is confirmed (dedicated HT/fault or
  // normal queue; a queue-full drop returned above and
  // never reaches here).  Deferred completion is not
  // awaited; ties keep the first capture (strict >).
  if (fast_eligible && result->t0_cycles > no_usb_seen) {
    diag1.isr_max_no_usb_fast_seen = result->t0_cycles;
    diag1.isr_max_no_usb_fast_start_serial = input->start_serial;
    diag1.isr_max_no_usb_fast_reset_id = input->reset_id;
    diag1.isr_max_no_usb_fast_valid = true;
  }
  diag1.disp_enqueued++;

  __atomic_store_n(&raw->state, MUX_DIAG1_RAW_FILLING,
                   __ATOMIC_RELEASE);
  // Fix6 F6-1: copy only the judgement/detail scalars and
  // the valid attempts.  With fill_detail (firmware) the
  // attempts are transcribed once, directly into this
  // owned slot; FAST_NO never reaches here.  Unused
  // attempt slots keep old bytes but are bounded by
  // total_count in correlate/evidence/assemble, so they
  // are never exposed.
  {
    const uint32_t valid_attempts =
        input->total_count < 3u ? input->total_count : 3u;
    memcpy(&raw->input, input,
           offsetof(mux_diag1_adc_input_t, attempts));
    if (input->fill_detail != NULL) {
      input->fill_detail(&raw->input);
    } else {
      memcpy(raw->input.attempts, input->attempts,
             valid_attempts * sizeof(mux_diag1_attempt_t));
    }
    memcpy(&raw->input.old_fault_reason,
           &input->old_fault_reason,
           sizeof(mux_diag1_adc_input_t) -
               offsetof(mux_diag1_adc_input_t,
                        old_fault_reason));
    raw->input.fill_detail = NULL;
  }
  raw->adc_seq = result->adc_seq;
  raw->reason_mask = reasons;
  raw->route = result->route;
  raw->enqueue_cycle = input->exit_cycle;
  raw->packed = (generation_mismatch ? (1u << 0) : 0u) |
                (usb_prio_mismatch ? (1u << 5) : 0u) |
                (priority_consistent ? (1u << 6) : 0u);
  if (diag1.prev_good_inclusive_valid &&
      diag1.prev_good_inclusive_start_serial == input->start_serial &&
      diag1.prev_good_inclusive_reset_id == input->reset_id) {
    raw->packed |= 1u << 2;
    raw->prev_good_inclusive_cycles = diag1.prev_good_inclusive_cycles;
  }
  if (diag1.c1_config.present &&
      diag1.c1_config.start_serial == input->start_serial &&
      diag1.c1_config.reset_id == input->reset_id) {
    raw->packed |= 1u << 3;
    raw->c1_config_start_cycle = diag1.c1_config.start_cycle;
    if (diag1.c1_config.config.clock_valid) {
      raw->packed |= 1u << 4;
      raw->c1_hclk_hz = diag1.c1_config.config.hclk_hz;
      raw->c1_pclk1_hz = diag1.c1_config.config.pclk1_hz;
      raw->c1_pclk2_hz = diag1.c1_config.config.pclk2_hz;
      raw->c1_tmr2_hz = diag1.c1_config.config.tmr2_hz;
      raw->c1_adc_hz = diag1.c1_config.config.adc_hz;
      raw->c1_period_n = diag1.c1_config.config.period_n;
      raw->c1_compare_k = diag1.c1_config.config.compare_k;
      raw->c1_requested_delay_us =
          diag1.c1_config.config.requested_delay_us;
    }
  }
  // Bounded USB capture copy (candidate-related events).
  // Fix5: the scan range is fixed at snapshot time and
  // the loop ends by count (min(unconsumed, ring size));
  // events published during the ISR are not chased, and
  // sequence order is never judged by integer comparison.
  raw->missing = 0u;
  raw->usb_captured_count = 0u;
  raw->usb_latest_seq = latest;
  raw->usb_first_seq =
      diag1.consumed_seq == 0u
          ? 1u
          : mux_diag1_seq_next(diag1.consumed_seq);
  if (generation_mismatch) {
    if (usb_snapshot_ok) {
      diag1.consumed_pos = pub_pos;
      diag1.consumed_seq = latest;
    }
    raw->usb_first_seq =
        latest == 0u ? 1u : mux_diag1_seq_next(latest);
  } else if (!usb_snapshot_ok) {
    // Publish race: history unrecoverable for this ISR,
    // consumed not advanced, no fabricated valid event.
    raw->missing = 1u;
    diag1.read_race_count++;
  } else {
    uint32_t scan_count = unconsumed;
    if (scan_count > MUX_DIAG1_RING_ENTRIES) {
      const uint32_t lost = scan_count - MUX_DIAG1_RING_ENTRIES;
      raw->missing += lost;
      diag1.ring_overwrite_count += lost;
      scan_count = MUX_DIAG1_RING_ENTRIES;
    }
    const uint32_t start_pos = pub_pos - scan_count;
    if (scan_count > 0u) {
      raw->usb_first_seq =
          mux_diag1_seq_at(latest, pub_pos, start_pos);
    }
    uint32_t new_consumed_pos = pub_pos;
    uint32_t new_consumed_seq = latest;
    const uint32_t exit_rel = input->exit_cycle - input->entry_cycle;
    // Fix6: one-direction scan; the sequence advances by
    // one per element instead of being recomputed from
    // the head (seq_at) for every element.
    uint32_t seq = raw->usb_first_seq;
    uint32_t pool_head =
        use_pool ? mux_diag1_load_acquire(&diag1.pool_head) : 0u;
    const uint32_t pool_tail =
        use_pool ? mux_diag1_load_acquire(&diag1.pool_tail) : 0u;
    for (uint32_t i = 0u; i < scan_count; i++) {
      const uint32_t pos = start_pos + i;
      const mux_diag1_usb_entry_t *slot =
          &diag1.ring[pos & (MUX_DIAG1_RING_ENTRIES - 1u)];
      const uint32_t seq_before =
          __atomic_load_n((uint32_t *)&slot->seq, __ATOMIC_ACQUIRE);
      mux_diag1_usb_entry_t entry;
      entry.seq = seq_before;
      entry.irq_id = slot->irq_id;
      entry.entry_cycle = slot->entry_cycle;
      entry.exit_cycle = slot->exit_cycle;
      entry.log_end_cycle = slot->log_end_cycle;
      entry.gintsts = slot->gintsts;
      entry.gintmsk = slot->gintmsk;
      entry.pending = slot->pending;
      entry.flags = slot->flags;
      entry.ms_at_exit = slot->ms_at_exit;
      const uint32_t seq_after =
          __atomic_load_n((uint32_t *)&slot->seq, __ATOMIC_ACQUIRE);
      if (seq_before != seq || seq_after != seq) {
        raw->missing++;
        if (seq_after != seq_before) {
          diag1.read_race_count++;
        } else if (seq_before != 0u) {
          // A different published sequence in this slot:
          // overwritten by a later position (distance in
          // the 1..MAX cycle, never integer comparison).
          diag1.ring_overwrite_count++;
        } else {
          diag1.incomplete_event_count++;
        }
        seq = mux_diag1_seq_next(seq);
        continue;
      }
      if ((int32_t)(entry.entry_cycle - input->entry_cycle) >=
          (int32_t)exit_rel) {
        // At/after a1: carry over to the next ISR.
        // Fix6 F6-5a: physical pos may be 0 (position
        // wraps, published serial skips 0).  No progress
        // in this scan keeps the previous cursor; with
        // progress the last consumed real serial is used.
        new_consumed_pos = pos;
        new_consumed_seq = i == 0u ? diag1.consumed_seq
                                   : mux_diag1_seq_prev(seq);
        break;
      }
      if (use_pool) {
        if (pool_head - pool_tail >=
            MUX_DIAG1_USB_POOL_ENTRIES) {
          raw->packed |= 1u << 1;
          raw->missing++;
          diag1.pool_incomplete_count++;
          seq = mux_diag1_seq_next(seq);
          continue;
        }
        diag1.usb_pool[pool_head &
                       (MUX_DIAG1_USB_POOL_ENTRIES - 1u)] = entry;
        pool_head++;
      } else {
        usb_dst[raw->usb_captured_count] = entry;
      }
      raw->usb_captured_count++;
      seq = mux_diag1_seq_next(seq);
    }
    if (use_pool) {
      // Publish the pool range once, before queue_head.
      mux_diag1_store_release(&diag1.pool_head, pool_head);
    }
    diag1.consumed_pos = new_consumed_pos;
    diag1.consumed_seq = new_consumed_seq;
  }
  if (use_pool) {
    mux_diag1_store_release(
        &diag1.queue_head,
        mux_diag1_load_acquire(&diag1.queue_head) + 1u);
  }
}

// Fix6 F6-4 path/event recording (finish, after a2 sample;
// lightweight fixed records, timing-invalid counts but
// contributes no max/over measurement).  Fix7 separates
// the next-entry interval from the primary-fault relation,
// keeps startup / latest-restart HT occurrence slots, and
// tracks the immediately previous event (timing-invalid
// events included) for the relation check.
static bool mux_diag1_event_is_prev_next(
    const mux_diag1_event_t *ev) {
  return ev->valid && ev->adc_seq == diag1.prev_next_seq &&
         ev->reset_id == diag1.prev_next_reset_id &&
         ev->start_serial == diag1.prev_next_start_serial &&
         ev->entry_cycle == diag1.prev_next_entry_cycle &&
         ev->next_state == MUX_DIAG1_NEXT_NONE;
}

static void mux_diag1_close_next_entry(mux_diag1_event_t *ev) {
  if (mux_diag1_event_is_prev_next(ev)) {
    ev->next_entry_interval = diag1.prev_next_interval;
    ev->next_state = diag1.prev_next_state;
  }
}

static void mux_diag1_record_path_event(
    const mux_diag1_adc_input_t *input,
    const mux_diag1_adc_result_t *result, uint32_t core,
    uint32_t post_core, uint32_t inclusive,
    uint32_t finalize_cycles, bool timing_valid) {
  // Close the previous event's next-entry interval.  This
  // is only the entry-to-entry interval; it never decides
  // the primary-fault relation.
  if (diag1.prev_next_state != MUX_DIAG1_NEXT_NONE) {
    for (uint32_t i = 0u; i < MUX_DIAG1_EVENT_COUNT; i++) {
      mux_diag1_close_next_entry(&diag1.events[i]);
    }
    for (uint32_t i = 0u; i < MUX_DIAG1_OCC_COUNT; i++) {
      mux_diag1_close_next_entry(&diag1.occ_events[i]);
    }
    mux_diag1_close_next_entry(&diag1.last_normal);
    mux_diag1_close_next_entry(&diag1.prev_event);
  }
  const bool outcome_fault =
      input->publish_outcome == MUX_DIAG1_OUTCOME_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_GUARD_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_COMMIT_FAIL;
  const bool primary =
      outcome_fault &&
      (input->first_fault_relation ==
           MUX_DIAG1_FIRST_FAULT_THIS ||
       result->disposition == MUX_DIAG1_DISP_DEDICATED_FAULT);
  uint32_t path;
  if (input->publish_outcome == MUX_DIAG1_OUTCOME_HELD) {
    // Fix8 F8-2: the first HT after RESET fixes the
    // startup serial in its dedicated occurrence slot
    // (timing-invalid occurrences included).  Repeats of
    // that serial stay on the startup side; the first HT
    // of any other serial is restart side, and repeats
    // of a restart serial stay there.  Equality only --
    // serial magnitude is never compared, so rollover
    // needs no special case.  ht_last_start_serial keeps
    // tracking the latest HT serial for the slot update
    // below; no new state or ISR scan is added.
    const mux_diag1_event_t *startup_ht =
        &diag1.occ_events[MUX_DIAG1_OCC_STARTUP_HT];
    const bool startup_side =
        !diag1.ht_seen || !startup_ht->valid ||
        (input->start_serial == startup_ht->start_serial &&
         input->reset_id == startup_ht->reset_id);
    path = startup_side ? MUX_DIAG1_PATH_STARTUP_HT
                        : MUX_DIAG1_PATH_RESTART_HT;
  } else if (primary) {
    path = MUX_DIAG1_PATH_PRIMARY_FAULT;
  } else if (outcome_fault) {
    path = MUX_DIAG1_PATH_SECONDARY_FAULT;
  } else if (result->disposition == MUX_DIAG1_DISP_FAST_NO) {
    path = MUX_DIAG1_PATH_NORMAL_FAST_NO;
  } else if (result->disposition == MUX_DIAG1_DISP_CUTOFF &&
             diag1.fault_claimed) {
    path = MUX_DIAG1_PATH_SECONDARY_FAULT;
  } else {
    path = MUX_DIAG1_PATH_NORMAL_DETAILED;
  }
  ((mux_diag1_adc_result_t *)result)->path = path;
  // F7-2: occurrence, inclusive validity and capture
  // validity are independent.  Capture is the finalize
  // elapsed time; a half-wrap-or-more span is ambiguous.
  const bool capture_valid = finalize_cycles < 0x80000000u;
  mux_diag1_path_agg_t *agg = &diag1.path_agg[path];
  agg->count++;
  if (capture_valid) {
    agg->capture_valid_count++;
    if (!agg->max_capture_valid ||
        finalize_cycles > agg->max_capture) {
      agg->max_capture = finalize_cycles;
      agg->max_capture_seq = result->adc_seq;
      agg->max_capture_valid = true;
    }
  } else {
    agg->capture_invalid_count++;
  }
  if (timing_valid) {
    agg->inclusive_valid_count++;
    if (!agg->max_inclusive_valid ||
        inclusive > agg->max_inclusive) {
      agg->max_inclusive = inclusive;
      agg->max_inclusive_seq = result->adc_seq;
      agg->max_inclusive_valid = true;
    }
    if (mux_dma_phase_isr_over_period(inclusive)) {
      agg->over_count++;
    }
  } else {
    agg->inclusive_invalid_count++;
  }
  mux_diag1_event_t ev;
  ev.valid = true; // occurrence identity, timing separate
  ev.timing_valid = timing_valid;
  ev.capture_valid = capture_valid;
  ev.start_serial = input->start_serial;
  ev.reset_id = input->reset_id;
  ev.adc_seq = result->adc_seq;
  ev.path = path;
  ev.reason_mask = result->reason_mask;
  ev.disposition = result->disposition;
  ev.t0_cycles = result->t0_cycles;
  ev.core_cycles = core;
  ev.capture_cycles = finalize_cycles;
  ev.post_core_cycles = post_core;
  ev.inclusive_cycles = inclusive;
  ev.next_entry_interval = 0u;
  ev.next_state = MUX_DIAG1_NEXT_NONE;
  ev.entry_cycle = input->entry_cycle;
  if (input->publish_outcome == MUX_DIAG1_OUTCOME_HELD) {
    // Startup HT is fixed for the RESET generation; the
    // restart slot holds the first HT of the latest restart
    // serial.  Same-serial repeats on either side never
    // overwrite the first occurrence of that serial and
    // never count as replacements; the replacement count
    // rises only when a different-serial HT evicts the
    // existing restart record.  The startup record is
    // never evicted.
    if (path == MUX_DIAG1_PATH_STARTUP_HT) {
      if (!diag1.occ_events[MUX_DIAG1_OCC_STARTUP_HT].valid) {
        diag1.occ_events[MUX_DIAG1_OCC_STARTUP_HT] = ev;
      }
    } else {
      mux_diag1_event_t *slot =
          &diag1.occ_events[MUX_DIAG1_OCC_RESTART_HT];
      if (!slot->valid) {
        *slot = ev;
      } else if (slot->start_serial != input->start_serial ||
                 slot->reset_id != input->reset_id) {
        *slot = ev;
        diag1.restart_ht_replacements++;
      }
    }
    // Legacy serial_first_ht keeps its Fix6 meaning: first
    // HT of the latest serial, timing-valid records only.
    if (timing_valid &&
        (!diag1.events[MUX_DIAG1_EVENT_SERIAL_FIRST_HT].valid ||
         diag1.events[MUX_DIAG1_EVENT_SERIAL_FIRST_HT]
                 .start_serial != input->start_serial)) {
      diag1.events[MUX_DIAG1_EVENT_SERIAL_FIRST_HT] = ev;
    }
    diag1.ht_seen = true;
    diag1.ht_last_start_serial = input->start_serial;
  }
  if (input->publish_outcome == MUX_DIAG1_OUTCOME_PUBLISHED) {
    if (timing_valid &&
        (!diag1.events[MUX_DIAG1_EVENT_NORMAL_MAX].valid ||
         inclusive > diag1.events[MUX_DIAG1_EVENT_NORMAL_MAX]
                         .inclusive_cycles)) {
      diag1.events[MUX_DIAG1_EVENT_NORMAL_MAX] = ev;
    }
    // Last normal occurrence even when timing-invalid: it
    // is still the preceding normal for relation purposes.
    diag1.last_normal = ev;
  }
  if (primary && !diag1.primary_fixed) {
    // Fix the relation and the related records at primary
    // determination; secondary faults never update them.
    diag1.primary_fixed = true;
    diag1.occ_events[MUX_DIAG1_OCC_PRIMARY_FAULT] = ev;
    if (timing_valid) {
      diag1.events[MUX_DIAG1_EVENT_PRIMARY_FAULT] = ev;
    }
    diag1.primary_relation_prev = diag1.prev_event;
    diag1.primary_relation_prev_valid = diag1.prev_event.valid;
    if (!diag1.last_normal.valid) {
      diag1.primary_relation_state =
          MUX_DIAG1_PRIMARY_RELATION_NO_PRECEDING_NORMAL;
      diag1.primary_relation_intervening_valid = false;
      diag1.primary_relation_generation_valid = false;
    } else {
      diag1.occ_events[MUX_DIAG1_OCC_NORMAL_BEFORE_PRIMARY] =
          diag1.last_normal;
      if (diag1.last_normal.timing_valid) {
        diag1.events[MUX_DIAG1_EVENT_NORMAL_BEFORE_PRIMARY] =
            diag1.last_normal;
      }
      const uint32_t seq_diff =
          result->adc_seq - diag1.last_normal.adc_seq;
      const bool generation_change =
          diag1.last_normal.reset_id != input->reset_id ||
          diag1.last_normal.start_serial != input->start_serial;
      diag1.primary_relation_generation_change =
          generation_change ? 1u : 0u;
      diag1.primary_relation_generation_valid = true;
      const bool prev_is_normal =
          diag1.prev_event.valid &&
          diag1.prev_event.adc_seq ==
              diag1.last_normal.adc_seq &&
          diag1.prev_event.reset_id ==
              diag1.last_normal.reset_id &&
          diag1.prev_event.start_serial ==
              diag1.last_normal.start_serial &&
          diag1.prev_event.entry_cycle ==
              diag1.last_normal.entry_cycle &&
          (diag1.prev_event.path ==
               MUX_DIAG1_PATH_NORMAL_FAST_NO ||
           diag1.prev_event.path ==
               MUX_DIAG1_PATH_NORMAL_DETAILED);
      const bool prev_is_immediate =
          diag1.prev_event.valid &&
          result->adc_seq == diag1.prev_event.adc_seq + 1u;
      if (!prev_is_immediate || seq_diff == 0u) {
        // Insufficient / inconsistent predecessor record:
        // relation is unknown, never guessed adjacent.
        diag1.primary_relation_state =
            MUX_DIAG1_PRIMARY_RELATION_UNKNOWN;
        diag1.primary_relation_intervening_valid = false;
      } else if (prev_is_normal && seq_diff == 1u &&
                 !generation_change) {
        diag1.primary_relation_state =
            MUX_DIAG1_PRIMARY_RELATION_IMMEDIATE;
        diag1.primary_relation_intervening = 0u;
        diag1.primary_relation_intervening_valid = true;
      } else {
        diag1.primary_relation_state =
            MUX_DIAG1_PRIMARY_RELATION_INTERVENING;
        if (seq_diff >= 1u && seq_diff < 0x80000000u) {
          diag1.primary_relation_intervening = seq_diff - 1u;
          diag1.primary_relation_intervening_valid = true;
        } else {
          // Intervening is proven by the predecessor, but
          // the count cannot be ordered in 32 bits.
          diag1.primary_relation_intervening_valid = false;
        }
      }
    }
  }
  // Every counted ISR becomes the previous event for the
  // next entry, timing-invalid included.
  diag1.prev_event = ev;
#if HMK_MUX_DIAG1_POST_A2
  // Stash the separate post-a2 pending record (same event
  // identity).  A still-pending previous record means its
  // a3 was never taken: count it missing for its path.
  if (diag1.post_pending.valid) {
    diag1.post_agg[diag1.post_pending.path].missing_count++;
  }
  diag1.post_pending.valid = true;
  diag1.post_pending.reset_id = input->reset_id;
  diag1.post_pending.start_serial = input->start_serial;
  diag1.post_pending.adc_seq = result->adc_seq;
  diag1.post_pending.path = path;
  diag1.post_pending.entry_cycle = input->entry_cycle;
  diag1.post_pending.a2_cycle =
      input->entry_cycle + inclusive;
  diag1.post_pending.inclusive_cycles = inclusive;
  diag1.post_pending.timing_valid = timing_valid;
  diag1.post_pending.generation = diag1.post_generation;
#endif
}

#if HMK_MUX_DIAG1_POST_A2
void mux_diag1_post_a2_finish(uint32_t a3_cycle) {
  if (!diag1.post_pending.valid) {
    return;
  }
  const mux_diag1_post_pending_t pending = diag1.post_pending;
  diag1.post_pending.valid = false;
  (void)__atomic_fetch_add((uint32_t *)&diag1.post_seq, 1u,
                           __ATOMIC_ACQ_REL);
#if defined(MUX_DIAG1_TEST_HOOKS)
  MUX_DIAG1_TEST_HOOK(MUX_DIAG1_TEST_HOOK_POST_A2_WRITE);
#endif
  // A RESET during the write invalidates this record; do
  // not resurrect pre-RESET aggregates after it.
  if (pending.generation == diag1.post_generation) {
    const uint32_t post_a2 = a3_cycle - pending.a2_cycle;
    const uint32_t entry_to_a3 = a3_cycle - pending.entry_cycle;
    // Ambiguous spans (>= half a DWT wrap) are invalid;
    // shorter elapsed times may include higher-priority
    // interrupt interruption and are reported as elapsed,
    // not as ADC instruction cost.
    const bool valid = pending.timing_valid &&
                       post_a2 < 0x80000000u &&
                       entry_to_a3 < 0x80000000u &&
                       pending.inclusive_cycles + post_a2 ==
                           entry_to_a3;
    mux_diag1_post_agg_t *agg = &diag1.post_agg[pending.path];
    agg->count++;
    if (!valid) {
      agg->invalid_count++;
    } else {
      if (entry_to_a3 >= MUX_DIAG1_PERIOD_CYCLES) {
        agg->over_period_count++;
      }
      if (!agg->max_post_a2_valid ||
          post_a2 > agg->max_post_a2) {
        agg->max_post_a2 = post_a2;
        agg->max_post_a2_seq = pending.adc_seq;
        agg->max_post_a2_valid = true;
      }
      if (!agg->max_entry_to_a3_valid ||
          entry_to_a3 > agg->max_entry_to_a3) {
        agg->max_entry_to_a3 = entry_to_a3;
        agg->max_entry_to_a3_seq = pending.adc_seq;
        agg->max_entry_to_a3_valid = true;
      }
      // Same-event records for the max-inclusive ISR and
      // the max entry-to-a3 ISR, kept separately; maxima
      // from different ISRs are never added together.
      mux_diag1_post_record_t rec;
      rec.valid = true;
      rec.reset_id = pending.reset_id;
      rec.start_serial = pending.start_serial;
      rec.adc_seq = pending.adc_seq;
      rec.inclusive_cycles = pending.inclusive_cycles;
      rec.post_a2_cycles = post_a2;
      rec.entry_to_a3_cycles = entry_to_a3;
      rec.remaining_signed =
          MUX_DIAG1_PERIOD_CYCLES - entry_to_a3;
      rec.next_entry_interval = 0u;
      rec.next_entry_valid = false;
      rec.entry_cycle = pending.entry_cycle;
      mux_diag1_post_record_t *max_inclusive =
          &diag1.post_records[pending.path]
                             [MUX_DIAG1_POST_MAX_INCLUSIVE];
      if (!max_inclusive->valid ||
          pending.inclusive_cycles >
              max_inclusive->inclusive_cycles) {
        *max_inclusive = rec;
      }
      mux_diag1_post_record_t *max_entry =
          &diag1.post_records[pending.path]
                             [MUX_DIAG1_POST_MAX_ENTRY_TO_A3];
      if (!max_entry->valid ||
          entry_to_a3 > max_entry->entry_to_a3_cycles) {
        *max_entry = rec;
      }
      diag1.prev_post_valid = true;
      diag1.prev_post_seq = pending.adc_seq;
      diag1.prev_post_path = pending.path;
      diag1.prev_post_entry_cycle = pending.entry_cycle;
    }
  }
  (void)__atomic_fetch_add((uint32_t *)&diag1.post_seq, 1u,
                           __ATOMIC_RELEASE);
}
#else
void mux_diag1_post_a2_finish(uint32_t a3_cycle) {
  (void)a3_cycle;
}
#endif

void mux_diag1_adc_finish(const mux_diag1_adc_input_t *input,
                          const mux_diag1_adc_result_t *result,
                          uint32_t inclusive_end_cycle,
                          uint32_t finalize_cycles) {
  // Fix6 F6-5b: close exactly the records finalize
  // started.  adc_seq wraps through 0, so it is not the
  // start/freeze discriminator; a started record reaches
  // mux_diag1_adc_end() on every branch below.
  if (!result->record_started) {
    return;
  }
  const uint32_t core = input->exit_cycle - input->entry_cycle;
  const uint32_t post_core = inclusive_end_cycle - input->exit_cycle;
  const uint32_t inclusive = inclusive_end_cycle - input->entry_cycle;
  const bool timing_valid = core < 0x80000000u &&
                            post_core < 0x80000000u &&
                            inclusive < 0x80000000u;
  // finalize_cycles is now the ISR capture time (a1 -> end
  // of capture); deferred time is measured separately.
  diag1.capture_last_cycles = finalize_cycles;
  if (finalize_cycles > diag1.capture_max_cycles) {
    diag1.capture_max_cycles = finalize_cycles;
  }
  diag1.adc_finalize_last_cycles = finalize_cycles;
  diag1.adc_finalize_measured = true;
  if (finalize_cycles > diag1.adc_finalize_max_cycles) {
    diag1.adc_finalize_max_cycles = finalize_cycles;
  }
  const uint32_t route = result->route;
  if (!timing_valid) {
    diag1.adc_timing_invalid_count++;
  } else {
    const bool over = mux_dma_phase_isr_over_period(inclusive);
    if (core > diag1.adc_core_max_cycles) {
      diag1.adc_core_max_cycles = core;
    }
    if (!diag1.adc_inclusive_max_valid ||
        inclusive > diag1.adc_inclusive_max_cycles) {
      diag1.adc_inclusive_max_valid = true;
      diag1.adc_inclusive_max_cycles = inclusive;
      diag1.adc_inclusive_max_adc_seq = result->adc_seq;
      diag1.adc_inclusive_max_core_cycles = core;
      diag1.adc_inclusive_max_post_core_cycles = post_core;
      diag1.adc_inclusive_max_route = route;
    }
    if (over) {
      diag1.adc_inclusive_over_period_count++;
    }
    if (result->retry) {
      diag1.adc_retry_count++;
      if (inclusive > diag1.adc_retry_inclusive_max_cycles) {
        diag1.adc_retry_inclusive_max_cycles = inclusive;
      }
      if (over) {
        diag1.adc_retry_inclusive_over_period_count++;
      }
    }
    if (route < MUX_DIAG1_ROUTE_COUNT) {
      diag1.route_count[route]++;
      if (over) {
        diag1.route_over_period_count[route]++;
      }
      if (inclusive > diag1.route_inclusive_max_cycles[route]) {
        diag1.route_inclusive_max_cycles[route] = inclusive;
      }
    }
    if (input->publish_outcome == MUX_DIAG1_OUTCOME_PUBLISHED ||
        input->publish_outcome == MUX_DIAG1_OUTCOME_HELD) {
      diag1.prev_good_inclusive_valid = true;
      diag1.prev_good_inclusive_cycles = inclusive;
      diag1.prev_good_inclusive_start_serial = input->start_serial;
      diag1.prev_good_inclusive_reset_id = input->reset_id;
    }
  }
  mux_diag1_record_path_event(input, result, core, post_core,
                              inclusive, finalize_cycles,
                              timing_valid);
  // Slot completion + first-HT section, then release --
  // also when timing-invalid.  A captured candidate must
  // always reach a terminal state: leaving it FILLING
  // would block the queue head (and the pool) forever, and
  // a dedicated slot would stay claimed with an empty
  // section.  Instead it is published READY with packed
  // bit7; deferred reports UNKNOWN / invalid_time with
  // null residuals and masked core/post/inclusive, and
  // adc_timing_invalid_count carries the explicit count.
  {
    mux_diag1_raw_t *raw = NULL;
    if (result->disposition == MUX_DIAG1_DISP_QUEUED) {
      raw = &diag1.queue[result->slot_index];
    } else if (result->disposition == MUX_DIAG1_DISP_DEDICATED_HT) {
      raw = &diag1.dedicated_ht;
    } else if (result->disposition == MUX_DIAG1_DISP_DEDICATED_FAULT) {
      raw = &diag1.dedicated_fault;
    }
    if (raw != NULL) {
      raw->core_cycles = core;
      raw->post_core_cycles = post_core;
      raw->inclusive_cycles = inclusive;
      raw->capture_cycles = finalize_cycles;
      if (!timing_valid) {
        raw->packed |= 1u << 7;
      }
      if (result->disposition == MUX_DIAG1_DISP_DEDICATED_HT) {
        diag1.first_ht_valid = true;
        diag1.first_ht_adc_seq = result->adc_seq;
        diag1.first_ht_reset_id = input->reset_id;
        diag1.first_ht_start_serial = input->start_serial;
        diag1.first_ht_entry_cycle = input->entry_cycle;
        diag1.first_ht_first_t0_cycle = input->first_t0_cycle;
        diag1.first_ht_exit_cycle = input->exit_cycle;
        diag1.first_ht_t0_cycles = result->t0_cycles;
        diag1.first_ht_core_cycles = core;
        diag1.first_ht_post_core_cycles = post_core;
        diag1.first_ht_inclusive_cycles = inclusive;
        diag1.first_ht_outcome = input->publish_outcome;
        diag1.first_ht_route = route;
        diag1.first_ht_reason_mask = result->reason_mask;
        diag1.first_ht_capture_cycles = finalize_cycles;
        diag1.first_ht_period_n = raw->c1_period_n;
        diag1.first_ht_compare_k = raw->c1_compare_k;
        diag1.first_ht_requested_delay_us = raw->c1_requested_delay_us;
        diag1.first_ht_prev_good_valid = (raw->packed & (1u << 2)) != 0u;
        diag1.first_ht_prev_good_inclusive =
            raw->prev_good_inclusive_cycles;
        diag1.first_ht_timing_invalid = !timing_valid;
        diag1.first_ht_processed = false;
      }
      __atomic_store_n(&raw->state, MUX_DIAG1_RAW_READY,
                       __ATOMIC_RELEASE);
    }
  }
  mux_diag1_adc_end();
}

// Fix4 deferred processing (main loop): bounded per call,
// adc_seq order across queue + dedicated slots.
static uint32_t mux_diag1_pending_count(void) {
  uint32_t pending = mux_diag1_load_acquire(&diag1.queue_head) -
                     mux_diag1_load_acquire(&diag1.queue_tail);
  if (mux_diag1_load_acquire(&diag1.dedicated_ht.state) ==
      MUX_DIAG1_RAW_READY) {
    pending++;
  }
  if (mux_diag1_load_acquire(&diag1.dedicated_fault.state) ==
      MUX_DIAG1_RAW_READY) {
    pending++;
  }
  return pending;
}

static bool mux_diag1_deferred_one(mux_diag1_clock_fn clock_fn) {
  // Pick smallest adc_seq among ready heads.
  mux_diag1_raw_t *raw = NULL;
  const mux_diag1_usb_entry_t *captured = NULL;
  uint32_t kind = 0u; // 0 queue, 1 ht, 2 fault
  // Fix6 F6-5b: valid-flag + rollover-aware ordering.
  // M is a real sequence, never a free marker.  Signed
  // difference ordering is valid while the pending span
  // is < 2^31 sequences (~42.9 h at 72 us); pending is
  // at most 10 records, so only a dedicated record left
  // unprocessed across that span is ambiguous, and it is
  // taken first (oldest claim) rather than misselected
  // as newest.
  bool have_best = false;
  uint32_t best_seq = 0u;
  const uint32_t queue_tail =
      mux_diag1_load_acquire(&diag1.queue_tail);
  if (queue_tail != mux_diag1_load_acquire(&diag1.queue_head)) {
    mux_diag1_raw_t *head =
        &diag1.queue[queue_tail & (MUX_DIAG1_QUEUE_ENTRIES - 1u)];
    if (__atomic_load_n(&head->state, __ATOMIC_ACQUIRE) ==
        MUX_DIAG1_RAW_READY) {
      raw = head;
      best_seq = head->adc_seq;
      have_best = true;
      kind = 0u;
    }
  }
  if (__atomic_load_n(&diag1.dedicated_ht.state, __ATOMIC_ACQUIRE) ==
          MUX_DIAG1_RAW_READY &&
      (!have_best ||
       (int32_t)(diag1.dedicated_ht.adc_seq - best_seq) < 0)) {
    raw = &diag1.dedicated_ht;
    captured = diag1.dedicated_ht_usb;
    best_seq = raw->adc_seq;
    have_best = true;
    kind = 1u;
  }
  if (__atomic_load_n(&diag1.dedicated_fault.state, __ATOMIC_ACQUIRE) ==
          MUX_DIAG1_RAW_READY &&
      (!have_best ||
       (int32_t)(diag1.dedicated_fault.adc_seq - best_seq) < 0)) {
    raw = &diag1.dedicated_fault;
    captured = diag1.dedicated_fault_usb;
    best_seq = raw->adc_seq;
    have_best = true;
    kind = 2u;
  }
  if (raw == NULL) {
    return false; // head still FILLING in the ISR; retry later
  }
  __atomic_store_n(&raw->state, MUX_DIAG1_RAW_PROCESSING,
                   __ATOMIC_RELEASE);
  // Pool entries for queued candidates are contiguous from
  // pool_tail in adc_seq order; copy out before correlate
  // (pool slots are freed only after processing).
  static mux_diag1_usb_entry_t captured_copy[MUX_DIAG1_RING_ENTRIES];
  if (kind == 0u) {
    for (uint32_t i = 0u; i < raw->usb_captured_count; i++) {
      captured_copy[i] = diag1.usb_pool[
          (mux_diag1_load_acquire(&diag1.pool_tail) + i) &
          (MUX_DIAG1_USB_POOL_ENTRIES - 1u)];
    }
    captured = captured_copy;
  }
  const uint32_t start = clock_fn != NULL ? clock_fn() : 0u;
  if (clock_fn != NULL) {
    const uint32_t residence = start - raw->enqueue_cycle;
    if (residence < 0x80000000u &&
        residence > diag1.deferred_max_residence_cycles) {
      diag1.deferred_max_residence_cycles = residence;
    }
  }
  const uint32_t seq_diff = diag1.adc_isr_count - raw->adc_seq;
  if (seq_diff > diag1.deferred_max_residence_seq_diff) {
    diag1.deferred_max_residence_seq_diff = seq_diff;
  }
  mux_diag1_adc_result_t result;
  mux_diag1_correlate(raw, captured, &result);
  diag1.last_deferred_result = result;
  const uint32_t duration = clock_fn != NULL ? clock_fn() - start : 0u;
  diag1.deferred_last_cycles = duration;
  diag1.deferred_total_cycles += duration;
  if (duration > diag1.deferred_max_cycles) {
    diag1.deferred_max_cycles = duration;
  }
  for (uint32_t k = 0u; k < MUX_DIAG1_EVIDENCE_COUNT; k++) {
    if ((result.evidence_filled_mask & (1u << k)) != 0u) {
      diag1.evidence_capture_cycles[k] = raw->capture_cycles;
      diag1.evidence_deferred_cycles[k] = duration;
      diag1.evidence_reason_mask[k] = raw->reason_mask;
      diag1.evidence_usb_captured[k] = raw->usb_captured_count;
    }
  }
  if (diag1.first_ht_valid && raw->adc_seq == diag1.first_ht_adc_seq) {
    diag1.first_ht_processed = true;
    diag1.first_ht_usb_class = result.usb_class;
    diag1.first_ht_deferred_cycles = duration;
  }
  diag1.deferred_processed++;
  diag1.processed_through_seq = raw->adc_seq;
  // Fix5 ownership return order: correlation/evidence/
  // counts are complete and pool reads are done (captured
  // copy).  Save return-needed values locally, FREE the
  // slot, return the pool range, and release-publish
  // queue_tail LAST.  After that publication the slot may
  // already hold a new READY candidate written by an ADC
  // interrupt, so nothing here touches raw again.
  // Dedicated HT/fault free without advancing queue_tail
  // (no double-FREE through a common tail).
  const uint32_t captured_count = raw->usb_captured_count;
  __atomic_store_n(&raw->state, MUX_DIAG1_RAW_FREE, __ATOMIC_RELEASE);
  if (kind == 0u) {
    mux_diag1_store_release(
        &diag1.pool_tail,
        mux_diag1_load_acquire(&diag1.pool_tail) + captured_count);
    MUX_DIAG1_TEST_HOOK(MUX_DIAG1_TEST_HOOK_BEFORE_TAIL_PUBLISH);
    mux_diag1_store_release(&diag1.queue_tail, queue_tail + 1u);
    MUX_DIAG1_TEST_HOOK(MUX_DIAG1_TEST_HOOK_AFTER_TAIL_PUBLISH);
  }
  return true;
}

void mux_diag1_deferred_task(mux_diag1_clock_fn clock_fn) {
  if (mux_diag1_pending_count() == 0u) {
    return;
  }
  diag1.deferred_calls++;
  (void)__atomic_fetch_add((uint32_t *)&diag1.deferred_seq, 1u,
                           __ATOMIC_ACQ_REL);
  const uint32_t start = clock_fn != NULL ? clock_fn() : 0u;
  uint32_t done = 0u;
  while (done < MUX_DIAG1_DEFERRED_PER_CALL_MAX &&
         mux_diag1_pending_count() > 0u) {
    if (done > 0u && clock_fn != NULL &&
        clock_fn() - start >= MUX_DIAG1_DEFERRED_BUDGET_CYCLES) {
      diag1.deferred_budget_exhausted++;
      break;
    }
    if (!mux_diag1_deferred_one(clock_fn)) {
      break; // no READY head; never spin on a FILLING slot
    }
    done++;
  }
  (void)__atomic_fetch_add((uint32_t *)&diag1.deferred_seq, 1u,
                           __ATOMIC_RELEASE);
}

void mux_diag1_deferred_drain(mux_diag1_clock_fn clock_fn) {
  // Terminates: every captured candidate is published READY
  // by finish (timing-invalid included), and a call that
  // makes no progress stops the drain instead of spinning.
  while (mux_diag1_pending_count() > 0u) {
    const uint32_t before = diag1.deferred_processed;
    mux_diag1_deferred_task(clock_fn);
    if (diag1.deferred_processed == before) {
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// OP8 freeze assembly + OP16/OP17
// ---------------------------------------------------------------------------

bool mux_diag1_snapshot_seqs(uint32_t *adc_seq, uint32_t *usb_seq) {
  *adc_seq = __atomic_load_n((uint32_t *)&diag1.adc_seq, __ATOMIC_ACQUIRE);
  *usb_seq = __atomic_load_n((uint32_t *)&diag1.usb_seq, __ATOMIC_ACQUIRE);
  const uint32_t deferred_seq =
      __atomic_load_n((uint32_t *)&diag1.deferred_seq, __ATOMIC_ACQUIRE);
#if HMK_MUX_DIAG1_POST_A2
  const uint32_t post_seq =
      __atomic_load_n((uint32_t *)&diag1.post_seq, __ATOMIC_ACQUIRE);
#else
  const uint32_t post_seq = 0u;
#endif
  return ((*adc_seq & 1u) == 0u) && ((*usb_seq & 1u) == 0u) &&
         ((deferred_seq & 1u) == 0u) && ((post_seq & 1u) == 0u);
}

static void mux_diag1_put_u16(uint8_t *dst, uint16_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
}
static void mux_diag1_put_u32(uint8_t *dst, uint32_t value) {
  dst[0] = (uint8_t)(value & 0xFFu);
  dst[1] = (uint8_t)((value >> 8u) & 0xFFu);
  dst[2] = (uint8_t)((value >> 16u) & 0xFFu);
  dst[3] = (uint8_t)((value >> 24u) & 0xFFu);
}

void mux_diag1_assemble(uint32_t snapshot_id, uint32_t reset_id,
                        uint32_t start_serial,
                        const mux_diag1_config_t *config) {
  uint32_t *fields = diag1.snapshot_fields;
  memset(fields, 0, sizeof(diag1.snapshot_fields));
  uint32_t masks[MUX_DIAG1_VALID_MASKS];
  memset(masks, 0, sizeof(masks));
  uint32_t index = 0u;
#define D1_SET(value)                                                          \
  do {                                                                         \
    fields[index] = (value);                                                   \
    masks[index / 32u] |= 1u << (index % 32u);                                 \
    index++;                                                                   \
  } while (0)
#define D1_SKIP() (index++)
#define D1_SET64(value)                                                        \
  do {                                                                         \
    D1_SET((uint32_t)((value) & 0xFFFFFFFFu));                                 \
    D1_SET((uint32_t)((value) >> 32u));                                        \
  } while (0)
  D1_SET(MUX_DIAG1_VERSION);
  D1_SET(MUX_DIAG1_RECORD_BYTES);
  D1_SET(snapshot_id);
  for (uint32_t i = 0u; i < MUX_DIAG1_VALID_MASKS; i++) {
    D1_SET(0u); // masks filled in at the end
  }
  D1_SET(1u); // diag_enabled
  D1_SET(HMK_MUX_DMA_ALLOW_ONE_STEP ? 1u : 0u);
  D1_SET(HMK_MUX_DMA_ALLOW_STEP0_COMPLETE ? 1u : 0u);
  D1_SET(MUX_DMA_PHASE_PROFILE_ENABLED ? 1u : 0u);
  D1_SET(reset_id);
  D1_SET(start_serial);
  if (config != NULL && config->clock_valid) {
    D1_SET(config->hclk_hz);
    D1_SET(config->pclk1_hz);
    D1_SET(config->pclk2_hz);
    D1_SET(config->tmr2_hz);
    D1_SET(config->adc_hz);
    D1_SET(config->period_n);
    D1_SET(config->compare_k);
    D1_SET(config->requested_delay_us);
  } else {
    for (uint32_t i = 0u; i < 8u; i++) {
      D1_SKIP();
    }
  }
  // F4: fetch-time (current) vs C1-generation configuration,
  // kept separate; the legacy fields above stay current.
  D1_SET(start_serial);
  D1_SET(reset_id);
  if (config != NULL && config->clock_valid) {
    D1_SET(config->hclk_hz);
    D1_SET(config->pclk1_hz);
    D1_SET(config->pclk2_hz);
    D1_SET(config->tmr2_hz);
    D1_SET(config->adc_hz);
    D1_SET(config->period_n);
    D1_SET(config->compare_k);
    D1_SET(config->requested_delay_us);
    D1_SET(1u);
  } else {
    for (uint32_t i = 0u; i < 8u; i++) {
      D1_SKIP();
    }
    D1_SET(0u);
  }
  if (diag1.c1_config.present) {
    D1_SET(diag1.c1_config.start_serial);
    D1_SET(diag1.c1_config.reset_id);
    D1_SET(diag1.c1_config.start_cycle);
    if (diag1.c1_config.ms_valid) {
      D1_SET(diag1.c1_config.start_ms);
    } else {
      D1_SKIP();
    }
    if (diag1.c1_config.config.clock_valid) {
      D1_SET(diag1.c1_config.config.hclk_hz);
      D1_SET(diag1.c1_config.config.pclk1_hz);
      D1_SET(diag1.c1_config.config.pclk2_hz);
      D1_SET(diag1.c1_config.config.tmr2_hz);
      D1_SET(diag1.c1_config.config.adc_hz);
      D1_SET(diag1.c1_config.config.period_n);
      D1_SET(diag1.c1_config.config.compare_k);
      D1_SET(diag1.c1_config.config.requested_delay_us);
      D1_SET(1u);
    } else {
      for (uint32_t i = 0u; i < 8u; i++) {
        D1_SKIP();
      }
      D1_SET(0u);
    }
  } else {
    for (uint32_t i = 0u; i < 13u; i++) {
      D1_SKIP();
    }
  }
  D1_SET(diag1.c1_active ? 1u : 0u);
  D1_SET(diag1.c1_start_count);
  D1_SET(diag1.c1_end_count);
  if (diag1.c1_start_count > 0u) {
    D1_SET(diag1.c1_start_cycle);
    if (diag1.c1_start_ms_valid) {
      D1_SET(diag1.c1_start_ms);
    } else {
      D1_SKIP();
    }
  } else {
    D1_SKIP();
    D1_SKIP();
  }
  if (diag1.c1_start_count > 0u) {
    D1_SET(diag1.c1_latest_start_cycle);
    if (diag1.c1_latest_start_ms_valid) {
      D1_SET(diag1.c1_latest_start_ms);
    } else {
      D1_SKIP();
    }
  } else {
    D1_SKIP();
    D1_SKIP();
  }
  if (diag1.c1_end_count > 0u) {
    D1_SET(diag1.c1_end_cycle);
    if (diag1.c1_end_ms_valid) {
      D1_SET(diag1.c1_end_ms);
    } else {
      D1_SKIP();
    }
    D1_SET(diag1.c1_end_reason);
  } else {
    D1_SKIP();
    D1_SKIP();
    D1_SKIP();
  }
  if (diag1.adc_started) {
    D1_SET(diag1.last_adc_exit_cycle);
    if (diag1.last_adc_uptime_valid) {
      D1_SET(diag1.last_adc_uptime_ms);
    } else {
      D1_SKIP();
    }
    D1_SET(diag1.adc_isr_count); // last_adc_seq
  } else {
    D1_SKIP();
    D1_SKIP();
    D1_SKIP();
  }
  if (diag1.nvic_taken) {
    D1_SET(diag1.nvic.prigroup);
    D1_SET(diag1.nvic.prio_otghs);
    D1_SET(diag1.nvic.prio_wkup);
    D1_SET(diag1.nvic.prio_dma1_ch1);
    D1_SET(diag1.nvic.prio_dma2_ch1);
    D1_SET(diag1.nvic.prio_systick);
    D1_SET(diag1.nvic.enable_otghs ? 1u : 0u);
    D1_SET(diag1.nvic.enable_wkup ? 1u : 0u);
    D1_SET(diag1.nvic.enable_dma1_ch1 ? 1u : 0u);
    D1_SET(diag1.nvic.enable_dma2_ch1 ? 1u : 0u);
    D1_SET(diag1.nvic.systick_tickint ? 1u : 0u);
    D1_SET(diag1.nvic.systick_enable ? 1u : 0u);
    D1_SET(diag1.nvic_unexpected_mask);
    D1_SET(diag1.nvic.cycle);
    if (diag1.nvic.ms_valid) {
      D1_SET(diag1.nvic.ms);
    } else {
      D1_SKIP();
    }
  } else {
    for (uint32_t i = 0u; i < 15u; i++) {
      D1_SKIP();
    }
  }
  D1_SET(diag1.otghs_clock_enabled ? 1u : 0u);
  D1_SET(diag1.gint_read_enabled ? 1u : 0u);
  D1_SET(diag1.crm_ahben1);
  D1_SET(diag1.crm_apb2en);
  if (diag1.mount_count > 0u && diag1.first_mount_time_valid) {
    D1_SET(diag1.first_mount_cycle);
    D1_SET(diag1.first_mount_ms);
    D1_SET(diag1.first_mount_before_diag_init ? 1u : 0u);
  } else if (diag1.mount_count > 0u) {
    D1_SKIP();
    D1_SKIP();
    D1_SET(diag1.first_mount_before_diag_init ? 1u : 0u);
  } else {
    D1_SKIP();
    D1_SKIP();
    D1_SKIP();
  }
  D1_SET(diag1.mount_count);
  D1_SET(diag1.suspend_count);
  D1_SET(diag1.resume_count);
  D1_SET(diag1.transition_total);
  D1_SET(diag1.transition_total > MUX_DIAG1_TRANSITION_ENTRIES
             ? diag1.transition_total - MUX_DIAG1_TRANSITION_ENTRIES
             : 0u);
  for (uint32_t i = 0u; i < MUX_DIAG1_TRANSITION_ENTRIES; i++) {
    if (i < diag1.transition_total &&
        diag1.transition_total - i <= MUX_DIAG1_TRANSITION_ENTRIES) {
      // Slots hold the most recent transitions in ring order;
      // emit oldest-first among those retained.
      const uint32_t retained =
          diag1.transition_total < MUX_DIAG1_TRANSITION_ENTRIES
              ? diag1.transition_total
              : MUX_DIAG1_TRANSITION_ENTRIES;
      if (i >= retained) {
        D1_SKIP();
        D1_SKIP();
        D1_SKIP();
        D1_SKIP();
        continue;
      }
      const uint32_t seq = diag1.transition_total - retained + i;
      const mux_diag1_transition_t *slot =
          &diag1.transitions[seq & (MUX_DIAG1_TRANSITION_ENTRIES - 1u)];
      D1_SET(slot->type);
      if ((slot->valid_flags & MUX_DIAG1_TRANSITION_TIME_VALID) != 0u) {
        D1_SET(slot->cycle);
        D1_SET(slot->ms);
      } else {
        D1_SKIP();
        D1_SKIP();
      }
      D1_SET(slot->valid_flags);
    } else {
      D1_SKIP();
      D1_SKIP();
      D1_SKIP();
      D1_SKIP();
    }
  }
  const mux_diag1_usb_totals_t *totals_sets[2] = {&diag1.usb_totals,
                                                  &diag1.usb_totals_c1};
  for (uint32_t set = 0u; set < 2u; set++) {
    const mux_diag1_usb_totals_t *totals = totals_sets[set];
    D1_SET(totals->hs_count);
    D1_SET(totals->wkup_count);
    D1_SET(totals->total_count);
    if (totals->total_count > 0u) {
      D1_SET(totals->max_cycles);
      D1_SET(totals->max_irq_id);
      D1_SET(totals->max_pending);
      D1_SET(totals->max_gintsts);
    } else {
      D1_SKIP();
      D1_SKIP();
      D1_SKIP();
      D1_SKIP();
    }
    D1_SET64(totals->cumulative_cycles);
    D1_SET(totals->band_count);
    for (uint32_t cause = 0u; cause < MUX_DIAG1_CAUSE_COUNT; cause++) {
      D1_SET(totals->cause_count[cause]);
    }
    if (totals->first_usbrst_seq != 0u) {
      D1_SET(totals->first_usbrst_seq);
      D1_SET(totals->first_usbrst_cycle);
      D1_SET(totals->first_usbrst_ms);
    } else {
      D1_SKIP();
      D1_SKIP();
      D1_SKIP();
    }
    if (totals->first_enumdne_seq != 0u) {
      D1_SET(totals->first_enumdne_seq);
      D1_SET(totals->first_enumdne_cycle);
      D1_SET(totals->first_enumdne_ms);
    } else {
      D1_SKIP();
      D1_SKIP();
      D1_SKIP();
    }
    D1_SET(totals->gint_not_acquired_count);
    D1_SET(totals->dma1_active_count);
    D1_SET(totals->retto_base_count);
    D1_SET(totals->occupied_max_cycles);
    D1_SET(totals->log_max_cycles);
    D1_SET64(totals->occupied_cumulative_cycles);
    D1_SET64(totals->log_cumulative_cycles);
  }
  D1_SET(diag1.adc_isr_count);
  D1_SET(diag1.usb_events_overlapping);
  D1_SET(diag1.adc_isr_with_usb);
  D1_SET(diag1.adc_isr_unknown);
  D1_SET(diag1.missing_event_count);
  D1_SET(diag1.incomplete_event_count);
  D1_SET(diag1.generation_mismatch_count);
  D1_SET(diag1.ring_overwrite_count);
  D1_SET(diag1.read_race_count);
  D1_SET64(diag1.total_overlap_cycles);
  D1_SET64(diag1.unclassified_cycles);
  for (uint32_t seg = 0u; seg < MUX_DIAG1_SEG_COUNT; seg++) {
    D1_SET(diag1.segment_event_count[seg]);
    D1_SET(diag1.segment_isr_count[seg]);
    D1_SET64(diag1.segment_overlap_cycles[seg]);
  }
  for (uint32_t group = 0u; group < 3u; group++) {
    // Fix4: merge ISR fast-path sub-aggregates (NO=1,
    // UNKNOWN=2) with deferred group aggregates.
    uint32_t gcount = diag1.t0_group_count[group];
    uint64_t gtotal = diag1.t0_group_total[group];
    uint32_t gmax = diag1.t0_group_max[group];
    uint32_t gover = diag1.t0_group_over[group];
    if (group == 1u) {
      gcount += diag1.disp_fast_no;
      gtotal += diag1.fast_no_total_lo +
                ((uint64_t)diag1.fast_no_total_hi << 32u);
      if (diag1.fast_no_max > gmax) gmax = diag1.fast_no_max;
      gover += diag1.fast_no_over;
    } else if (group == 2u) {
      gcount += diag1.disp_prio_unknown;
      gtotal += diag1.prio_unknown_total_lo +
                ((uint64_t)diag1.prio_unknown_total_hi << 32u);
      if (diag1.prio_unknown_max > gmax) gmax = diag1.prio_unknown_max;
      gover += diag1.prio_unknown_over;
    }
    D1_SET(gcount);
    D1_SET64(gtotal);
    if (gcount > 0u || gmax > 0u || gtotal > 0u) {
      D1_SET(gmax);
    } else {
      D1_SKIP();
    }
    D1_SET(gover);
  }
  D1_SET(diag1.t0_over_count);
  D1_SET(diag1.usb_log_max_cycles);
  if (diag1.adc_finalize_measured) {
    D1_SET(diag1.adc_finalize_max_cycles);
    D1_SET(diag1.adc_finalize_last_cycles);
  } else {
    D1_SKIP();
    D1_SKIP();
  }
  D1_SET(mux_diag1_load_acquire(&diag1.usb_latest_seq));
  D1_SET(diag1.consumed_seq);
  D1_SET(diag1.contradiction_event_count);
  D1_SET(diag1.contradiction_adc_isr_count);
  D1_SET(diag1.t0_raw_overlap_isr_count);
  D1_SET(diag1.t0_raw_overlap_event_count);
  D1_SET(diag1.unresolved_deadline_next_start_count);
  D1_SET(diag1.segment_unknown_count);
  D1_SET(diag1.adc_timing_invalid_count);
  if (diag1.adc_isr_count > 0u && diag1.adc_finalize_measured) {
    D1_SET(diag1.adc_core_max_cycles);
    D1_SET(diag1.adc_inclusive_max_cycles);
  } else {
    D1_SKIP();
    D1_SKIP();
  }
  D1_SET(diag1.adc_inclusive_over_period_count);
  D1_SET(diag1.adc_retry_count);
  if (diag1.adc_retry_count > 0u) {
    D1_SET(diag1.adc_retry_inclusive_max_cycles);
  } else {
    D1_SKIP();
  }
  D1_SET(diag1.adc_retry_inclusive_over_period_count);
  if (diag1.adc_inclusive_max_valid) {
    D1_SET(diag1.adc_inclusive_max_adc_seq);
    D1_SET(diag1.adc_inclusive_max_core_cycles);
    D1_SET(diag1.adc_inclusive_max_post_core_cycles);
    D1_SET(diag1.adc_inclusive_max_route);
  } else {
    D1_SKIP();
    D1_SKIP();
    D1_SKIP();
    D1_SKIP();
  }
  for (uint32_t route = 0u; route < MUX_DIAG1_ROUTE_COUNT; route++) {
    D1_SET(diag1.route_count[route]);
    D1_SET(diag1.route_over_period_count[route]);
    if (diag1.route_count[route] > 0u) {
      D1_SET(diag1.route_inclusive_max_cycles[route]);
    } else {
      D1_SKIP();
    }
  }
  for (uint32_t kind = 0u; kind < MUX_DIAG1_EVIDENCE_COUNT; kind++) {
    if (!diag1.evidence_valid[kind]) {
      index += MUX_DIAG1_EVIDENCE_BLOCK_FIELDS;
      continue;
    }
    const uint32_t *block = diag1.evidence[kind];
    const uint32_t total_count = block[EV_TOTAL_COUNT] < 3u
                                     ? block[EV_TOTAL_COUNT]
                                     : 3u;
    // Fix2: transfer exactly the stored slots; never derive
    // the count from the handler-overlap event count.
    const uint32_t usb_stored =
        block[EV_USB_STORED_COUNT] < MUX_DIAG1_EVIDENCE_USB_MAX
            ? block[EV_USB_STORED_COUNT]
            : MUX_DIAG1_EVIDENCE_USB_MAX;
    for (uint32_t i = 0u; i < MUX_DIAG1_EVIDENCE_BLOCK_FIELDS; i++) {
      bool present = true;
      if (i >= MUX_DIAG1_EVIDENCE_HEADER_FIELDS &&
          i < MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
                  3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS) {
        const uint32_t attempt =
            (i - MUX_DIAG1_EVIDENCE_HEADER_FIELDS) /
            MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS;
        present = attempt < total_count;
      } else if (i >= MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
                          3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS) {
        const uint32_t usb =
            (i - MUX_DIAG1_EVIDENCE_HEADER_FIELDS -
             3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS) /
            MUX_DIAG1_EVIDENCE_USB_FIELDS;
        present = usb < usb_stored;
      }
      if (present) {
        D1_SET(block[i]);
      } else {
        D1_SKIP();
      }
    }
  }

  // Fix4 v4 tail (71 fields; own mask words first).
  {
    uint32_t tail_mask[3] = {0u, 0u, 0u};
    const uint32_t tail_start = index;
#define D1_TAIL(value)                                                         \
  do {                                                                         \
    fields[index] = (value);                                                   \
    tail_mask[(index - tail_start) / 32u] |=                                   \
        1u << ((index - tail_start) % 32u);                                    \
    index++;                                                                   \
  } while (0)
#define D1_TAIL_SKIP() (index++)
    D1_TAIL(0u);
    D1_TAIL(0u);
    D1_TAIL(0u);
    D1_TAIL(MUX_DIAG1_QUEUE_ENTRIES);
    D1_TAIL(MUX_DIAG1_DEFERRED_PER_CALL_MAX);
    D1_TAIL(MUX_DIAG1_DEFERRED_BUDGET_CYCLES);
    D1_TAIL(diag1.disp_enqueued);
    D1_TAIL(diag1.deferred_processed);
    D1_TAIL(mux_diag1_pending_count());
    D1_TAIL(diag1.disp_dropped);
    D1_TAIL(diag1.pool_incomplete_count);
    D1_TAIL(diag1.deferred_expired);
    D1_TAIL(diag1.disp_cutoff);
    D1_TAIL(diag1.cutoff_start_seq);
    D1_TAIL(diag1.disp_fast_no);
    D1_TAIL(diag1.disp_prio_unknown);
    D1_TAIL(diag1.queue_max_depth);
    D1_TAIL(diag1.processed_through_seq);
    D1_TAIL(diag1.adc_isr_count);
    D1_TAIL(diag1.deferred_calls);
    D1_TAIL(diag1.deferred_budget_exhausted);
    D1_TAIL(diag1.deferred_max_cycles);
    D1_TAIL(diag1.deferred_last_cycles);
    D1_TAIL((uint32_t)(diag1.deferred_total_cycles & 0xFFFFFFFFu));
    D1_TAIL((uint32_t)(diag1.deferred_total_cycles >> 32u));
    D1_TAIL(diag1.deferred_max_residence_cycles);
    D1_TAIL(diag1.deferred_max_residence_seq_diff);
    D1_TAIL(diag1.capture_max_cycles);
    D1_TAIL(diag1.capture_last_cycles);
    // first-HT section (22)
    if (diag1.first_ht_valid) {
      D1_TAIL(1u);
      D1_TAIL(diag1.first_ht_adc_seq);
      D1_TAIL(diag1.first_ht_reset_id);
      D1_TAIL(diag1.first_ht_start_serial);
      D1_TAIL(diag1.first_ht_entry_cycle);
      D1_TAIL(diag1.first_ht_first_t0_cycle);
      D1_TAIL(diag1.first_ht_exit_cycle);
      D1_TAIL(diag1.first_ht_t0_cycles);
      if (diag1.first_ht_timing_invalid) {
        // Section still filled (identity/class), but the
        // half-range spans are null, never measurements.
        D1_TAIL_SKIP();
        D1_TAIL_SKIP();
        D1_TAIL_SKIP();
      } else {
        D1_TAIL(diag1.first_ht_core_cycles);
        D1_TAIL(diag1.first_ht_post_core_cycles);
        D1_TAIL(diag1.first_ht_inclusive_cycles);
      }
      D1_TAIL(diag1.first_ht_outcome);
      D1_TAIL(diag1.first_ht_route);
      if (diag1.first_ht_processed) {
        D1_TAIL(diag1.first_ht_usb_class);
      } else {
        D1_TAIL_SKIP();
      }
      D1_TAIL(diag1.first_ht_capture_cycles);
      if (diag1.first_ht_processed) {
        D1_TAIL(diag1.first_ht_deferred_cycles);
      } else {
        D1_TAIL_SKIP();
      }
      D1_TAIL(diag1.first_ht_reason_mask);
      D1_TAIL(diag1.first_ht_processed ? 1u : 0u);
      D1_TAIL(diag1.first_ht_period_n);
      D1_TAIL(diag1.first_ht_compare_k);
      D1_TAIL(diag1.first_ht_requested_delay_us);
      if (diag1.first_ht_prev_good_valid) {
        D1_TAIL(diag1.first_ht_prev_good_inclusive);
      } else {
        D1_TAIL_SKIP();
      }
    } else {
      for (uint32_t i = 0u; i < 22u; i++) {
        D1_TAIL_SKIP();
      }
    }
    // evidence extension 5 x 4
    for (uint32_t kind = 0u; kind < MUX_DIAG1_EVIDENCE_COUNT; kind++) {
      if (diag1.evidence_valid[kind]) {
        D1_TAIL(diag1.evidence_capture_cycles[kind]);
        D1_TAIL(diag1.evidence_deferred_cycles[kind]);
        D1_TAIL(diag1.evidence_reason_mask[kind]);
        D1_TAIL(diag1.evidence_usb_captured[kind]);
      } else {
        D1_TAIL_SKIP();
        D1_TAIL_SKIP();
        D1_TAIL_SKIP();
        D1_TAIL_SKIP();
      }
    }
    fields[tail_start] = tail_mask[0] | 0x7u;
    fields[tail_start + 1u] = tail_mask[1];
    fields[tail_start + 2u] = tail_mask[2];
#undef D1_TAIL_SKIP
#undef D1_TAIL
  }
#undef D1_SET64
#undef D1_SKIP
#undef D1_SET
  // Fix6 v5 tail (100 fields; own mask words first).
  {
    uint32_t tail_mask[4] = {0u, 0u, 0u, 0u};
    const uint32_t tail_start = index;
#define D1_TAIL5(value)                                                        \
  do {                                                                         \
    fields[index] = (value);                                                   \
    tail_mask[(index - tail_start) / 32u] |=                                   \
        1u << ((index - tail_start) % 32u);                                    \
    index++;                                                                   \
  } while (0)
#define D1_TAIL5_SKIP() (index++)
    D1_TAIL5(0u);
    D1_TAIL5(0u);
    D1_TAIL5(0u);
    D1_TAIL5(0u);
    for (uint32_t i = 0u; i < MUX_DIAG1_PATH_COUNT; i++) {
      const mux_diag1_path_agg_t *agg = &diag1.path_agg[i];
      D1_TAIL5(agg->count);
      // Fix7 F7-2: each max+seq pair is masked together
      // when no valid measurement exists for it.
      if (agg->max_inclusive_valid) {
        D1_TAIL5(agg->max_inclusive);
        D1_TAIL5(agg->max_inclusive_seq);
      } else {
        D1_TAIL5_SKIP();
        D1_TAIL5_SKIP();
      }
      if (agg->max_capture_valid) {
        D1_TAIL5(agg->max_capture);
        D1_TAIL5(agg->max_capture_seq);
      } else {
        D1_TAIL5_SKIP();
        D1_TAIL5_SKIP();
      }
      D1_TAIL5(agg->over_count);
    }
    for (uint32_t i = 0u; i < MUX_DIAG1_EVENT_COUNT; i++) {
      const mux_diag1_event_t *ev = &diag1.events[i];
      if (!ev->valid) {
        for (uint32_t j = 0u; j < MUX_DIAG1_V5_EVENT_FIELDS;
             j++) {
          D1_TAIL5_SKIP();
        }
        continue;
      }
      D1_TAIL5(1u);
      D1_TAIL5(ev->start_serial);
      D1_TAIL5(ev->reset_id);
      D1_TAIL5(ev->adc_seq);
      D1_TAIL5(ev->path);
      D1_TAIL5(ev->reason_mask);
      D1_TAIL5(ev->disposition);
      D1_TAIL5(ev->t0_cycles);
      D1_TAIL5(ev->core_cycles);
      D1_TAIL5(ev->capture_cycles);
      D1_TAIL5(ev->post_core_cycles);
      D1_TAIL5(ev->inclusive_cycles);
      if (ev->next_state != MUX_DIAG1_NEXT_NONE) {
        D1_TAIL5(ev->next_entry_interval);
      } else {
        D1_TAIL5_SKIP();
      }
      D1_TAIL5(ev->next_state);
      D1_TAIL5(ev->entry_cycle);
    }
    fields[tail_start] = tail_mask[0] | 0xFu;
    fields[tail_start + 1u] = tail_mask[1];
    fields[tail_start + 2u] = tail_mask[2];
    fields[tail_start + 3u] = tail_mask[3];
#undef D1_TAIL5_SKIP
#undef D1_TAIL5
  }
  // Fix7 v6 tail (267 fields; own 9 mask words first).
  {
    uint32_t tail_mask[9] = {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    const uint32_t tail_start = index;
#define D1_TAIL6(value)                                                        \
  do {                                                                         \
    fields[index] = (value);                                                   \
    tail_mask[(index - tail_start) / 32u] |=                                   \
        1u << ((index - tail_start) % 32u);                                    \
    index++;                                                                   \
  } while (0)
#define D1_TAIL6_SKIP() (index++)
    for (uint32_t i = 0u; i < 9u; i++) {
      D1_TAIL6(0u);
    }
    D1_TAIL6(HMK_MUX_DIAG1_POST_A2 ? 1u : 0u);
    D1_TAIL6(diag1.restart_ht_replacements);
    D1_TAIL6(diag1.primary_relation_state);
    if (diag1.primary_relation_intervening_valid) {
      D1_TAIL6(diag1.primary_relation_intervening);
    } else {
      D1_TAIL6_SKIP();
    }
    if (diag1.primary_relation_generation_valid) {
      D1_TAIL6(diag1.primary_relation_generation_change);
    } else {
      D1_TAIL6_SKIP();
    }
    if (diag1.primary_relation_prev_valid) {
      const mux_diag1_event_t *prev =
          &diag1.primary_relation_prev;
      D1_TAIL6(prev->path);
      D1_TAIL6(prev->adc_seq);
      D1_TAIL6(prev->start_serial);
      D1_TAIL6(prev->reset_id);
      D1_TAIL6(prev->timing_valid ? 1u : 0u);
    } else {
      for (uint32_t i = 0u; i < 5u; i++) {
        D1_TAIL6_SKIP();
      }
    }
    for (uint32_t i = 0u; i < MUX_DIAG1_OCC_COUNT; i++) {
      const mux_diag1_event_t *ev = &diag1.occ_events[i];
      if (!ev->valid) {
        for (uint32_t j = 0u;
             j < MUX_DIAG1_V6_EVENT_FIELDS; j++) {
          D1_TAIL6_SKIP();
        }
        continue;
      }
      D1_TAIL6(1u);
      D1_TAIL6(ev->timing_valid ? 1u : 0u);
      D1_TAIL6(ev->capture_valid ? 1u : 0u);
      D1_TAIL6(ev->start_serial);
      D1_TAIL6(ev->reset_id);
      D1_TAIL6(ev->adc_seq);
      D1_TAIL6(ev->path);
      D1_TAIL6(ev->reason_mask);
      D1_TAIL6(ev->disposition);
      D1_TAIL6(ev->t0_cycles);
      if (ev->timing_valid) {
        D1_TAIL6(ev->core_cycles);
      } else {
        D1_TAIL6_SKIP();
      }
      if (ev->capture_valid) {
        D1_TAIL6(ev->capture_cycles);
      } else {
        D1_TAIL6_SKIP();
      }
      if (ev->timing_valid) {
        D1_TAIL6(ev->post_core_cycles);
        D1_TAIL6(ev->inclusive_cycles);
      } else {
        D1_TAIL6_SKIP();
        D1_TAIL6_SKIP();
      }
      if (ev->next_state != MUX_DIAG1_NEXT_NONE) {
        D1_TAIL6(ev->next_entry_interval);
      } else {
        D1_TAIL6_SKIP();
      }
      D1_TAIL6(ev->next_state);
      D1_TAIL6(ev->entry_cycle);
    }
    for (uint32_t i = 0u; i < MUX_DIAG1_PATH_COUNT; i++) {
      const mux_diag1_path_agg_t *agg = &diag1.path_agg[i];
      D1_TAIL6(agg->inclusive_valid_count);
      D1_TAIL6(agg->inclusive_invalid_count);
      D1_TAIL6(agg->capture_valid_count);
      D1_TAIL6(agg->capture_invalid_count);
    }
#if HMK_MUX_DIAG1_POST_A2
    for (uint32_t i = 0u; i < MUX_DIAG1_PATH_COUNT; i++) {
      const mux_diag1_post_agg_t *agg = &diag1.post_agg[i];
      D1_TAIL6(agg->count);
      D1_TAIL6(agg->invalid_count);
      D1_TAIL6(agg->missing_count);
      D1_TAIL6(agg->over_period_count);
      if (agg->max_post_a2_valid) {
        D1_TAIL6(agg->max_post_a2);
        D1_TAIL6(agg->max_post_a2_seq);
      } else {
        D1_TAIL6_SKIP();
        D1_TAIL6_SKIP();
      }
      if (agg->max_entry_to_a3_valid) {
        D1_TAIL6(agg->max_entry_to_a3);
        D1_TAIL6(agg->max_entry_to_a3_seq);
      } else {
        D1_TAIL6_SKIP();
        D1_TAIL6_SKIP();
      }
    }
    for (uint32_t i = 0u; i < MUX_DIAG1_PATH_COUNT; i++) {
      for (uint32_t k = 0u; k < MUX_DIAG1_POST_RECORD_COUNT;
           k++) {
        const mux_diag1_post_record_t *rec =
            &diag1.post_records[i][k];
        if (!rec->valid) {
          for (uint32_t j = 0u;
               j < MUX_DIAG1_V6_POST_RECORD_FIELDS; j++) {
            D1_TAIL6_SKIP();
          }
          continue;
        }
        D1_TAIL6(1u);
        D1_TAIL6(rec->reset_id);
        D1_TAIL6(rec->start_serial);
        D1_TAIL6(rec->adc_seq);
        D1_TAIL6(rec->inclusive_cycles);
        D1_TAIL6(rec->post_a2_cycles);
        D1_TAIL6(rec->entry_to_a3_cycles);
        D1_TAIL6(rec->remaining_signed);
        if (rec->next_entry_valid) {
          D1_TAIL6(rec->next_entry_interval);
        } else {
          D1_TAIL6_SKIP();
        }
      }
    }
#else
    // Post-a2 OFF: every post field is unmeasured (null),
    // never a measured zero.
    for (uint32_t i = 0u;
         i < MUX_DIAG1_PATH_COUNT *
                 MUX_DIAG1_V6_POST_AGG_FIELDS;
         i++) {
      D1_TAIL6_SKIP();
    }
    for (uint32_t i = 0u;
         i < MUX_DIAG1_PATH_COUNT *
                 MUX_DIAG1_POST_RECORD_COUNT *
                 MUX_DIAG1_V6_POST_RECORD_FIELDS;
         i++) {
      D1_TAIL6_SKIP();
    }
#endif
    fields[tail_start] = tail_mask[0] | 0x1FFu;
    for (uint32_t i = 1u; i < 9u; i++) {
      fields[tail_start + i] = tail_mask[i];
    }
#undef D1_TAIL6_SKIP
#undef D1_TAIL6
  }
  // The cursor must land exactly on the table size; the host
  // parser independently checks byte_length/pages.
  if (index != MUX_DIAG1_FIELDS) {
    memset(fields, 0, sizeof(diag1.snapshot_fields));
    return;
  }
  for (uint32_t i = 0u; i < MUX_DIAG1_VALID_MASKS; i++) {
    fields[MUX_DIAG1_F_VALID_MASK_0 + i] = masks[i];
  }
}

void mux_diag1_publish_snapshot(uint32_t snapshot_id) {
  diag1.snapshot_id = snapshot_id;
  diag1.snapshot_reset_id = diag1.snapshot_fields[MUX_DIAG1_F_RESET_ID];
  diag1.snapshot_valid = snapshot_id != 0u;
}

void mux_diag1_invalidate_snapshot(void) {
  diag1.snapshot_valid = false;
  diag1.snapshot_id = 0u;
}

bool mux_diag1_command_snapshot(uint8_t *payload) {
  if (payload == NULL || !diag1.snapshot_valid ||
      diag1.snapshot_id == 0u) {
    return false;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_DIAG1_SNAPSHOT;
  mux_diag1_put_u16(payload + 2, 0u);
  mux_diag1_put_u16(payload + 4, (uint16_t)MUX_DIAG1_RECORD_PAGES);
  mux_diag1_put_u16(payload + 6, (uint16_t)MUX_DMA_PHASE_INFO_BYTES);
  mux_diag1_put_u32(payload + 8, diag1.snapshot_id);
  mux_diag1_put_u32(payload + 12, diag1.snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  mux_diag1_put_u32(data + 0, MUX_DIAG1_VERSION);
  mux_diag1_put_u32(data + 4, MUX_DIAG1_RECORD_BYTES);
  mux_diag1_put_u32(data + 8, MUX_DIAG1_RECORD_PAGES);
  mux_diag1_put_u32(data + 12, diag1.snapshot_id);
  mux_diag1_put_u32(data + 16, 1u); // diag_enabled
  mux_diag1_put_u32(data + 20, MUX_DMA_MODE);
  return true;
}

bool mux_diag1_command_page(uint16_t page_index,
                            uint32_t expected_snapshot_id,
                            uint8_t *payload) {
  if (payload == NULL || !diag1.snapshot_valid ||
      expected_snapshot_id != diag1.snapshot_id ||
      diag1.snapshot_id == 0u || page_index >= MUX_DIAG1_RECORD_PAGES) {
    return false;
  }
  const uint32_t offset = (uint32_t)page_index * MUX_DMA_PAGE_DATA_BYTES;
  uint32_t data_bytes = MUX_DIAG1_RECORD_BYTES - offset;
  if (data_bytes > MUX_DMA_PAGE_DATA_BYTES) {
    data_bytes = MUX_DMA_PAGE_DATA_BYTES;
  }
  memset(payload, 0, MUX_DMA_PAYLOAD_BYTES);
  payload[0] = (uint8_t)MUX_DMA_FORMAT_VERSION;
  payload[1] = (uint8_t)MUX_DMA_OP_PHASE_DIAG1_PAGE;
  mux_diag1_put_u16(payload + 2, page_index);
  mux_diag1_put_u16(payload + 4, (uint16_t)MUX_DIAG1_RECORD_PAGES);
  mux_diag1_put_u16(payload + 6, (uint16_t)data_bytes);
  mux_diag1_put_u32(payload + 8, diag1.snapshot_id);
  mux_diag1_put_u32(payload + 12, diag1.snapshot_reset_id);
  uint8_t *data = payload + MUX_DMA_PAGE_HEADER_BYTES;
  for (uint32_t i = 0u; i < data_bytes; i++) {
    const uint32_t byte_index = offset + i;
    const uint32_t field = diag1.snapshot_fields[byte_index / 4u];
    data[i] = (uint8_t)(field >> ((byte_index % 4u) * 8u));
  }
  return true;
}

#if defined(MUX_DIAG1_TEST_HOOKS)
void mux_diag1_test_reset(void) {
  memset(&diag1, 0, sizeof(diag1));
  mux_diag1_test_hook = NULL;
}
void mux_diag1_test_ring_clear_seq(uint32_t seq) {
  for (uint32_t i = 0u; i < MUX_DIAG1_RING_ENTRIES; i++) {
    if (diag1.ring[i].seq == seq) {
      diag1.ring[i].seq = 0u;
    }
  }
}
void mux_diag1_test_ring_bump_started(uint32_t count) {
  for (uint32_t i = 0u; i < count; i++) {
    const uint32_t seq =
        diag1.usb_next_seq == 0u ? 1u : diag1.usb_next_seq;
    diag1.usb_next_seq = mux_diag1_seq_next(seq);
    mux_diag1_store_release(&diag1.usb_latest_seq, seq);
    diag1.usb_write_pos++;
    mux_diag1_store_release(&diag1.usb_pub_pos,
                            diag1.usb_write_pos);
  }
  diag1.consumed_pos = diag1.usb_write_pos;
  diag1.consumed_seq =
      mux_diag1_load_acquire(&diag1.usb_latest_seq);
}
void mux_diag1_test_arm_usb_rollover(uint32_t next_seq,
                                     uint32_t pub_pos) {
  diag1.usb_next_seq = next_seq;
  diag1.usb_write_pos = pub_pos;
  mux_diag1_store_release(&diag1.usb_pub_pos, pub_pos);
  const uint32_t latest =
      pub_pos == 0u ? 0u : mux_diag1_seq_prev(next_seq);
  mux_diag1_store_release(&diag1.usb_latest_seq, latest);
  diag1.consumed_pos = pub_pos;
  diag1.consumed_seq = latest;
}
void mux_diag1_test_set_usb_seq_odd(bool odd) {
  diag1.usb_seq = odd ? 1u : 0u;
}
uint32_t mux_diag1_test_latest_seq(void) {
  return mux_diag1_load_acquire(&diag1.usb_latest_seq);
}
uint32_t mux_diag1_test_consumed_seq(void) { return diag1.consumed_seq; }
uint32_t mux_diag1_test_pending_count(void) {
  return mux_diag1_pending_count();
}
const mux_diag1_adc_result_t *mux_diag1_test_last_result(void) {
  return &diag1.last_deferred_result;
}
void mux_diag1_test_set_fast_no_total_lo(uint32_t value) {
  diag1.fast_no_total_lo = value;
}
void mux_diag1_test_set_deferred_hook(mux_diag1_test_hook_fn fn) {
  mux_diag1_test_hook = fn;
}
void mux_diag1_test_arm_adc_rollover(uint32_t adc_isr_count) {
  diag1.adc_isr_count = adc_isr_count;
  // Keep the disposition identity consistent with a real
  // long run: prior ISRs are accounted as FAST_NO.
  diag1.disp_fast_no = adc_isr_count;
  diag1.route_count[MUX_DIAG1_ROUTE_NORMAL] = adc_isr_count;
  diag1.t0_group_count[1] = 0u; // merged from disp_fast_no
}
void mux_diag1_test_arm_path_count(
    uint32_t path, uint32_t count, uint32_t inclusive_valid,
    uint32_t inclusive_invalid, uint32_t capture_valid,
    uint32_t capture_invalid) {
  if (path >= MUX_DIAG1_PATH_COUNT) {
    return;
  }
  mux_diag1_path_agg_t *agg = &diag1.path_agg[path];
  agg->count = count;
  agg->inclusive_valid_count = inclusive_valid;
  agg->inclusive_invalid_count = inclusive_invalid;
  agg->capture_valid_count = capture_valid;
  agg->capture_invalid_count = capture_invalid;
}
uint32_t mux_diag1_test_pool_used(void) {
  return mux_diag1_load_acquire(&diag1.pool_head) -
         mux_diag1_load_acquire(&diag1.pool_tail);
}
#endif

#endif // HMK_MUX_DMA_USB_DIAG
