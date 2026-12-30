# Mochiko40HE AutoTest A1・A2

Fix8、Linux、Python 3.14 venv、PlatformIO 6.2、dfu-util 0.11、
hidraw、標準の ~/.platformio/packages/toolchain-gccarmnoneeabi を想定。
リポジトリ直下で実行する。以下は送信しない確認手順。

```fish
set root "$HOME/hmk-results/fix8-001"
python -m scripts.autotest doctor --json
python -m scripts.autotest init --session "$root" --port 1-4
python -m scripts.autotest build --session "$root" --variant off
python -m scripts.autotest plan --session "$root" --variant off --json
python -m scripts.autotest run --session "$root" --plan-id ID --json
```

ID は plan_id に置き換える。ON は variant に on を指定する。
init は新規のみ。max-trials は 1〜10、max-writes は 0〜10（既定10）。
build は毎回1試行を使う。trial-NNNN の manifest.json に本体と配布binの
SHA256、検査終了値、ファイル別ハッシュを保存する。同じ時刻の .argv、
.log、.json は引数、結合出力、終了記録。Git差分やバックアップを外部共有しない。
検査失敗時も計画は表示できる。blocked が空になるまで実行不可。
JSON v1 は command、session_id、trial_id、status、reason_code、artifacts、
next_actions を返す。終了値は成功0、設定2、安全停止3、ビルド検査4、
DFU・復帰5、上限8。DRY_RUN は計画表示だけの成功を示す。

実機使用は未検証。既知の現行配布binを独立に確認し、plan に
--recovery で指定する。ポート、ハッシュ、予算、変更範囲を確認し、
明示承認がある場合に限り run に --execute と --allow-flash の両方を付ける。
hmkconf を終了し、直結・無操作で使用する。実行中に機器やファイルを変更しない。
A1 は信頼できるローカル作業ツリーとセッションを前提とする。自動反復や
権限分離は行わない。復帰後30秒待ち、既存診断を fault、dma、fault、phase
の順で取得して版とvariantのみを確認する。性能判定は行わない。

失敗時は再実行せず、接続を維持して delivery のログと write.json を保全する。
通常機とDFUの列挙を確認し、転送中断時は書き込み結果不明として扱う。
手動復旧は別途承認後、同じポートと alt 0 の内部 Flash を再確認し、
既知の recovery.bin のハッシュと suffix を検証してアプリ領域だけを復元する。
本体長の読戻し一致後にのみ leave し、再列挙を確認する。backup.raw は
配布binとして使わない。復旧元が不明なら書き込まず担当者に引き継ぐ。

## Fix1 の入力照合とオフライン試験

ビルド前後、plan、run（実行時はポートロック取得後にも）で HEAD、Git 状態、
追跡差分、未追跡一覧、CLI 本体を照合する。旧 manifest は SOURCE_CHANGED
で停止する。再ビルドして新しい plan を確認すること。許可フラグは省略不可。

Git の未追跡一覧（標準の ignore を適用）から、src、include、hardware、
keyboards、linker、scripts、lib、boards、test 配下の C/C++、アセンブラ、
ヘッダ、リンカスクリプト、ライブラリ、Python、ini、keyboard.json、
scripts/schema と boards・lib の JSON、直下の .py・.h・.ld を対象とする。
manifest の source.inputs は相対パスと内容の SHA256 を記録する。
生成設定・生成ヘッダは従来どおり成果物として別途保存する。
.pio、venv、.venv、__pycache__、測定 ZIP・ログ・テキスト、対象外の
JSON やリポジトリ外の出力は内容を読まない。対象ディレクトリ内で
種類不明の入力、リンク、読取失敗を検出した場合は停止する。

Linux の memfd と fcntl ファイルシールを使う。実機不要の回帰試験は
`python -m unittest discover -s scripts -p 'test_autotest_a1*.py' -v`。
scripts/fixtures/autotest_a1 の実機抜粋に模擬応答を組み合わせる。

## Fix2 のビルド記録と DFU 照合

