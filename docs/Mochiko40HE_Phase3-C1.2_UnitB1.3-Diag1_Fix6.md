# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix6 実装指示書

2026-12-28　AT32F405RCT7・216 MHz・D01  
基準 [Fix5 0583f85](https://github.com/310u/libhmk/commit/0583f8503d13b71235feee6c455b0ef35716392e) ｜ [Fix5 実装指示書](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix5.md)

## 1. 目的と範囲

診断を有効にした状態でC1の正常公開を継続させ、約1,700 cyclesの遅延を調べられる状態にする。上記コミットを含む実装用ブランチで作業する。このブランチは指示書専用。

| ID | 優先度 | 作業 | 判定の要点 |
|---|---|---|---|
| F6-1 | P0 | ISR内の生データ取得とコピーを削減 | 初回HT・正常公開のcapture最大が各2,000 cycles以下 |
| F6-2 | P0 | ADC ISR内の診断集計と後処理を削減 | 起動・再開HTと正常公開のinclusiveが各13,500 cycles以下 |
| F6-3 | P1 | 同一N/Kでのdelay再設定を調査 | 依存項目と再開前後の実測を対応づけ、再起動の要否を報告 |
| F6-4 | P1 | 経路別に診断コストを記録 | 直前正常と一次故障を個別に復元できる |
| F6-5 | P1 | USB物理位置とADC連番の周回不具合を修正 | 周回後も消費位置・処理順・スナップショットが正しい |

先にF6-5の再現試験とF6-4の最小計測を用意し、F6-1、F6-2の効果を同条件で比較する。F6-3は調査に限定する。通常C1、NVIC優先度、USB・TMR・ADC・DMA設定、初回HT保留、最大3回の再観測と期限、公開・棄却条件、C0退避を維持する。割り込み禁止区間、待機、動的確保、無制限の再試行を追加しない。B1.4の制御変更は含めない。

## 2. Fix5実測と判定の境界

`B13Diag1Fix5_D01_00.zip` はCachyOSでの通信確認後の探索測定1回。正式な再接続後30秒試験とは分ける。Diag1 v4のbefore/afterで一次故障は一致した。C1のN/Kは1,944/540、半バッファ周期は1,944 × 8 = 15,552 cycles（72 µs）。以下の時間単位はcycles。

| 事象 | ADC連番 | core | post_core | うちcapture | inclusive | 周期との差（正は超過） |
|---|---:|---:|---:|---:|---:|---:|
| 起動時HT保留 | 1 | 9,906 | 5,920 | 5,192 | 15,826 | +274 |
| 故障直前の正常公開 | 10 | 10,949 | 5,803 | 未特定 | 16,752 | +1,200 |
| 一次故障 | 11 | 19,607 | 5,852 | 5,339 | 25,459 | +9,907 |

- 初回HTはFix3の25,997から短縮した。全17回はHT保留2、正常公開8、一次故障1、二次故障6。周期以上は順に2、1、1、0回。正常公開の超過が残っている。
- 連番10→11の入口間隔は17,512。周期との差1,960はMUXの1ステップに近いが、ステップ欠落は未確定。17,512 − 16,752 = 760にはa2以降の処理と次の入口までの時間が含まれる。
- 連番11はHT境界56、ADC残数47→44→43、GPIO残数7。一次故障はreason 6 REMAINING、detail 4 GPIO_RANGE、mask 0x09（ADC_RANGEとGPIO_RANGE）。取得時のreason 5 ORDER、C0、N/K 432/0、fallback 1は後続状態として区別する。
- FAST_NO 7、登録4、処理4、未処理・破棄とも0、cutoff 6、最大深さ2/8。C1中のUSB記録0、T0はno_usb 10、unknown 1、世代不一致1。最大T0は274、一次故障は235でno_usb。過去の約1,700 cyclesのT0遅延は今回確認できていない。入口間隔の超過とは分ける。

## 3. F6-1　保存対象を絞り、同じデータを二度運ばない

[analog.c](https://github.com/310u/libhmk/blob/0583f85/src/hardware/at32f405xx/analog.c#L2462) の `analog_diag1_fill_pending` はa1より前に試行情報を転記する。[mux_diag1.c](https://github.com/310u/libhmk/blob/0583f85/src/mux_diag1.c#L1969) では保存枠取得後に入力構造体を再コピーしている。captureだけの短縮では前者が残る。

1. 経路ごとに初期化、転記、設定複製、USB履歴走査の回数・バイト数を逆アセンブルと照合する。FAST_NO確定に必要な判定材料と詳細保存用データを分離する。a1で確定する条件の先読みは禁止する。
2. FAST_NO時の詳細配列作成を省き、保存時は有効試行分だけを所有権のある枠へ直接転記する。未使用部分は有効長で遮断し、外部出力時に旧データを露出させない。ISRローカルや再利用されるscratchへの参照を後段に残さない。
3. 設定を共有する場合は世代を固定し、再設定・RESETをまたぐ枠の参照寿命を保証する。難しければ必要な値だけ枠に保存する。USB履歴は最大16件の一方向走査とし、各要素で先頭から連番を求め直さない。境界、欠落、上書き、未消費の扱いを維持する。
4. 初回HT・一次故障の専用枠、通常キュー、保存失敗、cutoffを個別に試験する。満杯時に未処理枠を上書きせず、利用完了後に空きを公開する。Fix5の保存確定時の最大値更新と同値先着を維持する。

## 4. F6-2　診断集計を軽くする

[analog_mux_isr_exit](https://github.com/310u/libhmk/blob/0583f85/src/hardware/at32f405xx/analog.c#L2545) のa1からfinalize、既存統計、a2、[adc_finish](https://github.com/310u/libhmk/blob/0583f85/src/mux_diag1.c#L2125) を経て例外復帰までを点検する。

- ISRには時点依存の読取り、判定に使う状態、軽量カウンタ、記録の確定を残す。派生値計算・重複集計・出力形式への整形を後段へ移す。後段で変化したレジスタを読み直さない。枠公開のrelease/acquire順とスナップショットの整合性を保つ。
- coreが同じなら13,500までのpost_core予算は初回HT 3,594、直前正常 2,551。正常時captureが2,000なら残り551。初回HTのcapture以外だけでも728あるため両方を削る。a2を早めたり重い処理をa2直後に移したりして達成扱いにしない。
- a2以降の更新・復帰命令、スタック、入口間隔も比較する。後段処理のFix5最大は22,229。8,000は次の候補に進むかの判断値。1件・1呼出しの時間、深さ、滞留、欠落を別々に報告する。

## 5. F6-3　同じN/Kで再開する理由を調べる

`main.c` の `analog_init` → `main_apply_analog_scan_runtime_config` と、`analog.c` のdelay setter、pending消化、停止・再開を追う。起動時1 µsから保存値2 µsへ変わり、N/Kは同じままserial 1→2、再設定回数1。故障時は再設定中フラグ1、再開後公開数1だった。

- 要求値、実効値、タイマ位相、ADC開始経路、DMA残数・境界同期、世代、診断最大値の初期化、C0復帰時設定について、どの値が停止・再開に依存するかを表にする。
- 保存値1 µsと2 µsの起動をホストで比較する。実機の標準試験は2 µs固定。各serialの初回HT、最初の正常公開、詳細保存理由、次の入口間隔を比較する。連番10が再開後の最大値更新で詳細保存されたかは記録で判別する。
- N/K一致だけで再設定を省略しない。省略可能条件、保持すべき副作用、未確認項目を報告し、既定動作は維持する。

## 6. F6-4　同じISRの時間と保存理由を結びつける

- 起動HT、再開HT、正常FAST_NO、正常詳細保存、一次故障、二次故障を区別し、件数・最大inclusive・最大capture・周期以上の件数を集計する。各最大値の連番を保持する。未計測はnull、計測した0は0とする。
- 各serialの初回HT、正常inclusive最大、一次故障直前の正常公開、一次故障について、世代・serial・ADC連番・経路・候補理由ビット・保存結果・T0・core・capture・post_core・inclusive・次入口までの間隔を同一事象で取得する。次入口がない場合や直前に別事象を挟んだ場合を識別する。別連番の最大値を合成しない。
- 既存のa0/a1/a2と時間定義を維持する。軽量な固定長記録を使い、追加計測の有無で負荷差を確認する。計測負荷を推定で差し引いて合否を決めない。
- v4の配置と意味を保持できる範囲で既存情報を使う。追加伝送が必要ならDiag1 v5として版・長さ・ページ数を明示し、FW、CLI、仕様、テストを同時更新する。OP0～15とOP16/17の既存取得契約、v1～v4読取りを維持する。未知版、混在世代、破損、RESET失効を検出する。

## 7. F6-5　周回境界を修正する

### USBの物理位置0と未消費を区別する

[消費位置更新](https://github.com/310u/libhmk/blob/0583f85/src/mux_diag1.c#L2089) で物理位置posが0のとき消費済み連番を一律0にしている。物理位置は0を通り、公開連番は0を飛ばす。

- M = UINT32_MAX とし、`arm_usb_rollover(M, M-1)` 相当からMと1を区間 [a0, a1) 内、2をa1以降に公開する。現状は初回の消費済みが0になる。期待値は消費済み1、最新2、次回消費済み2。処理件数2件＋1件、欠落0、重複0。
- 進捗なしなら従来の消費カーソルを保持し、進捗ありなら最後に消費した実連番を使う。真の初期状態0、空、全件持越し、上書き、a1一致も試験する。

### ADCの周回で記録を閉じ忘れない

[begin](https://github.com/310u/libhmk/blob/0583f85/src/mux_diag1.c#L1757) のカウントが0に戻るとfinishの早期returnで終了処理を飛ばす。再現時はguardが1、3、5と奇数のまま進み、OP8取得失敗、pending 1が残った。72 µs周期なら約85.9時間で到達する。

- 記録開始の成否、凍結・スキップ、連番、累積件数を区別する。開始した記録は全分岐で必ず一度だけ閉じる。識別子で0を予約する場合も件数の意味を変えない。
- 専用枠と通常枠の選択でMを空き番として使わない。有効フラグと世代・周回を考慮した順序を使う。比較可能な距離の上限を示し、古い専用枠を誤選択しない。CLIの連番比較も合わせる。
- M−1、M、周回直後、次の連番に専用枠と通常枠を混在させ、処理順、一度だけの消化、guard偶数、pending解消、OP8・JSON取得成功、旧世代拒否を検証する。凍結とRESETも組み合わせる。

## 8. 検証と実装報告

Fix5の固定T0 1,000回（初回HT詳細1、FAST_NO 999）、満杯からの9件目、USB周回を回帰試験する。さらに各保存経路、試行数1～3、世代変更、履歴欠落、キュー飽和、一次故障保全を検証する。入力が同一なら制御判定と既存診断値が一致することを確認する。計測時間など変化する項目は別に比較する。

リポジトリ直下のBashで実行する。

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

実装SHA、変更ファイル、修正前後の再現値、経路別の転記量と命令差、追加試験名・件数・未実施項目、両機種のCppcheck、Clang-Tidy、全FWビルド、CIリンクを報告する。D01のFix5基準はRAM 70,388 B、Flash 125,668 B。差分、スタック、通常版への混入有無を示す。D01予算チェックは通常版CIと分け、ERROR時はELFのLOAD属性・.bss・予約領域・実ロード範囲を確認する。閾値は変更しない。

## 9. 実機測定への引継ぎ

書込みは別途指示後に行う。D01専用FWと同じSHAのCLIを使い、診断版を確認する。保存値2 µs、RGB固定、同一PC・ポート・ケーブル、hmkconf終了、診断RESETなし。毎回USB再接続後30秒間無操作とし、別のキーボードで実行する。30秒は待機時間であり、C1の継続時間は別途確認する。

CachyOSのfish用。リポジトリ直下で.venvを有効化する。今回の環境ではhidでUsage Pageが0になったため、当該プロセスだけhidrawを使う。IF 3、Page 0xffab、Usage 0xabを確認済み。デバイス番号は固定しない。

```fish
function hmkdiag
    python -c 'import sys, hidraw, runpy
sys.modules["hid"] = hidraw
sys.argv[0] = "scripts/scan_rate_diag.py"
runpy.run_path(sys.argv[0], run_name="__main__")' $argv
end

function measure_d01_fix6 --argument-names run
    mkdir "$run"; or return 1
    set -l prefix "$run/$run"
    read -P 'Mochiko40HEを抜き差しし、別のキーボードでEnter ' reply; or return 1
    sleep 30; or return 1
    hmkdiag --mux-fault --fault-json "$prefix"_before.json; or return 1
    hmkdiag --mux-dma > "$prefix"_snapshot.txt; or return 1
    cat "$prefix"_snapshot.txt
    hmkdiag --mux-fault --fault-json "$prefix"_after.json; or return 1
    hmkdiag --mux-phase --phase-json "$prefix"_phase.json; or return 1
end

measure_d01_fix6 B13Diag1Fix6_D01_01
```

まず01の4ファイルを確認する。起動直後の破綻、周期超過、退避、記録矛盾、継続的な滞留があればログを保全して解析に戻る。問題がなければ末尾を02、03に替えて各回再接続する。失敗した試行は上書きしない。

**実機合格条件**　3回とも起動・再開HTおよび正常公開のinclusive最大13,500以下、同capture最大2,000以下、周期以上0回、fallback 0、C1正常公開継続。before/afterで一次故障の有無・内容と世代が一致し、原因判定に使う区間で履歴欠落・破棄・未解消の滞留がないこと。故障経路のコストは別集計する。未測定は判定保留とする。

正常稼働を確認後、約1,700 cyclesの遅延が再現した場合に、同一事象のT0、USB処理時間・占有、両残差、直前正常inclusiveを比較する。USBなし群と同条件の通常C1も照合する。対象事象が出ない場合はUSB仮説を保留し、B1.4への移行は実測後に判断する。
