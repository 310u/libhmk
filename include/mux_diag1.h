#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "mux_dma.h"

// Phase 3-C1.2 unit B1.3-Diag1 (D01): does a USB HS interrupt
// preempting the ADC DMA ISR explain the ~1,700-cycle entry ->
// first-observation (T0) delay?  This module is compiled only
// in the D01 build (HMK_MUX_DMA_USB_DIAG=1, normal C1
// comparison configuration, T0-T11 profile OFF, allow flags 0).
// Every other build sees only the declarations below and links
// none of it: no sampling, no aggregation, no buffers.
//
// Writers and snapshot consistency (no shared update counter):
//   * USB HS/WKUP handlers (NVIC priority 0, same priority, so
//     they never nest into each other) are the only writers of
//     the USB ring and the USB totals.  They bracket those
//     updates with usb_seq (odd while writing) and publish each
//     ring entry by release-storing its sequence number last.
//   * The ADC DMA ISR (priority 1) is the only writer of the
//     correlation aggregates and evidence blocks, bracketed by
//     adc_seq.  It reads the USB ring without waiting: an entry
//     whose sequence is missing, overwritten or changed during
//     the copy makes that ISR "unknown", never "no USB".
//   * OP8 (main loop) freezes the Diag1 record in the same
//     generation as the OP8/10/12/14 records by requiring the
//     phase aggregate sequence, adc_seq and usb_seq to all be
//     even and unchanged across assembly (bounded retries,
//     shared with the existing OP8 loop).  OP16 creates no new
//     generation; it only serves the OP8-committed record.
//   * USB never waits for ADC or for a USB command, and no
//     writer ever touches another writer's sequence counter.
//
// Timing definitions (Fix1): a USB event carries u0 (handler
// entry sample), u1 (just after tud_int_handler(1) returns;
// exit_cycle) and u2 (log end, sampled inside publish after
// the log work, before the sequence release).  Handler time
// and the 1500-1900 band stay u1-u0; occupied is u2-u0 and
// log is u2-u1, derived on the host.  u0->u1 includes the
// cause/NVIC reads, so it is not TinyUSB alone.  An ADC ISR
// carries a0 (existing entry), a1 (existing diag1 exit
// sample; the correlation window is fixed [a0,a1)) and a2
// (after correlation, evidence and the existing ISR-time
// statistics, just before return): core=a1-a0 keeps the
// existing ISR-time definition, inclusive=a2-a0 is the
// diagnostic-inclusive time judged against the period.
// USB during correlation counts in inclusive but is never
// added to the T0 cause, and the ring is not rescanned
// after a1.  USB time is never subtracted from observation
// deadlines or publish judgement; host residuals are
// analysis-only.  Diag1 v3 (Fix2) is explicit in the OP16
// info record; the host CLI also reads v1 (no u2: occupied
// residual null, never u1-substituted) and v2.  Fix2: a
// missing/invalid u2 never rejects the record -- the
// occupied union of obtained intervals is kept raw, the
// confirmed occupied overlap is masked out (null on the
// host) and both residuals are null with LOG_INVALID kept.
// Evidence counts are separated: usb_event_count (handler
// overlap in [a0,a1)), usb_evidence_candidate_count
// (handler / occupied-only / in-scope time anomaly, once
// per serial), usb_stored_count (first-come, max 4) and
// usb_evidence_omitted_count = candidate - stored.

#define MUX_DIAG1_VERSION 3u
#define MUX_DIAG1_RING_ENTRIES 16u
#define MUX_DIAG1_TRANSITION_ENTRIES 8u
#define MUX_DIAG1_EVIDENCE_USB_MAX 4u
// T0 "over" threshold for the distribution / first-over
// evidence: strictly greater than 1200 cycles (same boundary
// as the existing entry->GPIO buckets).
#define MUX_DIAG1_T0_OVER_CYCLES 1200u
#define MUX_DIAG1_USB_BAND_LO_CYCLES 1500u
#define MUX_DIAG1_USB_BAND_HI_CYCLES 1900u

// USB IRQ ids recorded in the ring / evidence.
enum {
  MUX_DIAG1_IRQ_OTGHS = 0,
  MUX_DIAG1_IRQ_OTGHS_WKUP = 1,
};

// GINTSTS pending-cause categories (pending = GINTSTS &
// GINTMSK, multi-bit: one IRQ may count in several categories,
// so the category sum need not equal the IRQ count).
enum {
  MUX_DIAG1_CAUSE_USBRST = 0,
  MUX_DIAG1_CAUSE_ENUMDNE,
  MUX_DIAG1_CAUSE_RXFLVL,
  MUX_DIAG1_CAUSE_OEPINT,
  MUX_DIAG1_CAUSE_IEPINT,
  MUX_DIAG1_CAUSE_SOF,
  MUX_DIAG1_CAUSE_USBSUSP,
  MUX_DIAG1_CAUSE_WKUINT,
  MUX_DIAG1_CAUSE_OTHER,
  MUX_DIAG1_CAUSE_COUNT,
};

