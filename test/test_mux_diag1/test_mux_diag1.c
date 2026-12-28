// Unit B1.3-Diag1 (D01) USB-correlation tests.  Mock USB
// history is published through the real ring writer and
// correlated through the same segment/overlap function the
// ADC ISR uses; no final-counter assignment shortcuts.
#include <string.h>
#include <unity.h>

#include "mux_diag1.h"
#include "mux_dma.h"

static uint32_t mock_log_end;
static bool mock_clock_enabled = true;

static void setup_diag_prios(uint32_t prio_otghs, uint32_t prio_wkup,
                             uint32_t prio_dma1_ch1) {
  mock_clock_enabled = true;
  mux_diag1_test_reset();
  mux_diag1_board_init(true, 0x20000000u, 0u, 0u);
  const mux_diag1_config_t c1_config = {
      .hclk_hz = 216000000u, .pclk1_hz = 54000000u,
      .pclk2_hz = 108000000u, .tmr2_hz = 216000000u,
      .adc_hz = 27000000u, .period_n = 1944u, .compare_k = 540u,
      .requested_delay_us = 2u, .clock_valid = true,
  };
  mux_diag1_note_c1_start(0u, 0u, true, 2u, 2u, &c1_config);
  const mux_diag1_nvic_snapshot_t snapshot = {
      .prigroup = 3u,
      .prio_otghs = prio_otghs,
      .prio_wkup = prio_wkup,
      .prio_dma1_ch1 = prio_dma1_ch1,
      .prio_dma2_ch1 = 1u,
      .prio_systick = 15u,
      .enable_otghs = true,
      .enable_wkup = true,
      .enable_dma1_ch1 = true,
      .enable_dma2_ch1 = true,
      .systick_tickint = true,
      .systick_enable = true,
      .crm_ahben1 = 0x20000000u,
      .crm_apb2en = 0u,
      .cycle = 10u,
      .ms = 1u,
      .ms_valid = true,
  };
  mux_diag1_note_nvic_snapshot(&snapshot);
}

static void setup_diag(void) { setup_diag_prios(0u, 0u, 1u); }

void setUp(void) { setup_diag(); }
void tearDown(void) {}

static mux_diag1_adc_input_t make_input(uint32_t entry, uint32_t t0) {
  mux_diag1_adc_input_t input;
  memset(&input, 0, sizeof(input));
  input.entry_cycle = entry;
  input.first_t0_cycle = entry + t0;
  input.first_gpio_pre_cycle = entry + t0 + 20u;
  input.exit_cycle = entry + 6000u;
  input.judgement_end_cycle = entry + t0 + 300u;
  input.judgement_end_valid = true;
  input.uptime_ms = 100u;
  input.uptime_valid = true;
  input.reset_id = 2u;
  input.start_serial = 2u;
  input.boundary = 112u;
  input.half_flag = false;
  input.legacy_count = 1u;
  input.total_count = 1u;
  input.attempts[0].t0_delta = t0;
  input.attempts[0].t1_delta = t0 + 146u;
  input.attempts[0].adc_before = 105u;
  input.attempts[0].adc_after = 105u;
  input.attempts[0].gpio_before = 8u;
  input.attempts[0].gpio_after = 8u;
  input.attempts[0].cnt_before = 1700u;
  input.attempts[0].cnt_after = 1835u;
  input.attempts[0].tail_valid = true;
  input.attempts[0].tail_cnt = 1835u;
  input.attempts[0].tail_gpio = 8u;
  input.attempts[0].valid_mask = MUX_DIAG1_ATTEMPT_VALID_ALL |
                                 MUX_DIAG1_ATTEMPT_VALID_TAIL;
  input.publish_outcome = MUX_DIAG1_OUTCOME_PUBLISHED;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_NONE;
  input.early_action = MUX_DMA_EARLY_STOP_STABLE;
  return input;
}

static uint32_t mock_clock(void) { return mock_log_end; }

static uint32_t publish_usb_full(uint32_t irq_id, uint32_t entry,
                                 uint32_t exit_cycle,
                                 uint32_t log_end, uint32_t pending,
                                 bool gint_valid, bool dma1_active,
                                 bool dma1_valid, bool retto_base,
                                 bool retto_valid) {
  mock_log_end = log_end;
  const mux_diag1_usb_event_input_t event = {
      .irq_id = irq_id,
      .entry_cycle = entry,
      .exit_cycle = exit_cycle,
      .gintsts = pending,
      .gintmsk = 0xFFFFFFFFu,
      .gint_valid = gint_valid,
      .dma1_active = dma1_active,
      .dma1_valid = dma1_valid,
      .retto_base = retto_base,
      .retto_valid = retto_valid,
      .ms_at_exit = 100u,
      .ms_valid = true,
      .clock_fn = mock_clock_enabled ? mock_clock : NULL,
  };
  return mux_diag1_usb_publish(&event);
}

static void publish_usb(uint32_t entry, uint32_t exit_cycle,
                        uint32_t pending) {
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, entry, exit_cycle, exit_cycle,
                   pending, true, true, true, false, true);
}

static void publish_usb_log(uint32_t entry, uint32_t exit_cycle,
                            uint32_t log_end, uint32_t pending) {
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, entry, exit_cycle, log_end,
                   pending, true, true, true, false, true);
}

// finalize + finish (a2 = a1 + post_core) through the real
// bracket, as analog_mux_isr_exit does.
static void finalize_finish(mux_diag1_adc_input_t *input,
                            mux_diag1_adc_result_t *result,
                            uint32_t post_core) {
  mux_diag1_adc_finalize(input, result);
  mux_diag1_adc_finish(input, result, input->exit_cycle + post_core,
                       50u);
  // Native env is the post-a2 ON build: a3 = a2 + 321.
  mux_diag1_post_a2_finish(input->exit_cycle + post_core + 321u);
  const uint32_t disposition = result->disposition;
  mux_diag1_deferred_drain(NULL);
  if (disposition == MUX_DIAG1_DISP_QUEUED ||
      disposition == MUX_DIAG1_DISP_DEDICATED_HT ||
      disposition == MUX_DIAG1_DISP_DEDICATED_FAULT) {
    const mux_diag1_adc_result_t *deferred =
        mux_diag1_test_last_result();
    if (deferred->adc_seq == result->adc_seq) {
      const uint32_t route = result->route;
      *result = *deferred;
      result->route = route;
      result->disposition = disposition;
    }
  }
}

// Fix4: ISR capture only, deferred deliberately not run.
static void capture_only(mux_diag1_adc_input_t *input,
                         mux_diag1_adc_result_t *result,
                         uint32_t post_core) {
  mux_diag1_adc_finalize(input, result);
  mux_diag1_adc_finish(input, result, input->exit_cycle + post_core,
                       50u);
  mux_diag1_post_a2_finish(input->exit_cycle + post_core + 321u);
}

// V4 tail offsets (see scan_rate_diag.py tail field order).
enum {
  TAIL_ENQUEUED = 6,
  TAIL_PROCESSED = 7,
  TAIL_PENDING = 8,
  TAIL_DROPPED = 9,
  TAIL_POOL_INCOMPLETE = 10,
  TAIL_EXPIRED = 11,
  TAIL_CUTOFF = 12,
  TAIL_CUTOFF_START = 13,
  TAIL_FAST_NO = 14,
  TAIL_FIRST_HT = 29,
};

static bool tail_present(const uint32_t *fields, uint32_t offset) {
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  return (tail[offset / 32u] & (1u << (offset % 32u))) != 0u;
}

// Fix7 v6 tail offsets: 9 masks, 10 header, occ 4x17,
// path validity 6x4, post agg 6x8, post records 6x2x9.
enum {
  V6_POST_ENABLED = 9,
  V6_RESTART_REPLACEMENTS = 10,
  V6_RELATION_STATE = 11,
  V6_RELATION_INTERVENING = 12,
  V6_RELATION_GENERATION = 13,
  V6_RELATION_PREV_PATH = 14,
  V6_RELATION_PREV_SEQ = 15,
  V6_OCC = 19,
  V6_PATH_VALIDITY = 19 + 4 * 17,
  V6_POST_AGG = 19 + 4 * 17 + 6 * 4,
  V6_POST_RECORD = 19 + 4 * 17 + 6 * 4 + 6 * 8,
};
static bool v6_present(const uint32_t *fields, uint32_t offset) {
  const uint32_t *tail = &fields[MUX_DIAG1_F_V6_TAIL];
  return (tail[offset / 32u] & (1u << (offset % 32u))) != 0u;
}
static uint32_t v6_field(const uint32_t *fields, uint32_t offset) {
  return fields[MUX_DIAG1_F_V6_TAIL + offset];
}

static uint32_t fields_buf[MUX_DIAG1_FIELDS];

static uint32_t assemble_reset_id = 2u;
static uint32_t assemble_start_serial = 2u;
static const uint32_t *assemble_fields(void) {
  const mux_diag1_config_t config = {
      .hclk_hz = 216000000u,
      .pclk1_hz = 54000000u,
      .pclk2_hz = 108000000u,
      .tmr2_hz = 216000000u,
      .adc_hz = 27000000u,
      .period_n = 1944u,
      .compare_k = 540u,
      .requested_delay_us = 2u,
      .clock_valid = true,
  };
  mux_diag1_assemble(7u, assemble_reset_id,
                     assemble_start_serial, &config);
  mux_diag1_publish_snapshot(7u);
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(mux_diag1_command_snapshot(payload));
  memset(fields_buf, 0, sizeof(fields_buf));
  for (uint32_t page = 0u; page < MUX_DIAG1_RECORD_PAGES; page++) {
    TEST_ASSERT_TRUE(mux_diag1_command_page(
        (uint16_t)page, 7u, payload));
    const uint32_t data_bytes =
        (uint32_t)payload[6] | ((uint32_t)payload[7] << 8u);
    memcpy((uint8_t *)fields_buf +
               page * MUX_DMA_PAGE_DATA_BYTES,
           payload + MUX_DMA_PAGE_HEADER_BYTES, data_bytes);
  }
  return fields_buf;
}

static bool field_present(const uint32_t *fields, uint32_t index) {
  return (fields[MUX_DIAG1_F_VALID_MASK_0 + index / 32u] &
          (1u << (index % 32u))) != 0u;
}

// Section 6 table, synthetic P01/A01-based intervals through
// the shared segment function: overlap and host residual.
static void test_overlap_table_synthetic(void) {
  struct {
    uint32_t t0;
    int32_t usb_start;
    int32_t usb_end;
    uint32_t overlap;
    uint32_t residual;
  } cases[2] = {
      {2037u, 100, 1798, 1698u, 339u}, // P01-based synthetic
      {1884u, 80, 1760, 1680u, 204u},  // A01-based synthetic
  };
  for (uint32_t i = 0u; i < 2u; i++) {
    mux_diag1_adc_input_t input = make_input(100000u, cases[i].t0);
    mux_diag1_interval_t segments[MUX_DIAG1_SEG_INTERVAL_MAX];
    const uint32_t count = mux_diag1_build_segments(&input, segments);
    const mux_diag1_interval_t usb = {cases[i].usb_start,
                                      cases[i].usb_end, 0u};
    mux_diag1_overlap_result_t result;
    mux_diag1_overlap(segments, count, &usb, 1u, 6000, &result);
    TEST_ASSERT_EQUAL_UINT32(
        cases[i].overlap,
        result.segment_overlap_cycles[MUX_DIAG1_SEG_T0]);
    TEST_ASSERT_EQUAL_UINT32(cases[i].residual,
                             cases[i].t0 - cases[i].overlap);
    TEST_ASSERT_TRUE(result.segment_has_usb[MUX_DIAG1_SEG_T0]);
  }
  // Union, never double-counted: two overlapping USB events.
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  mux_diag1_interval_t segments[MUX_DIAG1_SEG_INTERVAL_MAX];
  const uint32_t count = mux_diag1_build_segments(&input, segments);
  const mux_diag1_interval_t usb[2] = {{100, 500, 0u}, {400, 900, 0u}};
  mux_diag1_overlap_result_t result;
  mux_diag1_overlap(segments, count, usb, 2u, 6000, &result);
  TEST_ASSERT_EQUAL_UINT32(
      800u, result.segment_overlap_cycles[MUX_DIAG1_SEG_T0]);
  TEST_ASSERT_EQUAL_UINT32(2u, result.total_event_count);
}

static void test_finalize_usb_in_t0_and_no_usb(void) {
  // USB starts right after entry, before any ADC-side flag
  // could exist: recovered from ring history.
  publish_usb(100100u, 101798u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 2037u);
  mux_diag1_adc_result_t result;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1698u, result.t0_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(339u,
                           result.t0_cycles - result.t0_overlap_cycles);

  setup_diag();
  input = make_input(100000u, 2037u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2037u, result.t0_cycles); // residual
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_T0_OVER_COUNT]);
  TEST_ASSERT_TRUE(field_present(fields, MUX_DIAG1_F_MAX_T0_NO_USB_VALID));
}

static void test_finalize_boundaries(void) {
  mux_diag1_adc_result_t result;
  // USB starts exactly at first t0: T0 overlap 0, first-obs.
  publish_usb(101000u, 101500u, MUX_DIAG1_GINT_IEPINT);
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_event_count);
  const uint32_t *fields = assemble_fields();
  // segment_first_obs is the second segment (4 fields each).
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT + 4u]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT]);

  // USB completed before ISR entry: not added to T0.
  setup_diag();
  publish_usb(99000u, 99500u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);

  // Pre-entry start still overlapping T0 (signed relative).
  setup_diag();
  publish_usb(99500u, 100500u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(500u, result.t0_overlap_cycles);
}

static void test_finalize_two_usb_t0_one_retry(void) {
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  input.total_count = 2u;
  input.attempts[1] = input.attempts[0];
  input.attempts[1].t0_delta = 2500u;
  input.attempts[1].t1_delta = 2700u;
  publish_usb(100100u, 100300u, MUX_DIAG1_GINT_RXFLVL);
  publish_usb(100500u, 100700u, MUX_DIAG1_GINT_IEPINT);
  publish_usb(102600u, 102650u, MUX_DIAG1_GINT_OEPINT);
  mux_diag1_adc_result_t result;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(3u, result.usb_event_count);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_ADC_ISR_COUNT]);
  // T0 segment: 2 events, 1 ISR.  Extra-obs: 1 event, 1 ISR.
  TEST_ASSERT_EQUAL_UINT32(
      2u, fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT + 12u]);
  TEST_ASSERT_EQUAL_UINT32(
      400u, fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT + 2u]);
}

static void test_finalize_dwt_wrap(void) {
  const uint32_t entry = 0xFFFFFF00u;
  publish_usb(entry + 100u, entry + 1798u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(entry, 2037u);
  mux_diag1_adc_result_t result;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1698u, result.t0_overlap_cycles);
}

static void test_ring_loss_is_unknown_not_no_usb(void) {
  mux_diag1_adc_result_t result;
  // More than one ring lap between ISRs.
  for (uint32_t i = 0u; i < 20u; i++) {
    publish_usb(100100u + i, 100200u + i, MUX_DIAG1_GINT_RXFLVL);
  }
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_TRUE(result.missing_count >= 4u);
  const uint32_t *fields = assemble_fields();
  // t0 groups: usb, no_usb, unknown (5 fields each).
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DIAG1_F_T0_USB_COUNT + 5u]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_T0_USB_COUNT + 10u]);

  // Incomplete (mid-write) entry.
  setup_diag();
  const uint32_t seq = publish_usb_full(
      MUX_DIAG1_IRQ_OTGHS, 100100u, 100500u, 100500u,
      MUX_DIAG1_GINT_RXFLVL, true, true, true, false, true);
  mux_diag1_test_ring_clear_seq(seq);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1u, result.missing_count);
}

static void test_generation_breaks(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 500u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  // Diagnostic RESET: next ISR unknown, history not adopted.
  mux_diag1_note_reset();
  publish_usb(200100u, 200900u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 1000u);
  input.reset_id = 3u;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_TRUE(result.generation_mismatch);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_overlap_cycles);

  // Start-serial change likewise.
  setup_diag();
  input = make_input(100000u, 500u);
  finalize_finish(&input, &result, 100u);
  input = make_input(200000u, 500u);
  input.start_serial = 3u;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
}

