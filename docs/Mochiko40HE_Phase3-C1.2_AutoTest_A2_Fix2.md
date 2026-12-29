# Mochiko40HE Phase 3-C1.2 AutoTest A2 Fix2 実装指示書

2026-12-29 ／ [310u/libhmk](https://github.com/310u/libhmk)

| 項目 | 指定 |
|---|---|
| 実装ブランチ | `feature/mochiko40he-autotest` |
| レビュー基準 | [ac5e4b72b12ffd985037e62998cc723f5eb16304](https://github.com/310u/libhmk/commit/ac5e4b72b12ffd985037e62998cc723f5eb16304) |
| 指示書の保管ブランチ | `docs/mochiko40he-b13-diag1` |
| 前提 | [A2](./Mochiko40HE_Phase3-C1.2_AutoTest_A2.md) ・ [A2 Fix1](./Mochiko40HE_Phase3-C1.2_AutoTest_A2_Fix1.md) ・実装側の `docs/autotest/` |

## 1. 目的と作業範囲

保存したDiag1 v6の矛盾を再解析時に検出し、来歴が不正な測定を比較基準から除外する。共有ZIPには仕様で定義した情報だけを含める。以下の4件を修正し、各不具合を検出するオフライン回帰テストを追加する。特定のAIや会話履歴に依存しないこと。

| ID | 優先度 | 完了条件 |
|---|---|---|
| A2-06 | 高 | 最大値間の矛盾と単一標本の取り違えを検出し、正常な別イベント最大値を受理する |
| A2-07 | 高 | Diag1の平坦な値と入れ子の値を照合し、不一致を測定無効にする |
| A2-08 | 中 | 不正なハッシュを持つ基準・候補を比較から除外する |
| A2-09 | 中 | 想定外のキーや型不正の値を共有ZIPのどのファイルにも残さない |

- 開始時にブランチ、HEAD、作業差分を記録する。基準以降の変更、未追跡の指示書、既存ログ、ビルド成果物、仮想環境を保持する。指示書ブランチに実装を加えない。
- **今回はホスト側の修正とオフライン検証まで。** 実機列挙、HID通信、DFU移行、書き込み、リセット、実機反復は行わない。機器操作はモックに置換する。FW、Diag1 v6の通信仕様、閾値、A1の安全条件、予算、A2の実行許可・排他・STOP・再送防止を維持する。A3自律改善、B1.3-Diag1 Fix9、実装のコミット、push、マージは対象外。
- 初めに4件の再現テストを追加する。修正前の失敗と修正後の成功を同じ入力で記録する。実測値、ファイル名、テスト用IDのハードコードによる判定は禁止。
- delivery、measurement、performanceを独立に扱う。矛盾は `INVALID / INCONCLUSIVE`、必須証拠の欠落は少なくとも `PARTIAL` としPASS禁止。整合した性能超過は `VALID / FAIL`。解析成功と性能判定の終了値を区別し、通常の解析成功0、`--gate` の不成立6、成立した性能FAIL 7、合格0を維持する。6を7より優先する。
- 理由コードは以下の名称を推奨する。同等の既存コードを使う場合は対応を文書化する。測定軸の理由、経路、出典キー、比較値、単位、該当seqを追跡可能にする。共有用の根拠に不正な入力文字列を転記しない。

## 2. A2-06　最大値と単一標本の整合性

対象は `scripts/autotest/analyze.py` の `check_a3()` と呼出側。テストの出発点は `scripts/test_autotest_a2_fix1.py` の `sample()` と `test_distinct_maxima`。

### 再現と修正

1. ONの `normal_fast_no` で有効数1、最大Entry→A3が15551 cyclesの正常例から、`max_post_a2_cycles=20000`、`max_post_a2_seq=99999` に変更する。Fix1ではVALID/PASS。修正後は `A3_MAX_BOUNDS` でINVALIDとする。
2. 同じ母集団で各イベントの時間は非負、Entry→A3はInclusiveとPost A2の和。したがって最大Post A2は最大Entry→A3以下でなければならない。対象イベントが揃っている場合は最大Inclusiveも最大Entry→A3以下。欠測がある場合は母集団の範囲を確認し、根拠のない比較をしない。各イベント内の加算、残余、周期以上の件数、最大値とseqの組の既存検査も維持する。
3. 周回なし・欠測なしで対象が1件なら3種類の最大値は同一イベントに由来する。両詳細の `reset_id/start_serial/adc_seq`、経路、各時間、残余、保存済みの次回間隔、および集計seqを照合する。1項目だけ変えても `A3_SINGLE_EVENT_CONFLICT` 等でINVALIDとする。保持された過去イベントのreset_idを一律に現在のreset_idと比較しない。
4. 複数標本では最大値ごとのseqが異なり得る。異なる最大値を足して単一イベントを復元しない。32 bit周回後の0や1もあり得るため、経路件数、欠測・無効件数、起動中の総件数など利用可能な証拠を使う。周回の根拠がある場合に単一標本と決めつけない。判定不能の扱いをテストと文書で明示する。

### 必須試験

- 上記の20000と99999の組に加え、最大値の大小だけが矛盾する複数標本例、1件でseqだけが異なる例、同一seqで世代だけが異なる例を分離する。
- 正常な単一標本、複数標本で別seq、最大値同値、周回後の保持値、未発生経路、OFFを回帰する。15551／15552／16000 cyclesと超過0／1の境界、既存のinclusive上限13500、capture上限2000を変えない。
- startup_ht、restart_ht、normal_fast_no、normal_detailed、primary_fault、secondary_faultの整合性を確認する。障害経路を正常経路の性能集計に加えない。A3後の例外復帰余裕は未測定のままとする。

## 3. A2-07　Diag1 v6の二重表現を照合する

対象は `analyze.py` と必要に応じて `records.py`。仕様の根拠は `scripts/scan_rate_diag.py` のv6検査と構造化処理（基準版6500〜6700、7650〜7708行付近）。ここでの「生データ」はphase.json内の平坦なフィールドを指す。Flashのrawファイルは不要。

H04のコピーで `phase["diag1"]["record"]` をdとし、次の2値のうち前者だけを15747から100に変える。Fix1では測定がVALIDのまま。修正後は `A3_RAW_CONFLICT`、INVALID / INCONCLUSIVE、ゲート6。故障自体の記録は残す。

```python
d["post_a2_normal_fast_no_max_entry_to_a3_cycles"]
d["diag1_post_a2"]["paths"]["normal_fast_no"]["max_entry_to_a3_cycles"]
```

### 実装条件

- 6経路で共通の対応表または純粋な変換関数を使う。検査前に一方の値から他方を上書きしない。通常の保存フォルダとZIPの両方で実行する。
- `post_a2_enabled` と構造化enabled、経路別のcount、invalid_count、missing_count、over_period_count、最大Post A2・Entry→A3のcyclesとseqを照合する。valid_count_mod_2_32はv6と同じ計算で検算する。対応する `path_*_max_inclusive_*` と `diag1_paths` も突き合わせる。
- `max_inclusive` と `max_entry_to_a3` の各詳細についてvalidと詳細有無、reset_id、start_serial、adc_seq、inclusive_cycles、post_a2_cycles、entry_to_a3_cycles、remaining_cycles、next_entry_intervalを照合する。集計の `..._cycles` と詳細の `..._entry_to_a3_cycles` を区別する。
- 型と範囲を先に検査する。整数とboolの暗黙一致は禁止。v6で定義された変換だけを許可する。例として平坦なremainingの4294967101は符号付き32 bitで−195となり、H04の構造化値と一致する。null、0、未出現キーは区別する。
- OFFで仕様どおり未測定のフィールドや、未発生の経路を誤検出しない。平坦な表現を元から含まない旧形式・合成fixtureと、二重表現が部分的に欠損したv6記録の扱いを分ける。完全な二重表現を期待する入力で片側欠落ならPASS禁止。省略形式を許す場合は適用条件を明記し、部分削除で検証を回避できないようにする。

### 必須試験

正常なH04相当、平坦側だけ変更、構造化側だけ変更、両側一致だがA2-06違反、片側欠落、詳細valid矛盾、signed変換、OFF・未観測、共有往復を含む。取得失敗や既存の性能FAILに隠れないよう理由コードまで検査する。ZIP内の意味検査ではテスト用コピーのhashes.jsonも更新し、単なるZIP_HASH検出と分けて試験する。

## 4. A2-08　比較に使うハッシュの形式を検証する

対象は `scripts/autotest/compare.py` のexclusion、比較の正規化処理、`offline.py` のゲート。既存の基準選択、重複排除、測定条件、delivery、測定成立の検査を残す。

### 再現と修正

- 他の条件がすべて成立する基準の `body_sha256` だけを文字列 `unknown` にする。Fix1ではbaseline_valid=true、差分が数値、ゲート0になる。推奨理由は `INVALID_BODY_SHA256` と `INVALID_BUILD_FINGERPRINT`。
- 基準と全候補の `body_sha256`、`build_fingerprint` を同じ関数で検証する。文字列かつASCIIの16進数ちょうど64桁。例えば `re.fullmatch(r"[0-9a-fA-F]{64}", value)` を型確認後に使う。大文字は比較用コピーで小文字に正規化する。空白除去、型変換、ゼロ埋め、欠落値の推測はしない。形式検査のみでverifiedに昇格させない。
- 不正基準はbaseline_valid=false、理由を明示し、全行・全群を参考扱いにする。基準依存のabsolute、relativeはnull、改善認定不可、compare --gateは6。候補を新しい基準に選び直さない。成立した候補だけの参考統計は保持可能。
- 不正候補は該当行に除外理由を付け、差分をnullにし、試行数・統計・失敗率の分母から除外する。ほかの有効候補は維持する。有効な基準まで無効にしない。ゲートの既存契約を維持し、候補の除外をJSONとMarkdownの両方に表示する。
- 旧A1の抜粋で来歴が足りなくても単体解析は可能にする。実測ログに架空のfingerprintを付与しない。測定条件のunknownとハッシュ不正を区別する。

### 必須試験

2フィールド × 基準・候補で、欠落、null、空、unknown、63/65桁、非16進文字、全角、前後空白、末尾改行、数値、bool、配列をテーブル駆動で試す。正常な小文字・大文字・混在、同一値の正規化、異なる有効値、無効基準と性能FAIL併存時の終了6を確認する。CLIまたはoffline.process経由でも検査する。

既存 `scripts/test_autotest_a2.py` の比較例では短い `"a"` や `"on"/"off"` を使っている。成功を期待する合成入力にだけ異なる有効な64桁値を与え、OFF 3件の中央値17080、19330など元のアサーションを維持する。短い値を拒否する負例を別に残す。

## 5. A2-09　共有ZIPの出力を許可リストで制御する

対象は `export.py` のclean、share、handoff、`acquisition.py` のportable、必要に応じて `records.py`。出力の目的は第三者が取得状況と判定を再検証できること。ローカル原本を改変しない。

### 再現

1. `phase.record.private_note` に英数字とアンダースコアだけのダミー文字列を入れる。Fix1ではphase.jsonに残る。
2. measurement.jsonの `wait_seconds` に同種の文字列を入れて解析・共有する。Fix1ではacquisition.json、measurement.json、summary.json、handoff.jsonに残る。文字列が除去フィルタを偶然通らないケースだけで試験しない。

### 実装条件

- 出力ファイルと各階層の許可キー・型・列挙値・範囲・null可否を定義する。診断キーはv6の既存定義から生成できる。ネストした辞書・配列を丸ごと通さない。未知キー、未知の経路、任意の文字列を含む追加項目は除外する。禁止語の正規表現だけに依存しない。
- 取得値、識別子、時刻、条件、理由コード、根拠のfile/key/value、派生した比較表・handoffも対象にする。raw argv、ログ本文、絶対パス、ユーザー名、環境変数、認証情報、任意メモ、バイナリを含めない。許可された匿名IDや正規の機器情報は保持し、自由記述に置換しない。理由や例外文に不正な値を埋め込まない。
- wait_secondsは有限の非負数またはnull。bool、文字列、負数、NaN、無限大、辞書等を実測値として保存しない。欠測時は全出力でnullに統一しWAIT_MISSING等を保持する。短い実測時間は値とWAIT_SHORTを保持する。already_runningとdfu_leaveの待機規則を混同しない。
- JSONだけでなくsnapshot.txtも定義済みの項目と型から組み立てる。共有対象データを検証・正規化してから派生結果を生成し、最後に出力バイトからhashes.jsonを作る。共有前に判定されたINVALID/PARTIAL、失敗理由、証拠の欠落、recorded_onlyを再解析で格上げしない。必須構造を安全に表現できない場合は明示エラーとし、不完全なZIPを成功扱いしない。
- 有効な試行ではmeasurement_id、条件、比較用ハッシュ、Diag1 v6検査に必要な両表現、取得履歴、測定・性能判定を保持する。全キーの消去や一律のexport拒否で試験を通さない。

### 必須試験

- 2件の再現入力に加え、before/afterのrecord、diag1の深い辞書と配列、snapshotの未知キー、取得時刻、派生した根拠に異なるダミー値を注入する。各ZIPを展開せずに全エントリの名前・内容を読み、禁止したキーとダミー値が一つもないことを確認する。正常な許可キーと値の保持も検査する。
- 有効な入力、WAIT_MISSING、WAIT_SHORT、COMMAND_FAILED、A3_RAW_CONFLICTで解析 → export → 再解析 → 再exportを行う。異常の理由と重み、識別子、ハッシュ検査を確認する。再読込後に欠落した来歴を捏造しない。個人情報はテストに使用しない。

## 6. 検証と完了報告

新規テストは `scripts/test_autotest_a2_fix2.py` を推奨する。既存Linux CIの `test_autotest_a2*.py` で検出させる。既存76件（A1 33、A2 20、Fix1 23）の検証目的を維持し、削除・スキップ・検査緩和をしない。必要なfixture変更は理由を報告する。実機不要の最小fixtureを使い、実測抜粋と合成を明記する。

### 実測ログでの確認

原本があれば読取専用で扱い、変更は一時コピーかメモリ内だけで行う。`$HOME/hmk-results/` 下の各ディレクトリの `trial-0001` を参照する。欠落時は未確認と明記して、独立に進められる試験を続ける。

| ディレクトリ | variant | 障害直前のNormal inclusive（cycles） | 照合項目 |
|---|---|---:|---|
| A1-H02-20261229-152433 | OFF | 17131 | GPIO_RANGE |
| A1-H03-20261229-153131 | OFF | 17080 | GPIO_RANGE、書き込み省略 |
| A1-H04-20261229-155641 | ON | 13610 | ADC_RANGE、13610 + 2137 = 15747、残余−195 |
| A1-H05-20261229-160920 | OFF | 17080 | core 13682、capture 2852、次回間隔19330 |

H02〜H04の既知正常な取得記録はVALID / FAIL、単体の解析ゲート7を維持する。H05は原本と端末抜粋を区別する。条件や来歴が欠けている場合は正式比較を強制しない。生の測定フォルダ、ZIP、raw、FW、作業者固有パスは実装差分に入れない。

### fishでの実行例

リポジトリ直下で、依存関係を導入済みのPythonを使用する。失敗時にも独立した試験を実施し、各コマンドの終了値を個別に記録する。

```fish
set py "$HOME/ドキュメント/git/libhmk/.venv/bin/python"
"$py" -m unittest discover -s scripts -p 'test_autotest_a2_fix2*.py' -v
"$py" -m unittest discover -s scripts -p 'test_autotest*.py' -v
"$py" -m unittest discover -s scripts -p 'test_*.py' -v
git diff --check
git status --short
```

- `docs/autotest/README.md`、`JSON.md`、`HANDOFF.md` に判定例、形式・欠落の扱い、共有項目、比較制限を反映する。未追跡の新規テストもレビュー対象に含める。
- 報告はベースSHA、変更ファイル、各IDの修正前後と理由コード・ゲート、正常系と異常系の実施件数、ログ別の判定・共有往復、スキップ理由、残課題の順にまとめる。実行していない試験を合格に数えない。
- 実機操作・書き込み0回、コミット・pushなしを確認し、オフライン検証終了時点で停止する。