// DWC2 GINTSTS bit positions (AT32 SDK at32f402_405_usb.h
// otg_global_type.gintsts_bit, offsets 0x14/0x18; identical to
// TinyUSB dwc2_type.h).  Reads are non-destructive: the bits
// are write-1-to-clear and reading GINTSTS/GINTMSK neither
// clears a cause nor pops the RX FIFO (that is GRXSTSP, which
// Diag1 never reads).  SOF is never enabled by Diag1.
#define MUX_DIAG1_GINT_SOF (1u << 3)
#define MUX_DIAG1_GINT_RXFLVL (1u << 4)
#define MUX_DIAG1_GINT_USBSUSP (1u << 11)
#define MUX_DIAG1_GINT_USBRST (1u << 12)
#define MUX_DIAG1_GINT_ENUMDNE (1u << 13)
#define MUX_DIAG1_GINT_IEPINT (1u << 18)
#define MUX_DIAG1_GINT_OEPINT (1u << 19)
#define MUX_DIAG1_GINT_WKUINT (1u << 31)
#define MUX_DIAG1_GINT_NAMED_MASK                                              \
  (MUX_DIAG1_GINT_SOF | MUX_DIAG1_GINT_RXFLVL | MUX_DIAG1_GINT_USBSUSP |       \
   MUX_DIAG1_GINT_USBRST | MUX_DIAG1_GINT_ENUMDNE | MUX_DIAG1_GINT_IEPINT |     \
   MUX_DIAG1_GINT_OEPINT | MUX_DIAG1_GINT_WKUINT)

// usb_runtime transition types (main-loop notification times,
// distinct from bus ENUMDNE/USBRST).
enum {
  MUX_DIAG1_TRANSITION_MOUNT = 0,
  MUX_DIAG1_TRANSITION_SUSPEND = 1,
  MUX_DIAG1_TRANSITION_RESUME = 2,
};
// Transition valid_flags bits.
#define MUX_DIAG1_TRANSITION_TIME_VALID (1u << 0)
#define MUX_DIAG1_TRANSITION_BEFORE_DIAG_INIT (1u << 1)
#define MUX_DIAG1_TRANSITION_FIRST_MOUNT (1u << 2)

// C1 observation end reasons.
enum {
  MUX_DIAG1_END_NONE = 0,
  MUX_DIAG1_END_STOPPED = 1,      // route stop (incl. reconfig)
  MUX_DIAG1_END_FALLBACK_C0 = 2,  // C0 recovery took over
  MUX_DIAG1_END_BOTH_STOPPED = 3, // neutral publish, no route
};

// ADC ISR publish outcome (set by the outcome path, exactly
// one finalize per ISR on every route).
enum {
  MUX_DIAG1_OUTCOME_UNKNOWN = 0,
  MUX_DIAG1_OUTCOME_PUBLISHED = 1,
  MUX_DIAG1_OUTCOME_HELD = 2, // initial HT held
  MUX_DIAG1_OUTCOME_FAULT = 3,
  MUX_DIAG1_OUTCOME_GUARD_FAULT = 4,
  MUX_DIAG1_OUTCOME_COMMIT_FAIL = 5,
};

// Relation to the first-fault record.
enum {
  MUX_DIAG1_FIRST_FAULT_NONE = 0,
  MUX_DIAG1_FIRST_FAULT_THIS = 1,
  MUX_DIAG1_FIRST_FAULT_AFTER = 2,
};

// USB correlation class of one ADC ISR (T0 based).
enum {
  MUX_DIAG1_USB_CLASS_UNKNOWN = 0,
  MUX_DIAG1_USB_CLASS_YES = 1,
  MUX_DIAG1_USB_CLASS_NO = 2,
};

// ADC ISR route for the inclusive (diagnostic-inclusive)
// period counters (F2).  Retry is a separate axis.
enum {
  MUX_DIAG1_ROUTE_NORMAL = 0,
  MUX_DIAG1_ROUTE_RETRY_NORMAL = 1,
  MUX_DIAG1_ROUTE_HT_HOLD = 2,
  MUX_DIAG1_ROUTE_FIRST_FAULT = 3,
  MUX_DIAG1_ROUTE_SECONDARY_FAULT = 4,
  MUX_DIAG1_ROUTE_GUARD_ANOMALY = 5,
  MUX_DIAG1_ROUTE_COMMIT_FAIL = 6,
  MUX_DIAG1_ROUTE_COUNT = 7,
  MUX_DIAG1_ROUTE_UNKNOWN = 0xFFFFFFFFu,
};