static void test_c0_fallback_freezes_c1(void) {
  mux_diag1_adc_result_t result;
  publish_usb(100100u, 100500u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  mux_diag1_note_c1_end(110000u, 110u, true,
                        MUX_DIAG1_END_FALLBACK_C0);
  // Diagnostic USB traffic after fallback must not move C1
  // aggregates/evidence; overall totals keep counting.
  publish_usb(200100u, 201900u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 3000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(0u, result.adc_seq);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_ADC_ISR_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(2u,
                           fields[MUX_DIAG1_F_USB_HS_COUNT + 2u]);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           fields[MUX_DIAG1_F_USB_C1_HS_COUNT + 2u]);
  // max_t0 evidence still the C1 ISR (t0=1000 at offset +8).
  TEST_ASSERT_EQUAL_UINT32(
      1000u, fields[MUX_DIAG1_F_MAX_T0_VALID + 8u]);
}

static void test_usb_totals_causes_and_band(void) {
  const uint32_t pending = MUX_DIAG1_GINT_USBRST |
                           MUX_DIAG1_GINT_ENUMDNE |
                           MUX_DIAG1_GINT_RXFLVL | 1u; // + other
  publish_usb(1000u, 1000u + 1499u, pending);
  publish_usb(10000u, 10000u + 1500u, pending);
  publish_usb(20000u, 20000u + 1900u, MUX_DIAG1_GINT_ENUMDNE);
  publish_usb(30000u, 30000u + 1901u, MUX_DIAG1_GINT_RXFLVL);
  // WKUP: cause not acquired.
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS_WKUP, 40000u, 40100u, 40150u,
                   0u, false, false, true, true, true);
  const uint32_t *fields = assemble_fields();
  const uint32_t *usb = &fields[MUX_DIAG1_F_USB_HS_COUNT];
  TEST_ASSERT_EQUAL_UINT32(4u, usb[0]);  // hs
  TEST_ASSERT_EQUAL_UINT32(1u, usb[1]);  // wkup
  TEST_ASSERT_EQUAL_UINT32(5u, usb[2]);  // total
  TEST_ASSERT_EQUAL_UINT32(1901u, usb[3]); // max
  TEST_ASSERT_EQUAL_UINT32(2u, usb[9]);  // band 1500..1900 incl.
  TEST_ASSERT_EQUAL_UINT32(2u, usb[10]); // usbrst (multi-bit)
  TEST_ASSERT_EQUAL_UINT32(3u, usb[11]); // enumdne
  TEST_ASSERT_EQUAL_UINT32(3u, usb[12]); // rxflvl
  TEST_ASSERT_EQUAL_UINT32(2u, usb[18]); // other
  TEST_ASSERT_EQUAL_UINT32(1u, usb[25]); // gint not acquired
  TEST_ASSERT_EQUAL_UINT32(1u, usb[19]); // first usbrst seq
}

static void test_transitions_and_nvic_unexpected(void) {
  mux_diag1_test_reset();
  // Mount before Diag1 init: time not acquired.
  mux_diag1_note_transition(MUX_DIAG1_TRANSITION_MOUNT, 0u, 0u,
                            false);
  mux_diag1_board_init(true, 0x20000000u, 0u, 0u);
  mux_diag1_note_transition(MUX_DIAG1_TRANSITION_MOUNT, 5000u, 50u,
                            true);
  mux_diag1_note_c1_start(6000u, 60u, true, 2u, 2u, NULL);
  const mux_diag1_nvic_snapshot_t bad = {
      .prigroup = 3u, .prio_otghs = 0u, .prio_wkup = 1u,
      .prio_dma1_ch1 = 1u, .prio_dma2_ch1 = 1u,
      .prio_systick = 15u, .enable_otghs = true,
      .enable_wkup = true, .enable_dma1_ch1 = true,
      .enable_dma2_ch1 = true, .systick_tickint = true,
      .systick_enable = true, .cycle = 6000u, .ms = 60u,
      .ms_valid = true,
  };
  mux_diag1_note_nvic_snapshot(&bad);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(2u, fields[MUX_DIAG1_F_FIRST_MOUNT_CYCLE + 3u]);
  TEST_ASSERT_FALSE(
      field_present(fields, MUX_DIAG1_F_FIRST_MOUNT_CYCLE));
  TEST_ASSERT_TRUE(
      field_present(fields, MUX_DIAG1_F_FIRST_MOUNT_CYCLE + 2u));
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_FIRST_MOUNT_CYCLE + 2u]);
  const uint32_t unexpected =
      fields[MUX_DIAG1_F_NVIC_PRIGROUP + 12u];
  TEST_ASSERT_TRUE((unexpected &
                    MUX_DIAG1_NVIC_UNEXPECTED_WKUP_PRIO) != 0u);
  TEST_ASSERT_TRUE((unexpected &
                    MUX_DIAG1_NVIC_UNEXPECTED_USB_PRIO_MISMATCH) !=
                   0u);
  // Priority mismatch breaks the single-writer premise: the
  // classification is unknown, never no-USB.
  mux_diag1_adc_input_t input = make_input(100000u, 500u);
  mux_diag1_adc_result_t result;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
}

static void test_evidence_firsts_not_overwritten(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 500u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  finalize_finish(&input, &result, 100u);
  input = make_input(200000u, 2500u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_GUARD_FAULT;
  input.early_action = MUX_DMA_EARLY_DEADLINE_BEFORE_START;
  finalize_finish(&input, &result, 100u);
  input = make_input(300000u, 2600u);
  input.early_cause_bits = MUX_DMA_EARLY_BIT_TIME_LIMIT;
  finalize_finish(&input, &result, 100u);
  const uint32_t *fields = assemble_fields();
  // first_fault evidence adc_seq stays 1; deadline-fail first
  // stays the second ISR; max_t0 moves to the third.
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_FIRST_FAULT_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      2u, fields[MUX_DIAG1_F_FIRST_RETRY_DEADLINE_FAIL_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(2600u, fields[MUX_DIAG1_F_MAX_T0_VALID + 8u]);
  TEST_ASSERT_EQUAL_UINT32(
      2500u, fields[MUX_DIAG1_F_FIRST_T0_OVER_VALID + 8u]);
}

static void test_a01_p01_evidence_values(void) {
  // A01 logged values: TC boundary, ADC 105, GPIO 8,
  // CNT 1835, tail boundary pass.  Unlogged subfields are
  // masked out of the attempt valid_mask (null on host).
  mux_diag1_adc_input_t input = make_input(100000u, 1884u);
  input.attempts[0].valid_mask =
      MUX_DIAG1_ATTEMPT_VALID_ADC | MUX_DIAG1_ATTEMPT_VALID_GPIO |
      MUX_DIAG1_ATTEMPT_VALID_CNT | MUX_DIAG1_ATTEMPT_VALID_TAIL |
      MUX_DIAG1_ATTEMPT_VALID_PHASE;
  mux_diag1_adc_result_t result;
  finalize_finish(&input, &result, 100u);
  const uint32_t *fields = assemble_fields();
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(112u, ev[16]); // boundary TC
  TEST_ASSERT_EQUAL_UINT32(105u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 2u]);  // attempt0 adc
  TEST_ASSERT_EQUAL_UINT32(8u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 4u]);    // gpio
  TEST_ASSERT_EQUAL_UINT32(1835u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 8u]); // cnt_after
  TEST_ASSERT_EQUAL_UINT32(1u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 11u]);   // tail_valid
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_ATTEMPT_VALID_ADC | MUX_DIAG1_ATTEMPT_VALID_GPIO |
          MUX_DIAG1_ATTEMPT_VALID_CNT |
          MUX_DIAG1_ATTEMPT_VALID_TAIL |
          MUX_DIAG1_ATTEMPT_VALID_PHASE,
      ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 16u]);

  // P01 logged values: HT, first ADC 49, GPIO 7, ODT 1,
  // CNT 69 -> 543 -> 885 across three attempts; attempt 1 is
  // legacy, attempts 2-3 extra (non-adoption verifiable via
  // legacy_count=1, total_count=3).
  setup_diag();
  input = make_input(100000u, 2037u);
  input.half_flag = true;
  input.boundary = 56u;
  input.total_count = 3u;
  input.attempts[0].adc_before = 49u;
  input.attempts[0].adc_after = 49u;
  input.attempts[0].gpio_before = 7u;
  input.attempts[0].gpio_after = 7u;
  input.attempts[0].odt = 1u;
  input.attempts[0].cnt_after = 69u;
  input.attempts[1] = input.attempts[0];
  input.attempts[1].t0_delta = 2400u;
  input.attempts[1].t1_delta = 2550u;
  input.attempts[1].cnt_after = 543u;
  input.attempts[2] = input.attempts[0];
  input.attempts[2].t0_delta = 2800u;
  input.attempts[2].t1_delta = 2950u;
  input.attempts[2].cnt_after = 885u;
  finalize_finish(&input, &result, 100u);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(56u, ev[16]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[17]); // legacy_count
  TEST_ASSERT_EQUAL_UINT32(3u, ev[18]); // total_count
  TEST_ASSERT_EQUAL_UINT32(49u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 2u]);
  TEST_ASSERT_EQUAL_UINT32(7u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 4u]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 6u]); // odt
  TEST_ASSERT_EQUAL_UINT32(69u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 8u]);
  TEST_ASSERT_EQUAL_UINT32(543u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 17u + 8u]);
  TEST_ASSERT_EQUAL_UINT32(885u, ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS + 34u + 8u]);
}

