# Mochiko40HE Phase 3-C1.2 AutoTest A2 Fix3 実装指示書

2026-12-29 ／ [310u/libhmk](https://github.com/310u/libhmk)

| 項目 | 指定 |
|---|---|
| 実装先 | `feature/mochiko40he-autotest` |
| レビュー基準 | [605dccd11635a9d045f5eb7b7b43fd804bc2fb4a](https://github.com/310u/libhmk/commit/605dccd11635a9d045f5eb7b7b43fd804bc2fb4a) |
| 指示書保管先 | `docs/mochiko40he-b13-diag1` |
| 前提 | [A2](./Mochiko40HE_Phase3-C1.2_AutoTest_A2.md) ・ [Fix1](./Mochiko40HE_Phase3-C1.2_AutoTest_A2_Fix1.md) ・ [Fix2](./Mochiko40HE_Phase3-C1.2_AutoTest_A2_Fix2.md) |

## 1. 目的と範囲

- **A2-10（高）**　Diag1 v6の各経路で、平坦な記録と構造化した記録が食い違う場合に性能PASSを出さない。
- **A2-11（低）**　共有ZIPの再解析・再共有でもRetryの4指標を元のカウンタから再現する。
- 作業前にブランチ、HEAD、作業差分を記録する。既存の作業、未追跡指示書、ログ、仮想環境、ビルド成果物を保持する。実装先の `docs/autotest/` も読む。特定のAIや対話履歴に依存しない。
- **今回はホスト側実装とオフライン検証まで。** USB列挙、HID通信、DFU移行、リセット、書き込み、実機反復を行わない。機器操作はモックで代替する。FW、診断通信仕様、性能閾値、A1の安全条件、A2の書き込み禁止・再利用・排他・停止条件を変えない。AutoTest A3、B1.3-Diag1 Fix9、実装のコミット・push・マージは別作業。
- 先に2件の再現テストを作成し、修正前の失敗を記録する。修正後に同じ入力で成功を確認する。元データの上書き、ログ名による分岐、検査緩和、既存テストの削除・スキップで対応しない。

## 2. A2-10　経路別の二重表現を照合する

### 2.1 再現

基準版の `scripts/autotest/v6.py` の `check_raw()` は経路別の最大Inclusiveとそのseqだけを照合する。一方、`scripts/autotest/analyze.py` は構造化側のCapture最大値、件数、周期超過件数も合否判定に用いる。

Fix2の `dual(sample())` を起点に、両表現が揃い他の条件を満たす正常なON試行を作る。各行で新しいコピーを使い、`phase["diag1"]["record"]` 直下の平坦側だけを変更する。

| 平坦側キー | 変更後 | 構造化側の値 |
|---|---:|---:|
| path_normal_fast_no_max_capture_cycles | 2500 | 2000 |
| path_normal_fast_no_over_period_count | 1 | 0 |
| path_normal_fast_no_count | 99 | 1 |

現状は各例がVALID / PASS、共有後もゲート0。期待はINVALID / INCONCLUSIVE、ゲート6。H04コピーでも平坦側Captureを1582から2500へ変更する。既知の性能FAILより測定の矛盾が優先され、ゲート7から6に変わること。

### 2.2 実装

基準は `scripts/scan_rate_diag.py` のv6検査（6043–6128行付近）と `diag1_paths` 構築処理（7533–7557行付近）。平坦な値はphase.json内のデコード済み整数であり、Flashのrawファイルは使わない。

`d = phase["diag1"]["record"]` として、`d[f"path_{name}_{field}"]` と `d["diag1_paths"][name][field]` を照合する。次の6経路 × 10項目をすべて対象にする。

| 分類 | 対象 |
|---|---|
| 経路 | startup_ht、restart_ht、normal_fast_no、normal_detailed、primary_fault、secondary_fault |
| 件数 | count、over_period_count |
| Inclusive | max_inclusive_cycles、max_inclusive_seq、inclusive_valid_count、inclusive_invalid_count |
| Capture | max_capture_cycles、max_capture_seq、capture_valid_count、capture_invalid_count |

1. 既存の `MUX_DIAG1_PATH_NAMES` と共通のフィールド定義を用いる。`v6.py`、`projection.py`、テストfixtureの項目差が再発しないようにする。テスト側では仕様上の10項目が揃うことも独立に確認する。
2. Post A2のON/OFFにかかわらず照合する。障害経路も検査し、性能閾値は従来の対象経路にのみ適用する。既存のPost A2照合、単一標本・別イベント最大値・符号変換を維持する。
3. 値はuint32。bool、負数、範囲外、浮動小数、文字列を整数として扱わない。両側の値が存在して矛盾または型不正ならINVALID。キー欠落は少なくともPARTIAL、PASS禁止。必須カウンタの両側nullは一致扱いにしない。最大値とseqは一対で扱い、仕様上の未測定で両側とも対がnullなら許容する。seq=0や値0を欠落と区別する。
4. 同じ値に揃えた異常も検査する。Inclusive、Captureごとに `(valid_count + invalid_count) & 0xffffffff == count` を確認する。超過件数と有効件数の大小、最大Inclusiveと周期以上の件数、最大値とseqの対は取得時のv6周回規則に従う。有効数0でも周回で保持された最大値を一律に拒否しない。未発生経路に最大値を捏造しない。
5. Fix2で認めた平坦フィールドもフレーム情報もない旧形式・簡略fixtureは互換性を維持する。一部フィールドだけを削除して検査を回避できないこと。両表現を比較する前に一方から他方を作り直さない。元入力を変更しない。
6. 理由は既存の `A3_RAW_CONFLICT`、`A3_RAW_MISSING` を再利用可能。新設時は `acquisition.py` の保持対象、共有時の理由検証、JSON仕様を更新する。evidenceに出典、経路、該当キー、値、比較対象、単位、対応するseqを残す。CaptureにはCaptureのseqを使い、不正な文字列を共有用の根拠に含めない。

### 2.3 必須回帰テスト

- 3再現例を個別に検査し、6経路 × 10項目の片側変更を表駆動で検証する。平坦側と構造化側の双方を変更元にする。ON/OFF、片側削除、両側null、型不正、最大値とseqの片側のみ有効、両表現一致でも件数矛盾、複数箇所の同時不一致を含める。
- それ以外の証拠が正常で、両側の最大Captureが2000ならVALID / PASS、2001ならVALID / FAIL、片側だけ2001ならINVALID / INCONCLUSIVE。ゲートは順に0、7、6。最大Inclusiveの13500／13501と周期15551／15552も既存判定を維持する。周期境界は性能閾値と超過件数を区別して検査する。
- 未発生、周回後の保持値、正当な別seq、旧形式の正常例を残す。既存 `scripts/test_autotest_a2_fix2.py` の `dual()` は経路側を2項目しか生成しない。正常fixtureには残り8項目と対応する件数を設定し、欠落試験は完成後に対象キーだけを除去する。
- CLIまたは `offline.process` で通常の試行ディレクトリとZIPを検査する。ZIP内部の意味検査では一時コピーのhashes.jsonを再計算し、単なるZIP_HASH拒否を合格に数えない。共有・再共有後に測定の格上げがなく、理由が残ること。

## 3. A2-11　Retryの派生指標を再計算する

### 3.1 原因と計算契約

`projection.py` はRetryの通信フィールドを許可リストに基づいて保存する。取得後に算出された4項目が除外され、現行の `analyze.py` では再計算されない。基準は `scripts/scan_rate_diag.py` の4957–4963、5200–5204行付近。

`r = phase["retry"]["record"]`、`total = phase["record"]["total_comparisons"]` とする。下表の式は必要なカウンタが有効で、分母が正の場合に適用する。

| summary.retry のキー | 計算式 | 単位 |
|---|---|---|
| execution_rate | `r["executed"] / r["requested"]` | 比率 |
| recovery_rate | `r["recovered"] / r["executed"]` | 比率 |
| pre_old_only_ppm | `1_000_000 * r["pre_old_only"] / total` | ppm |
| post_old_only_ppm | `1_000_000 * r["post_old_only"] / total` | ppm |

- 解析側の副作用のない共通処理で計算する。原本、旧Fix2共有ZIP、新規共有ZIPとも同じ処理を通す。`export.share()` が正規化済みデータから作り直すsummary.jsonにも4キーを残す。入力辞書を直接更新しない。共有phase.jsonは必要な元カウンタを保持すればよい。
- 既存の派生値があっても必ず元カウンタから再計算する。任意の浮動小数や入力文字列を共有するように許可リストを緩めない。保存値と比較する場合も欠落だけで旧ZIPを不合格にしない。
- 分母0、必要な入力の欠落・null・不正型・uint32範囲外は該当指標のみnull。分子0かつ分母正なら0.0。分母を別のカウンタで代用しない。整数除算、百分率への変換、丸め、NaN、Infinityを避ける。未対応・無効なRetryブロックでは数値を捏造しない。既存の測定・性能・比較・書き込み判定には新たな性能基準を加えない。

### 3.2 回帰の基準値

保存済みログから確認した値。カウンタ列は requested / executed / recovered / pre_old_only / post_old_only / total_comparisons の順。

| 試行 | カウンタ | execution_rate | recovery_rate | pre_old_only_ppm | post_old_only_ppm |
|---|---|---:|---:|---:|---:|
| H02 OFF | 1 / 1 / 0 / 1 / 1 / 5 | 1.0 | 0.0 | 200000.0 | 200000.0 |
| H03 OFF | 1 / 1 / 0 / 1 / 1 / 5 | 1.0 | 0.0 | 200000.0 | 200000.0 |
| H04 ON | 0 / 0 / 0 / 0 / 0 / 20 | null | null | 0.0 | 0.0 |
| 合成例 | 4 / 2 / 1 / 3 / 1 / 10 | 0.5 | 0.5 | 300000.0 | 100000.0 |

- 4キーの存在と値を別々に検査する。H04ではキー欠落を `.get()` でnullと誤認しない。分母を別々に0にする例、分子0、割り切れない比率、欠落、bool、負数、不正な文字列、上限値を含める。非整数比は許容差を明記する。
- 旧ZIP相当の派生値なし、正しい保存値あり、誤った保存値あり、ダミーの自由記述を含む派生値ありを試す。元入力不変、再計算結果一致、全ZIPエントリにダミー文字列が残らないことを確認する。
- 原本解析 → export → ZIP内summary確認 → 再解析 → 再export → 再解析を行う。4指標、元カウンタ、measurement_id、conditions、各判定、異常理由を照合する。verifiedからrecorded_onlyへの既存の遷移は許容し、再共有でverifiedへ昇格させない。

## 4. 検証・報告

新規テストは `scripts/test_autotest_a2_fix3.py` を推奨する。Linux CIの `test_autotest_a2*.py` で収集されること。既存97件（A1 33、A2 20、Fix1 23、Fix2 21）の検証目的を維持する。CIは個人の保存ログなしで動作させ、合成データと実測ログを区別する。

### 保存済みログ

`$HOME/hmk-results/` 配下の各ディレクトリの `trial-0001` を読取専用で使用する。異常注入はメモリ上か一時コピーに限定する。

| ディレクトリ | 直前Normal inclusive（cycles） | 照合対象 |
|---|---:|---|
| A1-H02-20261229-152433 | 17131 | GPIO_RANGE |
| A1-H03-20261229-153131 | 17080 | GPIO_RANGE、書き込み省略 |
| A1-H04-20261229-155641 | 13610 | ADC_RANGE、Entry→A3 15747、残余−195 |
| A1-H05-20261229-160920 | 17080 | core 13682、capture 2852、次回間隔19330 |

H02〜H04は未変更の原本でVALID / FAIL、単体ゲート7を維持する。H05のRetry値は原本から取得し、他試行の値を流用しない。原本がない場合は未確認と記録し、実行可能な検証を続ける。生ログ、ZIP、FW、raw、個人環境のパスを実装差分に含めない。

### fishでのテスト例

リポジトリ直下で各終了値を個別に記録する。

```fish
set py "$HOME/ドキュメント/git/libhmk/.venv/bin/python"
"$py" -m unittest discover -s scripts -p 'test_autotest_a2_fix3*.py' -v
"$py" -m unittest discover -s scripts -p 'test_autotest*.py' -v
"$py" -m unittest discover -s scripts -p 'test_*.py' -v
git diff --check
git status --short
```

`docs/autotest/README.md`、`JSON.md`、`HANDOFF.md` に照合範囲、欠落・矛盾の扱い、Retryの計算元・単位・nullと0の違い、旧ZIPの再解析手順を反映する。

完了報告にはベースSHA、変更・新規ファイル、2件の修正前後の再現結果、理由コードとゲート、回帰試験の件数・失敗・スキップ理由、ログ別の4指標と共有往復結果、未検証項目を記載する。実機操作・書き込み0回、コミット・pushなしを確認し、オフライン検証終了時点で停止する。
