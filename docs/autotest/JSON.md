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