static void test_op8_freeze_and_op16_17(void) {
  mux_dma_init();
  setup_diag();
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  // OP16 before any OP8 freeze: unavailable, no generation.
  TEST_ASSERT_FALSE(mux_diag1_command_snapshot(payload));
  publish_usb(100100u, 100500u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  mux_diag1_adc_result_t result;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  const uint32_t snapshot_id =
      (uint32_t)payload[16 + 12] |
      ((uint32_t)payload[16 + 13] << 8u) |
      ((uint32_t)payload[16 + 14] << 16u) |
      ((uint32_t)payload[16 + 15] << 24u);
  TEST_ASSERT_TRUE(mux_diag1_command_snapshot(payload));
  const uint32_t diag_snapshot_id =
      (uint32_t)payload[16 + 12] |
      ((uint32_t)payload[16 + 13] << 8u) |
      ((uint32_t)payload[16 + 14] << 16u) |
      ((uint32_t)payload[16 + 15] << 24u);
  TEST_ASSERT_EQUAL_UINT32(snapshot_id, diag_snapshot_id);
  TEST_ASSERT_TRUE(mux_diag1_command_page(0u, snapshot_id, payload));
  TEST_ASSERT_FALSE(
      mux_diag1_command_page(0u, snapshot_id + 1u, payload));
  // Odd USB writer sequence: the OP8 freeze must not commit
  // a mixed generation.
  mux_diag1_test_set_usb_seq_odd(true);
  TEST_ASSERT_FALSE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  mux_diag1_test_set_usb_seq_odd(false);
  TEST_ASSERT_TRUE(mux_dma_command_phase_snapshot(2u, 3u, payload));
  // RESET invalidates the committed Diag1 snapshot.
  mux_dma_reset_diagnostics();
  TEST_ASSERT_FALSE(mux_diag1_command_snapshot(payload));
}


// --- Fix1 F1-F5 -------------------------------------------------------------
enum {
  TEV_T0_HANDLER_OVERLAP = 39,
  TEV_T0_OCCUPIED_OVERLAP = 40,
  TEV_HANDLER_RESIDUAL_VALID = 41,
  TEV_OCCUPIED_RESIDUAL_VALID = 42,
  TEV_RESIDUAL_REASON = 43,
  TEV_UNKNOWN_REASON = 44,
  TEV_CONTRADICTION_EVENTS = 45,
  TEV_CORE = 48,
  TEV_POST_CORE = 49,
  TEV_INCLUSIVE = 50,
  TEV_ROUTE = 52,
  TEV_PREV_GOOD_INCLUSIVE = 54,
  TEV_C1_CONFIG_SERIAL = 57,
  TEV_C1_CONFIG_PERIOD = 65,
  TEV_C1_CONFIG_COMPARE = 66,
};

static bool ev_present(const uint32_t *fields, uint32_t kind_offset,
                       uint32_t index) {
  const uint32_t mask_index = index < 32u ? 37u : (index < 64u ? 38u : 69u);
  return (fields[kind_offset + mask_index] &
          (1u << (index % 32u))) != 0u;
}

static const uint32_t *assemble_fields_current(
    uint32_t serial, const mux_diag1_config_t *config) {
  mux_diag1_assemble(7u, 2u, serial, config);
  mux_diag1_publish_snapshot(7u);
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  TEST_ASSERT_TRUE(mux_diag1_command_snapshot(payload));
  memset(fields_buf, 0, sizeof(fields_buf));
  for (uint32_t page = 0u; page < MUX_DIAG1_RECORD_PAGES; page++) {
    TEST_ASSERT_TRUE(
        mux_diag1_command_page((uint16_t)page, 7u, payload));
    const uint32_t data_bytes =
        (uint32_t)payload[6] | ((uint32_t)payload[7] << 8u);
    memcpy((uint8_t *)fields_buf + page * MUX_DMA_PAGE_DATA_BYTES,
           payload + MUX_DMA_PAGE_HEADER_BYTES, data_bytes);
  }
  return fields_buf;
}

static void test_f1_handler_occupied_residuals(void) {
  mux_diag1_adc_result_t result;
  // Synthetic: T0 2539, handler 1700, log 500, both inside.
  publish_usb_log(100339u, 102039u, 102539u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2200u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_TRUE(result.handler_residual_valid);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(839u, 2539u - result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(339u,
                           2539u - result.t0_occupied_overlap_cycles);
  const uint32_t *fields = assemble_fields();
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(1700u, ev[TEV_T0_HANDLER_OVERLAP]);
  TEST_ASSERT_EQUAL_UINT32(2200u, ev[TEV_T0_OCCUPIED_OVERLAP]);
  // Stored USB event: log_end + per-event overlaps.
  const uint32_t *usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
                            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(102539u, usb[11]); // log_end_cycle
  TEST_ASSERT_EQUAL_UINT32(1700u, usb[12]);
  TEST_ASSERT_EQUAL_UINT32(2200u, usb[13]);
  TEST_ASSERT_TRUE((usb[7] & MUX_DIAG1_USB_FLAG_LOG_END_VALID) != 0u);

  // Log clipped at T0 end: only the inside part counts.
  setup_diag();
  publish_usb_log(102000u, 102400u, 102900u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(400u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(539u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2000u,
                           2539u - result.t0_occupied_overlap_cycles);

  // Multiple + adjacent: unions, never double-counted.
  setup_diag();
  publish_usb_log(100100u, 100500u, 100600u, MUX_DIAG1_GINT_RXFLVL);
  publish_usb_log(100600u, 100900u, 100900u, MUX_DIAG1_GINT_IEPINT);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(800u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2u, result.t0_occupied_event_count);

  // No USB: residuals are T0 itself.
  setup_diag();
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);

  // DWT wrap with log end across the wrap.
  setup_diag();
  const uint32_t entry = 0xFFFFFF00u;
  publish_usb_log(entry + 100u, entry + 1800u, entry + 2300u,
                  MUX_DIAG1_GINT_RXFLVL);
  input = make_input(entry, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2200u, result.t0_occupied_overlap_cycles);

  // Missing u2: class confirmed by handler+NVIC, but no
  // confirmed residual and u1 is never substituted.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(100100u, 101800u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_occupied_overlap_cycles);
}

static bool publish_read_saw_odd;
static uint32_t publish_read_latest;
static uint32_t publish_read_clock(void) {
  uint32_t adc_seq = 0u;
  uint32_t usb_seq = 0u;
  publish_read_saw_odd = !mux_diag1_snapshot_seqs(&adc_seq, &usb_seq);
  publish_read_latest = mux_diag1_test_latest_seq();
  return 100600u;
}

static void test_f1_read_during_publish(void) {
  // u2 is sampled before publication: during publish the USB
  // sequence is odd and latest has not advanced.
  const mux_diag1_usb_event_input_t event = {
      .irq_id = MUX_DIAG1_IRQ_OTGHS,
      .entry_cycle = 100100u,
      .exit_cycle = 100500u,
      .gintsts = MUX_DIAG1_GINT_RXFLVL,
      .gintmsk = 0xFFFFFFFFu,
      .gint_valid = true,
      .dma1_active = true,
      .dma1_valid = true,
      .retto_base = false,
      .retto_valid = true,
      .ms_at_exit = 100u,
      .ms_valid = true,
      .clock_fn = publish_read_clock,
  };
  const uint32_t seq = mux_diag1_usb_publish(&event);
  TEST_ASSERT_TRUE(publish_read_saw_odd);
  TEST_ASSERT_EQUAL_UINT32(seq - 1u, publish_read_latest);
  TEST_ASSERT_EQUAL_UINT32(seq, mux_diag1_test_latest_seq());
}

static void run_timing_isr(uint32_t entry, uint32_t core,
                           uint32_t post_core, uint32_t outcome,
                           uint32_t legacy, uint32_t total,
                           uint32_t first_fault_relation,
                           mux_diag1_adc_result_t *result) {
  mux_diag1_adc_input_t input = make_input(entry, 500u);
  input.exit_cycle = entry + core;
  input.legacy_count = legacy;
  input.total_count = total;
  input.publish_outcome = outcome;
  input.first_fault_relation = first_fault_relation;
  finalize_finish(&input, result, post_core);
}

static void test_f2_inclusive_table_and_routes(void) {
  mux_diag1_adc_result_t result;
  // 13554 + 1997 = 15551: inside the period.
  run_timing_isr(100000u, 13554u, 1997u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  const uint32_t *fields = assemble_fields();
  const uint32_t *agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(13554u, agg[0]);  // core max
  TEST_ASSERT_EQUAL_UINT32(15551u, agg[1]);  // inclusive max
  TEST_ASSERT_EQUAL_UINT32(0u, agg[2]);      // over period
  // 13554 + 1998 = 15552: over by the >= boundary.
  run_timing_isr(200000u, 13554u, 1998u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  fields = assemble_fields();
  agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(1u, agg[2]);
  // Retry axis: 13296 + 2500 counts on both axes once.
  run_timing_isr(300000u, 13296u, 2500u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 2u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  fields = assemble_fields();
  agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(2u, agg[2]);       // overall over
  TEST_ASSERT_EQUAL_UINT32(1u, agg[3]);       // retry count
  TEST_ASSERT_EQUAL_UINT32(15796u, agg[4]);   // retry max
  TEST_ASSERT_EQUAL_UINT32(1u, agg[5]);       // retry over
  // 16000 + 500: no double count on the same axis.
  run_timing_isr(400000u, 16000u, 500u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  fields = assemble_fields();
  agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(3u, agg[2]);
  TEST_ASSERT_EQUAL_UINT32(16500u, agg[1]);
  // Max inclusive carries the same ISR core/post/route.
  TEST_ASSERT_EQUAL_UINT32(4u, agg[6]);      // adc_seq
  TEST_ASSERT_EQUAL_UINT32(16000u, agg[7]);
  TEST_ASSERT_EQUAL_UINT32(500u, agg[8]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_ROUTE_NORMAL, agg[9]);
  // Route axis: normal 3 (2 over), retry_normal 1 (1 over).
  TEST_ASSERT_EQUAL_UINT32(3u, agg[10]);
  TEST_ASSERT_EQUAL_UINT32(2u, agg[11]);
  TEST_ASSERT_EQUAL_UINT32(1u, agg[13]);
  TEST_ASSERT_EQUAL_UINT32(1u, agg[14]);

  // Every exit route is identified.
  setup_diag();
  run_timing_isr(100000u, 6000u, 100u, MUX_DIAG1_OUTCOME_HELD, 1u, 1u,
                 MUX_DIAG1_FIRST_FAULT_NONE, &result);
  run_timing_isr(200000u, 6000u, 100u, MUX_DIAG1_OUTCOME_FAULT, 1u,
                 1u, MUX_DIAG1_FIRST_FAULT_THIS, &result);
  run_timing_isr(300000u, 6000u, 100u, MUX_DIAG1_OUTCOME_FAULT, 1u,
                 1u, MUX_DIAG1_FIRST_FAULT_AFTER, &result);
  run_timing_isr(400000u, 6000u, 100u, MUX_DIAG1_OUTCOME_GUARD_FAULT,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_AFTER, &result);
  run_timing_isr(500000u, 6000u, 100u, MUX_DIAG1_OUTCOME_COMMIT_FAIL,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_AFTER, &result);
  fields = assemble_fields();
  agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  for (uint32_t route = 2u; route < MUX_DIAG1_ROUTE_COUNT; route++) {
    TEST_ASSERT_EQUAL_UINT32(1u, agg[10u + route * 3u]);
  }
  // prev_good_inclusive: held ISR inclusive 6100 reaches the
  // first fault; the fault does not overwrite it.
  const uint32_t *ev = &fields[MUX_DIAG1_F_FIRST_FAULT_VALID];
  TEST_ASSERT_EQUAL_UINT32(6100u, ev[TEV_PREV_GOOD_INCLUSIVE]);
  TEST_ASSERT_EQUAL_UINT32(6100u, ev[TEV_INCLUSIVE]);
  TEST_ASSERT_EQUAL_UINT32(6000u, ev[TEV_CORE]);
  TEST_ASSERT_EQUAL_UINT32(100u, ev[TEV_POST_CORE]);

  // Max core and max post_core in different ISRs: the max
  // inclusive record stays with its own ISR.
  setup_diag();
  run_timing_isr(100000u, 14000u, 100u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  run_timing_isr(200000u, 10000u, 3000u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  fields = assemble_fields();
  agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(14000u, agg[0]);
  TEST_ASSERT_EQUAL_UINT32(14100u, agg[1]);
  TEST_ASSERT_EQUAL_UINT32(1u, agg[6]);
  TEST_ASSERT_EQUAL_UINT32(100u, agg[8]);

  // DWT wrap across a0/a1/a2.
  setup_diag();
  run_timing_isr(0xFFFFF000u, 6000u, 500u,
                 MUX_DIAG1_OUTCOME_PUBLISHED, 1u, 1u,
                 MUX_DIAG1_FIRST_FAULT_NONE, &result);
  fields = assemble_fields();
  agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(6500u, agg[1]);
  TEST_ASSERT_EQUAL_UINT32(0u, agg[2]);
}

static mux_diag1_adc_input_t make_deadline_input(void) {
  // first_t0 at +1000; extra1 t1 = first_t0+1830; next-start
  // gate = first_t0+2050.
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  input.total_count = 2u;
  input.attempts[1] = input.attempts[0];
  input.attempts[1].t0_delta = 2600u;
  input.attempts[1].t1_delta = 2830u;
  input.judgement_end_cycle = 103050u;
  input.judgement_end_valid = true;
  input.deadline_next_start = true;
  input.early_action = MUX_DMA_EARLY_DEADLINE_BEFORE_START;
  return input;
}

static void test_f3_deadline_next_start_segments(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_deadline_input();
  mux_diag1_interval_t segments[MUX_DIAG1_SEG_INTERVAL_MAX];
  bool unknown = true;
  const uint32_t count =
      mux_diag1_build_segments_ex(&input, segments, &unknown);
  TEST_ASSERT_FALSE(unknown);
  bool prep_found = false;
  bool tail_found = false;
  for (uint32_t i = 0u; i < count; i++) {
    if (segments[i].segment == MUX_DIAG1_SEG_RETRY_PREP &&
        segments[i].start == 2830 && segments[i].end == 3050) {
      prep_found = true;
    }
    if (segments[i].segment == MUX_DIAG1_SEG_TAIL) {
      tail_found = segments[i].start == 3050;
    }
  }
  TEST_ASSERT_TRUE(prep_found);
  TEST_ASSERT_TRUE(tail_found);

  // USB [first_t0+1850, first_t0+2000): prep 150, tail 0.
  publish_usb(102850u, 103000u, MUX_DIAG1_GINT_RXFLVL);
  finalize_finish(&input, &result, 100u);
  const uint32_t *fields = assemble_fields();
  const uint32_t *seg = &fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT];
  TEST_ASSERT_EQUAL_UINT32(150u, seg[8u + 2u]);  // retry_prep overlap
  TEST_ASSERT_EQUAL_UINT32(0u, seg[16u + 2u]);   // tail overlap
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_CONTRADICTION_EVENT_COUNT + 4u]);
  TEST_ASSERT_EQUAL_UINT32(2u, input.total_count); // unstarted inactive

  // USB [first_t0+2000, first_t0+2100): prep 50, tail 50.
  setup_diag();
  publish_usb(103000u, 103100u, MUX_DIAG1_GINT_RXFLVL);
  input = make_deadline_input();
  finalize_finish(&input, &result, 100u);
  fields = assemble_fields();
  seg = &fields[MUX_DIAG1_F_SEGMENT_T0_EVENT_COUNT];
  TEST_ASSERT_EQUAL_UINT32(50u, seg[8u + 2u]);
  TEST_ASSERT_EQUAL_UINT32(50u, seg[16u + 2u]);

  // Invalid judgement end: unknown, span unclassified.
  setup_diag();
  publish_usb(102900u, 103000u, MUX_DIAG1_GINT_RXFLVL);
  input = make_deadline_input();
  input.judgement_end_cycle = 102800u; // before last t1
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_TRUE(result.segment_unknown);
  TEST_ASSERT_TRUE(result.unclassified_cycles > 0u);

  // Stable ending is not a next-start deadline expiry.
  input = make_deadline_input();
  input.deadline_next_start = false;
  input.early_action = MUX_DMA_EARLY_STOP_STABLE;
  const uint32_t count2 =
      mux_diag1_build_segments_ex(&input, segments, &unknown);
  bool tail_from_t1 = false;
  for (uint32_t i = 0u; i < count2; i++) {
    if (segments[i].segment == MUX_DIAG1_SEG_TAIL &&
        segments[i].start == 2830) {
      tail_from_t1 = true;
    }
  }
  TEST_ASSERT_TRUE(tail_from_t1);

  // 1943 in / 1944 out boundary of the start gate itself.
  mux_dma_phase_config_t config;
  TEST_ASSERT_TRUE(mux_dma_phase_config_init(
      &config, 1944u, 540u, 27000000u, 216000000u, 216000000u, 1u,
      MUX_DMA_LANES, MUX_DMA_STEPS));
  TEST_ASSERT_TRUE(mux_dma_phase_additional_observation_allowed(
      &config, 1000u, 1000u + 1943u));
  TEST_ASSERT_FALSE(mux_dma_phase_additional_observation_allowed(
      &config, 1000u, 1000u + 1944u));
}

static void test_f4_c1_config_snapshot(void) {
  mux_diag1_adc_result_t result;
  // C1 serial 2, N/K 1944/540 fault; C0 serial 3, 432/0 fetch.
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  finalize_finish(&input, &result, 100u);
  mux_diag1_note_c1_end(110000u, 110u, true,
                        MUX_DIAG1_END_FALLBACK_C0);
  const mux_diag1_config_t current = {
      .hclk_hz = 216000000u, .pclk1_hz = 54000000u,
      .pclk2_hz = 108000000u, .tmr2_hz = 216000000u,
      .adc_hz = 27000000u, .period_n = 432u, .compare_k = 0u,
      .requested_delay_us = 0u, .clock_valid = true,
  };
  const uint32_t *fields = assemble_fields_current(3u, &current);
  const uint32_t *c1 = &fields[MUX_DIAG1_F_C1_CONFIG_START_SERIAL];
  TEST_ASSERT_EQUAL_UINT32(2u, c1[0]);
  TEST_ASSERT_EQUAL_UINT32(1944u, c1[9]);
  TEST_ASSERT_EQUAL_UINT32(540u, c1[10]);
  const uint32_t *cur = &fields[MUX_DIAG1_F_CURRENT_CONFIG_START_SERIAL];
  TEST_ASSERT_EQUAL_UINT32(3u, cur[0]);
  TEST_ASSERT_EQUAL_UINT32(432u, cur[7]);
  TEST_ASSERT_EQUAL_UINT32(0u, cur[8]);
  const uint32_t *ev = &fields[MUX_DIAG1_F_FIRST_FAULT_VALID];
  TEST_ASSERT_EQUAL_UINT32(2u, ev[TEV_C1_CONFIG_SERIAL]);
  TEST_ASSERT_EQUAL_UINT32(1944u, ev[TEV_C1_CONFIG_PERIOD]);
  TEST_ASSERT_EQUAL_UINT32(540u, ev[TEV_C1_CONFIG_COMPARE]);

  // C1 restart with another config: top snapshot moves, the
  // saved fault evidence does not (no slot-reuse aliasing).
  const mux_diag1_config_t restarted = {
      .hclk_hz = 216000000u, .pclk1_hz = 54000000u,
      .pclk2_hz = 108000000u, .tmr2_hz = 216000000u,
      .adc_hz = 27000000u, .period_n = 1000u, .compare_k = 200u,
      .requested_delay_us = 1u, .clock_valid = true,
  };
  mux_diag1_note_c1_start(200000u, 200u, true, 4u, 2u, &restarted);
  fields = assemble_fields_current(4u, &restarted);
  c1 = &fields[MUX_DIAG1_F_C1_CONFIG_START_SERIAL];
  TEST_ASSERT_EQUAL_UINT32(4u, c1[0]);
  TEST_ASSERT_EQUAL_UINT32(1000u, c1[9]);
  ev = &fields[MUX_DIAG1_F_FIRST_FAULT_VALID];
  TEST_ASSERT_EQUAL_UINT32(2u, ev[TEV_C1_CONFIG_SERIAL]);
  TEST_ASSERT_EQUAL_UINT32(1944u, ev[TEV_C1_CONFIG_PERIOD]);

  // Reconfigure during fetch: the frozen copy does not move.
  const uint32_t frozen_serial = c1[0];
  mux_diag1_note_c1_start(300000u, 300u, true, 5u, 2u, &current);
  TEST_ASSERT_EQUAL_UINT32(frozen_serial, fields_buf[
      MUX_DIAG1_F_C1_CONFIG_START_SERIAL]);

  // Invalid config: serial kept, values null, valid=0.
  setup_diag();
  const mux_diag1_config_t invalid = {.clock_valid = false};
  mux_diag1_note_c1_start(1000u, 10u, true, 6u, 2u, &invalid);
  fields = assemble_fields();
  c1 = &fields[MUX_DIAG1_F_C1_CONFIG_START_SERIAL];
  TEST_ASSERT_EQUAL_UINT32(6u, c1[0]);
  TEST_ASSERT_EQUAL_UINT32(0u, c1[12]);
  TEST_ASSERT_FALSE(field_present(
      fields, MUX_DIAG1_F_C1_CONFIG_START_SERIAL + 9u));

  // RESET invalidates the stored C1 config and snapshot.
  mux_diag1_note_reset();
  fields = assemble_fields();
  TEST_ASSERT_FALSE(field_present(
      fields, MUX_DIAG1_F_C1_CONFIG_START_SERIAL));
  uint8_t payload[MUX_DMA_PAYLOAD_BYTES];
  mux_diag1_note_reset();
  TEST_ASSERT_FALSE(mux_diag1_command_snapshot(payload));
}

static void test_f5_nvic_cross_check(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input;
  // DMA1 inactive overlapping T0: UNKNOWN, raw overlap kept.
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u, 101800u, 101800u,
                   MUX_DIAG1_GINT_RXFLVL, true, false, true, false,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_DMA1_INACTIVE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(1u, result.contradiction_event_count);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_CONTRADICTION_EVENT_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_CONTRADICTION_EVENT_COUNT + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_CONTRADICTION_EVENT_COUNT + 2u]);

  // RETTOBASE=1 with DMA1 active: nesting contradiction.
  setup_diag();
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u, 101800u, 101800u,
                   MUX_DIAG1_GINT_RXFLVL, true, true, true, true,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_RETTO_BASE,
                           result.unknown_reason);

  // Missing NVIC state (either field): UNKNOWN.
  setup_diag();
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u, 101800u, 101800u,
                   MUX_DIAG1_GINT_RXFLVL, true, true, false, false,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NVIC_STATE_MISSING,
                           result.unknown_reason);
  setup_diag();
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u, 101800u, 101800u,
                   MUX_DIAG1_GINT_RXFLVL, true, true, true, false,
                   false);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NVIC_STATE_MISSING,
                           result.unknown_reason);

  // Mixed normal + contradiction in one T0: UNKNOWN wins.
  setup_diag();
  publish_usb(100100u, 100500u, MUX_DIAG1_GINT_RXFLVL);
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100600u, 101000u, 101000u,
                   MUX_DIAG1_GINT_IEPINT, true, false, true, false,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(800u, result.t0_occupied_overlap_cycles);

  // Contradiction outside T0 does not erase a T0 YES.
  setup_diag();
  publish_usb(100100u, 101800u, MUX_DIAG1_GINT_RXFLVL);
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 103000u, 103500u, 103500u,
                   MUX_DIAG1_GINT_IEPINT, true, false, true, false,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(0u, result.contradiction_event_count);

  // 5th event contradiction: judged before trimming to 4.
  setup_diag();
  for (uint32_t i = 0u; i < 4u; i++) {
    publish_usb(100100u + i * 200u, 100200u + i * 200u,
                MUX_DIAG1_GINT_RXFLVL);
  }
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 101000u, 101500u, 101500u,
                   MUX_DIAG1_GINT_IEPINT, true, false, true, false,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.contradiction_event_count);
  fields = assemble_fields();
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(1u, ev[31]); // usb_omitted_count

  // Group sums: YES + NO + UNKNOWN = adc_isr_count.
  setup_diag();
  publish_usb(100100u, 101800u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  input = make_input(200000u, 500u);
  finalize_finish(&input, &result, 100u);
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 300100u, 301800u, 301800u,
                   MUX_DIAG1_GINT_RXFLVL, true, false, true, false,
                   true);
  input = make_input(300000u, 2539u);
  finalize_finish(&input, &result, 100u);
  fields = assemble_fields();
  const uint32_t *groups = &fields[MUX_DIAG1_F_T0_USB_COUNT];
  TEST_ASSERT_EQUAL_UINT32(3u, fields[MUX_DIAG1_F_ADC_ISR_COUNT]);
  TEST_ASSERT_EQUAL_UINT32(3u, groups[0] + groups[5] + groups[10]);
  TEST_ASSERT_EQUAL_UINT32(
      fields[MUX_DIAG1_F_T0_OVER_COUNT],
      groups[4] + groups[9] + groups[14]);
}

