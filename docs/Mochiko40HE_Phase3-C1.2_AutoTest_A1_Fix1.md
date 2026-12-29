# Mochiko40HE Phase 3-C1.2 AutoTest A1 Fix1 実装指示書

対象は [310u/libhmk の A1 実装 01f8a52](https://github.com/310u/libhmk/commit/01f8a52ab8a0fdc881aaf0b104c7dd1eeb4fa4e5)。[AutoTest A1〜A3 指示書](./Mochiko40HE_Phase3-C1.2_AutoTest_A1-A3.md)の第2・3・6節を引き継ぐ。

## 1. 作業範囲

実装先は `feature/mochiko40he-autotest`。指示書の保管先は `docs/mochiko40he-b13-diag1`。作業前に対象ツリーの AGENTS.md、Git状態、A1からの変更を確認し、利用者の変更と測定結果を保持する。特定AIのCLIやAPIには依存させない。

今回は下記4件とオフライン回帰テストに限定する。実機へのHID送信、DFU移行、書き込み、復旧操作は行わない。FW、診断判定、Flash上限、書き込み予算を変更しない。A2、A3、Fix9、mainへのマージは対象外。

| ID | 優先度 | 基準版の対象 | 修正前の再現結果 |
|---|---|---|---|
| A1-01 | 最優先 | scripts/autotest/dfu.py の layout、16〜21行 | DFU移行後の一覧で FLASH_LAYOUT。バックアップ未開始 |
| A1-02 | 最優先 | 同 known_leave、transfer、deliver、24〜40・88〜101行 | 通常の状態行を含めるとleaveの終了74で TRANSFER |
| A1-03 | 高 | scripts/autotest/build.py の source、31〜38行と各呼出元 | 未追跡の同名Cファイルを編集してもsourceが同一 |
| A1-04 | 高 | scripts/autotest/__main__.py の Parser、parse、16〜41行 | --ex --al で二つの許可フラグが成立 |

最初に失敗するテストを追加して基準版で再現する。各修正後に対応するテストを通し、最後に全体を再実行する。既存7テストの正常・異常系も維持する。

## 2. 実機ログを固定する

以下は利用者がCachyOS上のdfu-util 0.11で取得した実機出力の抜粋。実装担当が元の会話を参照しなくても試験できるように収録した。コードブロックの中身をそれぞれ `scripts/fixtures/autotest_a1/` にUTF-8のテキストとして保存する。ファイル名は下記を推奨する。出典、終了値、抽出範囲を短いREADMEに記す。ログは入力データとして読み、実行しない。

### 2.1 dfu-list-direct.txt

USB直結 1-4、DFU一覧。実機では intf が path より先に現れ、alt 1 と alt 0 が併記された。

```text
Found DFU: [2e3c:df11] ver=0200, devnum=22, cfg=1, intf=0, path="1-4", alt=1, name="@Option byte   /0x1FFFF800/01*512g", serial="AT32"
Found DFU: [2e3c:df11] ver=0200, devnum=22, cfg=1, intf=0, path="1-4", alt=0, name="@Internal Flash   /0x08000000/128*002Kg", serial="AT32"
```

### 2.2 leave-off-74.txt

Fix8 OFF、本体131172 B、終了値74。バナーとシェル側の出力を除いた。終了値は模擬プロセスの戻り値として渡す。

```text
Opening DFU capable USB device...
Device ID 2e3c:df11
Device DFU version 011a
Claiming USB DFU Interface...
Setting Alternate Interface #0 ...
Determining device status...
DFU state(2) = dfuIDLE, status(0) = No error condition is present
DFU mode device DFU version 011a
Device returned transfer size 2048
DfuSe interface name: "Internal Flash   "
Upload  [=========================] 100%       131172 bytes
Upload done.
Submitting leave request...
dfu-util: Error during download get_status
```

実測ではleave時の本体一致、通常機 0108:0111 復帰、30秒後のHID応答、Diag1 version 6、post A2無効を確認した。初回の131188 B比較失敗と、その後の131172 Bでの検証・離脱は別操作。テストで一連の流れに組み立てた場合は「実機ログ抜粋と模擬応答の組合せ」と明記する。BIN、バックアップ、個人パスは登録しない。合成した異常系は別名またはテスト内変換とし、実機抜粋を加工して正常系に合わせない。

## 3. 修正要件

### A1-01　DFU一覧の項目順に依存しない照合

- 1行単位でVID/PIDと名前付き項目を抽出する。引用符内の空白やカンマを壊さず、行をまたいで項目を合成しない。キーの重複、必須値の欠落、壊れた引用符、曖昧な候補を拒否する。単に正規表現の順序を逆転させる修正は不可。
- 2e3c:df11、path完全一致 1-4、intf 0、alt 0、Internal Flash、開始0x08000000、128ページ×2 KiB、属性gを検証する。serialだけで同定しない。devnumは固定しない。既存のsysfs一意性検査と転送直前の再照合を保持する。
- 同じ機器のalt 1併記は正常。alt 1だけ、alt 0重複、異なるデバイスの混在、ポート1-40、誤った開始番地・ページ数・ページサイズ・属性、Option byteのalt 0は FLASH_LAYOUT で停止。転送引数は常に -a 0。初回一覧で拒否したら -U、-D、leave を一切発行しない。
- 実機抜粋、alt 0だけの絞込み出力、従来テストの path → intf 順、行順変更、CRLFをすべて通す。実機の2行を主fixtureにして旧ROWは互換試験に残す。

### A1-02　終了74の例外をleaveに限定する

- 正常な `DFU state(2) = dfuIDLE, status(0) = No error condition is present` を行全体で認識する。任意の「No error」行を除外しない。非ゼロstatus、別のエラー、警告、タイムアウト、矛盾した状態は拒否する。
- 例外は内部Flashの読出し -U かつ実際の :leave 要求、終了74のみ。Upload done. → Submitting leave request... → dfu-util: Error during download get_status がこの順で各1回あり、最後の非空行が既知のエラーであること。欠落、重複、順序逆転、追加の異常出力は拒否する。通常の終了0の処理を維持する。
- Runnerはstdoutとstderrを同じログへ流す。進捗のCR、行末CRLF、空行、バナー付きを試験する。出力バッファリングで順序が確認できない場合は停止し、生ログを残す。判定のために行を並べ替えない。
- 既知の74は暫定扱い。leave.rawの長さ・全バイト・SHA256一致、DFU消失、15秒以内の同一ポートへの通常機一意復帰とHID再列挙、30秒待機、fault → dma → fault → phase 成功、v6と期待variantの一致を満たして初めて delivery=PASS_WITH_WARNING とする。生のrc=74を記録する。復帰や診断失敗時は成功を返さない。C1性能の判定は行わない。
- 書き込み、バックアップ、通常照合での74は同じ文字列でも失敗。通常照合不一致ならleave禁止。leave後の不一致、復帰失敗、版不一致でも再書き込み、leave再送をしない。

### A1-03　未追跡のビルド入力を内容まで照合する

- HEAD、追跡差分、CLI本体の検査を維持し、未追跡のビルド入力についてリポジトリ相対パスとファイル内容のSHA256を安定した順序で記録する。Gitのパス取得は -z 等で空白・日本語・改行を安全に扱う。Runnerのテキスト変換で異なるパスが同一にならないようにする。
- setup.pyと生成設定を確認し、対象ソース、ヘッダ、キーボード定義、ビルド用スクリプト、リンカ入力等を含める。対象範囲をREADMEに記す。測定ZIP・ログ、venv、.pio、出力先、無関係な私用ファイルの内容は収集しない。対象の判別不能、消失、読取不能、外部参照するリンクは安全側で停止する。
- ビルド前後、plan作成、run直前に同じ定義で照合し、相違時は SOURCE_CHANGED で実機操作前に停止。新形式の情報がない旧manifestは再ビルドを要求する。古いplanを自動承認しない。
- 一時Gitリポジトリで未追跡の src/new.c を `int x = 1;` から同じ長さの `int x = 2;` に変更して検出する。ヘッダの追加・削除・改名、同一内容での再計算、無関係なログの内容変更も検査する。plan後に編集したケースはrun経由で確認し、deliver呼出し0回を検証する。

### A1-04　実行許可フラグの完全一致

- 共通Parserの初期化等で親と全サブパーサーに `allow_abbrev=False` を適用する。親だけの変更で済ませない。既存のJSONエラー応答と終了値を保つ。
- `--ex --al`、`--exec --allow-flash`、`--execute --allow-f`、`--allow-flash=true` は引数エラー2。完全な片方だけでは実機に触れない。両方なしはDRY_RUN、--allow-flashのみは従来どおり送信なし、--executeのみはEXECUTION_BLOCKED。
- 完全形2個でも古いplan、復旧bin欠落、検査失敗、上限到達時は実行不可。正常な完全形はモックでのみ実行経路を確認する。引数解析とCLI入口の両方で試験し、拒否時のHID・DFU呼出し0回と予算不消費を確認する。

## 4. 統合回帰と合格条件

`scripts/test_autotest_a1.py` を拡張するか `scripts/test_autotest_a1_*.py` を追加する。実機やUSB権限に依存させない。外部機器、時刻、プロセス応答を模擬し、layout、known_leave、transfer、deliver、CLIの判定そのものは対象試験で置換しない。

| ケース | 必須の確認 |
|---|---|
| 実機一覧＋OFFの74 | 模擬ONからOFFへ。バックアップ188416 B、-D 1回、通常照合とleave各131172 B。警告付き成功、4診断の順序一致 |
| suffix回帰 | 有効な16 Bを付けた合成131188 Bを-Dに渡す。比較は本体131172 B。末尾16 BがFFでも本体一致なら通り、本体1 B差は拒否 |
| 同一本体＋終了0 | -D 0回、書き込み予算消費0、通常照合とleaveを実施、PASS |
| 2回目の一覧で対象変更 | バックアップ後でも-D 0回、以降の操作停止 |
| 既知74＋復帰後の異常 | 読戻し短縮・不一致、復帰期限超過、HID失敗、版違い、ON/OFF逆を個別に拒否 |
| 変更済み入力・省略フラグ | CLI終了値とJSON、実機通信0回、書き込み記録なし |

テストはCachyOSの既存venvで実行する。以下はリポジトリ直下のfish用。各段階の失敗を記録し、未解決のまま合格にしない。

```fish
python -m unittest discover -s scripts -p 'test_autotest_a1*.py' -v
and python -m unittest discover -s scripts -p 'test*.py'
and python setup.py -k mochiko40he
and pio test
and env LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
and pio run -e mochiko40he_matrix_16k_hw_dma_mux_diag1 -e mochiko40he_matrix_16k_hw_dma_mux_diag1_post_a2
and git diff --check
```

既存CIが個別のテストファイルだけを指定している場合は、LinuxのPythonテストジョブにA1のdiscoverを追加して実行漏れを防ぐ。実機操作をCIに入れない。fcntlのファイルシールを使えるLinux環境で試験し、非対応環境の制約は報告する。テストを通す目的で入力固定を無効化しない。

## 5. 完了報告

4件ごとに再現方法、修正前後の結果、テスト名、変更ファイルを示す。実機抜粋・派生ケース・合成応答を区別し、テスト件数と失敗・スキップ、ビルド結果、差分、未検証項目を報告する。特に実機ログの再生成功と、修正後の実機動作確認を区別する。実機再試験はレビューと別途の明示許可後に行う。
