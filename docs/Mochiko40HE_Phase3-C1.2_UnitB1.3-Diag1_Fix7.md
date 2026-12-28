# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix7 実装指示書

2026-12-28　AT32F405RCT7・216 MHz・D01  
基準 [Fix6 6f34006](https://github.com/310u/libhmk/commit/6f34006c0bac3e9031192ed9be5297bed2dc40b0) ｜ [Fix6 実装指示書](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix6.md)

## 1. 目的と変更範囲

一次故障の直前に何が起きたかを正しく復元し、a2以降を含めてADC ISRの周期余裕を評価する。Fix6のCIと既存Python・C連携試験170件は成功したが、追加のホスト試験で以下の4件を再現した。a2以降の負荷は実機未測定。

| ID | 優先度 | 完了条件 |
|---|---|---|
| F7-1 | P0 | 再開HTを挟む正常公開と一次故障を隣接扱いせず、起動・再開のHTを独立に復元できる |
| F7-2 | P1 | 無効な計測はnull、有効な0 cyclesは0としてFWからJSONまで区別できる |
| F7-3 | P1 | 長期保持した初回HTが連番の半周を超えてもv4・v5の正常記録を読める |
| F7-4 | P1 | イベントのRESET世代・経路・種別の不整合をCLIが個別に拒否する |
| F7-5 | 実機判定前に必須 | a2以降の実測区間、残る未測定区間、計測自体の負荷を区別して報告できる |

基準コミットを含む実装ブランチを使う。このブランチは指示書専用。まず再現試験を追加し、同じ入力で修正前後を比較する。変更はD01診断、CLI、関連仕様と試験に限定する。通常C1、NVIC、USB・TMR・ADC・DMA設定、delay再設定、初回HT保留、再観測回数と期限、公開・棄却、C0退避を変えない。ISRに待機、割り込み禁止区間、動的確保、無制限再試行を追加しない。B1.4の制御変更は含めない。

## 2. F7-1　次の入口と一次故障との関係を分ける

対象は [mux_diag1_record_path_event](https://github.com/310u/libhmk/blob/6f34006/src/mux_diag1.c#L2232-L2352)。既存の `diag1_fix6_rollover` を残し、次の派生シナリオを追加する。M = UINT32_MAX。

| ADC連番 | start_serial | 事象 |
|---:|---:|---|
| M−1 | 1 | 起動HT保留 |
| M | 1 | 正常公開 |
| 0 | 2 | 再開HT保留 |
| 1 | 2 | 一次故障 |

Fix6ではMの次の入口が0の時点で `last_normal.next_state` がIMMEDIATEに確定する。一次故障時にこの値を複製するため、故障との間に再開HTが入ったことを判別しにくい。さらに `serial_first_ht` はserial 2で上書きされる。

1. 「次のADC入口までの間隔」と「一次故障の直前が正常公開だったか」を独立に表す。M→0の入口間隔は保存し、M→1の故障関係は介在あり・世代変更ありと識別する。既存の入口間隔を故障までの時間で上書きしない。
2. 各入口で直前の事象種別と識別子を保持する。故障時は同じreset_id・start_serial、ADC連番が1進んだこと、直前の正常公開をすべて確認する。連番差はuint32で扱い、同一世代のM→0は隣接とする。計測無効の事象も介在に数える。記録不足は不明にする。
3. 起動HTを固定保存し、最新の再開serialの初回HTは別枠で保持する。同一serial内で上書きしない。複数回再開時は保持範囲と置換回数を示す。RESET後は旧記録を引き継がない。一次故障確定時に関連記録を固定し、二次故障で更新しない。
4. 直前正常なし、正常→故障、正常→HT→故障、正常→計測無効→故障、複数再開、RESET、周回有無の両方を試験する。通常の0→1で入口間隔17,512の既存ケースも維持する。

## 3. F7-2　経路別最大値の有効性を伝える

対象は [経路集計](https://github.com/310u/libhmk/blob/6f34006/src/mux_diag1.c#L2285)、[送信マスク](https://github.com/310u/libhmk/blob/6f34006/src/mux_diag1.c#L3242)、[CLI検査](https://github.com/310u/libhmk/blob/6f34006/scripts/scan_rate_diag.py#L5943)。

起動HTの1回だけ `inclusive_end_cycle = entry_cycle - 1u` とし、captureは100とする。Fix6では `adc_timing_invalid_count=1` にもかかわらずstartup_htの最大inclusiveと連番がともに0になる。

- 経路の発生数と各時間の計測有効性を分ける。最大値と対応連番は必ず組で有効化する。初回の有効測定は値0・連番0でも採用する。件数の周回で有効性を失わない。
- 上の例ではcountは1、最大inclusiveと連番はともにnull。captureが独立に有効なら100と当該連番を残す。無効時間は最大・超過判定に入れない。経路別の無効数または有効数を示し、未計測を超過なしの根拠にしない。
- 全件無効、無効→有効0、有効→無効、最大値同値、DWT周回、片側だけ有効な破損マスクを試験する。旧v5の0/0のみから無効を推定しない。旧版で判別不能な場合はその制約を報告する。

## 4. F7-3　長期保持記録の半周制限を解消する

[CLIのfirst_ht検査](https://github.com/310u/libhmk/blob/6f34006/scripts/scan_rate_diag.py#L5905-L5912) で、初回HT連番1、最終連番0x80000000は通るが0x80000001はv4・v5とも拒否される。72 µs周期で半周は約42.95時間。初回HTの保持期間にはキューのような短い上限がない。

- v4は旧版の連番0予約と有効範囲を守り、周回前の大小比較に半周制限を持ち込まない。v5は0を実連番として許容する。長期記録は世代・有効フラグ・保存時の関係で検証し、32 bitだけで順序が決まらない場合は不明とする。新形式で周回世代が必要なら記録時と取得時を対で保持する。
- `deferred_processed_through_seq`、`deferred_cutoff_start_seq`、最大値の連番、累積件数にも同じ前提がないか点検する。短距離比較を使う箇所は距離上限を説明する。全検査の削除や全件の無条件受理は不可。
- v4・v5で上記2値と前後1、Mを試験する。v5ではM→0→1、初回HTが0、保持中に一周した記録を模擬する。期間を待たずハーネスでカウンタと内訳を整合させる。異なるRESET、旧版の禁止値、件数不一致は引き続き拒否する。

## 5. F7-4　イベントの意味をCLIで検証する

[parse_mux_phase_diag1_record](https://github.com/310u/libhmk/blob/6f34006/scripts/scan_rate_diag.py#L5960-L5999) に種別別の検査を追加する。snapshotのreset_id=2に対し、normal_maxにreset_id=99、path=primary_faultを入れた合成記録がFix6では受理された。片方だけを壊す試験も必ず作る。

| イベント | 許容経路 |
|---|---|
| serial_first_ht | startup_ht / restart_ht |
| normal_max、normal_before_primary | normal_fast_no / normal_detailed |
| primary_fault | primary_fault |

有効イベントのreset_idを同じスナップショットの世代と照合する。start_serialは再開で変わるため全件に最新値との一致を要求しない。新しい専用HT枠では起動・再開の種別も照合する。値とマスク、入口間隔と状態、core + post_core = inclusiveの既存検査を維持する。破損時は該当イベント名と項目を示し、既存の破損扱いで異常終了する。自動RESETや再取得を行わない。

v1～v5の正常データ読取り、OP0～15およびOP16/17の取得手順を維持する。既存欄の意味を変更せず、追加情報が必要ならDiag1 v6として版・長さ・ページ数・有効マスク・JSON仕様・ハーネスを同時更新する。最大ページ番号が通信仕様に収まることも確認する。

## 6. F7-5　a2以降の負荷と周期余裕を確認する

[analog_mux_isr_exit](https://github.com/310u/libhmk/blob/6f34006/src/hardware/at32f405xx/analog.c#L2560-L2605) はa2を読み、その後に [mux_diag1_adc_finish](https://github.com/310u/libhmk/blob/6f34006/src/mux_diag1.c#L2356) を呼ぶ。経路集計、イベント転記、専用枠の確定、READY公開、ADC記録終了、呼出し元の処理がinclusiveに含まれない。Fix6でこの区間の実機負荷は確定していない。

### 計測方法

1. a0（入口）、a1（相関窓の終端）、a2（finish直前）の位置と定義は固定する。D01だけで追加計測をビルド時に切替可能にする。同一SHA、最適化、クロック、設定の計測OFFとONを作る。通常版には追加読取り・RAM・分岐を残さない。
2. ONではa2を一度だけ読み、同じ値をfinishと追加計測で使う。対象経路の呼出し元まで追い、可能な限り復帰に近い共通位置でa3を採る。全return経路を点検し、a3を置けない経路は未測定と明示する。必要時のみfinish直後の中間点を別ビルドで採る。
3. 追加記録は固定長にし、reset_id、start_serial、ADC連番、経路を同一事象に対応づける。ADC記録終了後に公開済み枠を書き換えない。別記録の書込み中にOP8取得やRESETが入る場合の整合性を試験する。計測のためにUSB履歴を再走査しない。
4. DWT差分はuint32で周回に対応し、想定時間を超えて曖昧な差は無効にする。割り込みによる中断が含まれ得るので、区間の経過時間とADC自身の命令コストを区別する。

| 指標 | 同一ISRでの計算 | 解釈 |
|---|---|---|
| inclusive | a2 − a0 | 従来指標 |
| a2以降の実測時間 | a3 − a2 | finishとa3までの呼出し元処理 |
| 入口からa3まで | a3 − a0 | inclusiveと上記時間の和を照合 |
| a3時点の残り | 15,552 − (a3 − a0) | 符号付き。負値は超過 |
| 次入口まで | 次のa0 − 現在のa0 | 対応する次入口がなければnull |

起動HT、再開HT、正常FAST_NO、正常詳細、一次故障、二次故障ごとに件数・無効数・最大値・対応連番・周期以上の件数を報告する。最大inclusiveのISRと最大a3−a0のISRをそれぞれ保存する。異なるISRの最大値を足して実測値としない。

### 残る負荷と判断

- ON/OFFの逆アセンブルでa2以降の関数呼出し、構造体コピー、ストア、a3後の計測結果保存、エピローグ、例外復帰までの命令を比較する。ON/OFFの入口間隔、超過、正常公開、fallbackの差も報告する。計測コストの推定値を実測から差し引かない。
- a3後の処理とハードウェアの例外復帰はa3−a0に含まれない。次のa0−a3には待ち時間も含まれる。残り時間より未測定負荷が小さいと示せない場合、復帰余裕は判定保留とする。必要なら外部トレース等の追加確認方法を提案する。
- N/K=1,944/540では半周期15,552 cycles。inclusiveが目標上限13,500ならa2時点の残りは2,052 cycles。a3−a0が15,552以上ならその時点で未達。負荷が大きい場合は転記・集計の重複を特定し、時点依存の読取りと公開順を守って後段移行を検討する。

## 7. 回帰試験と完了報告

主な対象は `src/mux_diag1.c`、`include/mux_diag1.h`、`src/hardware/at32f405xx/analog.c`、`scripts/scan_rate_diag.py`、`scripts/mux_phase_harness.c`、対応するNative・Python試験。Fix5のFAST_NO、満杯時再利用、USBの物理位置0での持越し、Fix6のADC周回・guard偶数復帰・後段処理順・一次故障保全を維持する。Cの集計からOP8、OP16/17、JSONまで通す。

リポジトリ直下のBashで実行する。追加計測ON/OFFの実際の環境名と再現コマンドも報告する。両方のELFと逆アセンブルを別名で保存する。

```bash
python setup.py -k mochiko40he && pio test -e native_test_mux_diag1
pio test
python -m unittest discover -s scripts -p test_scan_rate_diag.py -v
python -m unittest discover -s scripts -p test_mux_phase_integration.py -v
LIBHMK_NATIVE_SANITIZERS=1 python setup.py -k mochiko40he && pio test
LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
E=mochiko40he_matrix_16k_hw_dma_mux_diag1
pio run -e mochiko40he -e mochiko40he_matrix_16k_hw_dma_mux -e "$E"
python scripts/check_memory_budget.py --keyboard mochiko40he --elf ".pio/build/$E/firmware.elf"
python scripts/summarize_stack_usage.py --build-dir ".pio/build/$E" --keyboard mochiko40he
arm-none-eabi-objdump -d -S ".pio/build/$E/firmware.elf" > "$E.disasm"
```

実装SHA、4件の修正前後の値・追加試験名、CIリンク、両機種のCppcheck、Clang-Tidy、全FWビルド、テスト件数・失敗・未実施、Fix6比のRAM・Flash・スタック、D01予算判定、通常版への混入有無を報告する。予算の閾値は変更しない。ホスト試験の合格と実機評価を分ける。

## 8. D01実機測定への引継ぎ

書込みは別途指示後に行う。[Fix6第9節](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix6.md#9-実機測定への引継ぎ)のCachyOS・fish手順を使用する。試行名は `B13Diag1Fix7_D01_OFF_01` と `B13Diag1Fix7_D01_ON_01` から開始する。FWのSHA・ELFハッシュ・計測設定・CLI版を記録する。

保存値2 µs、同じポート・ケーブル、RGB固定、hmkconf終了、無操作、診断RESETなし。各回USB再接続後30秒待ち、before → snapshot → after → phaseの4ファイルを保存する。まず各条件1回を確認し、起動直後の破綻、退避、履歴欠落、世代矛盾、周期超過があれば該当ログを保全して解析に戻る。問題がなければ各条件03まで実施する。

**実機判定**　起動・再開HTと正常公開でinclusive最大13,500以下、capture最大2,000以下、周期以上0件、fallback 0、C1正常公開継続を確認する。ONではa3までの周期超過も0件とし、例外復帰までの余裕は第6節に従って別に判定する。未発生の経路は未観測、未測定は保留とする。約1,700 cyclesのT0遅延とa2以降の負荷を混同せず、対象事象が再現しない場合はUSB原因説を保留する。
