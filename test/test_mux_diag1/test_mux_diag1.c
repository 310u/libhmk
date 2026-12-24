// Unit B1.3-Diag1 (D01) USB-correlation tests.  Mock USB
// history is published through the real ring writer and
// correlated through the same segment/overlap function the
// ADC ISR uses; no final-counter assignment shortcuts.
#include <string.h>
#include <unity.h>

#include "mux_diag1.h"
#include "mux_dma.h"

static void setup_diag(void) {
  mux_diag1_test_reset();
  mux_diag1_board_init(true, 0x20000000u, 0u, 0u);
  mux_diag1_note_c1_start(0u, 0u, true, 2u);
  const mux_diag1_nvic_snapshot_t snapshot = {
      .prigroup = 3u,
      .prio_otghs = 0u,
      .prio_wkup = 0u,
      .prio_dma1_ch1 = 1u,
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

static void publish_usb(uint32_t entry, uint32_t exit_cycle,
                        uint32_t pending) {
  mux_diag1_usb_publish(MUX_DIAG1_IRQ_OTGHS, entry, exit_cycle, pending,
                        0xFFFFFFFFu, true, true, false, 100u, true);
}

static uint32_t fields_buf[MUX_DIAG1_FIELDS];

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
  mux_diag1_assemble(7u, 2u, 2u, &config);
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
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_YES, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1698u, result.t0_overlap_cycles);
  TEST_ASSERT_EQUAL_UINT32(339u,
                           result.t0_cycles - result.t0_overlap_cycles);

  setup_diag();
  input = make_input(100000u, 2037u);
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(0u, result.usb_event_count);

  // Pre-entry start still overlapping T0 (signed relative).
  setup_diag();
  publish_usb(99500u, 100500u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(100000u, 1000u);
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_TRUE(result.missing_count >= 4u);
  const uint32_t *fields = assemble_fields();
  // t0 groups: usb, no_usb, unknown (5 fields each).
  TEST_ASSERT_EQUAL_UINT32(0u, fields[MUX_DIAG1_F_T0_USB_COUNT + 5u]);
  TEST_ASSERT_EQUAL_UINT32(1u, fields[MUX_DIAG1_F_T0_USB_COUNT + 10u]);

  // Incomplete (mid-write) entry.
  setup_diag();
  const uint32_t seq =
      mux_diag1_usb_publish(MUX_DIAG1_IRQ_OTGHS, 100100u, 100500u,
                            MUX_DIAG1_GINT_RXFLVL, 0xFFFFFFFFu, true,
                            true, false, 100u, true);
  mux_diag1_test_ring_clear_seq(seq);
  input = make_input(100000u, 1000u);
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_EQUAL_UINT32(1u, result.missing_count);
}

static void test_generation_breaks(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 500u);
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_NO, result.usb_class);
  // Diagnostic RESET: next ISR unknown, history not adopted.
  mux_diag1_note_reset();
  publish_usb(200100u, 200900u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 1000u);
  input.reset_id = 3u;
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
  TEST_ASSERT_TRUE(result.generation_mismatch);
  TEST_ASSERT_EQUAL_UINT32(0u, result.t0_overlap_cycles);

  // Start-serial change likewise.
  setup_diag();
  input = make_input(100000u, 500u);
  mux_diag1_adc_finalize(&input, &result);
  input = make_input(200000u, 500u);
  input.start_serial = 3u;
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
}

static void test_c0_fallback_freezes_c1(void) {
  mux_diag1_adc_result_t result;
  publish_usb(100100u, 100500u, MUX_DIAG1_GINT_RXFLVL);
  mux_diag1_adc_input_t input = make_input(100000u, 1000u);
  mux_diag1_adc_finalize(&input, &result);
  mux_diag1_note_c1_end(110000u, 110u, true,
                        MUX_DIAG1_END_FALLBACK_C0);
  // Diagnostic USB traffic after fallback must not move C1
  // aggregates/evidence; overall totals keep counting.
  publish_usb(200100u, 201900u, MUX_DIAG1_GINT_RXFLVL);
  input = make_input(200000u, 3000u);
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_usb_publish(MUX_DIAG1_IRQ_OTGHS_WKUP, 40000u, 40100u, 0u,
                        0u, false, false, true, 100u, true);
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
  mux_diag1_note_c1_start(6000u, 60u, true, 2u);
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
  mux_diag1_adc_finalize(&input, &result);
  TEST_ASSERT_EQUAL_UINT32(MUX_DIAG1_USB_CLASS_UNKNOWN,
                           result.usb_class);
}

static void test_evidence_firsts_not_overwritten(void) {
  mux_diag1_adc_result_t result;
  mux_diag1_adc_input_t input = make_input(100000u, 500u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_FAULT;
  input.first_fault_relation = MUX_DIAG1_FIRST_FAULT_THIS;
  mux_diag1_adc_finalize(&input, &result);
  input = make_input(200000u, 2500u);
  input.publish_outcome = MUX_DIAG1_OUTCOME_GUARD_FAULT;
  input.early_action = MUX_DMA_EARLY_DEADLINE_BEFORE_START;
  mux_diag1_adc_finalize(&input, &result);
  input = make_input(300000u, 2600u);
  input.early_cause_bits = MUX_DMA_EARLY_BIT_TIME_LIMIT;
  mux_diag1_adc_finalize(&input, &result);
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
  mux_diag1_adc_finalize(&input, &result);
  const uint32_t *fields = assemble_fields();
  const uint32_t *ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(112u, ev[16]); // boundary TC
  TEST_ASSERT_EQUAL_UINT32(105u, ev[39 + 2u]);  // attempt0 adc
  TEST_ASSERT_EQUAL_UINT32(8u, ev[39 + 4u]);    // gpio
  TEST_ASSERT_EQUAL_UINT32(1835u, ev[39 + 8u]); // cnt_after
  TEST_ASSERT_EQUAL_UINT32(1u, ev[39 + 11u]);   // tail_valid
  TEST_ASSERT_EQUAL_UINT32(
      MUX_DIAG1_ATTEMPT_VALID_ADC | MUX_DIAG1_ATTEMPT_VALID_GPIO |
          MUX_DIAG1_ATTEMPT_VALID_CNT |
          MUX_DIAG1_ATTEMPT_VALID_TAIL |
          MUX_DIAG1_ATTEMPT_VALID_PHASE,
      ev[39 + 16u]);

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
  mux_diag1_adc_finalize(&input, &result);
  fields = assemble_fields();
  ev = &fields[MUX_DIAG1_F_MAX_T0_VALID];
  TEST_ASSERT_EQUAL_UINT32(56u, ev[16]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[17]); // legacy_count
  TEST_ASSERT_EQUAL_UINT32(3u, ev[18]); // total_count
  TEST_ASSERT_EQUAL_UINT32(49u, ev[39 + 2u]);
  TEST_ASSERT_EQUAL_UINT32(7u, ev[39 + 4u]);
  TEST_ASSERT_EQUAL_UINT32(1u, ev[39 + 6u]); // odt
  TEST_ASSERT_EQUAL_UINT32(69u, ev[39 + 8u]);
  TEST_ASSERT_EQUAL_UINT32(543u, ev[39 + 17u + 8u]);
  TEST_ASSERT_EQUAL_UINT32(885u, ev[39 + 34u + 8u]);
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
  mux_diag1_adc_finalize(&input, &result);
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
  return UNITY_END();
}
