# Mochiko40HE Phase 3-C1.2 AutoTest A2 Fix1 実装指示書

作成日 2026-12-29 ／ リポジトリ `310u/libhmk`

| 項目 | 指定 |
|---|---|
| 実装先 | `feature/mochiko40he-autotest` |
| レビュー基準 | `70f1773e278c6d2e2bb2b6f64b60bf4467a183c1` |
| 指示書保管先 | `docs/mochiko40he-b13-diag1` |
| 前提 | [AutoTest A2](./Mochiko40HE_Phase3-C1.2_AutoTest_A2.md) と実装先の `docs/autotest/{README,JSON,HANDOFF}.md` |

## 1. 目的と作業範囲

正常なC1連続公開を認識し、測定の失敗や証拠の矛盾を、再解析・共有・反復・比較の全段階で保持する。測定者が指定した条件を計画から比較結果まで追跡できるようにする。本書で変更する点以外はA2仕様を継承する。特定のAI製品や対話履歴に依存しないこと。

- まず作業ブランチ、HEAD、作業差分を記録する。基準以降の変更を破棄しない。既存の未追跡指示書、測定結果、ビルド成果物、仮想環境を保全する。
- **今回はホスト側の実装とオフライン試験まで。** USB列挙、HID送信、DFU移行、実機書き込み、リセット、実機反復は行わない。実機を使うコードはモックに置換する。FW、Diag1 v6、NVIC、タイマ、Fix8閾値は変更しない。AutoTest A3、B1.3-Diag1 Fix9、実装のコミット・push・マージは別作業。
- A1の対象固定、plan照合、入力固定、バックアップ、Readback、leave終了74の限定処理、予算、メモリ検査を維持する。A2の排他、STOP、二重実行防止、書き込み禁止、ビルド再利用検査を緩和しない。
- 5件を独立したテストで修正前に再現し、原因を修正後に同じテストを通す。実測値による分岐やテスト専用の本番処理は禁止。

## 2. 判定の共通契約

`delivery`、`measurement`、`performance` を個別に出力する。既存のJSONキーと終了値を維持し、新規項目は型、欠測時の表現、旧形式の扱いを記載する。理由コードは軸別に重複を除き、ファイル名・キー・実測値・閾値・単位・該当seqを可能な範囲で添える。

| 状況 | 扱い |
|---|---|
| 記録同士が矛盾、取得コマンド失敗 | INVALID / INCONCLUSIVE |
| 必須証拠が不足 | PARTIAL。性能PASSを禁止し、確定した違反がなければINCONCLUSIVE |
| 測定成立、明確な性能違反 | VALID / FAIL |
| 測定成立、全必須条件を満たす | VALID / PASS |
| 環境条件だけが不明 | 測定自体の判定を保持し、比較は参考扱い |

通常の解析成功は終了0。`--gate` は測定不成立・判定保留6、成立した性能FAIL 7、合格0。複数件では6を7より優先する。比較の可否は性能とは別に明示し、基準不成立時の比較ゲートは6。単発runのdelivery基準と既存の安全停止コードを維持する。無効な測定は `--continue-on-performance-fail` でも続行しない。

## 3. 修正仕様と必須回帰テスト

### A2-01　連続公開を正しく認識する（高）

対象は `scripts/autotest/analyze.py` の99–103行付近と `session.py`。根拠は `src/mux_dma.c` の1361–1377、3510行付近。公開ごとに増える `published_since_restart` を現行処理が1と完全一致させている。

1. C1 active時は現在の起動世代の公開数を符号なし32 bitの整数として検証し、正値を公開の証拠とする。bool、負数、範囲外、文字列を受理しない。0、欠落、nullを公開成功とみなさない。未測定表現はv6のデコード契約に従う。
2. `current_adc_start_path`、C1 active、reset_id・start_serial、snapshotの公開実績、正常経路の観測を照合する。異なる時点の累積値に単純な完全一致を要求しない。世代矛盾はINVALID。C0退避後の0で既知のfallbackやfirst faultを隠さない。
3. 公開数1、2、300000で他の証拠を整合させた正常例をすべてVALID/PASSにする。0、欠落、null、true、負数、2の32乗、世代違い、過去世代だけの公開も試験する。モックで正常3回の反復が完走すること。

