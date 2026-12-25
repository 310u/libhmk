# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix3 u2・a2以後処理の逆アセンブル評価

2026-12-25　AT32F405RCT7・D01（`mochiko40he_matrix_16k_hw_dma_mux_diag1`）
Fix3 実装指示書 §3 に対する報告書。実ELFの静的命令数評価であり、実時間は未測定。

## 1. 比較条件（3版同一）

| 項目 | Fix1 | Fix2 | Fix3 |
|---|---|---|---|
| 版・SHA | `5a5f3c0f5a5a01889f29b41fd71c9fedf8db459d` | `f5d6408782eee3b6c62026b408d33ebba826d966` | `f5d6408` + 未コミット差分（5ファイル +660/−48、diff SHA-256 `7246fbbe…a9a7`。本報告書は含まない） |
| 作業ツリー | 独立クリーンクローン | 独立クリーンクローン | 実装ツリー（未コミット） |
| PlatformIO / GCC / binutils | Core 6.2.0 / arm-none-eabi-gcc 7.2.1 (7-2017-q4) / objdump 2.29.51.20171128 | 同左 | 同左 |
| 最適化 | `-Os -ffunction-sections -fdata-sections -mthumb -mcpu=cortex-m4 -fstack-usage`、リンク `-Os -Wl,--gc-sections,--relax` | 同左（mux_diag1/analog/board のコンパイル行がバイト一致を検証） | 同左 |
| LTO | なし | なし | なし |
| 定義 | 60件（`HMK_MUX_DMA_USB_DIAG=1`、`HMK_ADC_MUX_TIMER_DMA=1`、`HMK_ADC_HW_TRIGGER=1`、`HMK_ADC_DMA_FAST=1`、`BOARD_USB_HS`、`CFG_TUSB_MCU=OPT_MCU_AT32F402_405`、`AT32F405RCT7`、`F_CPU=216000000L` 等） | 同一集合 | 同一集合 |
| 手順 | `LIBHMK_STACK_USAGE=1 python3 setup.py -k mochiko40he` → `pio run -e mochiko40he_matrix_16k_hw_dma_mux_diag1 -v` | 同左 | 同左 |
| ELF SHA-256 | `6f24ec1e9fc805b6820ecef4a952cf72be9d1e1b22367eb48d71b4e081b27fc3` | `fc3a471b159e68102c296a8f77a6d46bf53e5840e1b6fb8f43580d386fda766a` | `955e5cc18bbdb199852851167ec15aad5443358618c0c36fa08604286b48bddb` |
| size text/data/bss | 120,888 / 404 / 63,192 | 121,112 / 404 / 63,392 | 121,120 / 404 / 63,392 |
| firmware.bin | 121,308 B | 121,532 B | 121,540 B |
| メモリ予算 | Flash headroom 3,932 B（下限32,768 B未満でERROR）、RAM used 62,052/102,908 | headroom 3,508 B（ERROR）、RAM 62,252 | headroom 3,500 B（ERROR）、RAM 62,252 |

- Fix2−Fix1: text +224 B、BSS/RAM +200 B。Fix3−Fix2: text +8 B（`mux_diag1_adc_finalize` +4 B 等）、RAM不変。
  予算ERRORは3版とも診断専用ビルドの既存状態で、通常ビルドの失敗ではない。
  なお予算スクリプトの flash 指標はセクションをLMA基準で合算するため `.bss` を含む。
- ELF・全逆アセンブル・ビルド生成物はコミットしない（評価出力は作業ツリー外に保存）。

## 2. 数え方と境界の特定

- ベクタから実ハンドラを確認した。DMA1_CH1（ベクタ `0x0800006c`）→ `DMA1_Channel1_IRQHandler`
  `0x08005d6c`（`analog_mux_dma_isr` はinline、`analog_mux_isr_exit` は別関数 `0x080044d0`）。
  OTGHS_WKUP（`0x08000170`）→ `0x08007242`、OTGHS（`0x08000174`）→ `0x08007236`、いずれも
  `board_diag1_usb_irq` `0x08006f7c` へ末尾分岐する。