static void test_f5_priority_and_wkup(void) {
  mux_diag1_adc_result_t result;
  // Abnormal DMA1 priority: overlap cannot be confirmed,
  // no-overlap is still NO.
  mux_diag1_test_reset();
  mux_diag1_board_init(true, 0x20000000u, 0u, 0u);
  mux_diag1_note_c1_start(0u, 0u, true, 2u, 2u, NULL);
  const mux_diag1_nvic_snapshot_t bad_prio = {
      .prigroup = 3u, .prio_otghs = 0u, .prio_wkup = 0u,
      .prio_dma1_ch1 = 2u, .prio_dma2_ch1 = 1u,
      .prio_systick = 15u, .enable_otghs = true,
      .enable_wkup = true, .enable_dma1_ch1 = true,
      .enable_dma2_ch1 = true, .systick_tickint = true,
      .systick_enable = true, .cycle = 10u, .ms = 1u,
      .ms_valid = true,
  };
  mux_diag1_note_nvic_snapshot(&bad_prio);
  publish_usb(100100u, 101800u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT, result.unknown_reason);
  input = make_input(200000u, 500u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);

  // WKUP: GINT unacquired, NVIC state still cross-checked.
  setup_diag();
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS_WKUP, 100100u, 101800u,
                   102000u, 0u, false, true, true, false, true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  const uint32_t *fields = assemble_fields();
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  const uint32_t *usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
                            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(0u,
                           usb[7] & MUX_DIAG1_USB_FLAG_GINT_VALID);
  TEST_ASSERT_EQUAL_UINT32(102000u, usb[11]); // log_end acquired
}



// --- Fix2 F2-1/F2-2 ---------------------------------------------------------
enum {
  TEV_USB_CANDIDATE = 70,
  TEV_USB_STORED = 71,
  TEV_USB_EVIDENCE_OMITTED = 72,
  TEV_OCCUPIED_RAW = 73,
  TEV_OCCUPIED_COMPLETE = 74,
};

static void test_fix2_missing_u2_and_evidence_counts(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input;
  const uint32_t *fields;
  const uint32_t *ev;
  const uint32_t *usb;

  // Doc table row 1: u0/u1/u2 = 100/1800/2300, T0 2539.
  publish_usb_log(100100u, 101800u, 102300u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2200u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_TRUE(result.handler_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);

  // Row 2: u2 missing.  Handler overlap known, occupied raw
  // union 0, confirmed occupied masked out, both residuals
  // invalid with LOG_INVALID kept, record still assembled.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(100100u, 101800u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_FALSE(ev_present(fields, MUX_DIAG1_F_MAX_T0_VALID,
                               TEV_T0_OCCUPIED_OVERLAP));
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_OCCUPIED_RAW]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_OCCUPIED_COMPLETE]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[TEV_USB_CANDIDATE]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[TEV_USB_STORED]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_USB_EVIDENCE_OMITTED]);
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_TRUE((usb[7] & MUX_DIAG1_USB_FLAG_LOG_END_VALID) == 0u);

  // Row 3: u2 order anomaly (1700 < u1 1800).  Raw u2 kept.
  setup_diag();
  publish_usb_log(100100u, 101800u, 101700u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(101700u, usb[11]); // raw log_end kept
  TEST_ASSERT_TRUE((usb[7] & MUX_DIAG1_USB_FLAG_LOG_END_VALID) != 0u);

  // Row 4: u2 beyond T0 end clips to 2439, residuals 839/100.
  setup_diag();
  publish_usb_log(100100u, 101800u, 102600u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(2439u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(100u,
                           2539u - result.t0_occupied_overlap_cycles);

  // Row 5: no USB, complete history: residuals are T0.
  setup_diag();
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_stored_count);

  // Row 6: NVIC contradiction only: UNKNOWN, residuals null,
  // but valid overlaps kept and occupied stays complete.
  setup_diag();
  publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u, 101800u, 102300u,
                   MUX_DIAG1_GINT_RXFLVL, true, false, true, false,
                   true);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_DMA1_INACTIVE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(2200u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_CONTRADICTION,
                           result.residual_reason);

  // u1 at/after T0 end with u2 missing: residuals still
  // invalid, confirmed occupied not issued.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(100100u, 102600u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(2439u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);

  // Missing u2 mixed with a later normal event: the missing
  // accumulation is not cleared; raw union keeps the normal
  // event's occupied interval.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(100100u, 101800u, MUX_DIAG1_GINT_RXFLVL);
  mock_clock_enabled = true;
  publish_usb_log(102000u, 102200u, 102300u, MUX_DIAG1_GINT_IEPINT);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(1900u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(300u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);

  // DWT wrap with missing u2, and time 0 as a valid value.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(0xFFFFFF64u, 0x00000608u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(0xFFFFFF00u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  setup_diag();
  publish_usb_log(0u, 100u, 200u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(0u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(100u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(200u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_TRUE(result.occupied_complete);

  // Occupied-only candidate: handler -100/-20, occupied to
  // +40.  Event count 0, candidate/stored 1, slot transferred.
  setup_diag();
  publish_usb_log(99900u, 99980u, 100040u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(40u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(1u, usb[0]); // seq transferred
  TEST_ASSERT_EQUAL_UINT32(40u, usb[13]);

  // Handler time anomaly only: 0/1/1/0, UNKNOWN.
  setup_diag();
  publish_usb_log(100100u, 100050u, 100200u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_INVALID_TIME,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);

  // Anomaly then normal: both stored in order, tail kept.
  setup_diag();
  publish_usb_log(100100u, 100050u, 100200u, MUX_DIAG1_GINT_RXFLVL);
  publish_usb_log(100200u, 100500u, 100600u, MUX_DIAG1_GINT_IEPINT);
  input = make_input(100000u, 1000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_stored_count);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(1u, usb[0]);
  TEST_ASSERT_EQUAL_UINT32(2u, usb[MUX_DIAG1_EVIDENCE_USB_FIELDS]);

  // Normal 4 exactly at the cap; then 5 with the last one
  // contradicting: first 4 stored, whole T0 UNKNOWN.
  setup_diag();
  for (uint32_t i = 0u; i < 4u; i++) {
    publish_usb_log(100100u + i * 300u, 100300u + i * 300u,
                    100300u + i * 300u, MUX_DIAG1_GINT_RXFLVL);
  }
  input = make_input(100000u, 2000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(4u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(4u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(4u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);
  setup_diag();
  for (uint32_t i = 0u; i < 5u; i++) {
    publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u + i * 300u,
                     100300u + i * 300u, 100300u + i * 300u,
                     MUX_DIAG1_GINT_RXFLVL, true, i < 4u, true,
                     false, true);
  }
  input = make_input(100000u, 2000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(4u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_omitted_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.contradiction_event_count);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_TRUE(result.occupied_complete);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(1u, usb[0]);
  TEST_ASSERT_EQUAL_UINT32(4u, usb[3u * MUX_DIAG1_EVIDENCE_USB_FIELDS]);

  // Stale slots: a later larger-T0 ISR with no candidates
  // replaces max_t0; previous slots are masked out.
  setup_diag();
  for (uint32_t i = 0u; i < 4u; i++) {
    publish_usb_log(100100u + i * 300u, 100300u + i * 300u,
                    100300u + i * 300u, MUX_DIAG1_GINT_RXFLVL);
  }
  input = make_input(100000u, 2000u);
  finalize_finish(&input, &result, 100u);
  input = make_input(200000u, 3000u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_candidate_count);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_USB_CANDIDATE]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_USB_STORED]);
  const uint32_t slot0 = MUX_DIAG1_F_MAX_T0_VALID +
                         MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
                         3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS;
  TEST_ASSERT_FALSE(field_present(fields, slot0));

  // Inclusive period boundary 15553 is over (>= 15552).
  setup_diag();
  run_timing_isr(100000u, 13554u, 1999u, MUX_DIAG1_OUTCOME_PUBLISHED,
                 1u, 1u, MUX_DIAG1_FIRST_FAULT_NONE, &result);
  fields = assemble_fields();
  const uint32_t *agg = &fields[MUX_DIAG1_F_ADC_CORE_MAX_CYCLES];
  TEST_ASSERT_EQUAL_UINT32(15553u, agg[1]); // inclusive max
  TEST_ASSERT_EQUAL_UINT32(1u, agg[2]);     // over period
}

// --- Fix3 F3-1 --------------------------------------------------------------
// Composite anomalies must keep their residual-invalid reason:
// classification (can the overlap be decided?) and residuals
// (can the overlap time be confirmed?) are independent, so a
// definite class or a zero individual-contradiction count must
// not drop the reason to UNKNOWN_CLASS (1), which the v3 CLI
// rejects as corruption.  a0=100000, first_t0=102539, T0
// [0, 2539) throughout.
static void test_fix3_a_prio_mismatch_no_usb(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input;
  const uint32_t *fields;
  const uint32_t *ev;
  const uint32_t *usb;

  // A: OTGHS=0 / WKUP=1 mutual mismatch, no USB events.
  // UNKNOWN/PRIORITY_INCONSISTENT, residual CONTRADICTION
  // with zero individual contradictions and no invented
  // events; raw overlaps 0/0, occupied incomplete (confirmed
  // null), counts 0/0/0/0.
  setup_diag_prios(0u, 1u, 1u);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT, result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_CONTRADICTION,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.contradiction_event_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);
  fields = assemble_fields();
  // NVIC snapshot as recorded: WKUP prio bit + the dedicated
  // OTGHS/WKUP mutual-mismatch bit, nothing else.
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_NVIC_PRIGROUP + 2u]); // prio_wkup
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_NVIC_UNEXPECTED_WKUP_PRIO |
          MUX_DIAG1_NVIC_UNEXPECTED_USB_PRIO_MISMATCH,
      fields[MUX_DIAG1_F_NVIC_PRIGROUP + 12u]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, fields[MUX_DIAG1_F_CONTRADICTION_EVENT_COUNT]);
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_CONTRADICTION,
                           ev[TEV_RESIDUAL_REASON]);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT,
      ev[TEV_UNKNOWN_REASON]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_CONTRADICTION_EVENTS]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_HANDLER_RESIDUAL_VALID]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_OCCUPIED_RESIDUAL_VALID]);
  TEST_ASSERT_FALSE(ev_present(fields, MUX_DIAG1_F_MAX_T0_VALID,
                               TEV_T0_OCCUPIED_OVERLAP));
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_OCCUPIED_RAW]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_OCCUPIED_COMPLETE]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_USB_CANDIDATE]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_USB_STORED]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_USB_EVIDENCE_OMITTED]);

}

static void test_fix3_b_missing_u2_mixed_normal(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input;
  const uint32_t *fields;
  const uint32_t *ev;
  const uint32_t *usb;

  // B: serial 1 u0/u1 = -100/-20 with u2 not acquired (clock
  // callback disabled, never 0-substituted), serial 2
  // 100/1800/2300 normal.  YES/NONE from serial 2, but the
  // serial-1 log may have reached T0: residual LOG_INVALID,
  // handler 1700, occupied raw 2200 incomplete (confirmed
  // null), counts 1/2/2/0, contradiction 0.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(99900u, 99980u, MUX_DIAG1_GINT_RXFLVL);
  mock_clock_enabled = true;
  publish_usb_log(100100u, 101800u, 102300u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NONE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.contradiction_event_count);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2200u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           ev[TEV_RESIDUAL_REASON]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_UNKNOWN_REASON]);
  TEST_ASSERT_EQUAL_UINT32(1700u, ev[TEV_T0_HANDLER_OVERLAP]);
  TEST_ASSERT_FALSE(ev_present(fields, MUX_DIAG1_F_MAX_T0_VALID,
                               TEV_T0_OCCUPIED_OVERLAP));
  TEST_ASSERT_EQUAL_UINT32(2200u, ev[TEV_OCCUPIED_RAW]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[TEV_OCCUPIED_COMPLETE]);
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  // Serial 1 raw times kept, u2 unacquired.
  TEST_ASSERT_EQUAL_UINT32(1u, usb[0]);
  TEST_ASSERT_EQUAL_UINT32(99900u, usb[2]);
  TEST_ASSERT_EQUAL_UINT32(99980u, usb[3]);
  TEST_ASSERT_TRUE((usb[7] & MUX_DIAG1_USB_FLAG_LOG_END_VALID) == 0u);
  // Serial 2 raw times kept verbatim.
  usb += MUX_DIAG1_EVIDENCE_USB_FIELDS;
  TEST_ASSERT_EQUAL_UINT32(2u, usb[0]);
  TEST_ASSERT_EQUAL_UINT32(100100u, usb[2]);
  TEST_ASSERT_EQUAL_UINT32(101800u, usb[3]);
  TEST_ASSERT_EQUAL_UINT32(102300u, usb[11]); // log_end_cycle
  TEST_ASSERT_TRUE((usb[7] & MUX_DIAG1_USB_FLAG_LOG_END_VALID) != 0u);
  TEST_ASSERT_EQUAL_UINT32(1700u, usb[12]);
  TEST_ASSERT_EQUAL_UINT32(2200u, usb[13]);

  // B serial 1 only: UNKNOWN/LOG_END_MISSING, residual 4.
  setup_diag();
  mock_clock_enabled = false;
  publish_usb(99900u, 99980u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_LOG_END_MISSING,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.contradiction_event_count);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);

  // B serial 2 only: YES, residuals 839/339, occupied
  // complete.
  setup_diag();
  publish_usb_log(100100u, 101800u, 102300u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NONE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_OK,
                           result.residual_reason);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_TRUE(result.handler_residual_valid);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(
      839u, 2539u - result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(
      339u, 2539u - result.t0_occupied_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);

}

