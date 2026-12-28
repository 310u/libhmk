# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix8 実装指示書

2026-12-28　AT32F405RCT7・216 MHz・D01 OFF / ON  
実装基準 [Fix7 500cd1e](https://github.com/310u/libhmk/commit/500cd1ecdc592a5d3d3edd3f96a9ac32df776c7b) ｜ [Fix7 実装指示書](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix7.md)

## 1. 目的と範囲

再開後の最初のADC割り込みで故障しても、その一次故障をCLIで読み出せるようにする。併せてHTの分類、直前イベント、a3最大値の整合性を修正し、D01実機比較に進む。以下はFix7の既存177テスト通過後に追加のホスト試験で再現した事象。実機での発生頻度は未確認。

| ID | 優先度 | 修正箇所 | 合格条件 |
|---|---|---|---|
| F8-1 | P0 | CLIの一次故障判定 | 再開直後・介在ISR 0件の正しいv6記録を受理し、同一世代での矛盾は拒否 |
| F8-2 | P1 | FWのHT分類 | 同じ起動serialでHTが繰り返されても再開扱いせず、初回記録を保持 |
| F8-3 | P1 | CLIの直前イベント照合 | 連番が一致してもRESET世代、開始serial、経路が矛盾すれば拒否 |
| F8-4 | P1 | CLIのa3集計照合 | 同じ経路の最大値・連番と対応する詳細記録の食い違いを拒否 |

このブランチは指示書専用。実装はFix7を含む作業ブランチで行う。各件の再現試験を先に追加する。Diag1 v6の形式・列挙値・ページ数、OP0～17、v1～v5読取り、a0～a3の位置と意味を維持する。計測項目やISR内の走査は増やさない。通常C1、NVIC、USB・ADC・DMA・タイマ設定、delay再設定、HT保留・公開・棄却・C0退避の制御は変更しない。

## 2. F8-1　再開直後の故障を受理する

[FWの関係判定](https://github.com/310u/libhmk/blob/500cd1e/src/mux_diag1.c#L2557-L2604) と [CLIの介在数検査](https://github.com/310u/libhmk/blob/500cd1e/scripts/scan_rate_diag.py#L6292-L6347) を合わせる。

`scripts/mux_phase_harness.c` の `diag1_fix7_restart_intervening` を残し、派生ケースを作る。同一reset_idでADC連番M−1、M、0、1（M = UINT32_MAX）を使う。最初の3回はserial 1で起動HT、正常、正常。最後だけserial 2で一次故障とし、再開HTを挟まない。

Fix7のFWは `intervening / generation_change=1 / intervening_count=0` を返す。再開でstart_serialは変わったが、間に完了したADC ISRは0件。この組合せをCLIがOP17で破損扱いする。

### 修正規則

- v6の関係区分は維持する。介在0件を受理する例外は、前回正常と一次故障のreset_idがスナップショットに一致し、start_serialが異なり、generation_change=1、ADC連番差がuint32で1、直前イベントが前回正常に一致する場合に限定する。F8-3の共通照合を使う。
- JSONに元の関係区分、世代変更、介在数0を残す。表示上も再開を挟んだことがわかるようにする。介在数の水増し、履歴の削除、同一世代のimmediateへの置換は禁止する。
- 正常→再開HT→故障では介在1件を維持する。正常記録なし、関係不明、距離不明のnull、RESETをまたぐ旧記録は従来の意味を維持する。

| 入力 | 期待結果 |
|---|---|
| 同一serial、正常→故障、M→0 | immediate、0件、変更なし |
| serial変更、正常→故障、0→1またはM→0 | intervening、0件、変更あり。CLI終了0、JSON保存 |
| serial変更、正常→再開HT→故障 | intervening、1件、直前はrestart_ht |
| 同一serialでinterveningかつ0件、または異なるserialでimmediate | 破損 |
| 0件だが連番差2、世代変更フラグ矛盾、直前記録欠落のいずれか | 個別に破損 |

## 3. F8-2　同一serialのHTを正しく分類する

[経路判定](https://github.com/310u/libhmk/blob/500cd1e/src/mux_diag1.c#L2425-L2429) はht_seenだけで再開扱いする。全ISRのstart_serialを2に固定し、HT→正常→HT→一次故障を与えると、startup_htとrestart_htの両方にserial 2が記録される。

- RESET後の初回HTはstartup_htとする。同じ起動serialでの再度のHTは起動側に数え、起動の初回記録を上書きしない。再開枠は未発生のままにする。
- 別serialの最初のHTでrestart_htを確定する。そのserial内の反復は再開側に数え、初回記録と置換数を維持する。さらに別serialのHTが既存再開枠を置換したときだけ置換数を1増やす。serialの大小比較は使わない。
- 既存のht_seen、ht_last_start_serial、専用枠の有効性を利用する。計測無効でもHTの発生自体は記録する。反復したISRも発生数、直前イベント、次入口の更新対象に含める。ONのa3集計にも同じ経路を使う。
- HTのserial列2, 2, 3, 3, 4で起動2回・再開3回、起動枠は最初の2、再開枠は4、置換1回を確認する。RESET後の最初のHT、初回計測無効、連番周回も試験する。

## 4. F8-3　直前イベントを種別と世代まで照合する

[CLIのprevious検査](https://github.com/310u/libhmk/blob/500cd1e/scripts/scan_rate_diag.py#L6348-L6376) を拡張する。一次故障直前の記録と最後の正常公開は、間に別のISRが入れば別事象になる。

1. 直前記録5項目の一括有効性を維持する。直前記録があれば一次故障の存在、reset_id、経路範囲、timing_validを確認する。immediateとinterveningでは直前ADC連番＋1が一次故障連番とuint32で一致することを確認する。unknownでは疎な履歴を隣接と推定しない。
2. immediateとF8-1の介在0件では、previousのreset_id、start_serial、adc_seq、path、timing_validを `occ_normal_before_primary_occurrence` の対応項目と照合する。正常経路2種の取り違えも拒否する。計測無効でも発生記録を使う。
3. 介在ありではpreviousを最後の正常公開に固定しない。同じ識別子を持つ再開HT記録があれば照合する。最新の再開枠しか残っていないときは、対応しない古い記録との一致を要求しない。

`diag1_fix7_post_a2` の正常なimmediate記録から、previous_reset_idを0→99、previous_start_serialを2→99、previous_pathを2→4、さらにtiming_valid反転、連番ずれを各1項目ずつ試す。すべて該当項目を示して拒否し、元データは受理する。

## 5. F8-4　a3の最大値と詳細記録を照合する

[CLIのpost_a2検査](https://github.com/310u/libhmk/blob/500cd1e/scripts/scan_rate_diag.py#L6377-L6479) で、ON時は各経路の集計とその経路の `max_entry_to_a3` 詳細を照合する。

- 集計の `max_entry_to_a3_cycles` と詳細の `entry_to_a3_cycles`、集計の `max_entry_to_a3_seq` と詳細の `adc_seq` を完全一致させる。0は有効値。最大値ペアと対応詳細の片側欠落も拒否する。有効件数の32 bit周回を考慮し、件数0だけで未測定と判断しない。
- 詳細2枠のそれぞれでinclusive + post_a2 = entry_to_a3、符号付きremaining = 15,552 − entry_to_a3を維持する。各詳細の値が対応する経路別最大値を超えていないか調べる。最大inclusive、最大post_a2、最大entry_to_a3は異なるISRで起き得るため、3者の連番一致や最大値同士の加算を要求しない。
- post集計は起動以来の値を保持する。RESET前の最大記録を現スナップショットのreset_idと一律比較しない。OFFの未測定、ONの全件無効、同値先着、負の残り時間、a3以降の余裕未判定を維持する。

ONのstartup_htで詳細を連番1、inclusive 6,900、post_a2 321、entry_to_a3 7,221、残り8,331に固定する。集計連番だけ1→88、集計時間だけ7,221→15,551を別々に変更して拒否を確認する。後者は周期未満なので超過件数検査だけでは検出できない。最大inclusiveと最大entry_to_a3のISRが異なる正常例も必ず通す。

## 6. 検証・完了報告

- 主な対象は `src/mux_diag1.c`、`scripts/scan_rate_diag.py`、`scripts/mux_phase_harness.c`、`test/test_mux_diag1/test_mux_diag1.c`、`scripts/test_scan_rate_diag.py`、`scripts/test_mux_phase_integration.py`。ハーネスで実際のFW出力を作り、OP8→OP16/17→JSONを通す。破損試験は正常な入力を毎回コピーして1項目だけ変える。
- 破損時は既存の `corrupt_phase_diag1_record` で異常終了し、該当イベント・経路と項目名を表示する。自動RESET、再取得、値の補正で矛盾を消さない。正常な旧版、周回、nullと0、一次故障固定、FAST_NO、キュー再利用、USB持越しを回帰試験する。
- リポジトリ直下のBashで以下を実行する。D01のOFFとONは個別に予算とスタックを確認し、エラーは各環境別に記録する。

```bash
python setup.py -k mochiko40he && pio test -e native_test_mux_diag1
pio test
python -m unittest discover -s scripts -p test_scan_rate_diag.py -v
python -m unittest discover -s scripts -p test_mux_phase_integration.py -v
LIBHMK_NATIVE_SANITIZERS=1 python setup.py -k mochiko40he && pio test
LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
OFF=mochiko40he_matrix_16k_hw_dma_mux_diag1
ON="${OFF}_post_a2"
pio run -e mochiko40he -e mochiko40he_matrix_16k_hw_dma_mux -e "$OFF" -e "$ON"
for E in "$OFF" "$ON"; do
  python scripts/check_memory_budget.py --keyboard mochiko40he --elf ".pio/build/$E/firmware.elf"
  python scripts/summarize_stack_usage.py --build-dir ".pio/build/$E" --keyboard mochiko40he
  arm-none-eabi-objdump -d -S ".pio/build/$E/firmware.elf" > "$E.disasm"
done
```

実装SHA、4件の修正前後の結果、追加テスト名、総件数・失敗・未実施、CIリンク、両機種のCppcheck、Clang-Tidy、Native・Sanitizer、全FWビルド、Fix7比のRAM・Flash・スタックとISR差分を報告する。予算閾値を変更しない。実機未測定の項目は保留とする。

## 7. 実機測定への引継ぎ

書込みは別途指示後に行う。[Fix6第9節](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix6.md#9-実機測定への引継ぎ)のCachyOS・fish手順を使用する。試行名は `B13Diag1Fix8_D01_OFF_01` と `B13Diag1Fix8_D01_ON_01` から開始する。FWのSHA・ELFハッシュ・計測設定・CLI版を記録する。

保存値2 µs、同じポート・ケーブル、RGB固定、hmkconf終了、無操作、診断RESETなし。各回USB再接続後30秒待ち、before → snapshot → after → phaseの4ファイルを保存する。まず各条件1回を確認し、起動直後の破綻、退避、履歴欠落、世代矛盾、周期超過があれば該当ログを保全して解析に戻る。問題がなければ各条件03まで実施する。

**実機判定**　起動・再開HTと正常公開でinclusive最大13,500以下、capture最大2,000以下、周期以上0件、fallback 0、C1正常公開継続を確認する。ONではa3までの周期超過も0件とし、例外復帰までの余裕はFix7指示書第6節に従って別に判定する。未発生の経路は未観測、未測定は保留とする。約1,700 cyclesのT0遅延とa2以降の負荷を混同せず、対象事象が再現しない場合はUSB原因説を保留する。