- u2・a2 とも DWT CYCCNT 読出しは `board_cycle_count` 内の同一命令
  `0x08006f72: ldr r0, [r3, #4]`（r3 = `0xe0001000`）。u2呼出しは
  `mux_diag1_usb_publish` 内の間接 `blx`（Fix1 `0x0800bd7c`、Fix2/Fix3 `0x0800bdac`）、
  a2呼出しは `analog_mux_isr_exit` 内の `bl`（Fix1 `0x0800451c`、Fix2/Fix3 `0x08004520`）。
- 例外復帰開始命令は USB `0x08006fe4`、ADC `0x0800671e`（いずれも `ldmia … pc`）。
  読出し命令の次の命令から復帰開始命令を含むところまでを数え、時計関数からの復帰、
  呼出先内部、バリア、レジスタ復元を含む。ハードウェアの例外入口・復帰動作は除く。
- 命令数は「通過命令数」（IT命令と述語off命令を含む）。最大値storeが実際に効くかは別記する。
  命令数とバイト数は区別し、分岐の両側を同時に加えない。命令数からcyclesは断定しない。
- 前提条件: USBは `clock_fn != NULL`、log/occupied とも `< 2^31`（集計実行）、
  ldrex/strex の release increment が1回で成功。HS/WKUPはu2後コードが同一
  （差はu2前の totals 加算のみ）だが、行は分けて記録する。
  ADCは timing 有効、inclusive非最大、周期超過なし、証跡loop 5回
  （一致block 64命令、clear 8命令、内側loop 3×14命令、一致1件あたり +56命令）。
  k = 当該ISRが埋めて adc_seq と一致する証跡block数。

## 3. 経路別表（1経路・1版につき1行）

