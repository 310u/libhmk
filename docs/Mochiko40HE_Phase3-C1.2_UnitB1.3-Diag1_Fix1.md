# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix1 実装指示書

2026-12-24　対象 AT32F405RCT7・D01　実装基準 [310u/libhmk@fd50716](https://github.com/310u/libhmk/commit/fd50716bf3056bb7d070591e9dd3afcf9be35485)　前提 [B1.3-Diag1 実装指示書](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1.md)

## 1. 目的と完了条件

約1,700 cycles（216 MHzで約7.87 µs）の突発遅延に対して、USB処理、診断記録、その他の時間を**同一のADC割り込み内で**切り分ける。今回の5件は測定方法の修正であり、遅延原因は未確定。USBが原因でないことを示せた場合も有効な調査結果とする。

実装は `fd50716` を含む作業ブランチで行う。この文書を置くブランチは指示書専用。以下の行番号とコードリンクは実装基準を指す。

| ID | 優先度 | 修正 | 完了条件 |
|---|---|---|---|
| F1 | P0 | USB本体時間と診断込み占有時間の分離 | 個別イベントの二つの終了時刻からT0残差を再計算できる |
| F2 | P0 | ADC診断込みの周期超過判定 | 同じISRの診断前後の時間を持ち、15,552 cycles以上を検出する |
| F3 | P1 | 追加試行後の次回開始期限超過 | 2回目の追加観測を開始できなかった待ち時間がRETRY_PREPに入る |
| F4 | P1 | C1稼働時の設定保持 | C0退避後も対象事象のC1設定と取得時設定を区別できる |
| F5 | P1 | USBとADCのネスト状態検証 | 時刻とNVIC状態が矛盾した事象をUSB中断確定・USBなしの両群から除外する |

**維持する条件**　`HMK_MUX_DMA_USB_DIAG=1` のD01だけで有効化する。詳細プロファイルとSTEP0・ONE_STEPの実採用は無効。NVIC、USB設定、RGB、ADC、TMR2、DMA、旧判定公開、両ガード、初回HT保留、最大3試行、first_t0から1,943 cycles以下の期限、C0退避、first-fault保存を変更しない。実時間からUSB重複分を差し引くのはホスト分析だけに限る。測定値で公開可否や期限を補正しない。

## 2. F1　USBの終了時刻を二つ記録する

対象は [board.c L342–361](https://github.com/310u/libhmk/blob/fd50716/src/hardware/at32f405xx/board.c#L342)、[mux_diag1.c L468–515](https://github.com/310u/libhmk/blob/fd50716/src/mux_diag1.c#L468)、[mux_diag1.h L187–202](https://github.com/310u/libhmk/blob/fd50716/include/mux_diag1.h#L187)、[scan_rate_diag.py L5595–5610](https://github.com/310u/libhmk/blob/fd50716/scripts/scan_rate_diag.py#L5595)。

現行のUSB終了時刻は `tud_int_handler(1)` の直後。ADCの再開はUSBイベント保存・集計の後になるため、現行の残差には診断処理の時間が残る。独立した `usb_log_max_cycles` で個別事象を補正してはならない。

### 実装手順

1. HSとWKUPの両方で、入口 `u0`、TinyUSBから戻った直後 `u1`、ログ処理の大部分を終えた公開直前 `u2` を同じDWT時計で記録する。`u0→u1` は既存の要因取得・NVIC読出しを含む。TinyUSB単体と表示しない。WKUPで未取得のGINT値は無効のままとする。
2. リングは1イベント1スロット。書込み開始時に無効化し、従来の本体時間、要因、active情報、統計更新を済ませ、`u2` を取得してスロットへ保存する。最後にreleaseで連番を公開し、最新連番を進める。公開済みスロットに後から時刻を追記しない。読取り前後の連番照合を維持する。
3. `u2` 後の最小限の確定処理、例外復帰、ハードウェアの例外入口は測定外。逆アセンブルで残る処理を報告する。ログ時間の統計更新を再帰的に計測しない。USB ISR内に待ち、文字列生成、動的確保、新たな割り込み禁止を入れない。
4. 現行のUSB時間・1,500～1,900 cycles帯の集計は `u1-u0` の定義を保つ。イベントごとに `handler_end_cycle`、`log_end_cycle`、有効フラグを残し、ホストで `handler_cycles`、`log_cycles`、`occupied_cycles` を導出する。`exit_cycle` は従来どおり `u1`。
5. T0を `[ADC入口, first_t0)` とする。同じADC ISRに属する全USBイベントの `[u0,u1)` と `[u0,u2)` を別々にT0へ切り詰め、各集合の和集合長を求める。個別証跡の保存上限4件で全件集計を打ち切らない。切り詰め後の本体重複は占有重複以下、占有重複はT0以下とする。

```text
handler_overlap  = length(union([u0,u1) ∩ T0))
occupied_overlap = length(union([u0,u2) ∩ T0))
handler_residual  = T0_raw - handler_overlap
occupied_residual = T0_raw - occupied_overlap
```

既存 `t0_residual_cycles` は本体基準のまま保持する。新規に `t0_handler_residual_cycles`、`t0_occupied_residual_cycles` と各有効性・無効理由を出す。時刻の順序は入口からの符号なし差分で検査する。半周以上、欠落、世代不一致、F5の状態矛盾では該当残差をnullとし、生時刻は保持する。v1に存在しない `u2` を `u1` で代用しない。

### F1の試験

合成例としてT0を2,539、USB本体を1,700、ログを500 cyclesとし、両区間がT0内に収まるとき、残差は839と339。T0末端でログ区間だけが切れる場合、USBなし、複数イベント、隣接区間、DWT周回、公開途中の読取り、リング上書きも検証する。初回t0の直前に終了したという仮定でログ時間全体を無条件に引かない。

## 3. F2　ADCの診断込み時間で周期を判定する

対象は [analog.c L2524–2551](https://github.com/310u/libhmk/blob/fd50716/src/hardware/at32f405xx/analog.c#L2524)、[mux_diag1.c L813–1045](https://github.com/310u/libhmk/blob/fd50716/src/mux_diag1.c#L813)、[mux_dma.cの既存周期判定](https://github.com/310u/libhmk/blob/fd50716/src/mux_dma.c#L2430)。

現行の `diag1_exit_cycle` は照合処理より前に取得される。`adc_finalize_max_cycles` と既存ISR時間の最大値が異なる回に発生すると、両者の和では周期超過を判定できない。

| 時刻 | 取得位置 | 用途 |
|---|---|---|
| a0 | 既存のC1 ISR入口 | 共通原点 |
| a1 | 現行のdiag1_exit_cycle | 既存の照合窓の終端、core時間 |
| a2 | 照合・証跡保存・既存の時間統計更新後、復帰直前 | 診断込み時間と周期判定 |

- 既存の `[a0,a1)` を照合窓として固定する。照合中に発生したUSBは `a2-a0` に含まれても、T0の原因には加えない。`a1` 後に全リングを再走査しない。
- `core=a1-a0`、`inclusive=a2-a0`、`post_core=a2-a1` を同一回で確定する。`post_core` は既存統計処理を含む。従来のfinalize単体の時間も区別して保持する。a2後には最小限の保存・加算・復帰のみを残す。
- B1.3の既存時間と周期カウンタの定義を保ち、D01の診断込みカウンタを追加する。`mux_dma_phase_isr_over_period(inclusive)` と同じ境界を使う。正常公開、再観測あり正常公開、初回HT保留、初回故障、二次故障、ガード異常、commit失敗を識別する。経路ごとの母数と超過数、再観測の有無を別軸で記録する。
- 必須項目は `adc_core_max_cycles`、`adc_finalize_max_cycles`、`adc_inclusive_max_cycles`、`adc_inclusive_over_period_count`、`adc_retry_inclusive_max_cycles`、`adc_retry_inclusive_over_period_count`。最大inclusive時には同じADC連番のcore、post_core、経路も残す。
- 個別証跡は `adc_seq` が今回と一致する保存先だけにa2を反映する。新しい時刻を含めて確定してから読取り可能にする。初回故障には直前正常ISRの `prev_good_inclusive_cycles` を追加し、start_serialやreset_idをまたぐ値は未取得とする。故障ISRで前回正常値を上書きしない。

### F2の試験

| core | post_core | inclusive | 期待 |
|---:|---:|---:|---|
| 13,554 | 1,997 | 15,551 | 周期内 |
| 13,554 | 1,998 | 15,552 | 超過1 |
| 13,296 | 2,500 | 15,796 | 再観測ありなら全体と再観測の各軸に1 |
| 16,000 | 500 | 16,500 | 同一軸で二重加算しない |

上記は合成値。全出口、周回、初回故障直前、最大coreと最大post_coreが別のISRになるケースを含める。実際の出口処理と共通の関数に模擬時刻を渡す。

## 4. F3　追加観測後の次回開始待ちを正しく分類する

対象は [mux_diag1_build_segments()](https://github.com/310u/libhmk/blob/fd50716/src/mux_diag1.c#L323) と [analog.c の期限ゲート](https://github.com/310u/libhmk/blob/fd50716/src/hardware/at32f405xx/analog.c#L2790)。

現行は `total > legacy` の場合に最終追加t1で観測処理を終了し、その後を全てTAILとする。追加1回目の後に次の開始が期限切れになった場合、判断中のUSBがTAILへ入る。

1. 最後に実行した試行のt1を基準とし、次の追加を試みたが開始前に期限切れとなった場合に限り、`[最終t1, judgement_end_cycle)` をRETRY_PREPへ追加する。既存の追加0回経路と重複させない。
2. 早期判定関数内での期限切れと、読出し直前の再採時での期限切れの両方を扱う。未開始の試行を有効化せず、EXTRA_OBSや試行数を増やさない。安定終了・全体拒否・上限到達を次回開始期限超過に含めない。
3. TAILの起点をこの準備区間の終端へ移す。終端が未取得、最終t1より前、a1より後なら不明として記録する。区間配列上限、半開区間、周回、USBが複数区間にまたがる場合を検証する。

**再現試験**　first_t0基準で追加1回目のt1=1,830、次回開始ゲート=2,050、USB=[1,850,2,000)とする。RETRY_PREPへの重複150、TAILへの重複0、追加実行1回、`unresolved_deadline_next_start` 1件。USB=[2,000,2,100)なら準備50、TAIL50。開始期限1,943以下、1,944以上の境界試験を残す。

## 5. F4　C1設定を開始世代ごとに保持する

対象は [analog.c のC1開始](https://github.com/310u/libhmk/blob/fd50716/src/hardware/at32f405xx/analog.c#L1398)、[C0の設定更新](https://github.com/310u/libhmk/blob/fd50716/src/hardware/at32f405xx/analog.c#L1234)、[mux_diag1_note_c1_start()](https://github.com/310u/libhmk/blob/fd50716/src/mux_diag1.c#L552)、[OP8での組立て](https://github.com/310u/libhmk/blob/fd50716/src/mux_dma.c#L3976)。

- 現状の `mux_diag1_note_c1_start()` はstart_serialを捨て、OP8では取得時のauditを読む。C1の設定確定後、タイマ開始前にstart_serial、reset_id、開始cycle・ms、HCLK、PCLK1/2、TMR2、ADC、N、K、要求delay、設定有効性をコピーする。auditへのポインタ保持は禁止。
- 取得時の既存フィールドを維持し、`current_config` と `c1_config` をCLI上で分離する。初回故障の設定は保存時に固定し、再起動後の最大T0等はその事象の世代に対応させる。小さな設定表への参照を使う場合はスロット再利用で過去の証跡が別設定を指さないようにする。
- C0退避や診断取得でC1の保存値を更新しない。初期化時にdelay再設定で複数のC1世代が生じ得る。最初の起動設定しか残さない実装も不可。世代を復元できない場合はnullを返す。N=1944、K=540を定数で代入しない。

**再現試験**　C1 serial=2、N/K=1944/540で故障し、C0 serial=3、N/K=432/0でOP8取得。故障側は2・1944/540、現在側は3・432/0となること。別設定でC1再開、設定無効、RESET失効、取得途中の再設定も確認する。

## 6. F5　時刻の重複とNVIC状態を照合する

対象は [board.c のIABR・ICSR採取](https://github.com/310u/libhmk/blob/fd50716/src/hardware/at32f405xx/board.c#L352)、[mux_diag1_adc_finalize()](https://github.com/310u/libhmk/blob/fd50716/src/mux_diag1.c#L874)、[Python証跡検査](https://github.com/310u/libhmk/blob/fd50716/scripts/scan_rate_diag.py#L5566)。

時刻のみから算出した重複は生データとして保持する。USB ISR入口のDMA1 CH1 activeとRETTOBASEをイベント単位で照合する。次表はT0分類の基準とする。

| T0とUSB占有区間 | DMA1 active | RETTOBASE | 判定 |
|---|---:|---:|---|
| 重複あり | 1 | 0 | 同一C1世代・履歴完全・優先度整合ならUSB中断確認 |
| 重複あり | 0 | 任意 | UNKNOWN、DMA1非active |
| 重複あり | 1 | 1 | UNKNOWN、ネスト状態矛盾 |
| 重複あり | 未取得 | 任意 | UNKNOWN、状態不足。RETTOBASE未取得も同様 |
| 重複なし | 任意 | 任意 | T0の履歴完全ならNO。後段だけのUSBは別集計 |
| 欠落・読取競合・世代不一致 | 任意 | 任意 | UNKNOWN、該当理由を保持 |

- `RETTOBASE=0` は他の例外もactiveであることを示す。単独では中断元の特定に使えない。DMA1 active、C1の時間窓、実効優先度、開始世代と組み合わせる。GINT要因の未取得とNVIC状態の未取得は別に扱う。
- 同一T0に正常イベントと矛盾イベントが混在する場合、T0全体の確定分類はUNKNOWNを優先する。生のイベント件数・重複時間と矛盾理由を残す。T0外だけの矛盾でT0の正常事象を消さない。時刻と本体ログの両方が有効な場合だけF1の確定残差を出す。
- 矛盾イベント数と該当ADC ISR数を別々に出す。4件を超える個別イベントもリング上で判定してから保存件数を絞る。USB要因を採れないWKUPではGINTSTS、GINTMSK、pendingを未取得として表示する。
- `YES + NO + UNKNOWN = adc_isr_count` と、各群のT0超過件数の和を維持する。生の時間重複件数と確定YES数を混同しない。現在のPython整合性検査も定義に合わせて更新する。

**回帰試験**　表の全行、USBが初回t0と同時に開始、複数USBのうち1件だけ矛盾、5件目に矛盾、異常な優先度設定、リング上書き、DWT周回をCとPythonの結合試験で確認する。

## 7. HID互換性・実装順序

1. F1～F5の修正前に再現試験を用意する。計測境界と新しい記録項目を先に決め、FW、ハーネス、CLIを同じ変更で整合させる。`src/commands.c` のディスパッチと `include/mux_dma.h` のfeature定義も確認する。
2. OP0～15は不変。現行Diag1 v1はOP16/17、feature bit 8、895個の32 bitフィールド、3,580 bytes、valid mask 28語。空きは1 bitしかない。追加項目を既存位置に上書きしない。**推奨はOP16/17の情報レコードでv2を明示し、新CLIがv1/v2を分岐して読む方式。** v1のデコードと既存キーの意味を残し、未知版は明示的に未対応扱いとする。旧CLIで新FWの取得が必要なら、v1を保持して新しい独立拡張を使う。
3. v2の版、長さ、ページ数、フィールド表、valid mask語数、各証跡の開始位置、静的assert、Python定義を同時更新。OP8の同一snapshot_id・reset_idで凍結する。USB・ADCの独立した更新検査、RESET失効、部分JSON保存、通信断後の非ゼロ終了を維持する。
4. `test/test_mux_diag1/test_mux_diag1.c`、`scripts/mux_phase_harness.c`、`scripts/test_mux_phase_integration.py`、`scripts/test_scan_rate_diag.py` を更新する。v1、v2、非対応、途中ページ欠落、旧ID、未取得値、同一世代の照合を確認する。期待カウンタの直接設定だけで済ませず、実装と共通の判定・集計・転送を通す。

## 8. 検証と報告

リポジトリ直下、Bashで実行する。ビルドと実機への書込みを分ける。書込みは明示的に指示された場合だけ行う。

```bash
python setup.py -k mochiko40he && pio test -e native_test_mux_diag1
pio test
python -m unittest discover -s scripts -p test_scan_rate_diag.py -v
python -m unittest discover -s scripts -p test_mux_phase_integration.py -v
LIBHMK_NATIVE_SANITIZERS=1 python setup.py -k mochiko40he && pio test
LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
E=mochiko40he_matrix_16k_hw_dma_mux_diag1
pio run -e mochiko40he -e mochiko40he_matrix_16k_hw_dma_audit -e mochiko40he_matrix_16k_hw_dma_mux -e mochiko40he_matrix_16k_hw_dma_mux_profile -e mochiko40he_matrix_16k_hw_dma_mux_onestep -e "$E"
python scripts/check_memory_budget.py --keyboard mochiko40he --elf ".pio/build/$E/firmware.elf"
python scripts/summarize_stack_usage.py --build-dir ".pio/build/$E" --keyboard mochiko40he
```

通常C1への追加命令・RAM混入、ADC中にUSBが入る場合のスタック、OP8凍結時間、USB側u2後とADC側a2後の命令列を確認する。CI・静的解析、Flash/RAM差、テスト件数、失敗・未実施項目を報告する。

### 実機確認

同一コミットのD01とCLIを使用する。前回の指示書第7節のPowerShell手順で試行名を `B13Diag1Fix1_D01_01` ～ `_03` に変更。USB再接続ごとに30秒待機し、hmkconf終了・MUX delay 2 µs・RGBと接続条件固定・無操作・診断RESETなしで4ファイルを保存する。通常C1も同条件で比較する。実稼働時間はC1の開始・終了記録から求める。

各試行につき初回故障、最大T0、最大USBなしT0、初回再観測期限失敗を別行で示す。次の項目を同じADC連番で揃える。

- 開始世代、reset_id、C1と取得時のN/K、ADC連番、経路、旧・新判定、再観測回数
- T0実測、USB本体と占有の重複長、両残差、IRQ種別・要因、active、RETTOBASE、判定不能理由
- core、post_core、inclusive、直前正常inclusive、周期超過、ADC/GPIO/CNTの各試行値

**判定**　診断込みで15,552 cycles以上となる正常公開が増えた場合は、測定負荷による影響を先に評価する。USB本体の重複が約1,700 cyclesに相当し、占有分を除いた残差が同一試行のUSBなし通常群に戻る現象が複数起動で再現すればUSB仮説を支持する。ログ部分だけが大きい場合は診断による遅延、履歴完全なNOでも再現する場合は別要因を調べる。欠落・矛盾・対象0件は判定保留。優先度変更やB2移行はこの修正に含めない。