Fix2 では Git の記録に加え、Git の ignore に関係なく src、include、hardware、
keyboards/mochiko40he、lib、linker、scripts、boards 内のビルド候補を列挙する。
src/venv も対象。リポジトリ直下の venv や測定ディレクトリは走査しない。
生成前、setup 後、検査後で候補の増減と SHA256 を照合する。生成設定の
platformio.ini、metadata.h、rgb_coords.h、board_def.h は別に記録する。
PlatformIO の pre スクリプトで再生成される metadata.h と rgb_coords.h は
ビルド直後の値を基準とし、検査中の変更は許可しない。

manifest の compiled（version 2）は対象環境、生成物、リンカスクリプト、
実コンパイル依存の相対パスと SHA256 を含む。対象環境の .pio/build 配下で
src の各 .o に対応する GCC の .i / .ii の行マーカーを読む。プロジェクト内の
C/C++ とヘッダが対象。PlatformIO packages、環境別 libdeps の外部ライブラリ、
外部起動アセンブリの内容は対象外。対応しない入力形式や参照先、欠落した
中間ファイルは安全停止する。旧 manifest や、別ビルドで共有生成物が変わった
試行は再ビルドが必要。各 variant は build → plan → dry-run の順で確認する。

DFU 中は最初の一覧の識別情報と sysfs の busnum・devnum を転送ごとに
照合する。各段階の *.target.json と終了74の leave.progress.json を確認する。
progress が null の場合は進捗表示なし。通常機復帰後は DFU 番号を引き継がない。
最終照合と dfu-util の起動には時間差があるため、実行中は抜き差し禁止。

## A2 オフライン解析

過去の記録は読取専用。元の argv は実行しない。以下の例は USB 操作なし。
出力は JSON の artifacts に示す一時ディレクトリに保存する。
共有方法と判定の扱いは [HANDOFF](HANDOFF.md) と [JSON 仕様](JSON.md) を参照。

```fish
set h02 "$HOME/hmk-results/A1-H02-20261229-152433"
set h03 "$HOME/hmk-results/A1-H03-20261229-153131"
set h04 "$HOME/hmk-results/A1-H04-20261229-155641"
set h05 "$HOME/hmk-results/A1-H05-20261229-160920"
python -m scripts.autotest status --session "$h04" --json
python -m scripts.autotest analyze --session "$h02" --trial 1 --json
python -m scripts.autotest compare --baseline "$h02/trial-0001" --trial "$h03/trial-0001" --trial "$h05/trial-0001" --json
python -m scripts.autotest export --session "$h03" --trial 1 --output "$HOME/H03-review.zip" --json
python -m scripts.autotest analyze --session "$HOME/H03-review.zip" --trial 1 --json
```

## A2 固定ビルドと反復計画

```fish
set root "$HOME/hmk-results/a2-off-001"
python -m scripts.autotest init --session "$root" --port 1-4 --max-trials 3 --max-writes 0
and python -m scripts.autotest build --session "$root" --variant off --json
and python -m scripts.autotest plan --session "$root" --variant off --no-write --repeat 3 --startup dfu_leave --json
# 表示された ID を使い、送信なしで確認
python -m scripts.autotest run --session "$root" --plan-id "$PLAN_ID" --no-write --json
python -m scripts.autotest measure --session "$root" --variant off --startup already_running --json
```

A2 の build は trial 内の workspace で実行する。共有生成物を切り替えない。
別の新規セッションで build に --reuse-build "$root/trial-0001" を指定すると、
過去の計画、manifest、検査、ソース、中間ファイル、ELF、本体、suffix を
確認した後、ビルドだけを取り込む。旧 A1 や不一致の記録は解析専用。
元の生成物やソースを編集した場合は再ビルドする。セッションは信頼する
ローカル記録に限る。ZIP を実行用に読み込まない。

max-writes=0 では plan と run の双方に --no-write が必要。実行許可は別途必要。
書き込み禁止の DFU でも再起動する。本体不一致では DFU に残る可能性がある。
通常機と DFU の列挙、保存ログ、復旧元を人が確認する。measure は再起動しない。
反復は書き込み禁止・DFU 離脱だけ。各回に1枠を使用し初回は build の枠を使う。
既定は初回の性能不合格で停止する。既知障害の再現でのみ plan に
--continue-on-performance-fail を指定する。無効な測定や転送失敗は続行不可。
STOP ファイルで次操作を止める。中断した実行は再送せず、人が状態を確認する。

## A2 Fix1 の測定条件

OFF をビルド済みで3試行分の枠があるセッションでの表示例。いずれも送信しない。