static void test_fix3_residual_reason_extras(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input;
  const uint32_t *fields;
  const uint32_t *ev;
  const uint32_t *usb;

  // A+B combined: the priority mismatch wins over the log
  // anomaly (residual 2, both residuals invalid).  Serial 2
  // also fails the per-event NVIC cross-check under the
  // inconsistent priorities, so the individual count is 1;
  // it is not inflated beyond the overlapping event.
  setup_diag_prios(0u, 1u, 1u);
  mock_clock_enabled = false;
  publish_usb(99900u, 99980u, MUX_DIAG1_GINT_RXFLVL);
  mock_clock_enabled = true;
  publish_usb_log(100100u, 101800u, 102300u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_UNKNOWN_PRIORITY_INCONSISTENT, result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_CONTRADICTION,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(1u, result.contradiction_event_count);
  TEST_ASSERT_EQUAL_UINT32(1700u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(2200u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(2u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);

  // Missing history + priority mismatch: history wins
  // (residual 7).
  setup_diag_prios(0u, 1u, 1u);
  const uint32_t lost_seq = publish_usb_full(
      MUX_DIAG1_IRQ_OTGHS, 100100u, 100500u, 100500u,
      MUX_DIAG1_GINT_RXFLVL, true, true, true, false, true);
  mux_diag1_test_ring_clear_seq(lost_seq);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_MISSING_HISTORY,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_MISSING_HISTORY,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(1u, result.missing_count);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);

  // Generation mismatch + priority mismatch: generation
  // wins (residual 6).
  setup_diag_prios(0u, 1u, 1u);
  mux_diag1_note_reset();
  input = make_input(100000u, 2539u);
  input.reset_id = 3u;
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_GENERATION_MISMATCH,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_GENERATION_MISMATCH,
                           result.residual_reason);
  TEST_ASSERT_FALSE(result.occupied_complete);

  // Normal priorities, no events: NO, both residuals 2539.
  setup_diag();
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NONE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_OK,
                           result.residual_reason);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_TRUE(result.handler_residual_valid);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(
      2539u, 2539u - result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(
      2539u, 2539u - result.t0_occupied_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_evidence_omitted_count);

  // DMA1 priority alone abnormal (OTGHS/WKUP still mutually
  // equal), no events: unchanged NO with confirmed
  // residuals; A's mismatch rule must not widen to this.
  setup_diag_prios(0u, 0u, 2u);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NONE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_OK,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.contradiction_event_count);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_TRUE(result.handler_residual_valid);
  TEST_ASSERT_TRUE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(
      2539u, 2539u - result.t0_occupied_overlap_cycles);
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_NVIC_UNEXPECTED_DMA1_PRIO,
      fields[MUX_DIAG1_F_NVIC_PRIGROUP + 12u]);

  // 5th event only contradicts (DMA1 inactive), all times
  // complete: UNKNOWN, residual 2, occupied stays complete
  // with its confirmed value, first 4 stored.
  setup_diag();
  for (uint32_t i = 0u; i < 5u; i++) {
    publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u + i * 300u,
                     100300u + i * 300u, 100300u + i * 300u,
                     MUX_DIAG1_GINT_RXFLVL, true, i < 4u, true,
                     false, true);
  }
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_DMA1_INACTIVE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_CONTRADICTION,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(1u, result.contradiction_event_count);
  TEST_ASSERT_EQUAL_UINT32(1000u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(1000u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_TRUE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(4u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_omitted_count);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_TRUE(ev_present(fields, MUX_DIAG1_F_MAX_T0_VALID,
                              TEV_T0_OCCUPIED_OVERLAP));
  TEST_ASSERT_EQUAL_UINT32(1000u, ev[TEV_T0_OCCUPIED_OVERLAP]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[TEV_OCCUPIED_COMPLETE]);
  usb = &ev[MUX_DIAG1_EVIDENCE_HEADER_FIELDS +
            3u * MUX_DIAG1_EVIDENCE_ATTEMPT_FIELDS];
  TEST_ASSERT_EQUAL_UINT32(1u, usb[0]);
  TEST_ASSERT_EQUAL_UINT32(4u, usb[3u * MUX_DIAG1_EVIDENCE_USB_FIELDS]);

  // 5th event only has u2 missing (handler overlaps T0):
  // the log anomaly aggregates beyond the 4 stored slots,
  // so residuals stay LOG_INVALID with the first 4 stored.
  setup_diag();
  for (uint32_t i = 0u; i < 4u; i++) {
    publish_usb_log(100100u + i * 300u, 100300u + i * 300u,
                    100300u + i * 300u, MUX_DIAG1_GINT_RXFLVL);
  }
  mock_clock_enabled = false;
  publish_usb(101300u, 101500u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 2539u);
  finalize_finish(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_NONE,
                           result.unknown_reason);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_LOG_INVALID,
                           result.residual_reason);
  TEST_ASSERT_EQUAL_UINT32(0u, result.contradiction_event_count);
  TEST_ASSERT_EQUAL_UINT32(1000u, result.t0_handler_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(800u, result.t0_occupied_overlap_cycles);
  TEST_ASSERT_FALSE(result.occupied_complete);
  TEST_ASSERT_FALSE(result.handler_residual_valid);
  TEST_ASSERT_FALSE(result.occupied_residual_valid);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(5u, result.usb_evidence_candidate_count);
  TEST_ASSERT_EQUAL_UINT32(4u, result.usb_stored_count);
  TEST_ASSERT_EQUAL_UINT32(1u, result.usb_evidence_omitted_count);
}


static void test_fix4_first_ht_deferred_multi_max(void) {
  // First HT, no USB, T0 over + max + max-no-USB coincide on
  // serial 1: captured once, dedicated section readable
  // before deferred runs (class/deferred masked), all three
  // evidence kinds reference the same serial after drain.
  mux_diag1_adc_input_t input = make_input(100000u, 2539u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  mux_diag1_adc_result_t result;
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DEDICATED_HT,
                           result.disposition);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_TRUE(tail_present(fields, TAIL_FIRST_HT));
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 1u]);
  TEST_ASSERT_EQUAL_UINT32(6000u, tail[TAIL_FIRST_HT + 8u]);
  TEST_ASSERT_EQUAL_UINT32(900u, tail[TAIL_FIRST_HT + 9u]);
  TEST_ASSERT_EQUAL_UINT32(6900u, tail[TAIL_FIRST_HT + 10u]);
  TEST_ASSERT_FALSE(tail_present(fields, TAIL_FIRST_HT + 13u));
  TEST_ASSERT_FALSE(tail_present(fields, TAIL_FIRST_HT + 15u));
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_FIRST_HT + 17u]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_PENDING]);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  fields = assemble_fields();
  tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 17u]);
  TEST_ASSERT_TRUE(tail_present(fields, TAIL_FIRST_HT + 13u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO,
                           tail[TAIL_FIRST_HT + 13u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_FIRST_T0_OVER_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(1u,
                           fields[MUX_DIAG1_F_MAX_T0_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 1u]);
}

static void test_fix4_deferred_stopped_fault_cutoff_c0(void) {
  // Deferred never runs during startup: HT serial 1, first
  // fault serial 2, then mass secondary faults are cutoff
  // (immediate counters only, primary evidence frozen).
  // After C0 fallback the deferred work still completes for
  // the C1 generation and is not overwritten.
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 253u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  input = make_input(200000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DEDICATED_FAULT,
                           result.disposition);
  for (uint32_t i = 0u; i < 50u; i++) {
    input = make_input(300000u + i * 20000u, 260u);
    input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
    input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_AFTER;
    capture_only(&input, &result, 900u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_CUTOFF,
                             result.disposition);
  }
  TEST_ASSERT_EQUAL_UINT32(2u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(2u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(2u, tail[TAIL_PENDING]);
  TEST_ASSERT_EQUAL_UINT32(50u, tail[TAIL_CUTOFF]);
  TEST_ASSERT_EQUAL_UINT32(2u, tail[TAIL_CUTOFF_START]);
  mux_diag1_note_c1_end(2000000u, 2000u, true,
                        MUX_DIAG1_END_FALLBACK_C0);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(2u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
  TEST_ASSERT_EQUAL_UINT32(
      2u, fields[MUX_DIAG1_F_FIRST_FAULT_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 1u]);
}

static void test_fix4_queue_full_drop(void) {
  // Eight queued candidates fill the queue; the ninth is
  // dropped explicitly (never a false NO), consumed is not
  // advanced for the dropped ISR.
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 9u; i++) {
    const uint32_t entry = 100000u + i * 20000u;
    publish_usb(entry + 100u, entry + 300u,
                MUX_DIAG1_GINT_RXFLVL);
    mux_diag1_adc_input_t input =
        make_input(entry, 2000u - i);
    capture_only(&input, &result, 100u);
    if (i < 8u) {
      TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                               result.disposition);
    } else {
      TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DROPPED,
                               result.disposition);
    }
  }
  TEST_ASSERT_EQUAL_UINT32(8u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(8u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_DROPPED]);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(8u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
}

static void test_fix4_pool_incomplete_unknown(void) {
  // USB pool (32) exhausted by two 16-event candidates; the
  // third candidate's window is unrecoverable: UNKNOWN /
  // missing history, residuals invalid, never NO.
  mux_diag1_adc_result_t result;
  for (uint32_t c = 0u; c < 3u; c++) {
    const uint32_t entry = 100000u + c * 100000u;
    for (uint32_t i = 0u; i < 16u; i++) {
      publish_usb(entry + 100u + i * 100u,
                  entry + 150u + i * 100u,
                  MUX_DIAG1_GINT_RXFLVL);
    }
    mux_diag1_adc_input_t input = make_input(entry, 2539u - c);
    capture_only(&input, &result, 100u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                             result.disposition);
  }
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  // Pool-incomplete count unit is events (16 missing).
  TEST_ASSERT_EQUAL_UINT32(16u, tail[TAIL_POOL_INCOMPLETE]);
  mux_diag1_deferred_drain(NULL);
  const mux_diag1_adc_result_t *last =
      mux_diag1_test_last_result();
  TEST_ASSERT_EQUAL_UINT32(3u, last->adc_seq);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           last->usb_class);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_MISSING_HISTORY,
                           last->unknown_reason);
  TEST_ASSERT_FALSE(last->handler_residual_valid);
  TEST_ASSERT_FALSE(last->occupied_residual_valid);
}

static void test_fix4_reset_expires_queue_dedicated_survives(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 253u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  publish_usb(200100u, 200300u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 2000u);
  capture_only(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_diag1_test_pending_count());
  mux_diag1_note_reset();
  // Queued candidate expires; dedicated first HT survives.
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_EXPIRED]);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 1u]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 17u]);
}

static void test_fix4_inclusive_period_boundaries(void) {
  // inclusive 15551 / 15552 / 15553 -> over F / T / T.
  const uint32_t posts[3] = {9551u, 9552u, 9553u};
  for (uint32_t i = 0u; i < 3u; i++) {
    setup_diag();
    mux_diag1_adc_input_t input = make_input(100000u, 253u);
    mux_diag1_adc_result_t result;
    finalize_finish(&input, &result, posts[i]);
    const uint32_t *fields = assemble_fields();
    // adc_inclusive_over_period_count is 3 fields after
    // adc_core_max (281): core_max, inclusive_max, over.
    TEST_ASSERT_EQUAL_UINT32(i == 0u ? 0u : 1u,
                             fields[283]);
    TEST_ASSERT_EQUAL_UINT32(6000u + posts[i], fields[282]);
  }
}

static void test_fix4_timing_invalid_queued_then_normal(void) {
  // Timing-invalid (post_core >= half range) queued
  // candidate must terminate as UNKNOWN / invalid_time
  // with null residuals, not block the queue head; the
  // following normal candidate still processes and the
  // deferred identities hold after drain.
  mux_diag1_adc_result_t result;
  publish_usb(100100u, 100300u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 2000u);
  capture_only(&input, &result, 0x80000000u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_pending_count());
  publish_usb(200100u, 201800u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 1900u);
  capture_only(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL); // must terminate
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  const mux_diag1_adc_result_t *last =
      mux_diag1_test_last_result();
  TEST_ASSERT_EQUAL_UINT32(2u, last->adc_seq);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES,
                           last->usb_class);
  TEST_ASSERT_TRUE(last->handler_residual_valid);
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(2u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(2u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_EXPIRED]);
  // Max-T0 evidence is the timing-invalid serial 1:
  // UNKNOWN / invalid_time, residuals invalid, and the
  // core/post/inclusive trio masked out (header offsets
  // 48/49/50, mask1 bits 16/17/18).
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(1u, ev[1]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN, ev[26]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_INVALID_TIME,
                           ev[43]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_UNKNOWN_INVALID_TIME,
                           ev[44]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[41]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[42]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[38] & (7u << 16u));
}

static void test_fix4_timing_invalid_dedicated_ht_fault(void) {
  // Dedicated first HT, timing-invalid: section is filled
  // (identity + processed class UNKNOWN), trio masked,
  // claim not left with a silently empty section.
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 2539u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 0x80000000u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DEDICATED_HT,
                           result.disposition);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_pending_count());
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_TRUE(tail_present(fields, TAIL_FIRST_HT));
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 1u]);
  TEST_ASSERT_FALSE(tail_present(fields, TAIL_FIRST_HT + 8u));
  TEST_ASSERT_FALSE(tail_present(fields, TAIL_FIRST_HT + 9u));
  TEST_ASSERT_FALSE(tail_present(fields, TAIL_FIRST_HT + 10u));
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 17u]);
  TEST_ASSERT_TRUE(tail_present(fields, TAIL_FIRST_HT + 13u));
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           tail[TAIL_FIRST_HT + 13u]);

  // Dedicated first fault, timing-invalid (core itself
  // past half range): first-fault evidence fills as
  // UNKNOWN / invalid_time and drain terminates.
  setup_diag();
  input = make_input(100000u, 260u);
  input.exit_cycle = input.entry_cycle + 0x80001000u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DEDICATED_FAULT,
                           result.disposition);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_pending_count());
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  fields = assemble_fields();
  const uint32_t *ev = &fields[MUX_DIAG1_F_FIRST_FAULT_VALID];
  TEST_ASSERT_EQUAL_UINT32(1u, ev[1]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN, ev[26]);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_RESIDUAL_INVALID_TIME,
                           ev[43]);
  TEST_ASSERT_EQUAL_UINT32(0u, ev[38] & (7u << 16u));
}

