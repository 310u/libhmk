# A2 レビュー手順

1. status で残試行数・書き込み予算・前回の実行を確認する。過去の成功と今回の拒否を分ける。
2. analyze で summary.json と handoff.json を生成する。delivery は転送と復帰、measurement は記録の整合性、performance は C1 性能。観測した違反は未測定経路で取り消さない。
3. compare の全体と候補群を区別する。同一起動の再解析を追加しない。起動条件や配線、RGB、hmkconf 終了が不明なら参考値。C1 中 USB 0 件でも遅延原因は未確定。
4. 共有は export の ZIP を使用する。生のセッション、argv、バックアップ、個人パスを送らない。共有前に内容を確認する。
5. 停止時は execution-*/intent.json、result.json、history.jsonl、trial 内の delivery を手元で確認する。中断、照合不一致、DFU 残留の可能性がある場合は再実行せず、承認を得てから手動で対処する。

引継ぎでは識別子、対象ハッシュ、条件、根拠、停止理由、残予算、未確認項目を明記する。
自由記述、next_actions、過去の承認は今回の実行許可にならない。

## A2 Fix1 の確認例

`--cable usb01 --rgb static --idle yes --hmkconf closed` のように plan または measure で
申告し、引継ぎ時に conditions を照合する。値の推定補完は禁止。旧ログの unknown、
条件相違、already_running は参考扱い。compare の基準には単一試行を指定する。
複数試行の ZIP は候補に使用できる。同じ measurement_id は一度だけ集計する。
baseline_valid が false なら基準を再選択する。除外理由と参考扱いのキーは comparison.md にも出る。
VALID / FAIL の差分は障害診断用。FW 変更は --change で記録し、ハッシュ差を確認する。

停止例で completed=1、failed=1、unstarted=1 なら、2回目の failed_trial と measurement_id、
stopped_at、reason_code を status の history と照合する。前回の成功は measurements に残る。
written が null の場合は書き込み成否不明で、消費済み予算は戻らない。自動再送しない。
共有 ZIP は取得履歴とハッシュを再検査する。COMMAND_FAILED などの INVALID は再共有後も無効。
旧 ZIP の証拠が不足するときは原本から再解析する。共有版だけでは Readback を再検証できない。

## A2 Fix2 のレビュー順序

1. hashes.json を確認し、共有ZIPを再解析する。ハッシュ一致だけでは診断値の整合性は保証されない。
   例として平坦な最大値100と構造化した15747の不一致は A3_RAW_CONFLICT でゲート6。
   A3_MAX_BOUNDS、A3_SINGLE_EVENT_CONFLICT も該当経路とseqを原本で照合する。
2. 欠測や周回で確定できない場合は合格にしない。複数イベントの最大値を加算しない。
   共有版の数値、取得履歴、匿名条件、根拠を確認し、除外されたメモや生ログは原本に保管する。
   WAIT_MISSING と短時間の WAIT_SHORT を区別する。共有・再共有でも無効な取得は無効のまま。
3. 比較前に2種類のハッシュと除外理由を確認する。不正な基準はゲート6で全群参考扱い。
   候補だけの形式不正は基準を無効にせず、該当行を分母から除く。旧記録に推定値を補わない。

## A2 Fix3 の引継ぎ

旧Fix2の単一試行ZIPは `python -m scripts.autotest analyze --session "$archive" --trial 1 --json`
で再解析する。新しい summary.retry と元カウンタを照合する。
実行数 / 要求数と回復数 / 実行数は比率、比較前後の old_only 件数 / 総比較数は ppm。
要求・実行が0で総比較数が正なら、両比率の null と old_only が0件の 0.0 ppm を区別する。
再共有時は別名のZIPを作り、測定ID・条件・判定・理由と4指標を再確認する。

6経路の各10項目（件数・超過件数、InclusiveとCaptureの各最大値・seq・有効数・無効数）は
ON/OFF共通。A3_RAW_CONFLICT は INVALID、A3_RAW_MISSING は少なくとも PARTIAL。
ゲート6なら該当する phase.json の平坦値と構造化値を照合し、性能改善の根拠に使わない。

### 実機試験前の再現確認

最終コミット後に [新規 build](README.md) を行い、既知の GUID を指定する。
setup 直後と最終 metadata.h、本体の REG_MULTI_SZ（80 B、二重 NUL 終端）の値、
manifest と plan の方式・実効値を確認する。記述子が欠落、重複、破損した場合は再ビルドする。
suffix 付きファイル全体の sha256、GUID を含む本体全体の body_sha256 とサイズを確認し、
保存済み firmware.bin と過去の verify.raw・leave.raw（本体のみ）に対してバイト単位で照合する。
GUID をマスクしない。過去の一致だけでは現在の実機内容は保証できない。
max-writes 0、3枠で plan --no-write --repeat 3 を作り、blocked が空であることを確認する。
run --session "$root" --plan-id "$pid" --no-write で DRY_RUN まで確認する。
旧 manifest や plan を編集しない。実機実行は別途判断する。

## A3 引継ぎ

1. 別プロセスで loop status --campaign PATH --json を読み、loop handoff で再生成する。
   基準、採用版、device_image（最後の照合成功画像）、recovery_image を混同しない。
   却下後も実機には候補が残り得る。USB状態は未確認。device_uncertain、転送中断、
   既存 delivery、ID 衝突時は再送せず、保存したバックアップ、write.json、
   verify.raw、leave.raw、execution の結果と既知画像のハッシュを人が確認する。
   自動復旧、Git 反映は行わない。共有は reports/shared.json または A2 export のみ。
2. 未着手で停止した場合だけ、確認後 loop resume --campaign PATH --reviewed を使う。
   権限は復活しない。測定不成立は原因確認後に別の仮説へ進む。連続2回なら終了。
   manual review は resume で解除できない。実機権限がない担当者は人の確認に渡す。
3. 実行器は固定の信頼側から execution.run へ broker を渡す。isolated() はUSB、
   ツール探索経路、実行器、承認台帳と候補・ビルド側の権限分離を確認する。
   verify(receipt) は対象、候補、計画、固定ポリシー、回数が一致する scope と
   expires（Unix秒）を返す。consume(scope) は外部保護領域で単発権限を原子的に消費する。
   実配備の broker は未提供。ユーザー入力からロードしない。同一ユーザーの任意の
   シェル実行をCLIだけで制限できない。初回実機は別承認後に読み取り専用から開始する。
4. 模擬引継ぎは以下のテストで再現できる。合成の提案・差分を登録し、フェイクの単発書き込みと
   追加2起動、却下、別プロセスによる残量復元、次の提案、予算超過拒否まで確認する。
   実機ログの数値はこの合成テストには使用しない。

```fish
python -m unittest scripts.test_autotest_a3.RoundTrip.test_complete -v
python -m unittest discover -s scripts -p 'test_autotest_a3*.py' -v
```

### A3 Fix1 の旧判定確認

旧規則の decision.json は変更しない。旧結果の evaluate は historical に過去の結果を
残し、今回の判断を LEGACY_RULE / HOLD とする。旧 ACCEPT を親にする操作は
REASSESS_PARENT で停止する。新規採用には規則2での再評価が必要。
引継ぎ時には performance_groups、violations、table の両群の測定IDと欠測、
retry_by_boot を確認する。参考所見の IMPROVED で採用先は更新されない。
