# Mochiko40HE Phase 3-C1.2 AutoTest A2 実装指示書

対象は 310u/libhmk。A1 Fix2 [2597e13](https://github.com/310u/libhmk/commit/2597e130f8f76219b39c4a9416f4dab604249a42) を基準とする。作成時点の main は fd609ce でA1未収録。実装は `feature/mochiko40he-autotest` のA1 Fix2を含む作業ツリーから開始する。着手時にHEAD・差分・AGENTS.mdを確認し、既にマージ済みならA1を含む後継版を使う。指示書の保管先 `docs/mochiko40he-b13-diag1` に実装コードを追加しない。

参照資料は [全体仕様](./Mochiko40HE_Phase3-C1.2_AutoTest_A1-A3.md)、[A1 Fix1](./Mochiko40HE_Phase3-C1.2_AutoTest_A1_Fix1.md)、[A1 Fix2](./Mochiko40HE_Phase3-C1.2_AutoTest_A1_Fix2.md)。A2の詳細は本書を優先する。AI製品のCLI、API、会話履歴を必要としない。

## 1. 完了時にできること

1. 保存済みA1記録を機器なしで再解析し、書き込み結果、測定の有効性、C1性能を分けて説明できる。
2. 一度ビルドした同じバイナリで個別に起動した試行を反復し、再ビルドや同一FWの再書き込みを省略できる。
3. 別variantのビルド後も、検証済みの元の成果物を再利用できる。利用者が手動でファイルをコピーしたり、ヘッダを書き戻したりする必要をなくす。
4. 同条件の試行を集計し、異なる条件や証拠不足を明示した比較表、機械可読JSON、共有用ZIPを生成できる。

**実装中はオフライン検証まで。** 実機の操作は別途明示指示後とする。A1の計画照合・入力固定・バックアップ・DFU対象固定・書き込み予算・終了74の条件・Flash/RAM検査を保持する。FW、診断仕様v6、NVIC、タイマ、判定閾値を変更しない。A3の自律的なソース変更、Fix9、コミット、push、マージは今回の範囲外。既存データ、未追跡の指示書、venvを保持する。

## 2. 実機結果と回帰試験の基準

環境はCachyOS、fish、Python 3.14.10、PlatformIO 6.2.0、dfu-util 0.11。通常機 0108:0111、IF3、Usage ffab/ab、480 Mbps、直結1-4。DFU 2e3c:df11、alt 0。H01は列挙と権限確認のみ。H02〜H05はDFU離脱後に通常機を検出して30秒待機。4回とも delivery=PASS_WITH_WARNING。実書き込み合計3回。

| 試行 | 実施内容 | 書込 | A2で再現すべき点 |
|---|---|---:|---|
| H01 | doctor | 0 | HID送信なし。性能試行に数えない |
| H02 | CI OFF → Local OFF | 1 | OFF基準の保存。照合成功後もC0退避を性能FAILとする |
| H03 | Local OFF → 同じOFF | 0 | 84ファイルの手動コピーと実行時のPythonパッチを廃止。-Uを3回、-Dなし |
| H04 | Local OFF → Local ON | 1 | 成功記録と後のSTALE_PLAN・WRITE_LIMITを別実行として表示。二重計上しない |
| H05 | Local ON → H02のOFF | 1 | metadata.hのみ変更していた。検証・退避・復元後に元のmanifestで成功 |

以下は初回障害の直前の同一イベント。単位はcycles。HTは起動時HTのinclusive、間隔は当該ISRから次のISR進入まで。H05は提供された端末要約が根拠で、完全なphase.jsonは未確認。

| 試行 | HT | 直前Core | Capture | Inclusive | 間隔 | 初回Fault seq | 初回Fault Inclusive | C1中USB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| H02 OFF | 13048 | 13702 | 2878 | 17131 | 19420 | 4 | 24330 | 0 |
| H03 OFF | 13055 | 13682 | 2852 | 17080 | 19330 | 4 | 24332 | 0 |
| H04 ON | 13134 | 11350 | 1582 | 13610 | 16547 | 3 | 22399 | 0 |
| H05 OFF | 13055 | 13682 | 2852 | 17080 | 19330 | 4 | 24332 | 0 |

- H02・H03はseq3のRetry付き公開で比較判定TIME_LIMIT、seq4でREMAINING / GPIO_RANGE、mask 0x09。H02の追加観測開始・終了は1862 / 2038、H03は1855 / 2032。基準期限1943。旧判定による公開と比較判定の棄却を分ける。
- H04はRetry要求0。normal_fast_no@2 は13610 + 2137 = 15747、周期15552を195超過。次回進入との差800は未計測区間を含む。初回障害はseq3のREMAINING / ADC_RANGE、mask 0x01。後続のHT_TC_ORDERやsecondary 17件で上書きしない。
- H05はinclusive超過2件。H03と値が一致しても別の起動。数値一致による重複排除は禁止。提示されていないRetry、fault詳細、fallback回数を補完しない。
- H02/H03/H05の端末値による参考中央値は直前inclusive 17080、間隔19330。H05の実記録を取得するまでは完全な3件の実測比較として出力しない。CI版のUSB再接続データは別群とする。

| 成果物 | 配布BIN / 本体 B | 配布BIN SHA256 | 本体 SHA256 |
|---|---:|---|---|
| Local OFF、H02/H03/H05 | 131196 / 131180 | `2187ba57de67dbdc24126eb7a8035edc91f73dbe670aba65da251c9614cd8854` | `13fbafa55f3fcef7b7e9a460de2b87601568594e7eaca8ad187d06da94926e02` |
| Local ON、H04 | 132636 / 132620 | `6edb5b7ef64969f17c9c3b2f97519bcdebfaa682c297b5779e3e5e2492aed8b3` | `b92debd603de83ad52288adc826c00c1ea004dc9e73357fffe50b0fb8fe907ef` |

値は回帰用。製品コードで固定しない。OFFとONでメタデータや配布サイズが異なる。variant名やファイル名だけで同一性を判定しない。

## 3. 実装順序と共通CLI

小単位ごとにテストし、まず既存ログだけで分析を完成させる。既存の `python -m scripts.autotest` を拡張する。モジュール名は提案。

| 順序 | モジュール | 責務 |
|---|---|---|
| A2.1 | analyze.py、records.py | A1互換読込、v6整合、独立判定、summary |
| A2.2 | compare.py、export.py | 条件別統計、比較、handoff、共有ZIP |
| A2.3 | measure.py、dfu.py | 取得処理の共通化、測定だけの実行、書込禁止 |
| A2.4 | reuse.py、build.py | 検証済み成果物の再利用と生成環境の復元 |
| A2.5 | __main__.py、session.py | 反復、排他、実行履歴、停止・中断復旧 |

既存A1のinit/build/plan/runとJSON契約を壊さない。下記は実装後のfish例。SESSION等には実在する絶対パスを指定する。例に実機実行フラグを付けない。

```fish
set h02 "$HOME/hmk-results/A1-H02-20261229-152433"
set h03 "$HOME/hmk-results/A1-H03-20261229-153131"
set h04 "$HOME/hmk-results/A1-H04-20261229-155641"
set h05 "$HOME/hmk-results/A1-H05-20261229-160920"

python -m scripts.autotest status --session "$h04" --json
python -m scripts.autotest analyze --session "$h02" --trial 1 --json
python -m scripts.autotest compare --baseline "$h02/trial-0001" --trial "$h03/trial-0001" --trial "$h05/trial-0001" --json
python -m scripts.autotest export --session "$h03" --trial 1 --output "$HOME/H03-review.zip" --json
```

```fish
set dest "$HOME/hmk-results/A2-off-001"
python -m scripts.autotest init --session "$dest" --port 1-4 --max-trials 3 --max-writes 0
and python -m scripts.autotest build --session "$dest" --variant off --reuse-build "$h02/trial-0001" --json
and python -m scripts.autotest plan --session "$dest" --variant off --no-write --repeat 3 --startup dfu_leave --json
# PLAN_ID は直前の出力から取得。次の行はdry-run。
python -m scripts.autotest run --session "$dest" --plan-id "$PLAN_ID" --no-write --json
```

- status、analyze、compare、exportはオフライン専用。USB接続、現行HEAD一致、PIO、再ビルドを要求しない。入力は読取専用とし、派生結果は別ディレクトリに保存する。ホスト固有の絶対パスをそのまま再実行しない。
- `measure --session DIR --variant off --startup already_running` は現在の起動を読む専用経路。既定は計画表示。明示的な --execute 時もbootloader、リセット、DFU転送は行わない。起動時刻不明なら参考値。already_runningを新規起動として反復しない。
- --jsonではstdoutにJSONを1件だけ出す。人向け進捗はstderr。従来のschema_version、command、session_id、trial_id、status、reason_code、artifacts、next_actionsにexecution_id、measurement_id、stageを追加。コマンド失敗と観測結果を分離する。
- 既存A1のrunではdelivery成功の終了0を維持する。analyze/compareは解析完了と性能結果を別フィールドで返し、性能判定を終了値に反映する明示オプション --gate を用意する。--gate時は合格0、測定不成立・判定保留6、性能FAIL 7。設定2、安全条件3、ビルド4、転送・復帰5、上限・停止8を維持。複数の問題は全件記録する。

## 4. A2.1　データ取得契約と判定

### 4.1 A1の既存ログを読み込む

`trial-NNNN/delivery/` の intent.json、result.json、failure.json、before.json、after.json、phase.json、*.target.json、*.raw.json、leave.progress.json、同じ接頭辞の .argv / .json / .log を読む。trialのmanifest.json、write.json、セッションの計画も存在すれば照合する。手元の生データがあればハッシュを検算する。

A1ではsnapshot.txtがなく、--mux-dmaの出力は時刻名の.logに入る。同じ接頭辞の.argvをJSON配列として解析し、独立した引数 --mux-dma で識別する。ファイル名順や最新時刻だけで採用しない。引数の混同、候補重複、終了値異常、出力欠落は明記する。A2ではsnapshot.txtも明示的に保存する。

A1の共有用ZIPはBIN・raw・manifestがない場合がある。単一ルートと H03_OFF/、H04_ON/ のような複数ルートに対応し、別試行を混ぜない。観測解析は可能な範囲で続行し、転送の再照合可否を verified / recorded_only / unknown で区別する。ログだけを実行用の成果物として再利用しない。ZIPは絶対パス、親参照、リンク、重複名、過大展開を拒否する。

### 4.2 新規取得は一度だけ

A1のdeliver末尾にある診断処理を共通化する。通常機復帰と対象HID確認後、単調時計の起点と実待機時間を記録し、30秒経過後に以下を直列実行する。A1とA2で二重取得しない。保存値2 µs、同じポート・ケーブル、RGB固定、hmkconf終了、無操作。確認不能な条件はunknownとする。待機中の先行プローブ、診断RESET、設定変更は禁止。

| 順 | 既存scan_rate_diag.pyの引数 | 出力 |
|---|---|---|
| 1 | --mux-fault --fault-json before.json | 最初の障害記録 |
| 2 | --mux-dma | snapshot.txt |
| 3 | --mux-fault --fault-json after.json | 読出し中の状態変化 |
| 4 | --mux-phase --phase-json phase.json | v6集計とイベント |

A1のhidraw専用子プロセスと端末同定を維持。各段階の開始・終了、終了値、原文、例外を記録する。HIDタイムアウトは即停止。取得失敗後に同じ試行を上書きしない。

### 4.3 判定を混ぜない

| 判定軸 | 値 | 例 |
|---|---|---|
| delivery | PASS / PASS_WITH_WARNING / FAIL / UNKNOWN / NOT_APPLICABLE | 既知のleave終了74はA1の全条件成立時のみ警告付き成功 |
| measurement | VALID / PARTIAL / INVALID | 記録の完全性・版・世代・順序・読出し結果 |
| performance | PASS / FAIL / INCONCLUSIVE | C1継続、公開、周期、診断負荷 |

各判定にreason_codesと根拠のファイル、JSONキー、値、単位、閾値、seqを残す。未測定はnull。初回fault記録がVALIDなら障害検出を意味する。beforeとafterは同じ故障記録か、読出し中に遷移したかを判定する。正常時の累積カウンタ増加まで不一致扱いにしない。異なる起動や矛盾した世代のデータを結合しない。明確な性能違反は他の経路が未測定でもFAILとして残す。証拠自体が信用できない場合は保留とする。

### 4.4 v6の抽出と性能基準

- phase.jsonの diag1.info.version=6 と diag1.record.diag1_post_a2.enabled を確認。通常経路は record.current_adc_start_path、C1状態は diag1.record.c1_active を併用。表示上mode=C1でもcurrent_path=1はC0。snapshotのfallback_count、エラー、公開数、first faultとsecondaryの履歴を分ける。起動後の正常公開継続が確認できなければ合格を出さない。
- 初回障害はbefore/afterの record.fields と diag1.record.first_fault_* を照合。reason、detail、fail_mask、uptime、attempt、ADC/GPIO残数、境界、フラグを残す。初回比較不一致、first_phase_fault、最終スナップショットのfault_reasonとの違いを保持する。
- 時間はC1時の設定から求める。216 MHz、N=1944、K=540、ADC 27 MHz、1 µsの基準例では8ステップで15552 cycles。C0退避後のN=432、K=0、2 µsを代用しない。周波数比とv6のperiod_cyclesを検算する。32 bitカウンタ差は同一世代・妥当な区間でのみ周回を扱う。
- 初回障害の直前は diag1_primary_relation と event_normal_before_primary_* を使い、immediate、世代一致、介在なし、有効なタイミングを確認する。最大値を直前値に代用しない。start_serial、reset_id、adc_seqをキーに同じイベントを照合する。
- 起動HT、再開HT、normal_fast_no、normal_detailed、primary_fault、secondary_faultとRetry有無を別軸で集計。core、capture、post_core、inclusive、a2→a3、entry→a3、次回進入間隔を保存。Captureはpost_coreに含まれる。同じイベントの値だけで inclusive = core + post_core、その他post = post_core − capture を検算する。
- ONは diag1_post_a2.paths のイベント別値で entry→a3 = inclusive + post_a2 を検算する。次回進入間隔 − entry→a3 は未計測時間を含む差として表示する。OFFでa2→a3を推定値で埋めない。OFFのinclusiveとONのentry→a3を同じ指標にしない。
- Retry要求・実行・回復・未解決、deadlineと追加観測開始終了、T0とentry→GPIO、usb_c1_total_count、USB重複・不明、deferredの処理数・滞留・欠落・cutoff・budget_exhaustedを表示。欠落や未処理を0と仮定しない。C1中USBが0でも過去の約1700 cyclesの遅延原因は未確定。
- Fix8基準はfallback 0、C1正常公開継続、起動・再開HTと正常公開のinclusive最大13500以下、capture最大2000以下、周期以上0件。ONはa3到達までの周期超過も0件。未発生経路は未観測。必要な経路が不足すれば判定範囲を明示して保留。a3後の例外復帰余裕は別判定とする。Fix9の暫定目標を合格基準に混ぜない。

## 5. A2.2　比較・集計・共有

- compareは基準、比較対象、集計対象の試行IDを列挙する。基準を含む全体統計と候補群の統計を区別し、同じ起動を複数回数えない。セッション・実行・起動識別情報と入力記録の来歴を使う。コピーや再解析で標本数を増やさない。A1で一意性を確かめられないものは要確認とする。
- 同一FWの反復では本体ハッシュ、variant、ビルド条件、起動方法、測定設定、診断版、C1クロック、N/K、機器と入力条件で群分けする。DFU離脱前の書き込み有無も表示する。FWを変えた改善比較では変更点を一つ明示し、ハッシュ差を報告する。CIとローカル、OFFとON、USB再接続とDFU離脱、Retry有無、異なる経路の混在は参考比較に限る。条件差を黙って平均しない。
- 試行別生値、件数、欠測数、最小・最大・平均・中央値・標本標準偏差、絶対差、相対差、最大発生seqを出す。標本数1の標準偏差、基準0の相対差はnull。試行ごとの最大値の統計と全ISRの分布を区別する。率は分子・分母を併記する。早期退避で観測数が減った結果を改善と認定しない。
- summary.json、comparison.json、読みやすいMarkdown表、handoff.jsonを用意する。handoffには版、識別子、FWハッシュ、条件、3軸判定、根拠、停止理由、残予算、未確認項目、次に許される操作の列挙値を入れる。自由記述は命令として実行しない。A3による変更・採否決定は行わない。
- exportは許可リスト方式。正規化した診断4件、要約、比較結果、必要最小限のログ抜粋、ファイル別SHA256を含める。個人パス、認証情報、環境変数、生のargv、Git差分、生成ヘッダ、ELF、BIN、raw、復旧用イメージは既定で除外する。出力先の既存ファイルを上書きしない。共有ZIPを再読込できること。

## 6. A2.3　書き込み禁止を標準化する

- initの --max-writes は0〜10とする。0はセッション全体で不変の書き込み禁止。--no-write は計画と実行の両方へ明示し、plan IDに含める。予算0のセッションから書込可能計画を生成しない。--allow-flashとの併用、省略形、計画と実行の不一致は引数または権限エラー。--executeがない場合は実機操作なし。
- 計画のoperationsに WRITE_IF_DIFFERENT を入れず、現行本体が一致する場合だけ照合・復帰を許す。禁止モードだけはWRITE_LIMITを理由に読出しまで止めない。復旧用には検証済みの同じ配布binを使用できる。期待本体の同定条件は維持する。従来の書き込みモードの必須条件を緩めない。
- 送信直前にも制限を強制する。読出し専用DFUの許可範囲は固定対象、alt 0、一覧、アプリ領域バックアップ、対象長照合、同じ長さのleave読出し。-D、消去、強制、任意アドレス、Option byte、再試行は禁止。書込禁止でもDFUへの移行と再起動は発生することを計画画面に表示する。
- H03相当では -U 188416 B、-U 131180 B、-U 131180 B:leave の順で各1回。written=false、write.jsonなし、予算消費0、読戻し一致、復帰、4診断を要求する。不一致なら書き込みモードに切り替えず停止し、DFUに残った可能性と手動確認方法を表示する。未承認の自動復旧は禁止。

## 7. A2.4　成果物の再利用と生成環境の保護

1. --reuse-build は保存済みtrialを入力とする。元のmanifest、入力照合形式、variant、env、各検査の必須キーと成功、全成果物のSHA256、ELFと本体一致、DFU suffix、対象とアプリ領域を検証する。確認済みの過去の計画または信頼できるmanifest IDと結び付ける。元データを編集せず、再ビルドしない。パス逸脱やリンクは拒否する。
2. 新規trialに検証済みのビルド成果物だけを取り込み、元セッションとmanifest IDを保存する。過去のwrite.json、delivery、intent、承認、成功結果、予算をコピーしない。元のmanifestを現行状態で作り直して照合を通すことは禁止。入力照合に失敗した場合でも履歴解析は可能にする。
3. 現行A1はソース、CLI、HEAD、生成物、.pioの中間ファイルを照合する。A2自身の実装でHEADやCLIが変わるため、H02の過去成果物がそのまま実行可能とは限らない。実行互換性を証明できない場合は明確に拒否し、A2版で一度作った新しい固定成果物を以後の反復に使う。過去のH02と同一FWだとは扱わない。旧記録は解析用に維持する。
4. 生成物は platformio.ini、include/metadata.h、include/rgb_coords.h、keyboards/mochiko40he/board_def.h。隔離されたビルド環境を優先する。共有ツリーを用いる場合はビルドと再利用で同じ排他を取り、現在値が既知の生成物と一致する場合に限定する。未知の編集を上書きしない。変更を伴う場合は事前に対象と復元方法を表示し、明示操作なしのplan・dry-runは実ツリーを変更しない。
5. 一時切替時は元ファイルと不在状態を退避し、ハッシュと復元記録を永続化する。試行前に対象の入力を再照合し、正常・異常終了時とも元に戻して検証する。途中で他の編集があれば上書きせず停止する。強制終了後は未復元の状態を検出し、新規操作を止める。復元失敗をdelivery成功で隠さない。
6. H05相当では、既知のON版metadata.hから既知のOFF版を一時使用し、作業後に元のON版metadata.hを復元する。実機に残るFWと作業ツリーの生成状態を別に報告する。ソース差分、必須中間ファイル欠落、ハッシュ不一致等をヘッダ差分として扱わない。

## 8. A2.5　反復・実行履歴と停止

- --repeat N は総起動回数。既定1。初版の自動反復は --no-write と dfu_leave の組合せだけに限定し、書き込みを伴う試行は単発とする。USB再接続は人が行い、切断・復帰を確認できた起動だけを数える。USBハブの電源、sudo、factory resetを使用しない。
- init時のmax_trialsは独立試行の上限。buildで確保したtrialを初回に使い、反復ごとに新規trialを割り当てる。N回でN枠、ビルドを別枠で二重消費しない。開始前に残枠を検証し、超過要求は実行前に拒否する。承認は対象ハッシュ、ポート、起動種別、実行回数、禁止条件を含む計画に限定。既存の消費済みセッションを自動複製しない。
- 一つの実行要求にexecution_id、各起動にmeasurement_idを発行する。実機操作前に意図を保存し、実行履歴は追記式、結果は原子的に保存する。sessionとポートを排他し、別の試行のdeliveryを上書きしない。中断状態は自動再送しない。
- H04再現では成功済み計画の再実行は実機へ一切送信せず、今回の終了3、STALE_PLAN、WRITE_LIMITを表示。過去の成功は previous_execution 等に分離し、今回のwrittenやdeliveryに転記しない。実行前後の予算を区別する。statusは保存済み成功の照会だけを可能にする。
- 既定は初回のC0退避、周期違反、測定不成立で残りを停止。既知の性能不合格を再現する実験に限り、明示的な --continue-on-performance-fail を計画に含めて許可できる。性能FAILの判定は維持する。機器変更、読戻し異常、HID障害、測定欠落、入力変更、明示停止、復元失敗、予算切れでは常に停止。未実施回数を記録する。

## 9. テストと受け入れ

- scripts/test_autotest_a2*.py と小さな匿名化fixtureを追加する。実機抜粋、端末要約、合成応答を明示し、実機記録がない値を架空の実測値として補わない。A1の既存23件とFix2追加10件、メモリ検査5件を維持する。CIはLinuxの既存ジョブにA2を追加し、USB不要・ネットワーク不要でテストする。
- H02〜H05の表、実測ゼロと欠測、未発生経路、同一値の異なる起動、同じログの二重入力、CI/ローカル混在、v6不一致、世代変化、32 bit周回、タイミング矛盾、障害後退避、deferred欠落、閾値前後、比較分母0、履歴ZIP再読込を試験する。
- 書込禁止時の-D要求拒否、既知74と異常74、異なる本体、DFU再列挙、既知・未知の生成ヘッダ、計画後の改変、部分復元、途中停止、同時起動、反復回数不足、STALE_PLANを注入し、終了値、送信履歴、残予算、元の作業ツリーを確認する。正常系は同一FW・3独立起動・実書込0回をモックで完走する。
- 検証例はリポジトリ直下のfish用。失敗時は原因を記録する。追加の検証順序は実装先のAGENTS.mdに従う。

```fish
python -m unittest discover -s scripts -p 'test_autotest_a2*.py' -v
and python -m unittest discover -s scripts -p 'test*.py'
and python setup.py -k mochiko40he
and pio test
and env LIBHMK_NATIVE_SANITIZERS=1 python setup.py -k mochiko40he
and pio test
and env LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
and pio run -e mochiko40he -e mochiko40he_matrix_16k_hw_dma_mux_diag1 -e mochiko40he_matrix_16k_hw_dma_mux_diag1_post_a2
and git diff --check
```

各envのメモリ予算・スタック検査、A2の実ビルドからplanとdry-run、利用可能なA1保存ログのオフライン再解析まで確認する。docs/autotest/README.md、HANDOFF.md、JSON仕様とfish例を更新する。対象外のFW、秘密情報、ログ原本はコミット対象に含めない。

### 実装完了時の報告と次の実機試験

変更ファイル、テスト件数・失敗・未実施、既存ログとの数値差、復元の前後ハッシュ、禁止した転送、出力先、未解決点を報告する。実機試験はレビュー後に別途指示を受ける。

| 順 | 実機試験候補 | 成功条件 |
|---|---|---|
| A2-H01 | H02〜H05保存ログの再解析 | USB操作0、既知の数値と判定を再現。不足証拠は明示 |
| A2-H02 | 現在のOFFで測定のみ | 再起動・書込0、4記録と3軸判定、起動条件を区別 |
| A2-H03 | 同一性が確認できたFWで単発の--no-write | 書込0、再列挙・照合・取得成功 |
| A2-H04 | 既知の性能不合格の反復を明示許可して3起動 | 書込0、各回の証拠、統計、停止履歴、ZIP照合 |
| A2-H05 | ON/OFFの成果物再利用・生成環境復元 | 元の作業環境と予算を照合。実書込が必要なら別途許可 |

A2の受け入れは障害を正確に記録・比較し、安全に停止できること。C1障害を解消する作業は別のFix9で扱う。
