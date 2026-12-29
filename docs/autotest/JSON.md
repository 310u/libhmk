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
