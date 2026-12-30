# A2 JSON v1

--json は UTF-8 の単一オブジェクトを stdout に出す。schema_version は整数1。
command、status、reason_code、session_id、execution_id、measurement_id、stage は文字列または null。
trial_id は整数または null。artifacts と next_actions は配列。非該当値は null または空配列。

- summary.json の delivery は PASS / PASS_WITH_WARNING / FAIL / UNKNOWN / NOT_APPLICABLE。
  verification は verified（保存バイトを再照合）、recorded_only（記録のみ）、unknown。
  measurement は VALID / PARTIAL / INVALID、performance は PASS / FAIL / INCONCLUSIVE。
  reason_codes は軸別の理由配列。evidence には出典、キー、値、単位、閾値、seq を含む。
  previous は同一世代の直前イベント。空なら最大値で代用しない。時間は cycles。
- comparison.json の baseline は測定 ID。rows は各試行、delta.relative は基準比の差。
  groups の all は基準を含む同条件群、candidates は基準を除く群。stats は試行別の統計。
  平均・中央値・標本標準偏差・有効数・欠測数を記録する。分母0、標本1件の標準偏差は null。
- handoff.json に識別子、ハッシュ、判定、根拠、残予算、未観測経路を保存する。
  ZIP の hashes.json はファイル名から SHA256 への対応。生の機器データは含めない。
- analyze / compare は解析成功で0。--gate では測定不成立・保留6、性能不合格7。
  run の単発成功は delivery に従う。中断・反復停止は8。CLI の status と性能判定は別。

## A2 Fix1 の追加項目

- plan、intent、measurement、summary、handoff、共有記録の conditions は文字列4項目の辞書。
  例は `{"cable":"usb01","rgb":"static","idle":"yes","hmkconf":"closed"}`。
  旧測定で不足するキーは unknown。比較行では conditions.conditions に入り、
  機器由来の c1_config 等と区別する。plan_id の計算にも含む。旧 plan は再作成が必要。
- 共有 ZIP の measurement.json は acquisition_version が整数1。acquisition.json は
  schema_version が整数1、measurement_id と元の measurement は文字列、issues は理由文字列配列。
  operations は取得順の配列で operation は before.json、snapshot.txt、after.json、phase.json。
  start_ns と end_ns は初回開始からの整数ナノ秒、rc は整数終了値、欠測は null。
  log_present は真偽値、snapshot_match は真偽値または未確認の null。
  wait_seconds は秒数または null、wait_status は OK / WAIT_SHORT / WAIT_MISSING。
  already_running には30秒待機を要求しない。hashes.json で全必須ファイルを照合する。
  ハッシュは破損検出用で署名ではない。旧共有版の履歴不足は LEGACY_ARCHIVE で参考扱い。
- 反復結果の completed、failed、unstarted は整数。unperformed は failed と unstarted の合計。
  failed_trial は失敗した試行番号または null。停止時は stage が STOPPED、
  stopped_at は PREPARE / DELIVERY / ANALYZE / OBSERVED。written は真偽値または不明の null。
  未作成の artifacts は空配列。完了した観測は measurements に残る。
- 比較の baseline_valid は真偽値、baseline_reason は理由文字列または null。
  行・群の reference_only は真偽値、reasons は文字列配列。excluded は除外された行の理由。
  基準不成立時と除外行の delta.absolute、delta.relative は null。基準0では比率のみ null。
  基準が複数なら終了2。基準不成立または測定不成立のゲート6は性能FAILの7より優先する。

## A2 Fix2 の整合性と出力範囲

- 6経路の post_a2_*、path_*_max_inclusive_* と diag1_post_a2、diag1_paths を照合する。
  v6 の有効フラグは整数1、未測定の詳細は null。構造化 enabled のみ真偽値。
  残余は平坦側の符号なし32ビットを符号付きに変換する（4294967101 → −195）。
  A3_RAW_CONFLICT は矛盾、A3_RAW_MISSING は片側欠落。後者だけなら PARTIAL。
  平坦な post_a2_ / path_ / valid_mask_ キーと byte_length、diag1_version がすべてない
  旧形式・合成入力のみ構造化値単独で検査する。OFF の未測定値は0に置き換えない。