| 版・SHA | IRQ・経路 | u2/a2読出しアドレス | 復帰アドレス | 呼出先・反復条件 | 命令数または範囲 | 前版との差と理由 |
|---|---|---|---|---|---|---|
| Fix1 `5a5f3c0` | HS・C1通常 | `0x08006f72`（blx `0x0800bd7c`） | `0x08006fe4` | calleeなし（occupied加算inline）、strex 1回 | 84 | 基準 |
| Fix1 `5a5f3c0` | HS・C1最大値更新 | `0x08006f72`（blx `0x0800bd7c`） | `0x08006fe4` | 同上、述語付き最大値store 5件が有効 | 84（有効store +5） | 基準 |
| Fix1 `5a5f3c0` | HS・C1無効 | `0x08006f72`（blx `0x0800bd7c`） | `0x08006fe4` | calleeなし、strex 1回 | 62 | 基準 |
| Fix1 `5a5f3c0` | WKUP・C1通常 | `0x08006f72`（blx `0x0800bd7c`） | `0x08006fe4` | HSと同一コード | 84 | 基準 |
| Fix1 `5a5f3c0` | WKUP・C1最大値更新 | `0x08006f72`（blx `0x0800bd7c`） | `0x08006fe4` | 同上、述語付きstore 5件有効 | 84（有効store +5） | 基準 |
| Fix1 `5a5f3c0` | WKUP・C1無効 | `0x08006f72`（blx `0x0800bd7c`） | `0x08006fe4` | HSと同一コード | 62 | 基準 |
| Fix2 `f5d6408` | HS・C1通常 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | calleeなし（occupied加算inline）、strex 1回 | 71 | −13。flags/C1 totals選択をu2前へ前倒し＋割付け変化（C1有効時は診断部総量不変＝境界移動、§4） |
| Fix2 `f5d6408` | HS・C1最大値更新 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | 同上、述語付き最大値store 5件が有効 | 71（有効store +5） | −13（同上） |
| Fix2 `f5d6408` | HS・C1無効 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | calleeなし、strex 1回 | 54 | −8（前倒し分は常時実行のため診断部総量は+5、§4） |
| Fix2 `f5d6408` | WKUP・C1通常 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | HSと同一コード | 71 | −13（同上） |
| Fix2 `f5d6408` | WKUP・C1最大値更新 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | 同上、述語付きstore 5件有効 | 71（有効store +5） | −13（同上） |
| Fix2 `f5d6408` | WKUP・C1無効 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | HSと同一コード | 54 | −8（同上） |
| Fix3 `f5d6408`+差分 | HS・C1通常 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | calleeなし、strex 1回 | 71 | 0。publish/board関数はFix2と命令列同一（アドレス・サイズも同一） |
| Fix3 `f5d6408`+差分 | HS・C1最大値更新 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | 同上、述語付きstore 5件有効 | 71（有効store +5） | 0（同上） |
| Fix3 `f5d6408`+差分 | HS・C1無効 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | calleeなし、strex 1回 | 54 | 0（同上） |
| Fix3 `f5d6408`+差分 | WKUP・C1通常 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | HSと同一コード | 71 | 0（同上） |
| Fix3 `f5d6408`+差分 | WKUP・C1最大値更新 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | 同上、述語付きstore 5件有効 | 71（有効store +5） | 0（同上） |
| Fix3 `f5d6408`+差分 | WKUP・C1無効 | `0x08006f72`（blx `0x0800bdac`） | `0x08006fe4` | HSと同一コード | 54 | 0（同上） |
| Fix1 `5a5f3c0` | ADC・正常公開 | `0x08006f72`（bl `0x0800451c`） | `0x0800671e` | finish+route_for(11)+over_period(5)、証跡loop 5回 k=0、strex 1回、呼出元tail 11 | 168 | 基準 |
| Fix1 `5a5f3c0` | ADC・保留（HT hold） | `0x08006f72`（bl `0x0800451c`） | `0x0800671e` | finish+route_for(6)+over_period(5)、k=0、tail 5 | 157 | 基準 |
| Fix1 `5a5f3c0` | ADC・再試行後公開 | `0x08006f72`（bl `0x0800451c`） | `0x0800671e` | finish+route_for(11)+over_period(5)、retry集計、k=0、tail 11 | 177 | 基準 |
| Fix1 `5a5f3c0` | ADC・初回故障 | `0x08006f72`（bl `0x0800451c`） | `0x0800671e` | finish+route_for(10)+over_period(5)、k=1、tail 2 | 207 | 基準 |
| Fix1 `5a5f3c0` | ADC・証跡複数更新 k=2 | `0x08006f72`（bl `0x0800451c`） | `0x0800671e` | 正常公開+k=2（一致block 64×2、clear 8×3、内側loop 3×14） | 280 | 基準 |
| Fix2 `f5d6408` | ADC・正常公開 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、証跡loop 5回 k=0、strex 1回、tail 11 | 148 | −20。route/retry判定をfinalize（a2前・inclusive内）へ前倒し、pending flag clearもa2前へ（−2）。ISR総量削減とは未確定（§4） |
| Fix2 `f5d6408` | ADC・保留（HT hold） | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、k=0、tail 5 | 142 | −15（同上） |
| Fix2 `f5d6408` | ADC・再試行後公開 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、retry集計、k=0、tail 11 | 157 | −20（同上） |
| Fix2 `f5d6408` | ADC・初回故障 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、k=1、tail 2 | 188 | −19（同上） |
| Fix2 `f5d6408` | ADC・証跡複数更新 k=2 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | 正常公開+k=2（一致block 64×2、clear 8×3、内側loop 3×14） | 260 | −20（同上） |
| Fix3 `f5d6408`+差分 | ADC・正常公開 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、証跡loop 5回 k=0、strex 1回、tail 11 | 148 | 0。finish/isr_exit/ハンドラはFix2と命令列同一（呼出し先アドレスのみ+4 B移動） |
| Fix3 `f5d6408`+差分 | ADC・保留（HT hold） | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、k=0、tail 5 | 142 | 0（同上） |
| Fix3 `f5d6408`+差分 | ADC・再試行後公開 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、retry集計、k=0、tail 11 | 157 | 0（同上） |
| Fix3 `f5d6408`+差分 | ADC・初回故障 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | finish+over_period(5)、k=1、tail 2 | 188 | 0（同上） |
| Fix3 `f5d6408`+差分 | ADC・証跡複数更新 k=2 | `0x08006f72`（bl `0x08004520`） | `0x0800671e` | 正常公開+k=2（一致block 64×2、clear 8×3、内側loop 3×14） | 260 | 0（同上） |