```fish
set conditions --cable usb01 --rgb static --idle yes --hmkconf closed
python -m scripts.autotest plan --session "$root" --variant off --no-write --repeat 3 --startup dfu_leave $conditions --json
python -m scripts.autotest measure --session "$root" --variant off --startup already_running $conditions --json
```

条件は測定者の申告で、機器設定は変更しない。ケーブルには同一品ごとに同じ匿名IDを使う。
先頭は半角英数字、全体は半角英数字と `-`、`_` の1〜32文字。パスや個人情報は使わない。
rgb は off / static / dynamic で明るさやパターンの一致までは保証しない。
idle は yes（待機・取得中に操作しない）/ no、hmkconf は closed / open。
各項目とも省略時は unknown。引数の重複・省略形・不正値は終了2。
run は保存した plan の条件を全試行に引き継ぐ。変更する場合は停止し、再計画する。
条件のない旧 plan は RECREATE_PLAN となる。旧ログはそのまま解析できる。

C1 の公開数は現世代で正の32ビット符号なし整数を必要とする。
ON では経路ごとに同じイベントの inclusive と post_a2 の和を検算し、周期以上を違反とする。
故障経路も整合性を確認する。A3 後の復帰余裕は未測定。既存の inclusive 13500、
capture 2000 cycles の上限も適用する。比較・停止時の扱いは [HANDOFF](HANDOFF.md) を参照。

## A2 Fix2 の再解析と共有

`analyze --session "$h04" --trial 1 --gate` は、正常に取得できた性能違反なら7、
測定が無効または証拠不足なら6を返す。ゲートなしの解析成功は0。
例えば同じ経路で最大Post A2が最大Entry→A3を超える場合は A3_MAX_BOUNDS、
平坦な値と構造化した値が異なる場合は A3_RAW_CONFLICT で INVALID / INCONCLUSIVE になる。
実測の H04 は 13610 + 2137 = 15747 cycles、残余 −195 cycles で VALID / FAIL。

比較用の body_sha256 と build_fingerprint は両方とも64桁のASCII十六進数が必要。
不正な基準では差分を計算しない。不正候補は集計から除く。来歴不足でも単体解析は可能。
共有時は既知の診断値、取得履歴、匿名IDと申告条件を選び、そこから集計・根拠を再生成する。
自由記述や独自の追加フィールドは引き継がれない。欠測の扱いは [JSON仕様](JSON.md) を参照。

実機不要の回帰テストは
`python -m unittest discover -s scripts -p 'test_autotest_a2_fix2*.py' -v`。

## A2 Fix3 のオフライン再解析

Fix2で作成した共有ZIPもそのまま読み込める。既存のZIPや保存ログを上書きせず、
新しい一時ディレクトリの summary.json を確認する。

```fish
set archive "$HOME/H03-review.zip"
python -m scripts.autotest analyze --session "$archive" --trial 1 --json
```

ON・OFFともに通常4経路と障害2経路で、件数、周期超過件数、Inclusive・Captureの
最大値とseq、有効・無効件数を照合する。矛盾は INVALID、キー不足は少なくとも PARTIAL。
どちらも --gate は6。旧簡略形式の扱いは [JSON仕様](JSON.md) を参照。

Retryは保存された元カウンタから、実行数 / 要求数、回復数 / 実行数を比率で、
比較前後それぞれの old_only 件数 / 総比較数を ppm で再計算する。
分母0や欠測では null、分母が正で分子0なら 0.0。旧ZIPの再取得は不要。

### Microsoft OS 2.0 GUID を指定して再現する

新規 build の off / on だけで使用できる。以下は新規セッションを使う fish の例。

```fish
set root (mktemp -d)/session
python -m scripts.autotest init --session "$root" --port 1-4 --max-trials 3 --max-writes 0
and python -m scripts.autotest build --session "$root" --variant off --ms-os-20-guid '{12345678-ABCD-0000-0000-ABCDEF012345}'
and python -m scripts.autotest plan --session "$root" --variant off --no-write --repeat 3
```

