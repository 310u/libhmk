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
} mux_diag1_usb_totals_t;

typedef struct {
  uint32_t type;
  uint32_t cycle;
  uint32_t ms;
  uint32_t valid_flags;
} mux_diag1_transition_t;

typedef struct {
  mux_diag1_usb_entry_t entry;
  uint32_t overlap_t0;
  uint32_t overlap_total;
} mux_diag1_evidence_usb_t;

typedef struct {
  // Writer sequence counters: usb_seq is touched only by the
  // USB handlers, adc_seq only by the ADC ISR finalize.  They
  // are deliberately separate (no shared non-nesting counter).
  volatile uint32_t usb_seq;
  volatile uint32_t adc_seq;

  // USB ring (USB writer, ADC + snapshot readers).
  mux_diag1_usb_entry_t ring[MUX_DIAG1_RING_ENTRIES];
  volatile uint32_t usb_next_seq;
  volatile uint32_t usb_latest_seq;
  mux_diag1_usb_totals_t usb_totals;
  mux_diag1_usb_totals_t usb_totals_c1;
  uint32_t usb_log_max_cycles;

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
  uint32_t c1_end_cycle;
  uint32_t c1_end_ms;
  bool c1_end_ms_valid;
  uint32_t c1_end_reason;

  // NVIC snapshot (main-loop writer, once).
  bool nvic_taken;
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
  uint32_t consumed_seq;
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
  mux_diag1_evidence_usb_t
      finalize_evidence[MUX_DIAG1_EVIDENCE_USB_MAX];

  // OP8-committed snapshot (main-loop writer/reader).
  uint32_t snapshot_fields[MUX_DIAG1_FIELDS];
  uint32_t snapshot_id;
  uint32_t snapshot_reset_id;
  bool snapshot_valid;
} mux_diag1_state_t;

static mux_diag1_state_t diag1;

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