static void test_fix4_queue_full_dropped_max_next_best(void) {
  // Queue full: a dropped larger T0 must not consume the
  // max-T0 seen value.  After drain, the next-best ISR
  // (below the dropped T0, above the captured max) earns
  // MAX_T0 and becomes the max evidence; dropped count
  // marks the loss (max of processed, honestly).
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 9u; i++) {
    const uint32_t entry = 100000u + i * 20000u;
    publish_usb(entry + 100u, entry + 300u,
                MUX_DIAG1_GINT_RXFLVL);
    mux_diag1_adc_input_t input =
        make_input(entry, i < 8u ? 2000u - i : 3000u);
    capture_only(&input, &result, 100u);
    TEST_ASSERT_EQUAL_UINT32(
        i < 8u ? MUX_DIAG1_DISP_QUEUED : MUX_DIAG1_DISP_DROPPED,
        result.disposition);
  }
  mux_diag1_deferred_drain(NULL);
  publish_usb(300100u, 300300u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(300000u, 2500u);
  capture_only(&input, &result, 100u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  TEST_ASSERT_TRUE((result.reason_mask &
                    MUX_DIAG1_REASON_MAX_T0) != 0u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(9u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(9u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_DROPPED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(10u, ev[1]);
  TEST_ASSERT_EQUAL_UINT32(2500u, ev[8]);
}

// Fix5 F5-1 repro: fixed T0=260, no USB.  First ISR HELD
// (dedicated HT), rest PUBLISHED, entry interval 15552,
// core 6000 post 900.  Deferred after every ADC, or only
// every 4th (index % 4 == 0); final drain.  Fix4 saved
// every ISR in detail (FAST_NO 0, enqueued 1000 / 507);
// Fix5 must keep only the first and FAST_NO the other 999.
static void run_fix5_fast_no_scenario(bool every) {
  setup_diag();
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 1000u; i++) {
    mux_diag1_adc_input_t input =
        make_input(100000u + i * 15552u, 260u);
    if (i == 0u) {
      input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
    }
    capture_only(&input, &result, 900u);
    if (every || (i % 4u) == 0u) {
      mux_diag1_deferred_task(NULL);
    }
  }
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(999u, tail[TAIL_FAST_NO]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_DROPPED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
  // NO group (index 1 at F_T0_USB_COUNT + 5): count/total/max.
  TEST_ASSERT_EQUAL_UINT32(
      1000u, fields[MUX_DIAG1_F_T0_USB_COUNT + 5u]);
  TEST_ASSERT_EQUAL_UINT32(
      260000u, fields[MUX_DIAG1_F_T0_USB_COUNT + 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, fields[MUX_DIAG1_F_T0_USB_COUNT + 7u]);
  TEST_ASSERT_EQUAL_UINT32(
      260u, fields[MUX_DIAG1_F_T0_USB_COUNT + 8u]);
  // Max no-USB evidence is serial 1.
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      260u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 8u]);
}

static void test_fix5_fast_no_1000_every(void) {
  run_fix5_fast_no_scenario(true);
}

static void test_fix5_fast_no_1000_quarter(void) {
  run_fix5_fast_no_scenario(false);
}

static void test_fix5_fast_no_sequence_and_usb_mix(void) {
  // 260 (HT) -> 260 FAST_NO -> 284 queued -> 270 FAST_NO
  // -> 284 FAST_NO (tie keeps first capture).
  mux_diag1_adc_result_t result;
  const uint32_t t0s[5] = {260u, 260u, 284u, 270u, 284u};
  const uint32_t want[5] = {
      MUX_DIAG1_DISP_DEDICATED_HT, MUX_DIAG1_DISP_FAST_NO,
      MUX_DIAG1_DISP_QUEUED, MUX_DIAG1_DISP_FAST_NO,
      MUX_DIAG1_DISP_FAST_NO};
  for (uint32_t i = 0u; i < 5u; i++) {
    mux_diag1_adc_input_t input =
        make_input(100000u + i * 20000u, t0s[i]);
    if (i == 0u) {
      input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
    }
    capture_only(&input, &result, 900u);
    TEST_ASSERT_EQUAL_UINT32(want[i], result.disposition);
    mux_diag1_deferred_task(NULL);
  }
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      3u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      284u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 8u]);

  // A USB-attached high T0 must not advance the USB-less
  // comparison max: the next no-USB 300 still earns it.
  setup_diag();
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  publish_usb(200100u, 201800u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 2000u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL);
  input = make_input(300000u, 300u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  TEST_ASSERT_TRUE((result.reason_mask &
                    MUX_DIAG1_REASON_MAX_T0_NO_USB) != 0u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      3u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      300u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 8u]);
}

static void test_fix5_fast_no_full_queue_and_reset_scope(void) {
  // Full queue: highest no-USB T0 dropped must not advance
  // the comparison max; next-best after drain is saved.
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 9u; i++) {
    mux_diag1_adc_input_t input =
        make_input(100000u + i * 20000u, i < 8u ? 260u + i : 300u);
    capture_only(&input, &result, 900u);
    TEST_ASSERT_EQUAL_UINT32(
        i < 8u ? MUX_DIAG1_DISP_QUEUED : MUX_DIAG1_DISP_DROPPED,
        result.disposition);
  }
  mux_diag1_deferred_drain(NULL);
  mux_diag1_adc_input_t input = make_input(300000u, 280u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  TEST_ASSERT_TRUE((result.reason_mask &
                    MUX_DIAG1_REASON_MAX_T0_NO_USB) != 0u);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      10u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      280u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 8u]);

  // RESET-expired unprocessed high candidate must not
  // suppress later candidates of the new generation.
  setup_diag();
  input = make_input(100000u, 500u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_note_reset();
  input = make_input(200000u, 260u);
  input.start_serial = 3u;
  input.reset_id = 3u;
  capture_only(&input, &result, 900u); // generation mismatch
  mux_diag1_deferred_drain(NULL);
  input = make_input(300000u, 300u);
  input.start_serial = 3u;
  input.reset_id = 3u;
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  TEST_ASSERT_TRUE((result.reason_mask &
                    MUX_DIAG1_REASON_MAX_T0_NO_USB) != 0u);
}

static void test_fix5_fast_no_total_carry(void) {
  // fast_no_total_lo 32-bit carry into the 64-bit NO total,
  // merged once (deferred NO 260 + fast_no wrapped total).
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  mux_diag1_test_set_fast_no_total_lo(0xFFFFFF00u);
  for (uint32_t i = 0u; i < 2u; i++) {
    input = make_input(200000u + i * 20000u, 260u);
    capture_only(&input, &result, 900u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_FAST_NO,
                             result.disposition);
  }
  const uint32_t *fields = assemble_fields();
  // lo: 0xFFFFFF00 + 520 = 0x100000108 -> lo 0x108, hi 1.
  // NO total = 260 (deferred) + 0x100000108.
  TEST_ASSERT_EQUAL_UINT32(
      260u + 0x108u, fields[MUX_DIAG1_F_T0_USB_COUNT + 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_T0_USB_COUNT + 7u]);
  TEST_ASSERT_EQUAL_UINT32(
      3u, fields[MUX_DIAG1_F_T0_USB_COUNT + 5u]);
}

// Fix5 F5-2 interrupt insertion: the hook runs the real
// ADC finalize+finish from inside deferred processing.
static uint32_t hook_inject_point;
static bool hook_injected;
static uint32_t hook_inject_t0;
static uint32_t hook_inject_entry;
static bool hook_inject_usb;

static void deferred_inject_hook(uint32_t point) {
  if (hook_injected || point != hook_inject_point) {
    return;
  }
  hook_injected = true;
  if (hook_inject_usb) {
    publish_usb(hook_inject_entry + 100u,
                hook_inject_entry + 300u,
                MUX_DIAG1_GINT_RXFLVL);
  }
  mux_diag1_adc_input_t input =
      make_input(hook_inject_entry, hook_inject_t0);
  mux_diag1_adc_result_t result;
  capture_only(&input, &result, 900u);
}

static void test_fix5_queue_reuse_after_tail_publish(void) {
  // Fill queue 8 with monotonic T0 260..267 (normal
  // publish, no dedicated slot), inject the 9th (268)
  // immediately after the first tail publication.
  // Fix4: enqueued 9, processed 8, pending 1 (head FREE).
  // Fix5: 9/9/0, serials 1..9 once in order, pool empty.
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 8u; i++) {
    mux_diag1_adc_input_t input =
        make_input(100000u + i * 20000u, 260u + i);
    capture_only(&input, &result, 900u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                             result.disposition);
  }
  hook_inject_point = MUX_DIAG1_TEST_HOOK_AFTER_TAIL_PUBLISH;
  hook_injected = false;
  hook_inject_t0 = 268u;
  hook_inject_entry = 300000u;
  hook_inject_usb = false;
  mux_diag1_test_set_deferred_hook(deferred_inject_hook);
  mux_diag1_deferred_drain(NULL); // bounded; must not stall
  mux_diag1_test_set_deferred_hook(NULL);
  TEST_ASSERT_TRUE(hook_injected);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pool_used());
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(9u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(9u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_DROPPED]);
  TEST_ASSERT_EQUAL_UINT32(
      9u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 1u]);
  TEST_ASSERT_EQUAL_UINT32(
      268u, fields[MUX_DIAG1_F_MAX_T0_NO_USB_VALID + 8u]);
  TEST_ASSERT_EQUAL_UINT32(
      9u, mux_diag1_test_last_result()->adc_seq);
}

static void test_fix5_queue_inject_before_publish_drops(void) {
  // Injection just before tail publication: queue still
  // full, 9th drops safely with counts matching; after
  // drain, acceptance resumes.
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 8u; i++) {
    mux_diag1_adc_input_t input =
        make_input(100000u + i * 20000u, 260u + i);
    capture_only(&input, &result, 900u);
  }
  hook_inject_point = MUX_DIAG1_TEST_HOOK_BEFORE_TAIL_PUBLISH;
  hook_injected = false;
  hook_inject_t0 = 268u;
  hook_inject_entry = 300000u;
  hook_inject_usb = false;
  mux_diag1_test_set_deferred_hook(deferred_inject_hook);
  mux_diag1_deferred_drain(NULL);
  mux_diag1_test_set_deferred_hook(NULL);
  TEST_ASSERT_TRUE(hook_injected);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  mux_diag1_adc_input_t input = make_input(400000u, 268u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(9u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(9u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_DROPPED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_PENDING]);
}

static void test_fix5_queue_reuse_usb_multiwrap_dedicated(void) {
  // USB-attached candidates, three queue wraps with an
  // after-publish injection each wrap; pool returns to 0.
  mux_diag1_adc_result_t result;
  uint32_t entry = 100000u;
  for (uint32_t cycle = 0u; cycle < 3u; cycle++) {
    for (uint32_t i = 0u; i < 8u; i++) {
      publish_usb(entry + 100u, entry + 300u,
                  MUX_DIAG1_GINT_RXFLVL);
      mux_diag1_adc_input_t input =
          make_input(entry, 2000u + cycle * 100u + i);
      capture_only(&input, &result, 900u);
      TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                               result.disposition);
      entry += 20000u;
    }
    hook_inject_point = MUX_DIAG1_TEST_HOOK_AFTER_TAIL_PUBLISH;
    hook_injected = false;
    hook_inject_t0 = 2008u + cycle * 100u;
    hook_inject_entry = entry;
    hook_inject_usb = true;
    mux_diag1_test_set_deferred_hook(deferred_inject_hook);
    mux_diag1_deferred_drain(NULL);
    mux_diag1_test_set_deferred_hook(NULL);
    entry += 20000u;
    TEST_ASSERT_TRUE(hook_injected);
    TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
    TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pool_used());
  }
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(27u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(27u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_DROPPED]);

  // Dedicated HT combined with a full queue + injection:
  // dedicated release must not advance queue_tail.
  setup_diag();
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DEDICATED_HT,
                           result.disposition);
  for (uint32_t i = 0u; i < 8u; i++) {
    input = make_input(200000u + i * 20000u, 261u + i);
    capture_only(&input, &result, 900u);
    TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                             result.disposition);
  }
  hook_inject_point = MUX_DIAG1_TEST_HOOK_AFTER_TAIL_PUBLISH;
  hook_injected = false;
  hook_inject_t0 = 269u;
  hook_inject_entry = 500000u;
  hook_inject_usb = false;
  mux_diag1_test_set_deferred_hook(deferred_inject_hook);
  mux_diag1_deferred_drain(NULL);
  mux_diag1_test_set_deferred_hook(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  fields = assemble_fields();
  tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(10u, tail[TAIL_ENQUEUED]);
  TEST_ASSERT_EQUAL_UINT32(10u, tail[TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, tail[TAIL_DROPPED]);
  TEST_ASSERT_EQUAL_UINT32(1u, tail[TAIL_FIRST_HT + 1u]);
}

static void test_fix5_queue_reset_op8_boundary(void) {
  // OP8 snapshot with a full pending queue, then RESET
  // expiry frees every slot (tail published last per
  // slot); a later candidate is accepted again.
  mux_diag1_adc_result_t result;
  for (uint32_t i = 0u; i < 8u; i++) {
    mux_diag1_adc_input_t input =
        make_input(100000u + i * 20000u, 260u + i);
    capture_only(&input, &result, 900u);
  }
  const uint32_t *fields = assemble_fields();
  const uint32_t *tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(8u, tail[TAIL_PENDING]);
  mux_diag1_note_reset();
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pool_used());
  fields = assemble_fields();
  tail = &fields[MUX_DIAG1_F_V4_TAIL];
  TEST_ASSERT_EQUAL_UINT32(8u, tail[TAIL_EXPIRED]);
  mux_diag1_adc_input_t input = make_input(300000u, 260u);
  input.start_serial = 3u;
  input.reset_id = 3u;
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
}

// Fix5 F5-3 USB sequence rollover.  M = UINT32_MAX; the
// test-only arm sets the start position, then every event
// goes through the real publish function.
#define SEQ_M 0xFFFFFFFFu

static void test_fix5_usb_rollover_basic(void) {
  mux_diag1_adc_result_t result;
  // Unpublished: scan 0, no false history missing.
  mux_diag1_test_arm_usb_rollover(1u, 0u);
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO,
                           mux_diag1_test_last_result()->usb_class);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_latest_seq());
  // Consumed at M-1, publish M: one event, reread 0.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(SEQ_M, 100u);
  TEST_ASSERT_EQUAL_UINT32(
      SEQ_M, publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u,
                              100300u, 100300u,
                              MUX_DIAG1_GINT_RXFLVL, true, true,
                              true, false, true));
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M, mux_diag1_test_consumed_seq());
  input = make_input(200000u, 260u);
  capture_only(&input, &result, 900u);
  // Queued only as the first no-USB max; M is not reread.
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      0u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M, mux_diag1_test_consumed_seq());
  // Consumed M, next publish is 1 (never 0), taken once.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(1u, 101u);
  TEST_ASSERT_EQUAL_UINT32(
      1u, publish_usb_full(MUX_DIAG1_IRQ_OTGHS, 100100u,
                           100300u, 100300u,
                           MUX_DIAG1_GINT_RXFLVL, true, true,
                           true, false, true));
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_latest_seq());
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_consumed_seq());
  const uint32_t *fields = assemble_fields();
  // Evidence USB slot 0 sequence is 1, not a transient 0.
  TEST_ASSERT_EQUAL_UINT32(
      1u, fields[MUX_DIAG1_F_MAX_T0_VALID + 75u + 51u]);
}

static void test_fix5_usb_rollover_sequence_16_and_over(void) {
  mux_diag1_adc_result_t result;
  // M-1, M, 1, 2 chronological, no duplicates.
  mux_diag1_test_arm_usb_rollover(SEQ_M - 1u, 98u);
  const uint32_t want[4] = {SEQ_M - 1u, SEQ_M, 1u, 2u};
  for (uint32_t i = 0u; i < 4u; i++) {
    TEST_ASSERT_EQUAL_UINT32(
        want[i],
        publish_usb_full(MUX_DIAG1_IRQ_OTGHS,
                         100100u + i * 100u, 100150u + i * 100u,
                         100150u + i * 100u,
                         MUX_DIAG1_GINT_RXFLVL, true, true, true,
                         false, true));
  }
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      4u, mux_diag1_test_last_result()->usb_event_count);
  const uint32_t *fields = assemble_fields();
  for (uint32_t i = 0u; i < 4u; i++) {
    TEST_ASSERT_EQUAL_UINT32(
        want[i], fields[MUX_DIAG1_F_MAX_T0_VALID + 75u + 51u +
                        i * MUX_DIAG1_EVIDENCE_USB_FIELDS]);
  }
  // M-14..M and 1: 16 events in 16 separate slots, no loss.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(SEQ_M - 14u, 85u);
  for (uint32_t i = 0u; i < 16u; i++) {
    publish_usb(100100u + i * 100u, 100150u + i * 100u,
                MUX_DIAG1_GINT_RXFLVL);
  }
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_latest_seq());
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      16u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(
      0u, mux_diag1_test_last_result()->missing_count);
  // Add 2 before consuming: 17 unconsumed, scan 16,
  // overwrite 1, history incomplete, residuals null.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(SEQ_M - 14u, 85u);
  for (uint32_t i = 0u; i < 17u; i++) {
    publish_usb(100100u + i * 100u, 100150u + i * 100u,
                MUX_DIAG1_GINT_RXFLVL);
  }
  TEST_ASSERT_EQUAL_UINT32(2u, mux_diag1_test_latest_seq());
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  const mux_diag1_adc_result_t *last =
      mux_diag1_test_last_result();
  TEST_ASSERT_EQUAL_UINT32(16u, last->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           last->usb_class);
  TEST_ASSERT_FALSE(last->handler_residual_valid);
  TEST_ASSERT_FALSE(last->occupied_residual_valid);
  TEST_ASSERT_TRUE(last->missing_count >= 1u);
}

static void test_fix5_usb_rollover_carryover_race_reset(void) {
  mux_diag1_adc_result_t result;
  // M inside the window, 1 after a1: this time to M,
  // next time from 1, no double consumption.
  mux_diag1_test_arm_usb_rollover(SEQ_M, 100u);
  publish_usb(100100u, 100300u, MUX_DIAG1_GINT_RXFLVL); // M
  publish_usb(106100u, 106300u, MUX_DIAG1_GINT_RXFLVL); // 1, after a1
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M, mux_diag1_test_consumed_seq());
  input = make_input(105000u, 260u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_QUEUED,
                           result.disposition);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_consumed_seq());
  // Publish race at rollover (usb_seq odd): finite,
  // UNKNOWN, no fabricated valid event.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(1u, 101u);
  mux_diag1_test_set_usb_seq_odd(true);
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_test_set_usb_seq_odd(false);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_USB_CLASS_UNKNOWN,
      mux_diag1_test_last_result()->usb_class);
  TEST_ASSERT_FALSE(
      mux_diag1_test_last_result()->handler_residual_valid);
  // RESET at rollover: old generation not mixed in.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(SEQ_M, 100u);
  publish_usb(100100u, 100300u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_note_reset();
  input = make_input(200000u, 260u);
  input.start_serial = 3u;
  input.reset_id = 3u;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_USB_CLASS_UNKNOWN,
      mux_diag1_test_last_result()->usb_class);
  TEST_ASSERT_EQUAL_UINT32(
      0u, mux_diag1_test_last_result()->usb_event_count);
}