// Why a T0 classification is UNKNOWN (F5); 0 = definite.
enum {
  MUX_DIAG1_UNKNOWN_NONE = 0,
  MUX_DIAG1_UNKNOWN_MISSING_HISTORY = 1,
  MUX_DIAG1_UNKNOWN_GENERATION_MISMATCH = 2,
  MUX_DIAG1_UNKNOWN_DMA1_INACTIVE = 3,
  MUX_DIAG1_UNKNOWN_RETTO_BASE = 4,
  MUX_DIAG1_UNKNOWN_NVIC_STATE_MISSING = 5,
  MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT = 6,
  MUX_DIAG1_UNKNOWN_INVALID_TIME = 7,
  MUX_DIAG1_UNKNOWN_LOG_END_MISSING = 8,
};

// Why a host residual is null (F1/F5); 0 = confirmed.
enum {
  MUX_DIAG1_RESIDUAL_OK = 0,
  MUX_DIAG1_RESIDUAL_UNKNOWN_CLASS = 1,
  MUX_DIAG1_RESIDUAL_CONTRADICTION = 2,
  MUX_DIAG1_RESIDUAL_INVALID_TIME = 3,
  MUX_DIAG1_RESIDUAL_LOG_INVALID = 4,
  MUX_DIAG1_RESIDUAL_OVERLAP_EXCEEDS_T0 = 5,
  MUX_DIAG1_RESIDUAL_GENERATION_MISMATCH = 6,
  MUX_DIAG1_RESIDUAL_MISSING_HISTORY = 7,
};

// Correlation segments (half-open, entry-relative).  These are
// Diag1 segments, unrelated to the B1.3 T0-T11 profile.
enum {
  MUX_DIAG1_SEG_T0 = 0,            // entry -> first t0
  MUX_DIAG1_SEG_FIRST_OBS = 1,     // first t0 -> legacy last t1
  MUX_DIAG1_SEG_RETRY_PREP = 2,    // legacy last t1 -> first
                                   // extra t0 (or judgement
                                   // end); also gaps between
                                   // extra attempts
  MUX_DIAG1_SEG_EXTRA_OBS = 3,     // each extra t0 -> t1
  MUX_DIAG1_SEG_TAIL = 4,          // observation end -> exit
  MUX_DIAG1_SEG_COUNT = 5,
};

// Evidence block kinds.
enum {
  MUX_DIAG1_EVIDENCE_FIRST_T0_OVER = 0,
  MUX_DIAG1_EVIDENCE_MAX_T0 = 1,
  MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB = 2,
  MUX_DIAG1_EVIDENCE_FIRST_FAULT = 3,
  MUX_DIAG1_EVIDENCE_FIRST_RETRY_DEADLINE_FAIL = 4,
  MUX_DIAG1_EVIDENCE_COUNT = 5,
};

// NVIC snapshot unexpected-mask bits (expected: GROUP_4 i.e.
// PRIGROUP=3, OTGHS/WKUP=0, DMA1CH1/DMA2CH1=1, SysTick=15,
// all four external IRQs enabled, SysTick TICKINT set).
// Unexpected values are recorded, never reconfigured.
#define MUX_DIAG1_NVIC_UNEXPECTED_PRIGROUP (1u << 0)
#define MUX_DIAG1_NVIC_UNEXPECTED_OTGHS_PRIO (1u << 1)
#define MUX_DIAG1_NVIC_UNEXPECTED_WKUP_PRIO (1u << 2)
#define MUX_DIAG1_NVIC_UNEXPECTED_DMA1_PRIO (1u << 3)
#define MUX_DIAG1_NVIC_UNEXPECTED_DMA2_PRIO (1u << 4)
#define MUX_DIAG1_NVIC_UNEXPECTED_SYSTICK_PRIO (1u << 5)
#define MUX_DIAG1_NVIC_UNEXPECTED_OTGHS_ENABLE (1u << 6)
#define MUX_DIAG1_NVIC_UNEXPECTED_WKUP_ENABLE (1u << 7)
#define MUX_DIAG1_NVIC_UNEXPECTED_DMA1_ENABLE (1u << 8)
#define MUX_DIAG1_NVIC_UNEXPECTED_DMA2_ENABLE (1u << 9)
#define MUX_DIAG1_NVIC_UNEXPECTED_SYSTICK_TICKINT (1u << 10)
#define MUX_DIAG1_NVIC_UNEXPECTED_USB_PRIO_MISMATCH (1u << 11)