- 最大Post A2と、母集団が一致する場合の最大Inclusiveは最大Entry→A3以下。
  A3_MAX_BOUNDS は上限矛盾。欠測・無効なしの1件では両詳細の世代、seq、時間と
  集計seqを照合する（A3_SINGLE_EVENT_CONFLICT）。経路件数の和が32ビットを超えるか
  adc_isr_count より大きい場合、周回の可能性がある。1件と断定できず詳細が異なる場合は
  A3_WRAP_UNCERTAIN で保留する。0件でも保持された最大値を検査する。
  evidence の reason、key、value、threshold、unit、seq で比較元と比較値を追跡する。
- 比較ハッシュは文字列のASCII十六進64桁のみ。比較用コピーでは小文字に統一する。
  INVALID_BODY_SHA256、INVALID_BUILD_FINGERPRINT は来歴の形式不正。該当行の
  absolute、relative は null。基準不成立では全行が対象。形式確認で verified にはならない。
- 共有版では measurement.json に匿名ID（英数字で始まる英数字・ハイフン・下線の1〜32文字、
  または16進64桁）、ハッシュ、試行・転送情報、条件を保存する。wait_seconds は有限の
  非負数または null。dfu_leave の欠測は WAIT_MISSING、30秒未満は実値と WAIT_SHORT。
  already_running には待機条件を適用しない。取得履歴は定義済みの操作・時刻・理由のみ。
  before/after は状態と障害フィールド、phase は既知の数値フィールドと構成・経路・イベント・
  遅延処理・A3の構造化値、snapshot.txt は定義済みの符号なし整数を保持する。
  未定義のキーや配列は除外し、不正なスカラーは null または省略とする。
  共有用 summary、comparison、handoff はこのデータから再計算する。

## A2 Fix3 の経路検査と Retry

phase.json の diag1.record 直下で `path_<経路>_<項目>` と `diag1_paths.<経路>.<項目>` を照合する。
startup_ht、restart_ht、normal_fast_no、normal_detailed、primary_fault、secondary_fault が対象。
各経路で次の10項目を検査する。

- count、over_period_count
- max_inclusive_cycles、max_inclusive_seq、inclusive_valid_count、inclusive_invalid_count
- max_capture_cycles、max_capture_seq、capture_valid_count、capture_invalid_count

uint32 のみ有効。最大値とseqは対で保持し、未測定時のみ対の null を許す。
有効数と無効数の和は32ビット周回を含めて count と一致する必要がある。
周回して有効数が0でも保持済みの最大値を検査する。超過件数は総数とInclusive有効数に対し
v6の周回規則で比較し、最大Inclusiveが15552 cycles以上なら超過が必要。
障害2経路は性能閾値の対象外。キー欠落は A3_RAW_MISSING、値・型・件数・対の矛盾は
A3_RAW_CONFLICT。evidence の Capture 項目には Capture のseqを使う。
Fix2で定義した簡略形式の扱いは継続する。

summary.retry の以下4キーは常に浮動小数または null。Fix2の旧ZIPも analyze で再計算する。
r は phase.retry.record、total は phase.record.total_comparisons。

| キー | 計算式 | 単位 |
|---|---|---|
| execution_rate | r.executed / r.requested | 比率 |
| recovery_rate | r.recovered / r.executed | 比率 |
| pre_old_only_ppm | 1000000 × r.pre_old_only / total | ppm |
| post_old_only_ppm | 1000000 × r.post_old_only / total | ppm |

Retryの取得状態が ok でなければ全項目 null。必要なカウンタが欠測・uint32外・型不正、
または分母0なら該当項目だけ null。分子0かつ分母正なら 0.0。
保存された派生値は使用せず、共有用 phase.json にも転記しない。

### GUID の来歴

build 出力と manifest の guid_mode は explicit または random。ms_os_20_guid は
最終本体の DeviceInterfaceGUIDs から読んだ大文字・波括弧付き38文字。
guid_offset は本体先頭から数えた UTF-16LE 文字列のバイト位置。
guid.json は requested（省略時 null）、setup（事前生成値）、generated（生成ファイルのハッシュ）を記録し、
manifest.files の照合対象とする。random の setup と最終値は異なり得る。
plan は方式・実効値と manifest 識別子を含み plan_id に結び付く。
run、反復コピー、再利用でも本体、ヘッダ、来歴を再照合する。
--reuse-build は元の検証済み plan、同一ソース・variant、全検査成功を要求し方式と実効値を引き継ぐ。
旧ログは解析できる。来歴のない旧成果物は REBUILD_REQUIRED のため新規 build を行う。
共有 ZIP の許可リストにはローカル設定や guid.json を追加しない。

