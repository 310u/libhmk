# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 Fix3 実装指示書

2026-12-25　AT32F405RCT7・D01  
実装基準 [Fix2 f5d6408](https://github.com/310u/libhmk/commit/f5d6408782eee3b6c62026b408d33ebba826d966) ｜ [Fix2 実装指示書](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix2.md)

## 1. 対象と完了条件

約1,700 cyclesの遅延調査に入る前に、異常時の記録回収と計測範囲の確認を完了する。作業はFix2を含む実装ブランチで行う。この文書の保存先は指示書専用。

| ID | 優先度 | 作業 | 必須成果 |
|---|---|---|---|
| F3-1 | P1 | 複合異常で残差無効理由が失われる経路を修正 | 再現2例がFWからCLIまで通り、両残差はnull。転送破損は拒否 |
| F3-2 | P1 | USBのu2後とADCのa2後に残る処理を逆アセンブルで評価 | 同条件のELF比較、経路別の命令数・根拠・計測上の限界を記載した報告書 |

D01の診断処理に限定する。通常C1、NVIC設定、USB処理の優先度、ADC・DMA・TMR2、ガード、再試行期限、公開条件、C0退避は変更しない。Diag1 v3のフィールド配置・番号・サイズ、OP0～17、v1/v2読取り、Fix2の保存件数と生集計を維持する。B1.4の実装、実機書込み、遅延原因の確定は別工程とする。

## 2. F3-1　分類と残差無効理由の整合

参照 [FWの完全性判定](https://github.com/310u/libhmk/blob/f5d6408/src/mux_diag1.c#L1382)・[分類と残差](https://github.com/310u/libhmk/blob/f5d6408/src/mux_diag1.c#L1409)・[理由コード](https://github.com/310u/libhmk/blob/f5d6408/include/mux_diag1.h#L177)・[CLIのv3検査](https://github.com/310u/libhmk/blob/f5d6408/scripts/scan_rate_diag.py#L6172)

### 2.1 先に再現する2経路

ADC入口a0を100,000、first_t0を102,539、a1をfirst_t0より後に設定する。以下はa0からの相対cycles。T0は [0, 2539)。標準は同一世代、履歴欠落なし、OTGHSとWKUPは優先度0、DMA1_CH1は1。正常な重複イベントはDMA1 active、RETTOBASE=0とする。異常条件はテスト入力で作る。

**A　USB優先度不一致、重複イベントなし**

OTGHS=0、WKUP=1をNVICスナップショットに入力し、USBイベントを投入しない。Fix2では `usb_prio_mismatch` が立ち、分類はUNKNOWN、占有は不完全になる。一方、個別の矛盾件数が0なので残差理由がUNKNOWN_CLASS（1）に落ち、CLIが拒否する。DMA1の優先度だけが異なる試験と分ける。

**B　先行イベントのu2欠落と正常重複の混在**

1. 連番1のu0/u1を −100/−20とし、時計コールバックを無効にしてu2を未取得にする。時刻0を欠測値として使わない。
2. 連番2では時計を戻し、u0/u1/u2を100/1800/2300とする。両件を同じADCの照合対象に含める。
3. 連番1のログがT0に届いたかは不明。連番2でUSB重複自体は確定する。Fix2ではYESが先に選ばれ、残差理由の分岐が先行欠測を拾えずUNKNOWN_CLASS（1）になる。

Bは区間処理を検証する合成入力。実機でこの順序を観測したという意味はない。

| 項目 | Aの期待値 | Bの期待値 |
|---|---|---|
| USB分類 / 分類不能理由 | UNKNOWN / PRIORITY_INCONSISTENT（6） | YES / NONE（0） |
| 残差無効理由 | CONTRADICTION（2） | LOG_INVALID（4） |
| 個別矛盾件数 | 0 | 0 |
| 本体重複 / 占有の生集計 | 0 / 0 | 1700 / 2200 |
| 占有完全性 / 確定占有 | false / null | false / null |
| 本体件数 / 候補 / 保存 / 省略 | 0 / 0 / 0 / 0 | 1 / 2 / 2 / 0 |
| 本体残差 / 占有残差 | null / null | null / null |

両ケースで残差有効フラグはともに0、従来の残差キーもnull、CLI終了コード0、diag1.statusはok。Bでは連番1のu2はnull、連番2の生時刻は保持する。占有生集計が本体重複を上回っても、完全性を推定しない。

### 2.2 FW修正方針

[集計関数](https://github.com/310u/libhmk/blob/f5d6408/src/mux_diag1.c#L1109) で、分類は「重複の有無を判定できるか」、残差は「重複時間を確定できるか」として独立に扱う。既存の分類順序と有効条件を保ち、無効理由を事象フラグから決める。

| 無効時の優先順 | 条件 | residual_reason |
|---|---|---|
| 1 | generation_mismatch | GENERATION_MISMATCH（6） |
| 2 | missing_history | MISSING_HISTORY（7） |
| 3 | usb_prio_mismatch または contradiction_event_count > 0 | CONTRADICTION（2） |
| 4 | invalid_time_possible | INVALID_TIME（3） |
| 5 | log_invalid_t0 または log_missing_possible_t0 | LOG_INVALID（4） |
| 6 | 重複長がT0を超える | OVERLAP_EXCEEDS_T0（5）。破損検査を維持 |
| 7 | その他 | UNKNOWN_CLASS（1）。通常の不完全経路では到達させない |

- 優先度設定の矛盾には既存のCONTRADICTIONを再利用する。分類理由と残差理由は別の列挙型。個別矛盾件数やUSBイベントを水増ししない。判定に使うのはOTGHSとWKUPの相互不一致を示す専用ビットに限定する。
- ログ欠測の判定を最終的なunknown_reasonだけに依存させない。保存上限4件を超えた事象も集計する。通常時のYES/NOと、時刻が完全な個別NVIC矛盾で占有確定値が残る動作を維持する。
- v3のCLIで理由1を一律許可しない。既存の許容集合（2、3、4、6、7）を維持する。Fix2の不整合レコードを推測で正常化しない。v1/v2の互換処理は変更しない。

### 2.3 必須テスト

`test/test_mux_diag1/test_mux_diag1.c` でA・Bを先に再現する。`scripts/mux_phase_harness.c` と `scripts/test_mux_phase_integration.py` に両シナリオを追加し、実際のNVIC記録・USB投入・ADC照合・max_t0証跡・OP8凍結・OP16/17転送・JSON復元を通す。最終フィールドの直接代入だけで済ませない。

| 追加条件 | 検証すること |
|---|---|
| Bの連番1だけ | UNKNOWN / LOG_END_MISSING、残差理由4 |
| Bの連番2だけ | YES、残差839 / 339、占有完全 |
| AとBの併発 | 優先度不一致が優先。理由2、両残差null |
| 履歴欠落と優先度不一致 | 履歴欠落が優先。理由7 |
| 通常設定かつイベントなし | NO、両残差2539 |
| DMA1優先度だけ異常、イベントなし | 従来どおりNO。Aの判定を拡張しない |
| 5件目だけ個別NVIC矛盾、時刻完全 | UNKNOWN、理由2、占有完全、先着4件を保存 |

`scripts/test_scan_rate_diag.py` では不完全なのに理由1、確定占有値あり、残差有効、保存件数不整合をそれぞれ独立に破損入力として拒否する。正常な不完全記録と破損記録のテストを分ける。

## 3. F3-2　u2・a2以後の処理量を実ELFで比較する

参照 [USB公開処理](https://github.com/310u/libhmk/blob/f5d6408/src/mux_diag1.c#L589)・[ADC終了側](https://github.com/310u/libhmk/blob/f5d6408/src/hardware/at32f405xx/analog.c#L2576)・[ADC統計更新](https://github.com/310u/libhmk/blob/f5d6408/src/mux_diag1.c#L1570)

### 3.1 比較条件

Fix1（`5a5f3c0`）、Fix2（`f5d6408`）、Fix3実装版の3つを独立したクリーンな作業ツリーでビルドする。Fix1→Fix2で前回の削減効果、Fix2→Fix3で今回の差を確認する。Fix3はコード変更を先にコミットし、そのSHAで評価後、報告書を別コミットにすると再現しやすい。

各版のSHA、D01環境名、PlatformIO・GCC・binutilsの版、最適化、LTO、定義、ELFのSHA-256を記録する。条件差があれば揃えて再比較する。実機用の最適化を維持し、計測専用の関数呼出しやログを追加しない。

各作業ツリーのルートで以下を実行する。Bashを使用し、PlatformIOが使用するツールチェーンのbinをPATHに入れる。出力先は作業ツリー外で版ごとに分ける。

```bash
set -euo pipefail
E=mochiko40he_matrix_16k_hw_dma_mux_diag1
OUT="$(mktemp -d)"
echo "$OUT"
git rev-parse HEAD > "$OUT/revision.txt"
pio --version > "$OUT/versions.txt"
arm-none-eabi-gcc --version >> "$OUT/versions.txt"
arm-none-eabi-objdump --version >> "$OUT/versions.txt"
LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
pio run -e "$E" -v > "$OUT/build.log" 2>&1
ELF=".pio/build/$E/firmware.elf"
cp "$ELF" "$OUT/firmware.elf"
sha256sum "$ELF" > "$OUT/sha256.txt"
arm-none-eabi-objdump -d -S "$ELF" > "$OUT/disasm.txt"
arm-none-eabi-nm -n -S "$ELF" > "$OUT/symbols.txt"
arm-none-eabi-size "$ELF" > "$OUT/size.txt"
python scripts/check_memory_budget.py --keyboard mochiko40he --elf "$ELF"
python scripts/summarize_stack_usage.py --build-dir ".pio/build/$E" --keyboard mochiko40he
```

### 3.2 数え方と評価経路

1. ベクタから実ハンドラを確認する。u2はUSBログ終了、a2はADC診断込み終了のDWT CYCCNT読出し命令を特定する。関数名やCの行だけで境界を決めない。間接呼出し、インライン化、末尾分岐も追う。
2. 読出し命令の**次の命令から、例外復帰を開始する命令を含むところまで**を数える。時計関数からの復帰、呼出先内部、バリア、レジスタ復元を含める。ハードウェアの例外復帰動作は別扱い。命令のバイト数と命令数を区別し、分岐の両側を同時に加えない。
3. USBはHSとWKUPを分け、C1有効時の通常更新と最大値更新、C1無効時を比較する。全期間・C1別集計、連番のrelease公開、更新終了まで追う。ADCは正常公開、保留、再試行後公開、初回故障、証跡複数更新を対象に、経路別集計、直前正常値、証跡ループ、呼出元の復帰を含める。
4. 各経路で分岐条件、反復回数、呼出先、実行命令数または根拠付きの上下限を示す。成立しない条件を混ぜて最大値を作らない。呼出先が追跡不能なら未確定部分を明記する。前倒しした処理がu2/a2の前に移っただけか、ISR全体でも減ったかを分ける。
5. 命令数からcyclesを断定しない。u2後の処理はUSB占有残差に残り得る。a2後の処理はinclusiveに入らない。周期境界15,552 cycles付近の余裕は静的解析だけでは決められない。別イベントの最大値を差し引かない。

### 3.3 提出物

実装側に `docs/Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix3_Timing.md` を追加する。以下の列で1経路・1版につき1行を記録し、読出しと復帰位置の短い逆アセンブル抜粋を添える。

| 版・SHA | IRQ・経路 | u2/a2読出しアドレス | 復帰アドレス | 呼出先・反復条件 | 命令数または範囲 | 前版との差と理由 |
|---|---|---|---|---|---|---|
| 記入例の形式 | HS・C1通常 | 実ELFから記入 | 実ELFから記入 | 通過した処理 | 根拠を併記 | 境界移動と総量を区別 |

評価結果に基づき残存処理を説明する。削減目標値は設けない。追加の最適化を行った場合は変更後のELFで評価をやり直す。ELF、全逆アセンブル、生成されたビルドファイルはコミットしない。実ELF未取得の場合は評価未完了とし、Cソースの比較だけで合格にしない。

## 4. 回帰試験と完了報告

Fix3実装版で以下を実施する。Sanitizer試験後は通常のビルド設定を再生成する。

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

- [ ] A・Bの修正前の失敗と修正後の結果を示す。生時刻、分類理由、残差理由、完全性、件数、JSON、CLI終了コードを照合する。
- [ ] 旧版読取り、Fix2の欠測・証跡上限、世代失効、通信断、15,551 / 15,552 / 15,553 cyclesの周期判定が維持される。
- [ ] 通常版・rev22のCppcheck、Clang-Tidy、Native、Sanitizer、Python、全FWビルドの結果とCIリンクを示す。失敗・スキップ・未実施を区別する。
- [ ] 3版の比較資料、Flash/RAM差、ADC中にUSBが割り込む場合のスタック評価、通常C1への影響有無を報告する。計測外の時間を実測していない場合は未測定と明記する。

両項目の完了後にD01実機測定へ進めるかを判断する。実機測定条件は[Fix2第6節](./Mochiko40HE_Phase3-C1.2_UnitB1.3-Diag1_Fix2.md#6-回帰試験提出物実機移行条件)を引き継ぎ、試行名を `B13Diag1Fix3_D01_01` ～ `_03` とする。今回の静的評価だけで約1,700 cyclesの原因を確定しない。