// One USB ring entry (USB writer only; seq published last).
typedef struct {
  volatile uint32_t seq; // 0 = unpublished / being written
  uint32_t irq_id;
  uint32_t entry_cycle;
  uint32_t exit_cycle; // u1: handler end (tud_int_handler return)
  uint32_t log_end_cycle; // u2: sampled inside publish, before
                          // the sequence is released
  uint32_t gintsts;
  uint32_t gintmsk;
  uint32_t pending;
  uint32_t flags; // bit0 gint_valid, bit1 dma1_active,
                  // bit2 retto_base, bit3 ms_valid,
                  // bit4 log_end_valid, bit5 dma1_valid,
                  // bit6 retto_valid, bit7 handler_end_valid
  uint32_t ms_at_exit;
} mux_diag1_usb_entry_t;
#define MUX_DIAG1_USB_FLAG_GINT_VALID (1u << 0)
#define MUX_DIAG1_USB_FLAG_DMA1_ACTIVE (1u << 1)
#define MUX_DIAG1_USB_FLAG_RETTO_BASE (1u << 2)
#define MUX_DIAG1_USB_FLAG_MS_VALID (1u << 3)
#define MUX_DIAG1_USB_FLAG_LOG_END_VALID (1u << 4)
#define MUX_DIAG1_USB_FLAG_DMA1_VALID (1u << 5)
#define MUX_DIAG1_USB_FLAG_RETTO_VALID (1u << 6)
#define MUX_DIAG1_USB_FLAG_HANDLER_END_VALID (1u << 7)

// Half-open interval in signed entry-relative cycles.  All
// differences are taken as unsigned 32-bit first and must stay
// below half a DWT wrap (~9.94 s at 216 MHz); longer spans are
// rejected as unknown by the caller, never compared raw.
typedef struct {
  int32_t start;
  int32_t end;
  uint32_t segment; // MUX_DIAG1_SEG_* for segment intervals
} mux_diag1_interval_t;

typedef struct {
  uint32_t segment_event_count[MUX_DIAG1_SEG_COUNT];
  uint32_t segment_overlap_cycles[MUX_DIAG1_SEG_COUNT];
  bool segment_has_usb[MUX_DIAG1_SEG_COUNT];
  uint32_t total_event_count; // events overlapping the window
  uint32_t total_overlap_cycles; // union over all segments
  uint32_t window_overlap_cycles; // union over [0, window_end)
  uint32_t unclassified_cycles; // window union - segment union
} mux_diag1_overlap_result_t;

// Pure segment/union computation shared by the ADC ISR and the
// host tests (mock clock / mock USB history feed this same
// function).  usb_intervals are entry-relative half-open
// intervals; segment_intervals likewise (several intervals may
// share one segment id, e.g. extra observations).  Overlap is
// the length of the union of intersections, so two USB events
// in one segment never double-count shared time.
void mux_diag1_overlap(const mux_diag1_interval_t *segment_intervals,
                       uint32_t segment_interval_count,
                       const mux_diag1_interval_t *usb_intervals,
                       uint32_t usb_interval_count, int32_t window_end,
                       mux_diag1_overlap_result_t *result);

// One ADC attempt as observed (entry-relative deltas).  The
// valid_mask marks obtained fields; unobtained fields stay
// null on the host, never zero-filled as measurements.
#define MUX_DIAG1_ATTEMPT_VALID_T0 (1u << 0)
#define MUX_DIAG1_ATTEMPT_VALID_T1 (1u << 1)
#define MUX_DIAG1_ATTEMPT_VALID_ADC (1u << 2)
#define MUX_DIAG1_ATTEMPT_VALID_GPIO (1u << 3)
#define MUX_DIAG1_ATTEMPT_VALID_ODT (1u << 4)
#define MUX_DIAG1_ATTEMPT_VALID_CNT (1u << 5)
#define MUX_DIAG1_ATTEMPT_VALID_FLAGS (1u << 6)
#define MUX_DIAG1_ATTEMPT_VALID_TAIL (1u << 7)
#define MUX_DIAG1_ATTEMPT_VALID_PHASE (1u << 8)
#define MUX_DIAG1_ATTEMPT_VALID_ALL                                            \
  (MUX_DIAG1_ATTEMPT_VALID_T0 | MUX_DIAG1_ATTEMPT_VALID_T1 |                   \
   MUX_DIAG1_ATTEMPT_VALID_ADC | MUX_DIAG1_ATTEMPT_VALID_GPIO |               \
   MUX_DIAG1_ATTEMPT_VALID_ODT | MUX_DIAG1_ATTEMPT_VALID_CNT |                \
   MUX_DIAG1_ATTEMPT_VALID_FLAGS | MUX_DIAG1_ATTEMPT_VALID_PHASE)
typedef struct {
  uint32_t t0_delta;
  uint32_t t1_delta;
  uint32_t adc_before;
  uint32_t adc_after;
  uint32_t gpio_before;
  uint32_t gpio_after;
  uint32_t odt;
  uint32_t cnt_before;
  uint32_t cnt_after;
  uint32_t flags_before; // MUX_DMA_EXT_FLAG_* packing
  uint32_t flags_after;
  uint32_t tail_cnt;
  uint32_t tail_gpio;
  bool tail_valid;
  uint32_t phase_classification;
  uint32_t phase_reject_reason;
  uint32_t valid_mask;
} mux_diag1_attempt_t;