## A3 loop v1

既存の共通キーに campaign_id、candidate_id、plan_id、decision、remaining、
stop_reason、next_actions を追加。対象外は null。終了0は操作成功、2は引数・入力、
3は検証・排他、4はビルド、5は転送等の実行失敗。--gate では証拠不足・保留6、
明確な性能FAIL 7、強制停止8。実行失敗はそのまま返す。

campaign.json が target を含む policy.json の識別子、HEAD、保存先を固定する。
limits.trials と writes は最大10、boots は独立の有限上限（最大100）。
候補数は prepare 着手、boot は起動操作前、書き込みはバックアップと対象照合後、
実転送直前に消費。失敗・中断で返金しない。権限は別管理。
campaign → A2 session → port → build の順に必要な排他を取得。
events.jsonl の各行は seq、previous、data。同期後 checkpoint と state.json を発行する。
状態消失や片側巻戻りは MANUAL_REVIEW。ファイル群を丸ごと過去へ戻せる主体には
外部の保護台帳が必要。handoff.json は上書き可能な派生ビューで権限を持たない。

CREATED → PROPOSED → BUILT → PLANNED → INTENT → BOOT → BACKED_UP →
WRITING → VERIFIED → LEFT → RETURNED → MEASURED → ANALYZED → DECIDED。
同一画像は skip_reason=IDENTICAL で WRITING を飛ばす。BOOT からは各起動で反復する。
STOPPED は独立 STOP マーカーを重ねた状態。FAILED は原因確認待ち、MANUAL_REVIEW は再送禁止。
権限・完全性・結果不明が最優先、次に停止要求、測定不成立、性能FAIL、目標・予算を確認する。

paths は startup_ht、restart_ht、normal_fast_no、normal_detailed、primary_fault、
secondary_fault の部分集合。metric は core_cycles、capture_cycles、other_post_cycles、
inclusive_cycles、post_a2_cycles、entry_to_a3_cycles、next_entry_interval。
unit は cycles、direction は lower / higher、minimum は正の整数、tolerance と
non_regression の各許容増分は非負整数。boots は1〜10、通常3。各比較層に3起動未満なら保留。
inclusive と capture は個別の試行別最大値、詳細は同一イベントが確認できる場合だけ扱う。
未観測は null。interval_minus_a3 は次回 entry までの差で、ISR 削減可能量は不明。

report.json の boots は全試行、counts は分母、groups は経路・seq・Retry別の試行統計、
comparison は元の A2 比較。recorded_only、unknown、起動条件差は参考扱い。
decision.json は固定基準と採用版への差、試行ID、単位、許容値と根拠を保存。
STOP、HOLD、REJECT を優先。中央値目標と非退行を満たしても性能FAIL残存時は
IMPROVED にとどめ、全件PASSかつ根拠十分な ACCEPT だけ参照を更新する。

### A3 Fix1 判定規則 2

rule_version=2 は判定規則の版。CLI の schema_version は1を維持する。
performance_groups は baseline、parent、candidate 別に全起動を分母として
passed / failed、boots（IDごとの理由集合）、by_reason（件数・分母・率）を記録する。
violations は各基準に対する NEW、INCREASED、CONTINUED、DECREASED、RESOLVED。
同一起動の重複理由は1件。比較可能な場合、FAIL率上昇と理由の新規発生・増加は
対象外経路でも REJECT。理由欠落や矛盾は HOLD。既知FAIL継続時の上限は IMPROVED。

groups と table は経路・指標ごとに variant、条件の識別子、固有の seq、primary seq、
起動全体の Retry 内訳で分ける。inclusive / capture / post A2 / entry to A3 は
それぞれ max_seq / capture_seq / post_seq / a3_seq を使う。core、other_post、
next_entry_interval は同じ最大 inclusive イベントの世代・adc_seq を照合する。
未観測値と seq=0 を区別し、各必須層で両群3起動以上を要求する。
table の before / after は count、missing、ids、median、max を含む。
absolute と worst_delta は候補から基準を引いた中央値差と最大値差で、負が短縮を示す。

retry_by_boot は A2 の元カウンタを保持する。requested、executed、attempts、
recovered、unresolved、見送り6分類、未解決6分類、回復3分類を検算する。
skipped_other が正なら skipped_other_detail も必須。起動単位の分類を個々の
イベント原因と断定しない。欠測・矛盾や層の片側欠落は HOLD。
Markdown の A3 evidence は同じ判定データから生成する。