uint32_t mux_diag1_build_segments(const mux_diag1_adc_input_t *input,
                                  mux_diag1_interval_t *intervals) {
  uint32_t count = 0u;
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

uint32_t mux_diag1_usb_publish(uint32_t irq_id, uint32_t entry_cycle,
                               uint32_t exit_cycle, uint32_t gintsts,
                               uint32_t gintmsk, bool gint_valid,
                               bool dma1_active, bool retto_base,
                               uint32_t ms_at_exit, bool ms_valid) {
  const uint32_t duration = exit_cycle - entry_cycle;
  const uint32_t pending = gint_valid ? (gintsts & gintmsk) : 0u;
  mux_diag1_usb_begin();
  const uint32_t seq = ++diag1.usb_next_seq;
  mux_diag1_usb_entry_t *entry =
      &diag1.ring[(seq - 1u) & (MUX_DIAG1_RING_ENTRIES - 1u)];
  // Unpublish the slot first, fill the payload, then release-
  // store the sequence last: a reader that sees this seq sees
  // the complete payload, and a reader racing an overwrite
  // sees the sequence change.
  __atomic_store_n((uint32_t *)&entry->seq, 0u, __ATOMIC_RELEASE);
  entry->irq_id = irq_id;
  entry->entry_cycle = entry_cycle;
  entry->exit_cycle = exit_cycle;
  entry->gintsts = gint_valid ? gintsts : 0u;
  entry->gintmsk = gint_valid ? gintmsk : 0u;
  entry->pending = pending;
  entry->flags = (gint_valid ? MUX_DIAG1_USB_FLAG_GINT_VALID : 0u) |
                 (dma1_active ? MUX_DIAG1_USB_FLAG_DMA1_ACTIVE : 0u) |
                 (retto_base ? MUX_DIAG1_USB_FLAG_RETTO_BASE : 0u) |
                 (ms_valid ? MUX_DIAG1_USB_FLAG_MS_VALID : 0u);
  entry->ms_at_exit = ms_at_exit;
  mux_diag1_usb_totals_add(&diag1.usb_totals, seq, irq_id, entry_cycle,
                           duration, gintsts, pending, gint_valid,
                           dma1_active, retto_base, ms_at_exit);
  if (diag1.c1_active) {
    mux_diag1_usb_totals_add(&diag1.usb_totals_c1, seq, irq_id,
                             entry_cycle, duration, gintsts, pending,
                             gint_valid, dma1_active, retto_base,
                             ms_at_exit);
  }
  __atomic_store_n((uint32_t *)&entry->seq, seq, __ATOMIC_RELEASE);
  diag1.usb_latest_seq = seq;
  mux_diag1_usb_end();
  return seq;
}

void mux_diag1_usb_note_log_cycles(uint32_t cycles) {
  mux_diag1_usb_begin();
  if (cycles > diag1.usb_log_max_cycles) {
    diag1.usb_log_max_cycles = cycles;
  }
  mux_diag1_usb_end();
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
                             uint32_t start_serial) {
  (void)start_serial;
  if (diag1.c1_start_count == 0u) {
    diag1.c1_start_cycle = cycle;
    diag1.c1_start_ms = ms;
    diag1.c1_start_ms_valid = ms_valid;
  }
  diag1.c1_start_count++;
  diag1.c1_active = true;
  // Arm the consumed sequence: USB history from before this
  // C1 run is never attributed to its first ISR.  A serial
  // change is still classified unknown at the first finalize
  // (generation break), so this arming cannot fabricate a
  // no-USB verdict.
  diag1.consumed_seq = diag1.usb_latest_seq;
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
  diag1.crm_ahben1 = snapshot->crm_ahben1;
  diag1.crm_apb2en = snapshot->crm_apb2en;
}

bool mux_diag1_nvic_snapshot_taken(void) { return diag1.nvic_taken; }

void mux_diag1_note_reset(void) {
  diag1.snapshot_valid = false;
  diag1.snapshot_id = 0u;
  diag1.generation_break_pending = true;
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
};

static void mux_diag1_fill_evidence(
    uint32_t kind, const mux_diag1_adc_input_t *input,
    const mux_diag1_adc_result_t *result,
    const mux_diag1_evidence_usb_t *usb_events, uint32_t usb_stored) {
  uint32_t *block = diag1.evidence[kind];
  memset(block, 0, sizeof(diag1.evidence[kind]));
  uint32_t mask0 = 0u;
  uint32_t mask1 = 0u;
#define EV_SET(index, value)                                                   \
  do {                                                                         \
    block[index] = (value);                                                    \
    if ((index) < 32u) {                                                       \
      mask0 |= 1u << ((index) & 31u);                                                  \
    } else {                                                                   \
      mask1 |= 1u << (((index) - 32u) & 31u);                                          \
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
  block[EV_VALID_MASK_0] = mask0 | (1u << (EV_VALID_MASK_0 & 31u));
  block[EV_VALID_MASK_1] = mask1 | (1u << (EV_VALID_MASK_1 - 32u));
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
  }
  diag1.evidence_valid[kind] = true;
  diag1.evidence_t0[kind] = result->t0_cycles;
}

void mux_diag1_adc_finalize(const mux_diag1_adc_input_t *input,
                            mux_diag1_adc_result_t *result) {
  memset(result, 0, sizeof(*result));
  result->usb_class = MUX_DIAG1_USB_CLASS_UNKNOWN;
  result->t0_cycles = input->first_t0_cycle - input->entry_cycle;
  // After C0 fallback / both-stopped, C1 aggregates and
  // evidence stay frozen: diagnostic USB traffic must not
  // move C1 maxima or first evidence.
  if (!diag1.c1_active && diag1.c1_end_count > 0u &&
      diag1.c1_end_count >= diag1.c1_start_count) {
    return;
  }
  mux_diag1_adc_begin();
  diag1.adc_isr_count++;
  result->adc_seq = diag1.adc_isr_count;
  const uint32_t exit_rel = input->exit_cycle - input->entry_cycle;
  bool unknown = false;
  uint32_t missing = 0u;
  if (exit_rel >= 0x80000000u || result->t0_cycles >= 0x80000000u) {
    unknown = true; // span beyond half a DWT wrap
  }
  if ((diag1.nvic_unexpected_mask &
       MUX_DIAG1_NVIC_UNEXPECTED_USB_PRIO_MISMATCH) != 0u) {
    unknown = true; // ring single-writer premise broken
  }
  const bool generation_mismatch =
      diag1.generation_break_pending ||
      (diag1.adc_started &&
       (input->start_serial != diag1.last_start_serial ||
        input->reset_id != diag1.last_reset_id));
  result->generation_mismatch = generation_mismatch;
  diag1.generation_break_pending = false;

  mux_diag1_interval_t *segments = diag1.finalize_segments;
  const uint32_t segment_count =
      mux_diag1_build_segments(input, segments);
  mux_diag1_interval_t *usb_intervals = diag1.finalize_usb;
  mux_diag1_evidence_usb_t *evidence_usb = diag1.finalize_evidence;
  uint32_t evidence_stored = 0u;
  // cppcheck-suppress variableScope ; used in the else branch
  uint32_t usb_interval_count = 0u;
  mux_diag1_overlap_result_t overlap;
  memset(&overlap, 0, sizeof(overlap));

  const uint32_t latest = diag1.usb_latest_seq;
  if (generation_mismatch) {
    unknown = true;
    diag1.generation_mismatch_count++;
    // History from the previous generation is not attributed.
    diag1.consumed_seq = latest;
  } else {
    uint32_t first_seq = diag1.consumed_seq + 1u;
    if (latest >= first_seq &&
        latest - diag1.consumed_seq > MUX_DIAG1_RING_ENTRIES) {
      const uint32_t lost =
          (latest - diag1.consumed_seq) - MUX_DIAG1_RING_ENTRIES;
      missing += lost;
      diag1.ring_overwrite_count += lost;
      unknown = true;
      first_seq = latest - MUX_DIAG1_RING_ENTRIES + 1u;
    }
    for (uint32_t seq = first_seq; seq <= latest; seq++) {
      const mux_diag1_usb_entry_t *slot =
          &diag1.ring[(seq - 1u) & (MUX_DIAG1_RING_ENTRIES - 1u)];
      const uint32_t seq_before =
          __atomic_load_n((uint32_t *)&slot->seq, __ATOMIC_ACQUIRE);
      mux_diag1_usb_entry_t entry;
      entry.seq = seq_before;
      entry.irq_id = slot->irq_id;
      entry.entry_cycle = slot->entry_cycle;
      entry.exit_cycle = slot->exit_cycle;
      entry.gintsts = slot->gintsts;
      entry.gintmsk = slot->gintmsk;
      entry.pending = slot->pending;
      entry.flags = slot->flags;
      entry.ms_at_exit = slot->ms_at_exit;
      const uint32_t seq_after =
          __atomic_load_n((uint32_t *)&slot->seq, __ATOMIC_ACQUIRE);
      if (seq_before != seq || seq_after != seq) {
        // Missing is never treated as zero / no-USB.
        missing++;
        unknown = true;
        if (seq_after != seq_before) {
          diag1.read_race_count++;
        } else if (seq_before > seq) {
          diag1.ring_overwrite_count++;
        } else {
          diag1.incomplete_event_count++;
        }
        continue;
      }
      const uint32_t duration = entry.exit_cycle - entry.entry_cycle;
      if (duration >= 0x80000000u) {
        missing++;
        unknown = true;
        diag1.incomplete_event_count++;
        continue;
      }
      const int32_t rel_start =
          (int32_t)(entry.entry_cycle - input->entry_cycle);
      const int32_t rel_end =
          (int32_t)(entry.exit_cycle - input->entry_cycle);
      if (rel_end <= 0 || rel_start >= (int32_t)exit_rel) {
        continue; // entirely outside this ISR window
      }
      if (usb_interval_count < MUX_DIAG1_RING_ENTRIES) {
        usb_intervals[usb_interval_count].start = rel_start;
        usb_intervals[usb_interval_count].end = rel_end;
        usb_intervals[usb_interval_count].segment = 0u;
        usb_interval_count++;
      }
      if (evidence_stored < MUX_DIAG1_EVIDENCE_USB_MAX) {
        // Per-event overlaps from the same segment function.
        mux_diag1_interval_t one = {rel_start, rel_end, 0u};
        mux_diag1_overlap_result_t one_result;
        mux_diag1_overlap(segments, segment_count, &one, 1u,
                          (int32_t)exit_rel, &one_result);
        evidence_usb[evidence_stored].entry = entry;
        evidence_usb[evidence_stored].overlap_t0 =
            one_result.segment_overlap_cycles[MUX_DIAG1_SEG_T0];
        evidence_usb[evidence_stored].overlap_total =
            one_result.total_overlap_cycles;
        evidence_stored++;
      }
    }
    diag1.consumed_seq = latest;
    mux_diag1_overlap(segments, segment_count, usb_intervals,
                      usb_interval_count, (int32_t)exit_rel, &overlap);
  }

  result->missing_count = missing;
  result->usb_event_count = overlap.total_event_count;
  result->t0_overlap_cycles =
      overlap.segment_overlap_cycles[MUX_DIAG1_SEG_T0];
  result->total_overlap_cycles = overlap.total_overlap_cycles;
  result->unclassified_cycles = overlap.unclassified_cycles;
  if (unknown) {
    result->usb_class = MUX_DIAG1_USB_CLASS_UNKNOWN;
    diag1.adc_isr_unknown++;
    diag1.missing_event_count += missing;
  } else if (overlap.segment_has_usb[MUX_DIAG1_SEG_T0]) {
    result->usb_class = MUX_DIAG1_USB_CLASS_YES;
  } else {
    result->usb_class = MUX_DIAG1_USB_CLASS_NO;
  }
  if (overlap.total_event_count > 0u) {
    diag1.adc_isr_with_usb++;
    diag1.usb_events_overlapping += overlap.total_event_count;
  }
  // Overlap aggregates only from complete-history ISRs: an
  // unknown ISR's observed overlap is a lower bound and must
  // not silently undercount as if complete.
  if (!unknown) {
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
  if (result->t0_cycles > MUX_DIAG1_T0_OVER_CYCLES) {
    diag1.t0_group_over[group]++;
    diag1.t0_over_count++;
    if (!diag1.evidence_valid[MUX_DIAG1_EVIDENCE_FIRST_T0_OVER]) {
      mux_diag1_fill_evidence(MUX_DIAG1_EVIDENCE_FIRST_T0_OVER, input,
                              result, evidence_usb, evidence_stored);
    }
  }
  if (!diag1.evidence_valid[MUX_DIAG1_EVIDENCE_MAX_T0] ||
      result->t0_cycles > diag1.evidence_t0[MUX_DIAG1_EVIDENCE_MAX_T0]) {
    mux_diag1_fill_evidence(MUX_DIAG1_EVIDENCE_MAX_T0, input, result,
                            evidence_usb, evidence_stored);
  }
  if (result->usb_class == MUX_DIAG1_USB_CLASS_NO &&
      (!diag1.evidence_valid[MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB] ||
       result->t0_cycles >
           diag1.evidence_t0[MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB])) {
    mux_diag1_fill_evidence(MUX_DIAG1_EVIDENCE_MAX_T0_NO_USB, input,
                            result, evidence_usb, evidence_stored);
  }
  const bool outcome_fault =
      input->publish_outcome == MUX_DIAG1_OUTCOME_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_GUARD_FAULT ||
      input->publish_outcome == MUX_DIAG1_OUTCOME_COMMIT_FAIL;
  if (outcome_fault &&
      !diag1.evidence_valid[MUX_DIAG1_EVIDENCE_FIRST_FAULT]) {
    mux_diag1_fill_evidence(MUX_DIAG1_EVIDENCE_FIRST_FAULT, input, result,
                            evidence_usb, evidence_stored);
  }
  const bool deadline_fail =
      input->early_action == MUX_DMA_EARLY_DEADLINE_BEFORE_START ||
      (input->early_cause_bits & MUX_DMA_EARLY_BIT_TIME_LIMIT) != 0u;
  if (deadline_fail &&
      !diag1.evidence_valid
           [MUX_DIAG1_EVIDENCE_FIRST_RETRY_DEADLINE_FAIL]) {
    mux_diag1_fill_evidence(
        MUX_DIAG1_EVIDENCE_FIRST_RETRY_DEADLINE_FAIL, input, result,
        evidence_usb, evidence_stored);
  }
  diag1.adc_started = true;
  diag1.last_start_serial = input->start_serial;
  diag1.last_reset_id = input->reset_id;
  diag1.last_adc_exit_cycle = input->exit_cycle;
  diag1.last_adc_uptime_ms = input->uptime_ms;
  diag1.last_adc_uptime_valid = input->uptime_valid;
  mux_diag1_adc_end();
}

void mux_diag1_adc_note_finalize_cycles(uint32_t cycles) {
  mux_diag1_adc_begin();
  diag1.adc_finalize_last_cycles = cycles;
  diag1.adc_finalize_measured = true;
  if (cycles > diag1.adc_finalize_max_cycles) {
    diag1.adc_finalize_max_cycles = cycles;
  }
  mux_diag1_adc_end();
}

// ---------------------------------------------------------------------------
// OP8 freeze assembly + OP16/OP17
// ---------------------------------------------------------------------------

bool mux_diag1_snapshot_seqs(uint32_t *adc_seq, uint32_t *usb_seq) {
  *adc_seq = __atomic_load_n((uint32_t *)&diag1.adc_seq, __ATOMIC_ACQUIRE);
  *usb_seq = __atomic_load_n((uint32_t *)&diag1.usb_seq, __ATOMIC_ACQUIRE);
  return ((*adc_seq & 1u) == 0u) && ((*usb_seq & 1u) == 0u);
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
  if (diag1.adc_isr_count > 0u) {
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
    D1_SET(diag1.t0_group_count[group]);
    D1_SET64(diag1.t0_group_total[group]);
    if (diag1.t0_group_count[group] > 0u) {
      D1_SET(diag1.t0_group_max[group]);
    } else {
      D1_SKIP();
    }
    D1_SET(diag1.t0_group_over[group]);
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
  D1_SET(diag1.usb_latest_seq);
  D1_SET(diag1.consumed_seq);
  for (uint32_t kind = 0u; kind < MUX_DIAG1_EVIDENCE_COUNT; kind++) {
    if (!diag1.evidence_valid[kind]) {
      index += MUX_DIAG1_EVIDENCE_BLOCK_FIELDS;
      continue;
    }
    const uint32_t *block = diag1.evidence[kind];
    const uint32_t total_count = block[EV_TOTAL_COUNT] < 3u
                                     ? block[EV_TOTAL_COUNT]
                                     : 3u;
    const uint32_t usb_stored =
        block[EV_USB_EVENT_COUNT] > block[EV_USB_OMITTED]
            ? block[EV_USB_EVENT_COUNT] - block[EV_USB_OMITTED]
            : 0u;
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
#undef D1_SET64
#undef D1_SKIP
#undef D1_SET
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
void mux_diag1_test_reset(void) { memset(&diag1, 0, sizeof(diag1)); }
void mux_diag1_test_ring_clear_seq(uint32_t seq) {
  diag1.ring[(seq - 1u) & (MUX_DIAG1_RING_ENTRIES - 1u)].seq = 0u;
}
void mux_diag1_test_ring_bump_started(uint32_t count) {
  diag1.usb_next_seq += count;
  diag1.usb_latest_seq += count;
}
void mux_diag1_test_set_usb_seq_odd(bool odd) {
  diag1.usb_seq = odd ? 1u : 0u;
}
uint32_t mux_diag1_test_latest_seq(void) { return diag1.usb_latest_seq; }
uint32_t mux_diag1_test_consumed_seq(void) { return diag1.consumed_seq; }
#endif

#endif // HMK_MUX_DMA_USB_DIAG