// Fix6 F6-5a: physical position passes 0 while published
// serial skips 0.  arm(M, M-1): M and 1 inside [a0,a1),
// 2 after a1 (carryover at physical pos 0).
static void test_fix6_usb_pos0_carryover(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_test_arm_usb_rollover(SEQ_M, SEQ_M - 1u);
  publish_usb(100100u, 100300u, MUX_DIAG1_GINT_RXFLVL); // M
  publish_usb(100400u, 100600u, MUX_DIAG1_GINT_RXFLVL); // 1
  publish_usb(106100u, 106300u, MUX_DIAG1_GINT_RXFLVL); // 2 after a1
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      2u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(0u,
      mux_diag1_test_last_result()->missing_count);
  TEST_ASSERT_EQUAL_UINT32(1u, mux_diag1_test_consumed_seq());
  TEST_ASSERT_EQUAL_UINT32(2u, mux_diag1_test_latest_seq());
  input = make_input(105000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(2u, mux_diag1_test_consumed_seq());
  // All carryover / a1 equality: no progress keeps cursor.
  setup_diag();
  mux_diag1_test_arm_usb_rollover(SEQ_M, SEQ_M - 1u);
  publish_usb(106000u, 106200u, MUX_DIAG1_GINT_RXFLVL); // M at a1
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      0u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M - 1u,
                           mux_diag1_test_consumed_seq());
  input = make_input(105000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(
      1u, mux_diag1_test_last_result()->usb_event_count);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M, mux_diag1_test_consumed_seq());
}

// Fix6 F6-5b: ADC count rollover must close the record
// exactly once (guard even), keep pending resolvable and
// order dedicated vs normal across M-1, M, 0, 1.
static void test_fix6_adc_rollover_close_and_order(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_test_arm_adc_rollover(SEQ_M - 2u);
  // M-1: dedicated HT.  M: normal queued (max).  0: normal.
  // 1: normal.  Deferred not run until all captured.
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M - 1u, result.adc_seq);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_DEDICATED_HT,
                           result.disposition);
  input = make_input(200000u, 300u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(SEQ_M, result.adc_seq);
  input = make_input(300000u, 320u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(0u, result.adc_seq);
  input = make_input(400000u, 340u);
  capture_only(&input, &result, 900u);
  TEST_ASSERT_EQUAL_UINT32(1u, result.adc_seq);
  uint32_t adc_seq = 0u;
  uint32_t usb_seq = 0u;
  TEST_ASSERT_TRUE(mux_diag1_snapshot_seqs(&adc_seq, &usb_seq));
  TEST_ASSERT_EQUAL_UINT32(4u, mux_diag1_test_pending_count());
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(4u, fields[MUX_DIAG1_F_V4_TAIL +
                                      TAIL_PROCESSED]);
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DIAG1_F_V4_TAIL +
                                      TAIL_PENDING]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_V4_TAIL + 17u]);
  // Freeze + RESET combination at rollover.
  setup_diag();
  mux_diag1_test_arm_adc_rollover(SEQ_M - 1u);
  input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u); // M dedicated HT
  input = make_input(200000u, 300u);
  capture_only(&input, &result, 900u); // 0 queued
  TEST_ASSERT_EQUAL_UINT32(0u, result.adc_seq);
  mux_diag1_note_reset(); // queued expires, dedicated survives
  TEST_ASSERT_TRUE(mux_diag1_snapshot_seqs(&adc_seq, &usb_seq));
  mux_diag1_deferred_drain(NULL);
  TEST_ASSERT_EQUAL_UINT32(0u, mux_diag1_test_pending_count());
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_V4_TAIL +
                                      TAIL_EXPIRED]);
}

// Fix6 F6-4: per-path aggregates and same-event records
// (serial first HT, normal max, normal before primary,
// primary fault) through the v5 tail.
static void test_fix6_path_event_records(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u); // startup HT seq1
  input = make_input(115552u, 260u);
  capture_only(&input, &result, 900u); // FAST_NO seq2 (tie)
  input = make_input(131104u, 260u);
  capture_only(&input, &result, 900u); // FAST_NO seq3
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_DISP_FAST_NO,
                           result.disposition);
  input = make_input(146656u, 274u);
  capture_only(&input, &result, 5803u); // normal max seq4
  input = make_input(164168u, 235u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 5852u); // primary seq5
  input = make_input(179720u, 240u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_AFTER;
  capture_only(&input, &result, 900u); // secondary/cutoff
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  const uint32_t *v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  // path counts: startup1 restart0 fast2 detailed1
  // primary1 secondary1
  TEST_ASSERT_EQUAL_UINT32(1u, v5[4u + 0u * 6u]);
  TEST_ASSERT_EQUAL_UINT32(0u, v5[4u + 1u * 6u]);
  TEST_ASSERT_EQUAL_UINT32(2u, v5[4u + 2u * 6u]);
  TEST_ASSERT_EQUAL_UINT32(1u, v5[4u + 3u * 6u]);
  TEST_ASSERT_EQUAL_UINT32(1u, v5[4u + 4u * 6u]);
  TEST_ASSERT_EQUAL_UINT32(1u, v5[4u + 5u * 6u]);
  // normal detailed max inclusive = 6000+5803, seq4, over0
  TEST_ASSERT_EQUAL_UINT32(11803u, v5[4u + 3u * 6u + 1u]);
  TEST_ASSERT_EQUAL_UINT32(4u, v5[4u + 3u * 6u + 2u]);
  const uint32_t ev = 4u + 36u;
  // serial first HT event seq1, next interval 15552 imm.
  TEST_ASSERT_EQUAL_UINT32(1u, v5[ev + 0u * 15u + 3u]);
  TEST_ASSERT_EQUAL_UINT32(15552u, v5[ev + 0u * 15u + 12u]);
  TEST_ASSERT_EQUAL_UINT32(1u, v5[ev + 0u * 15u + 13u]);
  // normal max = normal before primary = seq4 same event.
  TEST_ASSERT_EQUAL_UINT32(4u, v5[ev + 1u * 15u + 3u]);
  TEST_ASSERT_EQUAL_UINT32(4u, v5[ev + 2u * 15u + 3u]);
  TEST_ASSERT_EQUAL_UINT32(274u, v5[ev + 2u * 15u + 7u]);
  TEST_ASSERT_EQUAL_UINT32(17512u, v5[ev + 2u * 15u + 12u]);
  // primary fault seq5.
  TEST_ASSERT_EQUAL_UINT32(5u, v5[ev + 3u * 15u + 3u]);
  TEST_ASSERT_EQUAL_UINT32(235u, v5[ev + 3u * 15u + 7u]);
}

// Fix6 F6-1: valid attempts only are copied into the slot;
// unused attempt bytes never reach evidence.
static void test_fix6_valid_attempts_only(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 2000u);
  input.total_count = 1u;
  input.attempts[1].t0_delta = 0xDEADBEEFu;
  input.attempts[2].t0_delta = 0xCAFEBABEu;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  // max_t0 evidence attempt1 masked out.
  const uint32_t attempt1 =
      MUX_DIAG1_F_MAX_T0_VALID + 75u + 17u;
  TEST_ASSERT_FALSE(field_present(fields, attempt1));
  TEST_ASSERT_EQUAL_UINT32(
      2000u, fields[MUX_DIAG1_F_MAX_T0_VALID + 75u]);
}

// Fix7 F7-1 derived scenario: M-1 startup HT (serial 1),
// M normal (serial 1), 0 restart HT (serial 2), 1 primary
// fault (serial 2).  The normal next-entry interval stays
// M->0; the fault relation is intervening + generation
// change, and startup/restart HT are separate slots.
static void test_fix7_restart_intervening_rollover(void) {
  mux_diag1_test_arm_adc_rollover(SEQ_M - 2u);
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.start_serial = 1u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u); // seq M-1 startup
  input = make_input(115552u, 260u);
  input.start_serial = 1u;
  capture_only(&input, &result, 900u); // seq M normal
  input = make_input(131104u, 260u);
  input.start_serial = 2u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u); // seq 0 restart
  input = make_input(146656u, 260u);
  input.start_serial = 2u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 900u); // seq 1 primary
  input = make_input(162208u, 260u);
  input.start_serial = 2u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_AFTER;
  capture_only(&input, &result, 900u); // secondary: no update
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  // Startup occ: seq M-1 serial 1; restart occ: seq 0 s2.
  TEST_ASSERT_EQUAL_UINT32(
      SEQ_M - 1u, v6_field(fields, V6_OCC + 0u * 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 0u * 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_OCC + 1u * 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_OCC + 1u * 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 1u * 17u + 6u)); // path
  // Normal-before occ: seq M, next interval 15552 imm.
  TEST_ASSERT_EQUAL_UINT32(
      SEQ_M, v6_field(fields, V6_OCC + 2u * 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      15552u, v6_field(fields, V6_OCC + 2u * 17u + 14u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 2u * 17u + 15u));
  // Primary occ seq 1 (secondary did not overwrite).
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 3u * 17u + 5u));
  // Relation: intervening, count 1, generation change,
  // previous event restart HT seq 0.
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_INTERVENING,
      v6_field(fields, V6_RELATION_STATE));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RELATION_INTERVENING));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RELATION_GENERATION));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PATH_RESTART_HT,
      v6_field(fields, V6_RELATION_PREV_PATH));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_PREV_SEQ));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RESTART_REPLACEMENTS));
}

static void feed_primary(uint32_t entry) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(entry, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 900u);
}

static void test_fix7_relation_cases(void) {
  mux_diag1_adc_result_t result;
  // No preceding normal.
  feed_primary(100000u);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_NO_PRECEDING_NORMAL,
      v6_field(fields, V6_RELATION_STATE));
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC + 2u * 17u));
  TEST_ASSERT_FALSE(
      v6_present(fields, V6_RELATION_INTERVENING));

  // Normal -> primary immediate, entry interval 17512.
  setup_diag();
  mux_diag1_adc_input_t input = make_input(100000u, 274u);
  capture_only(&input, &result, 5803u);
  feed_primary(117512u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_IMMEDIATE,
      v6_field(fields, V6_RELATION_STATE));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_INTERVENING));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_GENERATION));
  TEST_ASSERT_EQUAL_UINT32(
      17512u, v6_field(fields, V6_OCC + 2u * 17u + 14u));

  // Normal -> timing-invalid HT -> primary: intervening,
  // previous timing_valid 0, no generation change.
  setup_diag();
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  input = make_input(115552u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result, input.entry_cycle - 1u,
                       100u);
  mux_diag1_post_a2_finish(input.entry_cycle + 1000u);
  feed_primary(131104u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_INTERVENING,
      v6_field(fields, V6_RELATION_STATE));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RELATION_INTERVENING));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_GENERATION));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PATH_STARTUP_HT,
      v6_field(fields, V6_RELATION_PREV_PATH));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_PREV_PATH + 4u));
  // Startup occ identity kept, timing fields masked.
  TEST_ASSERT_TRUE(v6_present(fields, V6_OCC));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_OCC + 1u)); // timing_valid
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC + 13u));
  TEST_ASSERT_EQUAL_UINT32(
      100u, v6_field(fields, V6_OCC + 11u)); // capture

  // Multiple restarts: startup fixed, restart slot is the
  // first HT of the latest serial, replacements counted.
  setup_diag();
  const uint32_t serials[5] = {1u, 2u, 2u, 3u, 4u};
  for (uint32_t i = 0u; i < 5u; i++) {
    input = make_input(100000u + i * 15552u, 260u);
    input.start_serial = serials[i];
    input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
    capture_only(&input, &result, 900u);
  }
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 3u)); // startup serial
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 5u)); // startup seq
  TEST_ASSERT_EQUAL_UINT32(
      4u, v6_field(fields, V6_OCC + 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      5u, v6_field(fields, V6_OCC + 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_RESTART_REPLACEMENTS));

  // RESET: no carryover of HT/normal/relation records.
  setup_diag();
  input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  input = make_input(115552u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_note_reset();
  input = make_input(200000u, 260u);
  input.reset_id = 3u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  assemble_reset_id = 3u;
  fields = assemble_fields();
  assemble_reset_id = 2u;
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC));
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC + 2u * 17u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_NO_PRECEDING_NORMAL,
      v6_field(fields, V6_RELATION_STATE));
}