// Everything one ADC ISR hands to the correlation finalize.
// Filled after all observations (never between the final
// publish guard and commit); the outcome fields are completed
// by the outcome path before analog_mux_isr_exit().
typedef struct {
  uint32_t entry_cycle;
  uint32_t first_t0_cycle;
  uint32_t first_gpio_pre_cycle;
  uint32_t exit_cycle; // sampled in analog_mux_isr_exit
  uint32_t judgement_end_cycle; // early-loop exit (no extra)
  bool judgement_end_valid;
  // F3: an extra attempt ran and the next start then expired
  // (early-decide-internal or re-sample gate).  Stable /
  // global / cap endings never set this.
  bool deadline_next_start;
  uint32_t uptime_ms;
  bool uptime_valid;
  uint32_t reset_id;
  uint32_t start_serial;
  uint32_t boundary; // 56 HT / 112 TC
  bool half_flag;
  uint32_t legacy_count; // attempts[0..legacy) are legacy
  uint32_t total_count;  // legacy + extra, <= 3
  mux_diag1_attempt_t attempts[3];
  uint32_t old_fault_reason;
  uint32_t old_detail_reason;
  uint32_t old_fail_mask;
  uint32_t phase_classification;
  uint32_t phase_reject_reason;
  uint32_t publish_outcome; // MUX_DIAG1_OUTCOME_*
  uint32_t first_fault_relation;
  uint32_t early_action; // MUX_DMA_EARLY_*
  uint32_t early_cause_bits;
  uint32_t decision_delta_cycles; // first decision - first t0
  bool decision_valid;
  uint32_t extra_start_delta_cycles; // first extra t0 - first t0
  bool extra_start_valid;
  bool prev_good_valid;
  uint32_t prev_good_entry_cycle;
  uint32_t prev_good_isr_cycles;
  uint32_t prev_good_cnt;
} mux_diag1_adc_input_t;

typedef struct {
  uint32_t adc_seq;
  uint32_t usb_class; // MUX_DIAG1_USB_CLASS_*
  uint32_t t0_cycles;
  uint32_t t0_overlap_cycles;
  uint32_t total_overlap_cycles;
  uint32_t unclassified_cycles;
  uint32_t usb_event_count;
  uint32_t missing_count;
  bool generation_mismatch;
  // F1: handler [u0,u1) and occupied [u0,u2) T0 union
  // overlaps over ALL ring events of this ISR.
  uint32_t t0_handler_overlap_cycles;
  uint32_t t0_occupied_overlap_cycles;
  bool handler_residual_valid;
  bool occupied_residual_valid;
  uint32_t residual_reason; // MUX_DIAG1_RESIDUAL_*
  uint32_t unknown_reason;  // MUX_DIAG1_UNKNOWN_*
  uint32_t contradiction_event_count; // T0 NVIC contradictions
  uint32_t t0_handler_event_count;
  uint32_t t0_occupied_event_count;
  // Fix2: evidence candidate/stored/omitted counts and the
  // occupied completeness split.  t0_occupied_overlap_cycles
  // is the raw union of obtained occupied intervals;
  // occupied_complete is false when a T0-affecting u2 is
  // missing/invalid (or history is incomplete), in which
  // case the confirmed occupied overlap is not issued.
  uint32_t usb_evidence_candidate_count;
  uint32_t usb_stored_count;
  uint32_t usb_evidence_omitted_count;
  bool occupied_complete;
  bool history_complete;
  bool segment_unknown;
  // Fix2 F2-3: a2-independent route/retry decided in
  // finalize (before a2), so finish() only stores/adds.
  uint32_t route;
  bool retry;
  uint32_t evidence_filled_mask; // kinds filled by this ISR
} mux_diag1_adc_result_t;

// Build the Diag1 segment intervals for one ADC ISR.
// Returns the interval count (<= MUX_DIAG1_SEG_INTERVAL_MAX).
#define MUX_DIAG1_SEG_INTERVAL_MAX 8u
uint32_t mux_diag1_build_segments(const mux_diag1_adc_input_t *input,
                                  mux_diag1_interval_t *intervals);
// As above, plus segment_unknown: true when a next-start
// deadline expiry (F3) has an unusable judgement end, so the
// [last t1, exit) span is left unclassified, never TAIL.
uint32_t mux_diag1_build_segments_ex(const mux_diag1_adc_input_t *input,
                                     mux_diag1_interval_t *intervals,
                                     bool *segment_unknown);