### A2-02　ON版のA3計測を再検算する（高）

対象は `analyze.py` の122–127、163–180行付近。実機取得時の `scripts/scan_rate_diag.py` のv6検査も参照する。保存JSONや共有ZIPの入力では取得時の検査を通ったと仮定しない。

- first faultや直前Normalがない正常起動でも、ONの観測済み各経路を検査する。性能対象はstartup_ht、restart_ht、normal_fast_no、normal_detailed。primary_fault、secondary_faultも保存された証拠の整合性を検査し、正常経路の統計に混ぜない。
- C1時の周波数・N・8ステップから算出した周期とv6のperiod_cyclesを照合する。例では15552 cycles。退避後の設定を使わない。周期以上を超過とする。最大値と超過件数の両方向の矛盾を検出する。
- 経路count、invalid_count、missing_count、valid_count_mod_2_32、over_period_count、各最大値とseqの組、最大イベントをv6定義に沿って確認する。欠落を0で補完しない。32 bit周回を考慮し、有効数のある経路では最大値と根拠を必須にする。未発生の任意経路は未観測として区別する。
- 同じイベント内で `inclusive_cycles + post_a2_cycles == entry_to_a3_cycles` と残余周期を検算する。max_entry_to_a3とmax_inclusiveが別seqの場合は各記録を個別に検算する。別イベントの最大値同士を足さない。直前Normalへの対応付けはreset_id、start_serial、adc_seq、経路が一致する場合だけ。A3後の保存・エピローグ・例外復帰余裕は未測定のままとする。
- OFFにA3値を要求しない。既存のinclusive最大13500以下、capture最大2000以下、周期以上0件などの基準を維持する。

| ON合成例（他の証拠は正常） | 期待結果 |
|---|---|
| 最大15551、超過0 | VALID / PASS |
| 最大15552または16000、超過1 | VALID / FAIL |
| 最大16000、超過0（再現例）または最大15551、超過1 | INVALID / INCONCLUSIVE |
| 有効件数あり、最大値や必須記録が欠落 | PASS禁止、欠落理由を出力 |
| 有効件数矛盾、同一イベントの加算不一致、最大seq矛盾 | INVALID / INCONCLUSIVE |

正常な別seqの最大値、未発生経路、OFF、既知H04も回帰対象にする。矛盾の試験は他の必須値を埋め、意図した理由コードで失敗したことを検査する。

### A2-03　共有ZIPで取得失敗の証拠を保持する（高）

対象は `records.py`、`export.py`、`analyze.py`、`offline.py`。現状ではexportedフラグだけで履歴検査が省略される。H02コピーの `--mux-dma` 終了値だけを1にすると、共有前のINVALIDが再読込後にVALIDとなる。

1. 共有用に版付きの最小限の取得記録（例 `acquisition.json`）を追加する。順序付き4操作、成否・終了値、ログ有無、相対時間と待機判定、snapshot整合、元の取得異常と判定、識別子を許可リストで保存する。生argv、ログ全文、絶対パス、ユーザー名、環境変数、認証情報、FW・Flash内容を含めない。
2. 通常入力と共有入力で共通の検証を行う。before → snapshot → after → phaseの順序、操作数、重複、終了値、時間、待機不足、記録矛盾を検査する。元の異常理由と再計算結果を統合し、元のINVALID/PARTIALを格上げしない。summaryのPASSだけを信用しない。原本バイトのない共有版はverifiedに昇格させない。
3. hashes.jsonの対象に新規記録を含め、不一致や必須ファイル欠落を検出する。旧共有ZIPで証拠不足なら理由付き参考扱いとし、既存A1の生ログ経路は維持する。読込時にコマンドを実行しない。
4. 正常、COMMAND_FAILED、順序逆転、空ログ、短い待機、snapshot矛盾、旧ZIP、記録削除・改変で、解析 → export → 再解析を試験する。正常例は判定と測定IDを維持し、取得失敗例はINVALID / INCONCLUSIVE、ゲート6を維持する。再exportでも異常理由を失わず、原本とZIPの同時比較で二重集計しない。秘密情報の混入も検査する。