区間内訳（通過命令数 / バイト数）:

- USB u2後 Fix1 C1有効: `bx lr` 1 + publish 81 + board tail 2 = 84 / 252 B。
  C1無効は22命令を飛ばして 62 / 184 B。
  Fix2/Fix3 C1有効: 1 + 68 + 2 = 71 / 198 B。C1無効: 54 / 154 B。
- ADC a2後 = `bx lr` 1 + isr_exit（finish外、Fix1 10、Fix2/Fix3 8）+ finish
  （正常/保留/再試行/故障/k=2: Fix1 146/141/155/194/258、Fix2/Fix3 128/128/137/177/240）
  + ハンドラtail（11/5/11/2/11）。

変種・上下限（他は基準条件）:

- USB log が `2^31` 以上（集計を飛ばす）: Fix1 26、Fix2/Fix3 23命令。
  `clock_fn == NULL` ではu2自体を採らない（u2経路ではない）。
- USB最大値storeは独立に0〜5件（C1有効）/ 0〜3件（C1無効）が効き、通過命令数は不変。
- ADC周期超過（inclusive ≥ 15,552）: finish +7（再試行経路 +10）。
  inclusive最大更新: finish +6。証跡は一致block追加ごとに +56
  （k=3正常公開: Fix1 336、Fix2/Fix3 316）。
- ldrex/strex は1回で計上。失敗1回ごとに +5命令で、静的な上限は主張しない。

## 4. 前倒しと総量の区別、残存処理

- USB診断部総量（`dcd_int_handler` 本体を除く。HS pending=RXFLVL等の定義条件）:
  C1有効時 HS 437 = 437、WKUP 361 = 361 で総量不変＝純粋な境界移動
  （u2前 +13 / u2後 −13）。C1無効時は前倒し分を常時払うため総量 +5
  （HS 311→316、WKUP 270→275）。Fix3はFix2と同一。
- ADCのa2後 −15〜−20の大半は finalize（a2前・inclusive内）への移動
  （finalizeコード +172 B、frame 168→184 B）。finalize実行総量は相関loopが
  データ依存で静的確定不可のため、ISR総量削減は未確定。Fix3の変更は
  finalize内の分岐条件のみで、a2後経路は不変。
- u2後に残る処理: occupied/log集計と最大値更新、連番のrelease公開
  （`dmb ish`、seq store、`usb_latest_seq` store、atomic increment）、
  レジスタ復元と例外復帰開始。a2後に残る処理: 経路別集計、直前正常値、
  証跡loop（5回、一致blockごとに内側loop）、周期超過判定、呼出元tail。
  いずれも時刻依存の最小限の保存・加算・公開に絞られており、
  公開済みスロット書換え・全リング再走査・割込み禁止追加・待機はない。
- 通常C1への影響: 対象コードは全て `HMK_MUX_DMA_USB_DIAG=1`（D01のみ）配下で、
  非診断ビルドは構成上不変。D01内ではC1有効時に2回目の totals 加算
  （HS 88 / WKUP 53命令、u2前）とC1 occupied区間（u2後、Fix2/Fix3 +17命令）が加わる。

## 5. スタック、未確定部分、限界

- frame（`-fstack-usage`、prologue照合済み、例外stacking除く）:
  DMA1ハンドラ 200 B、isr_exit 120→136 B、finalize 168→184 B、finish 64 B、
  board_diag1 72 B、publish 88→104 B、totals_add 48 B（Fix1→Fix2、Fix3はFix2と同一）。
  summary上限320 B以内（最大frame 264 B）。