typedef struct {
  uint32_t hclk_hz;
  uint32_t pclk1_hz;
  uint32_t pclk2_hz;
  uint32_t tmr2_hz;
  uint32_t adc_hz;
  uint32_t period_n;
  uint32_t compare_k;
  uint32_t requested_delay_us;
  bool clock_valid;
} mux_diag1_config_t;

// --- Writers ---------------------------------------------------------------

// Board init (after DWT enable): records the timebase and
// whether the OTGHS peripheral clock is enabled.  GINTSTS /
// GINTMSK reads in the HS handler are enabled only when the
// clock is on (it is enabled in board_usb_init and never
// disabled in this tree); the WKUP handler never reads them
// (PHY clock state during wakeup is not verified, so its
// cause is recorded as not acquired).
void mux_diag1_board_init(bool otghs_clock_enabled, uint32_t crm_ahben1,
                          uint32_t crm_apb2en, uint32_t cycle);

// USB handler exit (F1): one event, one ring slot.  The slot
// is invalidated at write start, payload + totals are filled,
// u2 (log end) is sampled through clock_fn, stored, and only
// then is the sequence release-published and the latest
// sequence advanced.  A published slot is never appended to.
// clock_fn == NULL records log_end as not acquired (never
// substituted with u1).  Handler time / band stay u1-u0.
// Returns the sequence.
typedef uint32_t (*mux_diag1_clock_fn)(void);
typedef struct {
  uint32_t irq_id;
  uint32_t entry_cycle;  // u0
  uint32_t exit_cycle;   // u1 handler end
  uint32_t gintsts;
  uint32_t gintmsk;
  bool gint_valid;
  bool dma1_active;
  bool dma1_valid;
  bool retto_base;
  bool retto_valid;
  uint32_t ms_at_exit;
  bool ms_valid;
  mux_diag1_clock_fn clock_fn; // samples u2 inside publish
} mux_diag1_usb_event_input_t;
uint32_t mux_diag1_usb_publish(const mux_diag1_usb_event_input_t *event);
bool mux_diag1_gint_read_enabled(void);

// usb_runtime callbacks (processing unchanged; this only
// records).  time_valid is false when the callback ran before
// the Diag1 timebase was ready.
void mux_diag1_note_transition(uint32_t type, uint32_t cycle, uint32_t ms,
                               bool time_valid);

// C1 route start/stop.  Start also arms the consumed USB
// sequence so pre-C1 history is never attributed to the first
// ISR; the first ISR after a start-serial change or a
// diagnostic RESET is classified unknown (generation break),
// not no-USB.  After C1 ends, overall USB totals keep
// counting (diagnostic traffic) but during-C1 totals, the
// correlation aggregates and evidence stay frozen.
// F4: the C1 configuration is copied here, before the timer
// starts; no audit pointer is retained.  Every start
// generation replaces the stored snapshot (initialisation
// delay re-setting may create several); evidence blocks keep
// their own copy from save time.
void mux_diag1_note_c1_start(uint32_t cycle, uint32_t ms, bool ms_valid,
                             uint32_t start_serial, uint32_t reset_id,
                             const mux_diag1_config_t *config);
void mux_diag1_note_c1_end(uint32_t cycle, uint32_t ms, bool ms_valid,
                           uint32_t reason);
bool mux_diag1_c1_active(void);
// Refine the end reason once the recovery outcome is known
// (C0 fallback / both-stopped), before any C1 restart.
void mux_diag1_update_c1_end_reason(uint32_t reason);

typedef struct {
  uint32_t prigroup;
  uint32_t prio_otghs;
  uint32_t prio_wkup;
  uint32_t prio_dma1_ch1;
  uint32_t prio_dma2_ch1;
  uint32_t prio_systick;
  bool enable_otghs;
  bool enable_wkup;
  bool enable_dma1_ch1;
  bool enable_dma2_ch1;
  bool systick_tickint;
  bool systick_enable;
  uint32_t crm_ahben1;
  uint32_t crm_apb2en;
  uint32_t cycle;
  uint32_t ms;
  bool ms_valid;
} mux_diag1_nvic_snapshot_t;
// Recorded once, at the first C1 start (initialisation
// complete: USB and DMA priorities are set).  Never
// reconfigures anything.
void mux_diag1_note_nvic_snapshot(const mux_diag1_nvic_snapshot_t *snapshot);
bool mux_diag1_nvic_snapshot_taken(void);

// Diagnostic RESET: invalidates the committed Diag1 snapshot
// and breaks the correlation generation.  Counters and
// evidence survive (since boot, like the other aggregates).
void mux_diag1_note_reset(void);