### A2-04　反復停止時の出力を失敗した試行に揃える（中）

対象は `session.py` のexecute、finish、`__main__.py` の例外処理、`offline.py` のstatus。現状は2回目のUSB_TIMEOUTでtrial_id=2と1回目のdelivery=PASS、trial-0001のパスが同時に返る。

- 各試行の開始時、成果物コピー・再照合の前に今回の状態を初期化する。実行全体の情報と試行ごとの結果を分離する。開始前に失敗した場合も前試行の情報を流用しない。
- CLI JSON、execution結果、履歴、statusに同じ失敗試行、measurement_id、stage、理由、成果物の所在を記録する。実在しないパスを成功成果物として返さない。失敗試行のdeliveryは転送失敗ならFAIL、未到達ならUNKNOWN。既に確定した同一試行の成功情報は保持する。writtenは確定値のみ、書き込み成否不明はnullとし予算を復活させない。
- 完了済み結果はmeasurementsに残す。完了数、失敗試行、未着手数を区別する。既存unperformedが未完了総数なら意味を保持して未着手数を別記する。STOP・例外後の自動再送禁止。
- 3回予定で1回目成功、2回目USB_TIMEOUTを注入。終了5、FAILED、trial_id=2、2回目の成果物、完了1、失敗1、未着手1、3回目未実行を確認する。初回失敗、コピー失敗、解析中の失敗、STOP、全成功も検査する。no-write時の書き込み実行・予算消費は0。

### A2-05　無効なBaselineによる改善判定を防ぐ（中）

対象は `compare.py`、`offline.py`、比較Markdown。現在は最初の行を集計除外後も差分の基準として使う。

1. 基準は明示された1測定に固定する。複数の測定を含む基準入力は明示選択を求めて設定エラーにし、候補を暗黙に基準へ繰り上げない。差分計算より先に測定成立、識別情報、来歴、重複、必要条件を確認する。
2. 基準がINVALID、PARTIAL、来歴不足なら全群reference_only=true、理由と基準IDを表示し、基準依存の差分・改善率はnull、改善判定不可。成立した候補だけの統計は参考値として残せる。不成立候補は件数、分母、統計から除外する。
3. VALID / FAILのH02等は有効な障害観測なので、条件差を明示した診断用の数値比較を残す。性能合格や正式な改善認定とは区別する。異条件・不明条件は参考扱い。FW変更時のハッシュ差と `--change` を保持し、条件差を隠さない。
4. 既知同条件でINVALID基準＋VALID候補を再現する。PARTIAL基準、無効候補、同一ID重複、基準値0、正常同条件、条件相違、H02とH04のOFF/ON混在も試験する。JSONとMarkdownの両方に比較可否・除外理由を出す。

## 4. 測定条件の指定機能

以下をFix1のCLI仕様とする。条件は測定者による申告であり、機器設定を変更する機能は追加しない。`plan` と `measure` に次の任意引数を設ける。すべて既定値は `unknown`。

| 引数 | 保存キー | 許可値 |
|---|---|---|
| `--cable` | cable | 匿名のケーブル識別子。英数字で始まる英数字・ハイフン・アンダースコアの1〜32文字 |
| `--rgb` | rgb | off / static / dynamic / unknown |
| `--idle` | idle | yes / no / unknown |
| `--hmkconf` | hmkconf | closed / open / unknown |

- cableは同じ物理ケーブルに同じ短いIDを使う。パス、自由記述、個人情報を入れない。idle=yesは待機・取得中に対象機を操作しない条件。rgbは動作モードを表す。明るさやパターンまで一致した証明には使わない。
- 入力を一箇所で検証する。省略形、同一引数の重複、不正値、空文字、パス、制御文字を設定エラー2で拒否し、機器操作や予算消費をしない。既存の引数省略禁止を維持する。
- 正規化した4項目をplan本体に含め、plan_id算出とrun直前の再照合対象にする。`run` には条件引数を追加しない。保存済みplanから読み、試行ごとのcontext経由で `measure.acquire()` に渡す。既存のunknown固定上書きを除く。改変したplanはUSB操作前に拒否する。条件のない旧planは再作成を案内し、過去の実行記録を変更しない。
- 反復中は同じ条件を使用する。変更時は停止して再計画する。単独measureはdry-runでも指定条件を表示する。already_runningは参考扱いのまま。指定漏れを自動で正常条件に変換しない。
- plan、intent、measurement.json、summary、handoff、共有ZIP、比較JSON・Markdownに条件を伝播する。旧ログの不足キーはunknown。共有入力でも許可値を検証する。環境の自己申告と機器から取得した設定値を区別する。
- 比較は各キーの値を明示的に照合し、辞書全体を文字列化した部分一致判定をやめる。1項目でも不明・相違なら理由とキーを示し参考扱い。全項目既知・同一で他の要件も満たす正常例は正式比較可能にする。