- ADC中にUSBが割り込む場合の推定（診断frameのみ）: ADC最深
  200+120+168=488 B（Fix1）/ 200+136+184=520 B（Fix2/Fix3）、USB診断publish最深
  72+88/104+48=208/224 B、合計 696 B（Fix1）/ 744 B（Fix2/Fix3）。
  ハードウェア例外stacking 2回分、ADC ISR下のmain stack、`dcd_int_handler`
  呼出し連鎖（publish時点では復帰済み、frameは `.su` に無し）は除く。未測定。
- 未確定部分: `dcd_int_handler`（TinyUSB）本体はデータ依存で単一の命令数に
  静的確定できない。finalize実行総量も同様。ldrex/strex再試行回数に静的上限はない。
- 命令数からcyclesは断定しない。u2後処理はUSB占有残差に残り得る。
  a2後処理はinclusiveに入らない。周期境界15,552 cycles付近の余裕は
  静的解析だけでは決められない。別イベントの最大値を差し引かない。
  約1,700 cycles遅延の原因は本評価では確定しない。実時間は未測定。

## 6. 逆アセンブル抜粋（読出し・復帰位置）

時計読出し（3版共通、`board_cycle_count`）:

```asm
08006f70 <board_cycle_count>:
 8006f70: 4b01      ldr r3, [pc, #4]    ; 0xe0001000 (DWT)
 8006f72: 6858      ldr r0, [r3, #4]    ; CYCCNT  <- u2/a2 read
 8006f74: 4770      bx  lr              ; first counted instruction
```

USB u2呼出しとpublish末尾（Fix2/Fix3。Fix1は blx `0x0800bd7c`、flags ORと
c1_active再読込みがu2後、release tail `0x0800be4a..0x0800be6e`）:

```asm
 800bda6: 6a73      ldr r3, [r6, #36]   ; clock_fn
 800bda8: 2b00      cmp r3, #0
 800bdaa: d04a      beq.n 800be42
 800bdac: 4798      blx r3              ; u2 sampled in callee
 800bdae: 2328      movs r3, #40        ; counting resumes after bx lr in callee
  ...
 800be08: b1ad      cbz r5, 800be36     ; c1_totals == NULL -> skip C1 occupied block
  ...
 800be42: f3bf 8f5b dmb ish             ; release publication
 800be48: f843 b00a str.w fp, [r3, sl]  ; entry->seq = seq
 800be4e: f8c3 b28c str.w fp, [r3, #652]; usb_latest_seq
 800be52: f3bf 8f5b dmb ish
 800be56: e853 2f00 ldrex r2, [r3]      ; usb_seq++ (1 iteration counted)
  ...
 800be68: e8bd 8ff0 ldmia.w sp!, {r4-r9, sl, fp, pc}  ; publish return
 8006fe2: b00a      add sp, #40
 8006fe4: e8bd 87f0 ldmia.w sp!, {r4-r9, sl, pc}      ; exception return start
```

ADC a2呼出しと復帰（Fix2/Fix3。Fix1は bl `0x0800451c`、pending clearが
finish後、finish内にroute_for呼出しあり）:

```asm
 800451c: 2300      movs r3, #0
 800451e: 702b      strb r3, [r5, #0]   ; pending clear BEFORE a2 (Fix2/Fix3)
 8004520: f002 fd26 bl 8006f70 <board_cycle_count>  ; a2
 8004524: 4633      mov r3, r6
 8004526: 4602      mov r2, r0
 8004528: 4669      mov r1, sp
 800452a: 4806      ldr r0, [pc, #24]
 800452c: f008 fca6 bl 800ce7c <mux_diag1_adc_finish>  ; Fix3: 800ce80
 8004530: 4638      mov r0, r7
 8004532: b019      add sp, #100
 8004534: e8bd 8ff0 ldmia.w sp!, {r4-r9, sl, fp, pc}  ; isr_exit return
  ; handler tails: normal/retry 0x08006be6.. (11), hold 0x08006ae0.. (5),
  ; fault converges directly:
 800671c: b029      add sp, #164
 800671e: e8bd 8ff0 ldmia.w sp!, {r4-r9, sl, fp, pc}  ; exception return start
```
