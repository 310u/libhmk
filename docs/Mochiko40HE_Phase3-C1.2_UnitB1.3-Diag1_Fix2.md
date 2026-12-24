# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix2 実装指示書

2026-12-24　AT32F405RCT7・D01  
実装基準 [5a5f3c0](https://github.com/310u/libhmk/commit/5a5f3c0f5a5a01889f29b41fd71c9fedf8db459d) ｜ 前提 [Fix1 実装指示書](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix1.md)

## 1. 目的と範囲

約1,700 cyclesの突発遅延を調べるため、異常時にもUSBの生時刻を回収し、計測範囲外の処理を明らかにする。USB起因かどうかは実機データで判定する。実装は基準コミットを含む作業ブランチで行う。この文書のブランチは指示書専用。

| ID | 優先度 | 作業 | 合格条件 |
|---|---|---|---|
| F2-1 | P0 | u2欠落時のFW・CLI整合 | 診断を取得でき、両残差がnull。真の破損は検出する |
| F2-2 | P0 | 個別証跡の件数分離 | 保存した全スロットが同じ順序・連番でJSONまで届く |
| F2-3 | P1 | u2・a2以後の負荷確認と削減 | 実際のELFで残存処理と計測限界を説明できる |
| F2-4 | P0 | Cppcheck復旧 | 通常・rev22の両ジョブが既存の判定基準で成功する |

D01の診断変更は `HMK_MUX_DMA_USB_DIAG=1` に限定。通常C1、NVIC優先度、USB設定、ADC・DMA・TMR2、GPIO、RGB、判定・公開、初回HT保留、両ガード、最大3試行、1,943 cyclesの再観測期限、C0退避を維持する。Fix1のRETRY_PREP、世代別N/K、NVIC矛盾判定を維持。STEP0・ONE_STEP実採用と詳細プロファイルは無効。B1.4の制御変更を含めない。

## 2. F2-1　欠測と転送破損を区別する

対象 [FWの照合](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L1224)・[残差判定](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L1331)・[CLI](https://github.com/310u/libhmk/blob/5a5f3c0/scripts/scan_rate_diag.py#L5945)

### 再現と期待値

ADC入口を0、最初の観測を2,539とする。区間は半開区間。USB開始をu0、本体終了をu1、ログ終了をu2とする。DMA1 active、RETTOBASE=0、優先度整合、同一世代を基本条件とする。

| u0 / u1 / u2 | 本体重複 | 占有重複 | 本体残差 / 占有残差 | 期待 |
|---|---:|---:|---|---|
| 100 / 1800 / 2300 | 1700 | 2200 | 839 / 339 | YES、有効 |
| 100 / 1800 / 欠落 | 1700 | 未確定 | null / null | 本体重複は既知。LOG_INVALIDを保持し取得成功 |
| 100 / 1800 / 1700 | 1700 | 未確定 | null / null | 順序異常。生時刻を保持 |
| 100 / 1800 / 2600 | 1700 | 2439 | 839 / 100 | T0末端で切り詰める |
| イベントなし・履歴完全 | 0 | 0 | 2539 / 2539 | NO、有効 |
| 正常時刻・DMA1 inactive | 1700 | 2200 | null / null | UNKNOWN、矛盾理由を保持 |

Fix1ではu2欠落時にFWが占有重複を0として送り、CLIが本体重複より小さいと判定してレコード全体を拒否する。以下の順で修正する。

1. FWで各時刻の取得フラグ、符号なし32 bit差分、半周未満、u0→u1→u2の順序を検査する。周回は許容する。時刻0も有効値になり得る。u2の代入補完は禁止。
2. T0に影響する欠測を全件で累積し、後続の正常イベントで消さない。u1がT0終端と一致またはそれ以後でも、本体が重なりu2が無効なら両残差は無効。T0外と確定できる事象は除く。u1までに重複が確定すればYESを許容するが、重複の有無自体が不明ならUNKNOWN。履歴欠落・世代不一致・NVIC矛盾のUNKNOWNを優先する。
3. 占有重複の完全性を残差の有効性と分けて表す。取得できた区間の和集合長を生集計として残し、不完全なら確定値はJSONでnullとする。矛盾だけで残差が無効になった場合は有効な重複時間を残す。個別の生時刻、取得フラグ、無効理由も出す。
4. CLIは版・構造・必須値・理由・有効フラグを先に検査する。占有時間の欠測が明示された場合だけ本体≦占有の比較を保留する。両残差をnullとし、他の証跡と前後の測定値を正常に返す。単に残差無効なら全検査を飛ばす実装は禁止。
5. 旧v2の既知の欠測表現も読む。両残差無効かつLOG_INVALIDなど欠測の根拠がある場合に限定し、理由が曖昧な場合は保存済みイベントのフラグ・時刻との照合を行う。復元不能な情報は未取得とする。v1ではu2を推定しない。

有効と宣言された逆転、T0を超える確定重複、相反する有効フラグ、UNKNOWNなのに残差有効、長さ破損は引き続き拒否する。通信断・ページ欠落・古いsnapshot_idは既存のエラー処理と部分JSON保存を維持する。

## 3. F2-2　集計件数と個別証跡を分離する

対象 [証跡保存](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L1215)・[件数設定](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L1314)・[転送](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L1975)・[Python復元](https://github.com/310u/libhmk/blob/5a5f3c0/scripts/scan_rate_diag.py#L6020)

現行は本体重複件数から転送件数を逆算している。本体が窓外でもログが窓内に残る場合や時刻異常を保存した場合に、末尾の証跡が消える。照合窓は [a0,a1)、T0は [a0,first_t0) のままとする。

| 証跡ごとの項目 | 定義 |
|---|---|
| `usb_event_count` | 従来どおり照合窓で正の本体重複を持つ件数 |
| `usb_evidence_candidate_count` | 本体重複、占有のみ重複、照合対象の時刻異常のいずれかに該当する件数。1連番1回 |
| `usb_stored_count` | 実際に保存した件数。先着順で最大4件 |
| `usb_evidence_omitted_count` | 候補数から保存数を引いた値。リング欠落と区別する |

- 候補の判定と加算を保存上限チェックの前に置く。有効なスロットを読めなかった場合は履歴欠落として扱い、架空のイベントを作らない。既存の `usb_omitted_count` は互換用に維持し、新版の復元には使わない。
- FWとCLIは同じ保存数でスロットを処理する。未使用スロットのvalid bitを落とし、前回の値を出さない。保存数が候補数と4の小さい方に一致しない場合、件数式不成立、必須スロット欠落は破損とする。個別の時刻未取得とは区別する。
- 5件目以降も重複の和集合、矛盾、欠測、分類に含める。証跡上限だけで残差を無効にしない。全件取得できなかった履歴欠落とは区別する。

### 転送仕様

追加情報を送るため、本指示では **Diag1 v3** を採用する。OP0～15、OP16/17の番号、feature bit 8を維持。v2のレイアウトを同じ版のまま変更しない。新CLIはv1/v2/v3を分岐し、旧版にない件数は推定せずnullにする。旧版スロットの読出しは従来の規則を使う。未知版は未対応と明示する。

`include/mux_diag1.h`、`src/mux_diag1.c`、`scripts/scan_rate_diag.py` の版、件数、長さ、ページ数、valid mask、証跡オフセット、静的assertを同期する。`src/commands.c` と `include/mux_dma.h` の上限・型幅も確認。OP8凍結、snapshot_id・reset_id、USB/ADCの更新検査、RESET失効を維持する。新旧の総バイト数とRAM差を報告する。

### 必須の合成試験

| 条件 | 本体件数 / 候補 / 保存 / 省略 | 確認内容 |
|---|---|---|
| なし | 0 / 0 / 0 / 0 | 前回のスロットが残らない |
| a0相対で −100 / −20 / +40 | 0 / 1 / 1 / 0 | 占有のみ40 cycles。生時刻が読める |
| 本体時刻異常のみ | 0 / 1 / 1 / 0 | UNKNOWN、異常連番を保持 |
| 時刻異常の後に正常1件 | 1 / 2 / 2 / 0 | 正常な末尾も欠けない |
| 正常4件 | 4 / 4 / 4 / 0 | 上限ちょうど |
| 本体重複5件、最後だけNVIC矛盾 | 5 / 5 / 4 / 1 | 最初の4件を保存、全体はUNKNOWN |

占有のみの例は境界処理用の人工入力。実機で起きたことを意味しない。F2-1の混在、DWT周回、リング上書き、公開途中の読取りも試す。

## 4. F2-3　計測終了後に残る処理を検証する

対象 [USBのu2以後](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L614)・[ADCのa2以後](https://github.com/310u/libhmk/blob/5a5f3c0/src/mux_diag1.c#L1492)・[ADC呼出側](https://github.com/310u/libhmk/blob/5a5f3c0/src/hardware/at32f405xx/analog.c#L2548)

影響量は未測定。基準版と修正版を同一ツールチェーン・最適化・D01設定で別々にビルドし、各ELFを保存する。シンボルがインライン化された場合は割り込みベクタから実ハンドラを追う。

```bash
E=mochiko40he_matrix_16k_hw_dma_mux_diag1
ELF=".pio/build/$E/firmware.elf"
# PlatformIOが使用したツールチェーンのbinをPATHに追加しておく
arm-none-eabi-objdump -d -S "$ELF" > "$E.disasm"
arm-none-eabi-nm -n -S "$ELF" > "$E.symbols"
```

1. HS/WKUPのu2取得から例外復帰命令までを追う。全期間・C1別の占有統計、最大値更新、release公開、最新連番、更新終了処理、呼出元の復帰を含める。
2. ADCのa2取得から復帰までを追う。正常公開、保留、再試行、初回故障、複数証跡同時更新で、経路集計、直前正常値、証跡更新、バリア、関数呼出しを比較する。
3. a2に依存しない経路選択・保存先決定等は可能な限りa2前へ移す。u2/a2確定後は時刻依存の最小限の保存・加算・公開に絞る。重い処理が残る場合は削減案と残す理由を報告する。計測値を使う集計を再帰的に測らない。公開済みスロットの書換え、全リング再走査、割り込み禁止追加、待機は禁止。
4. 経路別に測定終点と復帰のアドレス、残る命令数・分岐・呼出先・最大反復数を前後比較する。命令数をそのままcyclesに換算しない。実測できない時間は未測定と記す。例外入口・復帰やu2後の処理は占有残差に残り得る。a2以後はinclusiveに含まれない。
5. `core=a1-a0`、`post_core=a2-a1`、`inclusive=a2-a0` を同一ADC連番で検証する。15,551 / 15,552 / 15,553 cyclesで周期超過が偽 / 真 / 真となること。測定外の負荷で判定が変わり得る境界事例は実時間の余裕を断定しない。独立した最大値を引いて補正しない。

## 5. F2-4　Cppcheck両構成の復旧

[Fix1のCI](https://github.com/310u/libhmk/actions/runs/51603653128) では全11構成のビルド、Native Tests、Clang-Tidyが成功し、[通常](https://github.com/310u/libhmk/actions/runs/51603653128/job/159498319382)・[rev22](https://github.com/310u/libhmk/actions/runs/51603653128/job/159498319236) のRun Cppcheckが終了コード1。詳細は標準エラーからファイルに転送されており、**警告ID・原因は未確定**。

1. 変更前に両ジョブの `cppcheck-report-<keyboard>` を取得し、`cppcheck-<keyboard>.txt` を確認する。取得できない場合は基準コミットで下記を再現する。既知の警告もレポートに入るため、commonと機種別のbaselineを照合する。
2. 各診断のID、ファイル、行、該当式、機種、原因を記録する。必要に応じて成功した親 `fd50716` と同条件で比較し、新規警告と既存警告の行移動を分ける。最初に基準版の失敗を切り分け、F2-1～3適用後も再実行する。
3. 原因箇所を最小差分で修正する。volatile、メモリ順序、DWT周回、符号・型幅、ISRの処理順を壊さない。既知警告の行移動だけなら同一ID・同一式を確認し、必要な行番号だけ同期して証拠を添える。新規baseline登録、一括抑制、解析対象除外、終了コード無視、CI緩和で通さない。

### ローカル再現例

[build.yml](https://github.com/310u/libhmk/blob/5a5f3c0/.github/workflows/build.yml) に合わせる。リポジトリ直下のBash、PlatformIO導入済みの仮想環境で実行する。機種間の生成物を混ぜないよう、可能なら機種ごとに独立した作業ツリーで実行する。

```bash
set -euo pipefail
python -m pip install cppcheck==1.5.3
cppcheck --version  # 2.22.0
python -m unittest scripts.test_cppcheck_prepare
failed=0
for k in mochiko40he mochiko40he-rev22; do
  python setup.py -k "$k"
  pio run -e "$k" -t compiledb
  cp compile_commands.json "compile_commands.$k.orig.json"
  extra=()
  if [[ "$k" == mochiko40he-rev22 ]]; then
    extra+=(--require-define MOCHIKO_R22=1)
  fi
  python scripts/cppcheck_prepare.py --input compile_commands.json \
    --output "compile_commands.$k.cppcheck.json" \
    --header-dir ".cppcheck-defines-$k" "${extra[@]}"
  cat scripts/cppcheck-baseline/common.txt "scripts/cppcheck-baseline/$k.txt" \
    > "cppcheck-known-$k.txt"
  if ! cppcheck --project="compile_commands.$k.cppcheck.json" \
    --enable=warning,style,performance,portability --inline-suppr \
    --suppress=missingIncludeSystem --suppress=unusedFunction \
    --exitcode-suppressions="cppcheck-known-$k.txt" --error-exitcode=1 \
    2> "cppcheck-$k.txt"; then
    cat "cppcheck-$k.txt" >&2
    failed=1
  fi
done
exit "$failed"
```

通常とrev22のCI対象がD01固有コードまで含むかをコンパイル定義で確認し、含まれない場合はD01のcompiledbでも補足解析する。生成物は実装コミットに含めない。

## 6. 回帰試験・提出物・実機移行条件

先に失敗するテストを作成し、FW、転送、CLIを一体で直す。`test/test_mux_diag1/test_mux_diag1.c`、`scripts/mux_phase_harness.c`、`scripts/test_mux_phase_integration.py`、`scripts/test_scan_rate_diag.py` を対象とする。Cのイベント投入から照合、証跡選択、凍結、ページ転送、Python復元、JSONまで通す。旧版の固定入力と意図的な破損入力も別に用意する。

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

### 完了報告のチェックリスト

- [ ] F2-1・2の各入力に対する基準版と修正版の差、保存連番、件数、理由、残差、取得成否を示す。既存v1/v2の正常データとv3の往復試験が成功する。
- [ ] F2-3の逆アセンブル比較、Flash/RAM差、ADCにUSBが割り込む場合のスタック、OP8凍結時間を報告する。通常C1にD01の命令・RAMが混入していないことを確認する。
- [ ] F2-4の診断一覧、修正根拠、両構成の結果、CIリンク、Native・Sanitizer・Pythonのテスト件数、全FWビルド結果を記載する。未実施項目は理由を付けて分ける。
- [ ] 既存判定、C0退避、再試行期限、NVIC、C1世代の回帰がないことを確認する。CI未解決や証跡欠落が残る間は原因判定を保留する。

### 実機測定は別工程

実機書込みの指示後、[Fix1第8節](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix1.md#8-検証と報告) の条件で試行名を `B13Diag1Fix2_D01_01` ～ `_03` とし、同一コミットのFWとCLIを使う。USB再接続ごとに30秒、無操作、hmkconf終了、MUX delay 2 µs、RGBと接続条件固定、診断RESETなし。before・phase・afterのJSONとsnapshotテキストを保存する。通常C1も同条件で比較する。

初回故障、最大T0、最大USBなしT0、初回再観測期限失敗を分け、同じADC連番の時刻、重複、残差、証跡件数、NVIC状態、経路、周期超過を並べる。欠測や矛盾は件数と理由を示し、確定残差の分布から除外する。正常公開の周期超過が増えた場合は診断負荷を先に評価する。USB本体の約1,700 cyclesの重複と、占有分控除後の通常群への復帰が複数起動で再現するかを報告する。B1.4移行は別途判断する。