ASCII 十六進 8-4-4-4-12 桁。大小文字を受け付け、外側の波括弧は対で省略可能。
空白、改行、短縮オプション、重複、--reuse-build との併用は試行確保前に終了 2。
通常の setup / PIO と指定省略時は従来通り生成ごとに uuid4() を呼ぶ。
指定時だけ隔離 workspace に .autotest-ms-os-20.json を一時作成する。
setup.py と PlatformIO pre-script が共通の write_metadata で作業場所、絶対パス、
キーボードを照合する。環境変数は使わず、例外終了時も finally で設定を取り除く。
指定値の消失・改変や生成結果の不一致では終了 4 となり成功 manifest を作らない。
再利用条件と照合方法は [JSON](JSON.md) と [HANDOFF](HANDOFF.md) を参照。

## A3 共通評価ループ

campaign は外部の新規ディレクトリ、candidate は仮説1件、boot は独立起動1回。
A2 の session / trial は子操作として保持する。全操作で --json を指定できる。
端末向けも JSON で、進捗ログと証跡はローカルに保管する。以下は fish の例。

```fish
set work (mktemp -d)
set c "$work/campaign"
python -m scripts.autotest loop init --campaign "$c" --policy docs/autotest/policy.example.json --json
python -m scripts.autotest loop status --campaign "$c" --json
python -m scripts.autotest loop handoff --campaign "$c" --json
python -m scripts.autotest loop stop --campaign "$c" --json
python -m scripts.autotest loop resume --campaign "$c" --reviewed --json
```

- init では --baseline TRIAL_OR_ZIP を反復指定可能。固定基準用に同一画像のローカル原本を3起動以上用意する。省略時や ZIP のみでは正式採用不可。--recovery BIN は既知画像。初回の書き込み計画では現在画像の照合にも使う。
- propose --campaign "$c" --hypothesis H.json --diff D.json で親と1変更を登録する。
  [policy](policy.example.json) の allow は既定で空。人が事前審査した相対ファイル名をキー、1始まりの許可行番号の配列を値とする。範囲は src/mux_diag1.c、src/mux_dma.c、src/hardware/at32f405xx/analog.c の単一文の置換だけ。任意パッチ、削除、移動、モード変更、リンクは不可。機械検査だけで意味上の安全性を認定しない。
- [仮説](hypothesis.example.json) と [差分](diff.example.json) は合成データ。実ソースに適用する例ではない。parent は status の accepted_hash、diff_sha256 は JSON オブジェクトの records.identifier。before / after は改行を除く行全体。仮説と差分の再投入は不可。
- prepare --campaign "$c" --no-write で隔離ビルド、Python、Native、Sanitizer、メモリ、スタック、子計画と dry-run を行う。--allow-flash に切り替える場合は最初の1回だけ書き込み可能な計画を作り、残りは別 session で検証済み成果物を再利用する。--continue-on-performance-fail は同一候補で VALID / FAIL の残りだけ続ける。
- run --campaign "$c" --plan-id ID は dry-run。実行要求にはさらに --execute と計画に一致する --no-write または --allow-flash の一方が必要。CLI 単独では外部の承認・権限分離を確認できず ISOLATION_REQUIRED で停止する。
- evaluate --campaign "$c" [--gate] で固定基準および直前採用版と比較。再読込は同じ結果を返す。採用後や上限到達時は終了する。
- replay --input TRIAL_OR_ZIP ... --output NEW_DIR [--gate] は独立操作。原本群と匿名 ZIP 群は別々に解析する。集計で campaign や実機に触れない。

```fish
set r "$HOME/hmk-results"
set inputs
for f in "$r"/A2-H04-20261230-105944/*.zip "$r"/A2-H05-R1-analysis-20261230-112849/*.zip "$r"/A2-H06-20261230-114110/*.zip
    set -a inputs --input "$f"
end
python -m scripts.autotest loop replay $inputs --output "$work/report" --json
```

[JSON契約](JSON.md) と [引継ぎ](HANDOFF.md) も参照。

### A3 Fix1 の比較条件

現行の時間指標7種はすべて unit=cycles、direction=lower。
正の整数 minimum と非負整数の許容値を登録する。higher、未知の指標、真偽値の代用は
propose で終了2。prepare、run、新規 evaluate でも保存済み仮説を照合する。
改善は parent に対して要求し、性能違反と非退行は baseline と parent の両方で検査する。
再生は参考評価のみ。通常再生は成功時0、測定が成立した性能FAILは --gate で7。