// ADC ISR finalize: correlate this ISR with the USB history
// (including events that started before any ADC-side flag
// could be set, via the ring + DMA-active evidence), update
// aggregates and evidence exactly once.  Runs after the exit
// sample; USB time is not subtracted from any deadline.
// finalize() opens the adc_seq bracket and runs the
// correlation over the fixed [a0,a1) window; finish() must
// follow in the same ISR with a2 (sampled after correlation,
// evidence and the existing ISR-time statistics, just before
// return).  The bracket stays open across both, so evidence
// is never readable before its a2 fields are final.  finish
// derives core=a1-a0, post_core=a2-a1, inclusive=a2-a0 for
// the same ISR, updates the F2 route/retry period counters
// (over = mux_dma_phase_isr_over_period, >= 15552) and
// reflects a2 only into evidence blocks whose adc_seq is
// this ISR.  A frozen finalize (adc_seq 0) makes finish a
// no-op.
void mux_diag1_adc_finalize(const mux_diag1_adc_input_t *input,
                            mux_diag1_adc_result_t *result);
void mux_diag1_adc_finish(const mux_diag1_adc_input_t *input,
                          const mux_diag1_adc_result_t *result,
                          uint32_t inclusive_end_cycle,
                          uint32_t finalize_cycles);
// Route of one ISR from its outcome (F2); shared by the ISR
// and the host tests.
uint32_t mux_diag1_route_for(uint32_t publish_outcome,
                             uint32_t legacy_count, uint32_t total_count,
                             uint32_t first_fault_relation);

// --- Snapshot / HID ----------------------------------------------------------

// OP8 integration (mux_dma.c): read both writer sequences;
// assemble only inside a window where they and the phase
// aggregate sequence are even and unchanged.
bool mux_diag1_snapshot_seqs(uint32_t *adc_seq, uint32_t *usb_seq);
void mux_diag1_assemble(uint32_t snapshot_id, uint32_t reset_id,
                        uint32_t start_serial,
                        const mux_diag1_config_t *config);
void mux_diag1_publish_snapshot(uint32_t snapshot_id);
void mux_diag1_invalidate_snapshot(void);

// OP16/OP17: serve only the OP8-committed record.  OP16
// never creates a generation.
bool mux_diag1_command_snapshot(uint8_t *payload);
bool mux_diag1_command_page(uint16_t page_index,
                            uint32_t expected_snapshot_id,
                            uint8_t *payload);

// --- Wire record -------------------------------------------------------------
// Fixed u32LE field table, paged like the other records.
// valid_mask words mark obtained fields; clear = null on the
// host (unmeasured / not occurred), never a measured zero.
// Cumulative cycle counts are 64-bit lo/hi pairs.

#define MUX_DIAG1_USB_TOTALS_FIELDS 34u
#define MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS 17u
#define MUX_DIAG1_EVIDENCE_USB_FIELDS 14u
// Evidence block layout (offsets inside one block):
//   valid, adc_seq, reset_id, start_serial, entry_cycle,
//   first_t0_cycle, first_gpio_pre_cycle, exit_cycle,
//   t0_cycles, entry_to_gpio_cycles, isr_cycles, uptime_ms,
//   prev_good_entry_cycle, prev_good_isr_cycles, prev_good_cnt,
//   half_flag, boundary, legacy_count, total_count,
//   old_fault_reason, old_detail_reason, old_fail_mask,
//   phase_classification, phase_reject_reason, publish_outcome,
//   first_fault_relation, usb_class, usb_overlap_t0_cycles
//   (handler), usb_overlap_total_cycles, unclassified_cycles,
//   usb_event_count, usb_omitted_count, missing_count,
//   early_action, early_cause_bits, decision_delta_cycles,
//   extra_start_delta_cycles, valid_mask_0, valid_mask_1,
//   t0_handler_overlap_cycles, t0_occupied_overlap_cycles,
//   t0_handler_residual_valid, t0_occupied_residual_valid,
//   t0_residual_reason, usb_unknown_reason,
//   contradiction_event_count, t0_handler_event_count,
//   t0_occupied_event_count, core_cycles, post_core_cycles,
//   inclusive_cycles, finalize_cycles, route, retry,
//   prev_good_inclusive_cycles, unresolved_deadline_next_start,
//   segment_unknown, c1_config_start_serial,
//   c1_config_reset_id, c1_config_start_cycle,
//   c1_config_hclk_hz, c1_config_pclk1_hz, c1_config_pclk2_hz,
//   c1_config_tmr2_hz, c1_config_adc_hz, c1_config_period_n,
//   c1_config_compare_k, c1_config_requested_delay_us,
//   c1_config_valid, valid_mask_2,
//   usb_evidence_candidate_count, usb_stored_count,
//   usb_evidence_omitted_count,
//   t0_occupied_overlap_raw_cycles, t0_occupied_complete
//   (Fix2 v3; t0_occupied_overlap_cycles above is the
//   confirmed value and its header-mask bit is clear --
//   null on the host -- whenever t0_occupied_complete=0),
//   then 3 attempts x 17 fields (as v1), then
//   MUX_DIAG1_EVIDENCE_USB_MAX usb events x 14 fields:
//     seq, irq_id, entry_cycle, exit_cycle, gintsts, gintmsk,
//     pending, flags, overlap_t0_cycles, overlap_total_cycles,
//     ms_at_exit, log_end_cycle, overlap_t0_handler_cycles,
//     overlap_t0_occupied_cycles.
//   Header valid_mask_0/1/2 mark obtained header fields;
//   attempt/USB slots past the stored counts are masked out
//   of the record.  Overlaps are over ALL events of the ISR,
//   not only the 4 stored.
#define MUX_DIAG1_EVIDENCE_HEADER_FIELDS 75u
#define MUX_DIAG1_EVIDENCE_BLOCK_FIELDS                                         \
  (MUX_DIAG1_EVIDENCE_HEADER_FIELDS +                                          \
   3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS +                                     \
   MUX_DIAG1_EVIDENCE_USB_MAX * MUX_DIAG1_EVIDENCE_USB_FIELDS)