### fishでの使用例（計画表示のみ）

既にOFFをビルド済みで3試行分の枠がある新規A2セッションを想定する。条件値は例示であり過去試験の実測値を意味しない。

```fish
set root "$HOME/hmk-results/a2-fix1-off"
set conditions --cable usb01 --rgb static --idle yes --hmkconf closed

python -m scripts.autotest plan --session "$root" --variant off \
    --no-write --repeat 3 --startup dfu_leave $conditions --json

python -m scripts.autotest measure --session "$root" --variant off \
    --startup already_running $conditions --json
```

条件の全指定、一部指定、全省略、個別の不正入力、1項目変更によるplan_id変化、runでの上書き拒否、保存後の改変、全反復への継承、共有往復、旧ログの欠落、比較群の分離をテストする。同じ設定で引数順だけを変えた場合は同一の正規化結果にする。

## 5. 実機ログ回帰と受け入れ条件

同一試行の直前Normalを照合する。下表の値を独立した最大値の寄せ集めで再現しない。時間単位はcycles。

| 試行 | variant | 直前inclusive | 最初の障害 | C1中USB | 期待 |
|---|---|---:|---|---:|---|
| H02 | OFF | 17131 | GPIO_RANGE | 0 | VALID / FAIL |
| H03 | OFF | 17080 | GPIO_RANGE | 0 | VALID / FAIL |
| H04 | ON | 13610 | ADC_RANGE | 0 | VALID / FAIL |
| H05 | OFF | 17080 | 原本から確認 | 0 | 端末抜粋のみなら部分照合 |

- H04はnormal_fast_no@2の13610 + 2137 = 15747、周期超過195、最初の障害seq3。H05は端末記録のcore 13682、capture 2852、次回間隔19330、first fault seq4、inclusive 24332を照合可能な範囲で使う。
- 原本が利用可能なら読取専用で解析し、異常注入は一時コピーだけで行う。H03/H04同梱ZIPでは別測定として扱う。実測原本がなければその旨を報告し、匿名化した最小fixtureまたは合成データでCIを成立させる。実測・抜粋・合成を明記し、生ZIP、FW、raw、個人環境のパスをコミット対象にしない。
- 新規テストは `scripts/test_autotest_a2_fix1.py` など既存Linux CIの `test_autotest_a2*.py` に一致する名前にする。既存53件（A1 33、A2 20）を維持する。合成正常データは有効件数・世代・seq・最大イベントを整え、欠測をPASSさせるために判定を緩めない。

### オフライン検証コマンド

```fish
python -m unittest discover -s scripts -p 'test_autotest_a2_fix1*.py' -v
and python -m unittest discover -s scripts -p 'test_autotest*.py' -v
and python -m unittest discover -s scripts -p 'test_*.py' -v
and git diff --check
git status --short
```

実行環境と依存関係を記録し、既存CIでの検出も確認する。新規未追跡ファイルは別途内容を確認する。README、JSON仕様、HANDOFFに入力例、互換性、比較制限、失敗時の読取り方を追記する。

### 完了報告

1. ベースSHA、変更ファイル、新規ファイル、各修正の原因と対策。
2. A2-01〜05の修正前再現と修正後判定、理由コード、ゲート終了値。条件指定の正常・異常系結果。
3. 実機ログ別の原本有無、再解析値、共有前後の判定、各テストの成功・失敗・スキップ件数と理由。
4. 残課題、互換性への影響、実機操作・書き込み0回を確認し、オフライン検証終了時点で停止する。