// Fix7 F7-2 path max validity.
static void test_fix7_path_validity(void) {
  mux_diag1_adc_result_t result;
  // All-invalid startup HT: count 1, inclusive max null,
  // capture 100 with its seq.
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result, input.entry_cycle - 1u,
                       100u);
  mux_diag1_post_a2_finish(input.entry_cycle + 1000u);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  const uint32_t *v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(1u, v5[4u]); // startup count
  TEST_ASSERT_FALSE(
      (v5[0u] & (1u << 5u)) != 0u); // max_inc masked
  TEST_ASSERT_EQUAL_UINT32(100u, v5[4u + 3u]); // max capture
  TEST_ASSERT_EQUAL_UINT32(1u, v5[4u + 4u]);   // capture seq
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_PATH_VALIDITY + 0u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_PATH_VALIDITY + 1u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_PATH_VALIDITY + 2u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_PATH_VALIDITY + 3u));

  // Invalid -> valid 0 at seq 0 (normal_fast_no), then
  // valid -> invalid keeps the max; tie keeps first seq.
  setup_diag();
  input = make_input(50000u, 260u);
  capture_only(&input, &result, 900u); // generation warmup
  mux_diag1_test_arm_adc_rollover(SEQ_M - 1u);
  input = make_input(100000u, 260u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result, input.entry_cycle - 1u,
                       100u); // seq M invalid
  mux_diag1_post_a2_finish(input.entry_cycle + 1000u);
  input = make_input(115552u, 0u);
  input.exit_cycle = input.entry_cycle;
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(0u, result.adc_seq);
  mux_diag1_adc_finish(&input, &result, input.entry_cycle, 0u);
  mux_diag1_post_a2_finish(input.entry_cycle + 10u);
  input = make_input(131104u, 260u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result, input.entry_cycle - 1u,
                       50u); // invalid again
  mux_diag1_post_a2_finish(input.entry_cycle + 1000u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  const uint32_t fast = 4u + 2u * 6u;
  TEST_ASSERT_EQUAL_UINT32(3u, v5[fast]);
  TEST_ASSERT_EQUAL_UINT32(0u, v5[fast + 1u]); // max inc 0
  TEST_ASSERT_EQUAL_UINT32(0u, v5[fast + 2u]); // seq 0
  TEST_ASSERT_EQUAL_UINT32(100u, v5[fast + 3u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_PATH_VALIDITY + 2u * 4u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_PATH_VALIDITY + 2u * 4u + 1u));

  // Tie: first seq kept.  DWT rollover entry near M.
  setup_diag();
  input = make_input(50000u, 260u);
  capture_only(&input, &result, 900u); // generation warmup
  input = make_input(0xFFFFFFF0u, 260u);
  capture_only(&input, &result, 900u);
  input = make_input(20000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(6900u, v5[fast + 1u]);
  TEST_ASSERT_EQUAL_UINT32(2u, v5[fast + 2u]);

  // Count rollover does not lose max validity.
  setup_diag();
  input = make_input(50000u, 260u);
  capture_only(&input, &result, 900u); // generation warmup
  mux_diag1_test_arm_path_count(MUX_DIAG1_PATH_NORMAL_FAST_NO,
                                SEQ_M, SEQ_M, 0u, SEQ_M, 0u);
  input = make_input(100000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(0u, v5[fast]); // count wrapped
  TEST_ASSERT_EQUAL_UINT32(6900u, v5[fast + 1u]);
  TEST_ASSERT_EQUAL_UINT32(2u, v5[fast + 2u]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_PATH_VALIDITY + 2u * 4u));
}

// Fix7 F7-5 post-a2 aggregates/records (native ON build).
static bool post_hook_saw_odd;
static bool post_hook_reset;
static void post_write_hook(uint32_t point) {
  if (point != MUX_DIAG1_TEST_HOOK_POST_A2_WRITE) {
    return;
  }
  uint32_t adc_seq = 0u;
  uint32_t usb_seq = 0u;
  post_hook_saw_odd =
      !mux_diag1_snapshot_seqs(&adc_seq, &usb_seq);
  if (post_hook_reset) {
    mux_diag1_note_reset();
  }
}

static void test_fix7_post_a2_records(void) {
  mux_diag1_adc_result_t result;
  // Normal 1: inclusive 10000, post 100 (max inclusive).
  mux_diag1_adc_input_t input = make_input(100000u, 2000u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result,
                       input.exit_cycle + 4000u, 50u);
  mux_diag1_post_a2_finish(input.exit_cycle + 4100u);
  // Normal 2: inclusive 6900, post 5000 (max entry_to_a3).
  input = make_input(120000u, 2100u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result,
                       input.exit_cycle + 900u, 50u);
  mux_diag1_post_a2_finish(input.exit_cycle + 5900u);
  // Normal 3 closes normal 2's next-entry interval.
  input = make_input(155552u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_POST_ENABLED));
  const uint32_t agg =
      V6_POST_AGG + MUX_DIAG1_PATH_NORMAL_DETAILED * 8u;
  TEST_ASSERT_EQUAL_UINT32(2u, v6_field(fields, agg));
  TEST_ASSERT_EQUAL_UINT32(0u, v6_field(fields, agg + 1u));
  TEST_ASSERT_EQUAL_UINT32(5000u, v6_field(fields, agg + 4u));
  TEST_ASSERT_EQUAL_UINT32(2u, v6_field(fields, agg + 5u));
  TEST_ASSERT_EQUAL_UINT32(11900u, v6_field(fields, agg + 6u));
  TEST_ASSERT_EQUAL_UINT32(2u, v6_field(fields, agg + 7u));
  const uint32_t rec =
      V6_POST_RECORD +
      MUX_DIAG1_PATH_NORMAL_DETAILED * 18u;
  // Max-inclusive record: seq 1, 10000+100=10100,
  // remaining 5452, next interval 20000.
  TEST_ASSERT_EQUAL_UINT32(1u, v6_field(fields, rec + 3u));
  TEST_ASSERT_EQUAL_UINT32(10000u, v6_field(fields, rec + 4u));
  TEST_ASSERT_EQUAL_UINT32(100u, v6_field(fields, rec + 5u));
  TEST_ASSERT_EQUAL_UINT32(10100u, v6_field(fields, rec + 6u));
  TEST_ASSERT_EQUAL_UINT32(5452u, v6_field(fields, rec + 7u));
  TEST_ASSERT_EQUAL_UINT32(20000u, v6_field(fields, rec + 8u));
  // Max entry_to_a3 record: seq 2, remaining 3652,
  // next interval 35552.
  TEST_ASSERT_EQUAL_UINT32(2u, v6_field(fields, rec + 9u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      11900u, v6_field(fields, rec + 9u + 6u));
  TEST_ASSERT_EQUAL_UINT32(
      3652u, v6_field(fields, rec + 9u + 7u));
  TEST_ASSERT_EQUAL_UINT32(
      35552u, v6_field(fields, rec + 9u + 8u));

  // Over-period at a3, invalid span, and missing a3.
  setup_diag();
  input = make_input(50000u, 260u);
  capture_only(&input, &result, 900u); // generation warmup
  input = make_input(100000u, 260u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result,
                       input.exit_cycle + 900u, 50u);
  mux_diag1_post_a2_finish(input.entry_cycle + 15900u);
  input = make_input(120000u, 260u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result,
                       input.exit_cycle + 900u, 50u);
  mux_diag1_post_a2_finish(input.entry_cycle - 1u); // invalid
  input = make_input(140000u, 260u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result,
                       input.exit_cycle + 900u, 50u);
  // No a3 for seq 3; seq 4 finish counts it missing.
  input = make_input(160000u, 260u);
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  const uint32_t fast_agg =
      V6_POST_AGG + MUX_DIAG1_PATH_NORMAL_FAST_NO * 8u;
  TEST_ASSERT_EQUAL_UINT32(3u, v6_field(fields, fast_agg));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, fast_agg + 1u)); // invalid
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, fast_agg + 2u)); // missing
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, fast_agg + 3u)); // over
  const uint32_t fast_rec =
      V6_POST_RECORD + MUX_DIAG1_PATH_NORMAL_FAST_NO * 18u;
  // Remaining signed: 15552 - 15900 = -348 as u32.
  TEST_ASSERT_EQUAL_UINT32(
      (uint32_t)-348, v6_field(fields, fast_rec + 9u + 7u));

  // OP8 during the separate-record write sees odd post_seq;
  // RESET during the write discards the record.
  setup_diag();
  post_hook_saw_odd = false;
  post_hook_reset = true;
  mux_diag1_test_set_deferred_hook(post_write_hook);
  input = make_input(100000u, 260u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result,
                       input.exit_cycle + 900u, 50u);
  mux_diag1_post_a2_finish(input.exit_cycle + 1221u);
  mux_diag1_test_set_deferred_hook(NULL);
  post_hook_reset = false;
  TEST_ASSERT_TRUE(post_hook_saw_odd);
  uint32_t adc_seq = 0u;
  uint32_t usb_seq = 0u;
  TEST_ASSERT_TRUE(mux_diag1_snapshot_seqs(&adc_seq, &usb_seq));
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  TEST_ASSERT_EQUAL_UINT32(0u, v6_field(fields, fast_agg));
}

// Fix8 F8-1 FW side: M-1 startup HT (serial 1), M and 0
// normal (serial 1), 1 primary fault (serial 2) with no
// restart HT between.  Relation stays intervening with
// count 0 and generation change; the CLI exception is
// what accepts this record.
static void test_fix8_restart_no_intervening_relation(void) {
  mux_diag1_test_arm_adc_rollover(SEQ_M - 2u);
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.start_serial = 1u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u); // seq M-1 startup
  input = make_input(115552u, 260u);
  input.start_serial = 1u;
  capture_only(&input, &result, 900u); // seq M normal
  input = make_input(131104u, 260u);
  input.start_serial = 1u;
  capture_only(&input, &result, 900u); // seq 0 normal
  input = make_input(146656u, 260u);
  input.start_serial = 2u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  capture_only(&input, &result, 900u); // seq 1 primary
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC + 17u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_OCC + 2u * 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 2u * 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 3u * 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_OCC + 3u * 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_INTERVENING,
      v6_field(fields, V6_RELATION_STATE));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_INTERVENING));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RELATION_GENERATION));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PATH_NORMAL_FAST_NO,
      v6_field(fields, V6_RELATION_PREV_PATH));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_PREV_SEQ));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RELATION_PREV_SEQ + 1u));
}

// Fix8 F8-2: HT classification follows the startup
// serial, not ht_seen alone.
static void test_fix8_ht_classification(void) {
  mux_diag1_adc_result_t result;
  // All serial 2: HT -> normal -> HT -> primary fault.
  // Both HTs are startup side; restart slot unoccurred.
  mux_diag1_adc_input_t input = make_input(100000u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  input = make_input(115552u, 260u);
  capture_only(&input, &result, 900u);
  input = make_input(131104u, 260u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  feed_primary(146656u);
  mux_diag1_deferred_drain(NULL);
  const uint32_t *fields = assemble_fields();
  const uint32_t *v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(
      2u, v5[4u + MUX_DIAG1_PATH_STARTUP_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      0u, v5[4u + MUX_DIAG1_PATH_RESTART_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 5u)); // startup seq
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_OCC + 3u)); // startup serial
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC + 17u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RESTART_REPLACEMENTS));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PRIMARY_RELATION_INTERVENING,
      v6_field(fields, V6_RELATION_STATE));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RELATION_INTERVENING));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RELATION_GENERATION));
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_PATH_STARTUP_HT,
      v6_field(fields, V6_RELATION_PREV_PATH));
  TEST_ASSERT_EQUAL_UINT32(
      3u, v6_field(fields, V6_RELATION_PREV_SEQ));
  // ON a3 aggregation uses the same route.
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields,
                   V6_POST_AGG +
                       MUX_DIAG1_PATH_STARTUP_HT * 8u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields,
                   V6_POST_AGG +
                       MUX_DIAG1_PATH_RESTART_HT * 8u));

  // Serials 2,2,3,3: startup 2 / restart 2, first
  // records kept, no replacement yet.
  setup_diag();
  const uint32_t serials_a[4] = {2u, 2u, 3u, 3u};
  for (uint32_t i = 0u; i < 4u; i++) {
    input = make_input(100000u + i * 15552u, 260u);
    input.start_serial = serials_a[i];
    input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
    capture_only(&input, &result, 900u);
  }
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(
      2u, v5[4u + MUX_DIAG1_PATH_STARTUP_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      2u, v5[4u + MUX_DIAG1_PATH_RESTART_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      3u, v6_field(fields, V6_OCC + 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      3u, v6_field(fields, V6_OCC + 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RESTART_REPLACEMENTS));

  // Serials 2,2,3,3,4: startup 2 / restart 3, restart
  // slot serial 4, exactly one replacement.
  setup_diag();
  const uint32_t serials_b[5] = {2u, 2u, 3u, 3u, 4u};
  for (uint32_t i = 0u; i < 5u; i++) {
    input = make_input(100000u + i * 15552u, 260u);
    input.start_serial = serials_b[i];
    input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
    capture_only(&input, &result, 900u);
  }
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(
      2u, v5[4u + MUX_DIAG1_PATH_STARTUP_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      3u, v5[4u + MUX_DIAG1_PATH_RESTART_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_OCC + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      5u, v6_field(fields, V6_OCC + 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      4u, v6_field(fields, V6_OCC + 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RESTART_REPLACEMENTS));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields,
                   V6_POST_AGG +
                       MUX_DIAG1_PATH_STARTUP_HT * 8u));
  TEST_ASSERT_EQUAL_UINT32(
      3u, v6_field(fields,
                   V6_POST_AGG +
                       MUX_DIAG1_PATH_RESTART_HT * 8u));

  // First HT timing-invalid still fixes the startup
  // serial; serial rollover MAX,MAX,0,0,1 needs no
  // magnitude comparison.
  setup_diag();
  input = make_input(100000u, 260u);
  input.start_serial = SEQ_M;
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_adc_finish(&input, &result, input.entry_cycle - 1u,
                       100u);
  mux_diag1_post_a2_finish(input.entry_cycle + 1000u);
  const uint32_t serials_c[4] = {SEQ_M, 0u, 0u, 1u};
  for (uint32_t i = 0u; i < 4u; i++) {
    input = make_input(115552u + i * 15552u, 260u);
    input.start_serial = serials_c[i];
    input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
    capture_only(&input, &result, 900u);
  }
  mux_diag1_deferred_drain(NULL);
  fields = assemble_fields();
  v5 = &fields[MUX_DIAG1_F_V5_TAIL];
  TEST_ASSERT_EQUAL_UINT32(
      2u, v5[4u + MUX_DIAG1_PATH_STARTUP_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      3u, v5[4u + MUX_DIAG1_PATH_RESTART_HT * 6u]);
  TEST_ASSERT_EQUAL_UINT32(
      SEQ_M, v6_field(fields, V6_OCC + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_OCC + 1u)); // timing_valid
  TEST_ASSERT_EQUAL_UINT32(
      5u, v6_field(fields, V6_OCC + 17u + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_OCC + 17u + 3u));
  TEST_ASSERT_EQUAL_UINT32(
      1u, v6_field(fields, V6_RESTART_REPLACEMENTS));

  // RESET: the first HT after it is startup again and
  // the restart slot is unoccurred (path counts are
  // since-boot cumulative, occurrence slots are not).
  mux_diag1_note_reset();
  input = make_input(200000u, 260u);
  input.reset_id = 3u;
  input.start_serial = 2u;
  input.publish_outcome = MUX_DIAG1_OUTCOME_HELD;
  capture_only(&input, &result, 900u);
  mux_diag1_deferred_drain(NULL);
  assemble_reset_id = 3u;
  fields = assemble_fields();
  assemble_reset_id = 2u;
  TEST_ASSERT_TRUE(v6_present(fields, V6_OCC));
  TEST_ASSERT_EQUAL_UINT32(
      6u, v6_field(fields, V6_OCC + 5u));
  TEST_ASSERT_EQUAL_UINT32(
      2u, v6_field(fields, V6_OCC + 3u));
  TEST_ASSERT_FALSE(v6_present(fields, V6_OCC + 17u));
  TEST_ASSERT_EQUAL_UINT32(
      0u, v6_field(fields, V6_RESTART_REPLACEMENTS));
}

int main(void) {
  UNITY_BEGIN();
  RUN_TEST(test_overlap_table_synthetic);
  RUN_TEST(test_finalize_usb_in_t0_and_no_usb);
  RUN_TEST(test_finalize_boundaries);
  RUN_TEST(test_finalize_two_usb_t0_one_retry);
  RUN_TEST(test_finalize_dwt_wrap);
  RUN_TEST(test_ring_loss_is_unknown_not_no_usb);
  RUN_TEST(test_generation_breaks);
  RUN_TEST(test_c0_fallback_freezes_c1);
  RUN_TEST(test_usb_totals_causes_and_band);
  RUN_TEST(test_transitions_and_nvic_unexpected);
  RUN_TEST(test_evidence_firsts_not_overwritten);
  RUN_TEST(test_a01_p01_evidence_values);
  RUN_TEST(test_op8_freeze_and_op16_17);
  RUN_TEST(test_f1_handler_occupied_residuals);
  RUN_TEST(test_f1_read_during_publish);
  RUN_TEST(test_f2_inclusive_table_and_routes);
  RUN_TEST(test_f3_deadline_next_start_segments);
  RUN_TEST(test_f4_c1_config_snapshot);
  RUN_TEST(test_f5_nvic_cross_check);
  RUN_TEST(test_f5_priority_and_wkup);
  RUN_TEST(test_fix2_missing_u2_and_evidence_counts);
  RUN_TEST(test_fix3_a_prio_mismatch_no_usb);
  RUN_TEST(test_fix3_b_missing_u2_mixed_normal);
  RUN_TEST(test_fix3_residual_reason_extras);
  RUN_TEST(test_fix4_first_ht_deferred_multi_max);
  RUN_TEST(test_fix4_deferred_stopped_fault_cutoff_c0);
  RUN_TEST(test_fix4_queue_full_drop);
  RUN_TEST(test_fix4_pool_incomplete_unknown);
  RUN_TEST(test_fix4_reset_expires_queue_dedicated_survives);
  RUN_TEST(test_fix4_inclusive_period_boundaries);
  RUN_TEST(test_fix4_timing_invalid_queued_then_normal);
  RUN_TEST(test_fix4_timing_invalid_dedicated_ht_fault);
  RUN_TEST(test_fix4_queue_full_dropped_max_next_best);
  RUN_TEST(test_fix5_fast_no_1000_every);
  RUN_TEST(test_fix5_fast_no_1000_quarter);
  RUN_TEST(test_fix5_fast_no_sequence_and_usb_mix);
  RUN_TEST(test_fix5_fast_no_full_queue_and_reset_scope);
  RUN_TEST(test_fix5_fast_no_total_carry);
  RUN_TEST(test_fix5_queue_reuse_after_tail_publish);
  RUN_TEST(test_fix5_queue_inject_before_publish_drops);
  RUN_TEST(test_fix5_queue_reuse_usb_multiwrap_dedicated);
  RUN_TEST(test_fix5_queue_reset_op8_boundary);
  RUN_TEST(test_fix5_usb_rollover_basic);
  RUN_TEST(test_fix5_usb_rollover_sequence_16_and_over);
  RUN_TEST(test_fix5_usb_rollover_carryover_race_reset);
  RUN_TEST(test_fix6_usb_pos0_carryover);
  RUN_TEST(test_fix6_adc_rollover_close_and_order);
  RUN_TEST(test_fix6_path_event_records);
  RUN_TEST(test_fix6_valid_attempts_only);
  RUN_TEST(test_fix7_restart_intervening_rollover);
  RUN_TEST(test_fix7_relation_cases);
  RUN_TEST(test_fix7_path_validity);
  RUN_TEST(test_fix7_post_a2_records);
  RUN_TEST(test_fix8_restart_no_intervening_relation);
  RUN_TEST(test_fix8_ht_classification);
  return UNITY_END();
}
