# Mochiko40HE｜Phase 3-C1.2 Unit B1.3-Diag1 実装指示書

2026-12-24　対象 AT32F405RCT7・C1比較版　基準 [310u/libhmk@4048780](https://github.com/310u/libhmk/commit/40487800694edb155787bb85efa1eb4717422ca4)

## 1. 今回の判断課題

**ADC DMA ISRの入口から初回観測までに生じる約1,700 cyclesの追加遅延を、同じISRに割り込んだUSB HS処理で説明できるかを調べる。** 216 MHzで約7.87 µs、MUXの1ステップは1,944 cycles（9 µs）。平均処理時間が短くても、観測が1ステップ遅れるとGPIOとADC残数の組み合わせが変わる。

今回実装するのは **D01（優先度・RGB設定を維持した診断版）** とホスト側の取得・検証機能。D02～D04は結果に応じた次の比較案とする。計測が正常なら、USB仮説が否定された場合もDiag1の目的を達成したと扱う。

### 測定の出発点

| 指標 | B13Fix1_A01 通常版 | B13Fix1_P01 詳細計測版 |
|---|---:|---:|
| 初回故障までの時間 | 300 ms | 305 ms |
| 直前の正常ISR時間 | 10,149 | 12,198 |
| 故障時の入口間隔 | 15,526 | 15,554 |
| 入口→初回t0の最大 | 1,884 | 2,037 |
| 入口→GPIOの最大（初回故障経路） | 1,938 | 2,099 |
| 旧判定の初回故障 | TC・ADC_RANGE（6/1） | HT・GPIO_RANGE（6/4） |
| 再観測直後の故障 / 追跡件数 | 0 / 4 | 0 / 3 |

時間の単位は明記のない限りCPU cycles。P01のT0平均は338.6。最大との差は1,698.4。T2・T5・T7・T10でも最大と平均の差が約1,650～1,715に集まる。各最大値は別のISRで発生し得る。起動時刻の近さや最大値だけでUSB列挙を原因と決めない。

## 2. 基準構成と変更範囲

| 対象 | 参照箇所 | 実装内容 |
|---|---|---|
| USB | [board.c](../src/hardware/at32f405xx/board.c) L187–220、L320–326 | OTGHSとWKUPの入口・出口、要因記録 |
| USB状態 | [usb_runtime.c](../src/usb_runtime.c) L120付近 | mount、suspend、resumeの時刻と回数 |
| ADC | [analog.c](../src/hardware/at32f405xx/analog.c) L2380–2666、L2938–3122、L3211 | C1の時刻と試行列の紐付け、全出口の確定 |
| 診断 | [mux_dma.h](../include/mux_dma.h)、[mux_dma.c](../src/mux_dma.c)、[commands.c](../src/commands.c) | 集計、初回事象、同一世代スナップショット |
| ホスト | [scan_rate_diag.py](../scripts/scan_rate_diag.py) | 取得、整合性検査、JSON、要約 |
| ビルド | [setup.py](../setup.py)、[build.yml](../.github/workflows/build.yml) | D01専用環境と成果物を追加 |

- 通常C1の `mochiko40he_matrix_16k_hw_dma_mux` を継承し、提案フラグ `HMK_MUX_DMA_USB_DIAG=1` をD01だけに定義。環境名は `mochiko40he_matrix_16k_hw_dma_mux_diag1`。T0～T11の詳細計測は無効。通常版・C0・C1-P・onestep・他機種には新しい採時、集計、専用バッファを残さない。
- HCLK/TMR2 216 MHz、ADC 27 MHz、N=1944、K=540、実測時MUX delay 2 µs。B2の両採用フラグ0、旧判定公開、試行上限3、first_t0起点の期限1943以下、両公開ガード、tail、ADC列検査、C0退避、first-fault保持を維持する。
- NVICはGROUP_4、OTGHS/WKUP=0、DMA1 CH1・DMA2 CH1=1、SysTick=15が想定値。初期化完了時に実際のPRIGROUP、論理優先度、外部IRQの有効状態、SysTickのTICKINT、クロックを取得する。SysTickに外部IRQ用のEnable読出しを使わない。想定外なら値を残し、勝手に再設定しない。
- RGBは既存のTMR1・DMA1 CH2構成と実際の点灯設定を維持。DMA調停優先度とNVIC優先度を区別する。TinyUSB 0.20.0本体、USB記述子、ポーリング設定、ブートローダー、Flash設定は変更しない。

## 3. P0　USBとADCの時系列を同じ時計で取る

### 3.1 USB側

1. `OTGHS_IRQHandler` と `OTGHS_WKUP_IRQHandler` を別IDで記録する。冒頭で既存のDWT CYCCNTを採時し、`tud_int_handler(1)` を従来どおり1回だけ呼び、戻り直後に再採時する。ハンドラ自身のログ確定処理と例外出入りは測定範囲外であることを明記する。
2. TinyUSB処理前に、対象SDKの定義とクロック状態を確認のうえ、非破壊で読めるGINTSTSとGINTMSKを各1回取得する。`pending = GINTSTS & GINTMSK` を保存し、USBRST、ENUMDNE、RXFLVL、OEPINT、IEPINT、SOF、USBSUSP、WKUINT、その他を複数ビットのまま集計する。WKUPやクロック停止中に安全性を確認できないレジスタは未取得にする。FIFO、GRXSTSPの読出し、要因のクリア、SOFの追加有効化は禁止。要因の同時成立とISR回数を区別する。
3. 入口時にDMA1 CH1のNVIC active状態を採り、可能ならSCB ICSRのRETTOBASEも保存する。USB中のIPSRだけでは中断元を識別できない。DMA1 activeだけでもC0とC1は区別できないため、後述のC1の時刻窓とも照合する。
4. USB用の固定長リングを設ける。初期案は16件。各要素に連番、IRQ種別、開始・終了、要因、active情報、有効性を保存する。USB側だけが書き込み、ペイロード確定後に連番を公開する。両USB IRQが同優先度で相互にネストしない条件を確認する。上書き・未確定・読出し中の更新を検出し、欠落を0件扱いしない。
5. `usb_runtime.c` にある既存コールバックの処理を維持し、初回mountと直近の状態遷移を保存する。コールバック実行時刻はメインループ上の通知時刻。バス上のENUMDNEやUSBRSTとは別に扱う。初期化前に発生したイベントの有効性も区別する。

### 3.2 ADC側

- `analog_mux_dma_isr()` の既存 `entry_cycle` をT0起点に使う。`analog_mux_ext_scratch[0].t0_delta` と初回GPIO直前時刻を流用する。外側のDMA1ハンドラ入口とハードウェア完了時刻は別物。今回のT0だけでISR開始前の待ち時間を説明しない。
- **入口から初回観測までの追加処理は最小化する。** ADC側のフラグを入口採時後に立てるだけでは、その間に来たUSBを取り逃がす。USB側の履歴とDMA activeを使い、入口採時直後の事象も後から復元する。過去のエントリを誤採用しないよう、前回消費済みの連番と開始世代を管理する。
- 初回および追加観測中は既存の読出し順序を維持する。開始期限確認からADC beforeまでに新規処理を挿入しない。各試行のt0/t1、初回判定時刻、実際の追加開始時刻、tail結果を既存データから取得する。
- 照合・コピーは全観測終了後に行い、ステージング後の最終公開ガードとcommitの間には入れない。正常公開、初回HT保留、初回・二次故障、ガード失敗、commit失敗の全経路で1 ISRにつき1回だけ確定する。既存出口時間に含む診断処理と、出口採時後の残存処理を明示する。
- USB自体の中断時間は観測期限や公開判定から差し引かない。中断中もTMR2、GPIO DMA、ADCは進む。補正値はホスト分析専用とする。

### 3.3 区間判定

| 区間 | 半開区間の定義 |
|---|---|
| T0 | ISR入口から初回t0まで |
| 初回観測 | 初回t0から初回t1まで |
| 再観測準備 | 旧列の最終t1から最初の追加t0まで。未開始なら判定終了まで |
| 追加観測 | 実行された各追加試行のt0からt1まで |
| 後段 | 観測終了後から同一ISRの出口採時まで |

入口を原点とし、短い測定区間で `uint32_t(timestamp - entry_cycle)` を使う。生の絶対値を大小比較しない。窓の外から始まる履歴は符号付き相対時刻等で切り分け、全ての差分が半周未満であることを保証する。USB区間と対象区間の共通部分の長さを集計し、複数USBは区間の和集合を取る。未確定の境界や隙間は未分類にする。

DWTは216 MHzで約19.88秒ごとに周回する。30秒測定では周回するため、長期の順序にはイベント連番・起動後ms・reset_id・start_serialを併用する。累積cyclesは64 bitで保持する。世代変更やリング欠落時は因果判定不能として件数を残す。

## 4. P0　残す証跡と集計

USB入口では固定長の記録だけを行い、文字列生成・浮動小数点・動的確保・待ちループ・新規の全割り込み禁止を入れない。下表の名前は例。FWとCLIで単位・母数・未取得表現を一致させる。

| レコード | 必須項目 |
|---|---|
| 構成・期間 | バージョン、snapshot_id、reset_id、start_serial、実効NVIC、HCLK、N/K、C1開始時刻、観測終了時刻・終了理由、初回mount時刻 |
| USB全体とC1稼働中 | HS/WKUP別件数、最大・累積cycles、1,500～1,900両端含む件数、要因別件数、初回USBRST・ENUMDNE、最大時の要因 |
| ADCとの重複 | USBイベント数、USBが重なったADC ISR数、T0・初回観測・再観測準備・追加観測・後段ごとの件数と重複cycles、欠落・世代不一致件数 |
| T0分布 | USB重複あり・なし・不明の各群で件数、合計、最大、1,200超件数。既存GPIO遅延とは別に集計。分位点を出す場合はヒストグラム境界を明記 |
| 個別証跡 | 初回T0超過、最大T0、USBなし最大T0、初回故障、初回再観測期限失敗。重複する事象は同じIDを参照してよい |

**個別証跡には同一ADC ISRの値を一組で保存する。** ADC連番、入口・初回t0・GPIO直前・出口、直前正常ISR入口・時間・CNT、HT/TC、境界、旧列件数・全試行件数、旧判定・比較判定理由、実公開結果、最初の故障との対応を含める。最大値だけを別イベントから組み合わせない。

全試行（最大3）についてt0/t1、ADC before/after、GPIO before/after、ODT、CNT before/after、DMAフラグ、tail_validとtail CNT/GPIO、各試行の比較拒否理由を保存する。旧試行と追加試行を識別する。P01の1回目が採用されなかった理由を検証できるようにする。

重複したUSBの連番、IRQ、入口・出口、GINTSTS、GINTMSK、DMA active、重複長を添える。保存上限を超えたら省略数と判定可能性を明記。集計を続けても初回事象を上書きしない。C0退避後のUSB診断通信でC1の最大値や初回証跡を更新しない。

## 5. P1　HIDとPython

1. OP0～15のID、版、転送長、キー、意味を保持する。基準版はOP15とfeature bit 7まで使用済み。実装時に空きとビット幅を再確認し、提案としてOP16情報・OP17ページ、feature bit 8、Diag1 v1を割り当てる。非対応FWに新OPを送らない。
2. OP8で凍結する同一世代にDiag1を含める。OP16で別世代を作らない。ISR更新中の不整合を検出し、既存の再試行上限・失効処理に従う。USBとADCは別の書き手なので、単一の非ネスト前提の更新カウンタを両ISRから操作しない。USBがADCやUSBコマンドの完了を待つ構造は禁止。
3. `--mux-phase --phase-json` で `diag1.info`、`diag1.record`、`diag1.status` を取得する。Raw HIDは1要求ずつ。未測定はnull、正常な0件は0、旧版はunsupported。RESET失効・ページ破損・ID違い・通信断は区別し、取得済みJSONを保持して異常終了する。自動RESETやOP8の再取得で証跡を消さない。
4. ホストでは `T0_raw = first_t0 - entry`、`T0_residual = T0_raw - USB重複cycles` を同一イベントから計算する。残差には例外出入り・計測命令も残る。重複長がT0を超える、証跡が欠ける、世代不一致の場合は残差を無効とし、負値を0に丸めない。
5. 対象C1 ISR数 = T0重複あり + なし + 不明。T0超過数も同様に照合する。1 ISR内にUSBが2回来ても該当ADC ISRは1件。複数のUSB要因別件数の和はIRQ数と一致しなくてよい。

## 6. 回帰試験とビルド

FWと同じ区間判定関数に模擬時計・模擬USB履歴を渡して試験する。最終カウンタの直接代入だけでは合格としない。

| 模擬条件（cycles） | 期待結果 |
|---|---|
| T0=[0,2037)、USB=[100,1798) | 重複1,698、残差339。P01を参考にした合成例で、USB実測値ではない |
| T0=[0,1884)、USB=[80,1760) | 重複1,680、残差204。A01を参考にした合成例 |
| T0=2,037、USBなし、記録完全 | USBなしの遅延として保存。残差2,037 |
| USBが初回t0と同時に開始 | T0との重複0。初回観測側に分類 |
| USBがISR入口前に完了 | T0へ加算しない。ISR開始前の待ち時間は別評価 |
| USBが入口直後、ADC側の診断フラグ設定前に開始 | 履歴とactive情報から復元、復元不能なら不明 |
| 同一T0にUSBが2回、別のUSBが再観測中に1回 | イベント数・該当ISR数・区間別時間を分離 |
| 入口0xFFFFFF00から同じ試験 | 周回なしと同じ結果 |
| リング一周超、書込み途中、RESET、start_serial変更、C0移行 | 誤対応なし。欠落をUSBなしに含めない |
| OP17先頭・途中で通信断、旧FW、異なるID | 部分JSON保持、失敗理由、不要な再送なし |

実測回帰としてA01のTC・ADC105・GPIO8・CNT1835・tail境界通過、およびP01のHT・初回ADC49・GPIO7・ODT1・CNT 69→543→885を保持する。ログにないADC after等を実測として補完しない。合成値は明記する。既存Fix1の期限境界、キャッシュ等価性、旧判定公開、故障保存、follow集計を全て残す。

リポジトリ直下で実行する。新環境名を変更した場合は以下とCIを合わせる。

```bash
python setup.py -k mochiko40he && pio test
python -m unittest discover -s scripts -p test_scan_rate_diag.py -v
python -m unittest discover -s scripts -p test_mux_phase_integration.py -v
LIBHMK_NATIVE_SANITIZERS=1 python setup.py -k mochiko40he && pio test
LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
E=mochiko40he_matrix_16k_hw_dma_mux_diag1
pio run -e mochiko40he -e mochiko40he_matrix_16k_hw_dma_audit -e mochiko40he_matrix_16k_hw_dma_mux -e mochiko40he_matrix_16k_hw_dma_mux_profile -e mochiko40he_matrix_16k_hw_dma_mux_onestep -e "$E"
python scripts/check_memory_budget.py --keyboard mochiko40he --elf ".pio/build/$E/firmware.elf"
python scripts/summarize_stack_usage.py --build-dir ".pio/build/$E" --keyboard mochiko40he
```

CIの静的解析を通し、通常C1とD01のFlash・RAM差、ADC中にUSBが入る場合のネスト込みスタック見積り、逆アセンブル上のT0追加命令とUSB入口・出口の計測負荷を報告する。D01のbin・elf・SHA256・ビルド情報は独立した診断用成果物にし、通常配布ZIPには含めない。

## 7. 実機測定

最初はD01だけを測る。FW書込みは別途明示された場合に行う。既存と同じPC・USBポート・ケーブル、RGB設定、MUX delay 2 µs、hmkconf終了、無操作、診断RESETなし。各試行でUSBを再接続し、D01_01～03の3回を採る。30秒は取得までの待機時間であり、C1実稼働時間はログから求める。可能なら同一コミットの通常C1も同条件で再測定する。

```powershell
$run = "B13Diag1_D01_01"
if (Get-ChildItem -Filter "${run}_*") { throw "試行名を変更してください" }
Start-Sleep -Seconds 30
python scripts/scan_rate_diag.py --mux-fault --fault-json "${run}_before.json"
if ($LASTEXITCODE -ne 0) { throw "before failed" }
python scripts/scan_rate_diag.py --mux-dma | Tee-Object "${run}_snapshot.txt"
if ($LASTEXITCODE -ne 0) { throw "snapshot failed" }
python scripts/scan_rate_diag.py --mux-fault --fault-json "${run}_after.json"
if ($LASTEXITCODE -ne 0) { throw "after failed" }
python scripts/scan_rate_diag.py --mux-phase --phase-json "${run}_phase.json"
if ($LASTEXITCODE -ne 0) { throw "phase failed - preserve partial JSON" }
```

各試行で4ファイル、コミット、FW識別子、接続条件を残す。before/afterの初回故障IDと本体を照合し、二次故障数の変化を分けて報告する。故障時のN/Kはfirst-faultを使い、退避後のsnapshot設定と混同しない。

## 8. 判定と次工程

**診断機能の合格条件** は、既存回帰試験成功、採用フラグ0、同一世代保証、試行記録と件数の整合、USB有無の誤分類0、欠落の可視化、通常版の計測負荷増加なし。診断の影響で通常公開・再観測ISRの15,552 cycles以上が増えた場合は、計測負荷を削って再評価する。初回故障処理は別集計とする。

**原因の判定** は次の基準で行う。1,500～1,900 cyclesは調査用の目安で、範囲外も保存する。

| 観測結果 | 判断と次の行動 |
|---|---|
| 複数起動で故障T0内のUSB重複を確認し、残差が同じD01のUSBなし通常群に戻る | USB中断が遅延の主要因という仮説を強く支持。要因ビットと時間を示し、B1.4で観測区間の短縮・保護を検討 |
| USB重複はあるが残差も大きい | 複合要因。T0内のDMA状態読出し、クリア、バス待ちを分割調査 |
| 記録が完全でUSBなしでも同規模の遅延が再現 | 該当事象はUSB中断で説明できない。D02でRGB DMAを切り分ける |
| 対象事象0件、履歴欠落、世代混在、計測負荷過大 | 判定保留。計測方法または試行数を見直す |

D02はRGB転送だけ停止、D03はUSBとADCを同一優先度、D04はADC優先とする別試験案。D03ではUSB処理中のADC開始待ち、D04ではUSB応答遅延が生じ得る。いずれもD01には混ぜず、優先度変更時は列挙・HID応答・実効ポーリングレートも確認する。

完了報告には変更ファイル、差分要約、試験件数、未検証項目、リソース差、実機で取得すべきログを記載する。実測後は各試行の初回故障を1行にまとめ、T0実測、USB重複、残差、USB要因、CNT、旧・新拒否理由、欠落有無を並べる。USBの関与と、期限内に再観測できない問題は別々に結論を出す。