#define MUX_DIAG1_VALID_MASKS 39u
enum {
  MUX_DIAG1_F_VERSION = 0,
  MUX_DIAG1_F_BYTE_LENGTH = 1,
  MUX_DIAG1_F_SNAPSHOT_ID = 2,
  MUX_DIAG1_F_VALID_MASK_0 = 3,
  MUX_DIAG1_F_DIAG_ENABLED = 42,
  MUX_DIAG1_F_RESET_ID = 46,
  MUX_DIAG1_F_HCLK_HZ = 48,
  MUX_DIAG1_F_CURRENT_CONFIG_START_SERIAL = 56,
  MUX_DIAG1_F_C1_CONFIG_START_SERIAL = 67,
  MUX_DIAG1_F_C1_ACTIVE = 80,
  MUX_DIAG1_F_NVIC_PRIGROUP = 93,
  MUX_DIAG1_F_FIRST_MOUNT_CYCLE = 112,
  MUX_DIAG1_F_TRANSITION0_TYPE = 120,
  MUX_DIAG1_F_USB_HS_COUNT = 152,
  MUX_DIAG1_F_USB_C1_HS_COUNT = 186,
  MUX_DIAG1_F_ADC_ISR_COUNT = 220,
  MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT = 233,
  MUX_DIAG1_F_T0_USB_COUNT = 253,
  MUX_DIAG1_F_T0_OVER_COUNT = 268,
  MUX_DIAG1_F_CONTRADICTION_EVENT_COUNT = 274,
  MUX_DIAG1_F_ADC_CORE_MAX_CYCLES = 281,
  MUX_DIAG1_F_FIRST_T0_OVER_VALID = 312,
  MUX_DIAG1_F_MAX_T0_VALID = 494,
  MUX_DIAG1_F_MAX_T0_NO_USB_VALID = 676,
  MUX_DIAG1_F_FIRST_FAULT_VALID = 858,
  MUX_DIAG1_F_FIRST_RETRY_DEADLINE_FAIL_VALID = 1040,
  MUX_DIAG1_FIELDS = 1222,
};
#define MUX_DIAG1_RECORD_BYTES (MUX_DIAG1_FIELDS * 4u)
#define MUX_DIAG1_RECORD_PAGES                                                 \
  ((MUX_DIAG1_RECORD_BYTES + MUX_DMA_PAGE_DATA_BYTES - 1u) /                    \
   MUX_DMA_PAGE_DATA_BYTES)
_Static_assert(MUX_DIAG1_VALID_MASKS * 32u >= MUX_DIAG1_FIELDS,
               "diag1 valid masks cover the field table");
_Static_assert(MUX_DIAG1_F_FIRST_T0_OVER_VALID +
                       MUX_DIAG1_EVIDENCE_COUNT *
                           MUX_DIAG1_EVIDENCE_BLOCK_FIELDS ==
                   MUX_DIAG1_FIELDS,
               "diag1 evidence blocks end the field table");
_Static_assert(MUX_DIAG1_EVIDENCE_BLOCK_FIELDS == 182u,
               "diag1 evidence block size");

#if defined(MUX_DIAG1_TEST_HOOKS)
// Host-test-only hooks (never defined in a firmware env):
// simulate ring loss / in-progress entries / odd sequences so
// the unknown-classification paths are exercised through the
// same finalize code.
void mux_diag1_test_reset(void);
void mux_diag1_test_ring_clear_seq(uint32_t seq);
void mux_diag1_test_ring_bump_started(uint32_t count);
void mux_diag1_test_set_usb_seq_odd(bool odd);
uint32_t mux_diag1_test_latest_seq(void);
uint32_t mux_diag1_test_consumed_seq(void);
#endif
