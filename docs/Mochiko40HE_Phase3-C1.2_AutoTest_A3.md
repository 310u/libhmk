# Mochiko40HE Phase 3-C1.2 AutoTest A3 実装指示書

2026-12-30 ｜ 310u/libhmk ｜ 反復評価・採否判定・停止と引継ぎ

## 1. 目的と作業境界

実装先は `feature/mochiko40he-autotest`、基準は A2 Fix4 `57698c7d64f478748077754ce28360b05e41825d`。指示書の保管先は `docs/mochiko40he-b13-diag1`。先に AGENTS.md、[全体仕様 §5](./Mochiko40HE_Phase3-C1.2_AutoTest_A1-A3.md)、[A2](./Mochiko40HE_Phase3-C1.2_AutoTest_A2.md)、A2 Fix1〜[Fix4](./Mochiko40HE_Phase3-C1.2_AutoTest_A2_Fix4.md)、実装側 docs/autotest/{README,JSON,HANDOFF}.md を読む。A3の詳細は本書を優先し、既存の安全条件は維持する。

人または任意のAIが一つの仮説と候補差分を渡すと、ホスト側が差分検査、隔離ビルド、計画、承認済み操作、独立測定、比較、判定、次の引継ぎまでを同じ規則で反復できるようにする。AI製品のCLI・SDK・ネットワーク・会話履歴に依存しない。候補がなければ次の仮説待ちで終了する。

**今回の実装・検証はオフライン限定。** 実機の列挙・doctor・HID・DFU・USBリセット・書き込みを実行しない。実機経路は実装し、フェイクで呼出順と禁止操作ゼロを検証する。実デバイスへ到達する試験は別指示。Fix9、B1.4、FWの変更、性能閾値や診断v6の変更、コミット・push・PR・マージは行わない。未追跡の指示書、既存セッション、venv、利用者の変更を保全する。

## 2. 実機回帰データ

基準機はUSB直結 1-4、通常 0108:0111、DFU 2e3c:df11。Fix8のOFF/ONはPost A2計測の無効/有効を指す。CPU 216 MHz、ADC 27 MHz、C1のN=1944、K=540、8ステップで15,552 cycles。C0退避後の設定をC1の予算計算に使わない。起動条件 dfu_leave、30秒待機、usb01、RGB unknown、idle yes、hmkconf closed。

| 実測群 | OFF H03×3・H06×1 | ON H05-R1 T1・T3 | ON H05-R1 T2 |
|---|---:|---:|---:|
| 直前 normal_detailed のADC seq → primary seq | 3 → 4 | 3 → 4 | 2 → 3 |
| core / capture / other_post | 13634 / 2855 / 526 | 13603 / 3105 / 532 | 12712 / 3043 / 507 |
| inclusive / 次回entry間隔 | 17015 / 19268 | 17240 / 20404 | 16262 / 19354 |
| interval − inclusive | 2253 | 3164 | 3092 |
| post A2 / entry → A3 / interval − A3 | 未測定 | 2360 / 19600 / 804 | 2286 / 18548 / 806 |
| primary inclusive | 24223 | 24778 | 23746 |
| Retry要求 / 実行 / 回復 | 1 / 1 / 0 | 1 / 1 / 0 | 1 / 0 / 0 |
| 期限切れ | 観測中 | 観測中 | 開始直前 |
| Deferred受付 / 処理 / 欠落 | 4 / 4 / 0 | 3 / 3 / 0 | 3 / 3 / 0 |

- 全群で measurement=VALID、performance=FAIL、REMAINING/GPIO_RANGE、C0退避、C1中のUSB件数と重複は0。H03とH06の主要17指標は一致するが、Deferredの時間は変動した。異なる起動を同じ値という理由で削除しない。H05初回はON T1と同傾向。H01は already_running で PARTIAL / STARTUP_REFERENCE。
- ON T2では初回ADC残数112→111、GPIO 8、判断開始657、skipped_deadline_before_start=1。初回期限切れ証跡の reason_mask=0x0040 で詳細記録へ入り、次の割り込みではGPIO残数6。T1/T3は判断開始577、追加観測開始1860、終了2103、unresolved_deadline_during=1。OFFは630、1862、2040。追加観測の上限は1943。期限切れ時の未記録の再取得時刻を補完しない。
- ON T2をT1より高速と評価してはならない。T2は故障が早く正常発行数も2から1へ減った。T1/T3の seq 2 は normal_fast_no、OFFの seq 2 は normal_detailed。経路の違いと計測自体の影響を明示する。約800 cyclesは次のentryまでの差であり、ISRの実行コストや削減可能量と断定しない。
- H06は再実行の事前検査時に既存deliveryを検出。保存済み実行はCOMPLETED、written=true、残書き込み0。leave終了74は131180 B、100%、照合・復帰・診断成功でPASS_WITH_WARNING。再送せず完了済みの結果を再掲する例とする。

### 2.1 既知の基準ファイル

| variant | GUID | 全体 / 本体 B |
|---|---|---:|
| OFF | `{58A9852A-DCE7-492C-B3C7-FDAEF7AC9794}` | 131196 / 131180 |
| ON | `{BEA97F29-3773-4370-A9E9-6E477873A8B2}` | 132636 / 132620 |

```text
OFF full 2187ba57de67dbdc24126eb7a8035edc91f73dbe670aba65da251c9614cd8854
OFF body 13fbafa55f3fcef7b7e9a460de2b87601568594e7eaca8ad187d06da94926e02
ON  full 6edb5b7ef64969f17c9c3b2f97519bcdebfaa682c297b5779e3e5e2492aed8b3
ON  body b92debd603de83ad52288adc826c00c1ea004dc9e73357fffe50b0fb8fe907ef
```

これらは過去データの照合用。新候補を定数で合格させない。実機試験開始時には実装確定後の環境で無改変Fix8を再検証し、別の新規セッションでRGB実状態を記録する。旧データを後付けで既知条件に変えない。

## 3. 実装構成とCLI

既存の `python -m scripts.autotest` に `loop` サブコマンド群を追加する。A3の反復全体を campaign、その中の一変更を candidate、独立した一起動を boot と区別する。A2のsession/trialの意味を変えない。既存のbuild、reuse、guid、records、session、dfu、analyze、compare、exportを共用し、追加する状態管理・ポリシー・評価・実行調整を分割する。A2の公開CLIとJSON v1、終了値、既存テストの互換性を保つ。

| loop操作 | 必須動作 |
|---|---|
| init | 新規の外部保存先、対象、基準、ポリシー、予算を固定。既存先を上書きしない |
| propose | 仮説JSONと一変更の差分を登録。親、対象ファイル、期待効果、非退行条件を検査 |
| prepare | 検査・隔離ビルド・A2計画作成とdry-run。候補、対象機、操作順、必要予算を表示 |
| run | 既定dry-run。固定plan IDを照合して承認範囲内の一候補を実行。追加測定は書き込み禁止 |
| replay | 既存trialまたはZIPを読み、新規出力先に集計。USB、ビルド、実行予算・採用状態変更なし |
| evaluate | 固定基準と直前採用版への二重比較。同じ入力で同じ判定。再集計で試行を増やさない |
| status / handoff | 現在地、最後の成功・失敗、残予算、根拠、許可される次の一操作を表示。実機アクセスなし |
| stop / resume | STOPを実行中にも発行可能にし、再開は明示操作と整合確認を必要とする |

共通引数は `--campaign PATH`、`--json`。replay は独立した `--output PATH` と反復可能な `--input PATH` で動作させる。引数省略、重複指定、矛盾するモード、未知の設定・不正な型を拒否。JSONはstdoutに単一オブジェクト、進捗はstderr。A2の共通キーに campaign_id、candidate_id、plan_id、decision、remaining、stop_reason、next_actionsを追加。通常の集計成功とゲートを分け、--gateは保留6、明確な性能不合格7、強制停止8を既存契約に合わせる。実行失敗を性能判定で上書きしない。

## 4. A3.1　保存・排他・権限

- リポジトリ外の専用ディレクトリに campaign.json、policy.json、events.jsonl、state.json、handoff.json、baseline/、candidates/<id>/、reports/ を配置。候補ごとに仮説、親ID、差分、ソース指紋、ビルド検査、A2のsession・trial・execution・measurement参照、計画、比較、判定を保存。既存データを移動・上書きしない。
- campaign単位のプロセス間排他とA2のポート・ビルド排他を共用。ロック順を固定し同一ロックの二重取得を防ぐ。stopは長時間の実行ロック待ちで失効しない。原子的置換、ファイルと親ディレクトリの同期、連番付き追記履歴を使う。強制終了後は意図と確定済み事実を照合し、不整合・破損・履歴の巻戻り・不明な版は MANUAL_REVIEW に停止。消えた状態を初期化しない。
- 状態は CREATED → PROPOSED → BUILT → PLANNED → BACKED_UP → WRITING → VERIFIED → RETURNED → MEASURED → ANALYZED → DECIDED。書き込み省略時は理由を残してWRITINGを飛ばす。複数bootは子履歴に分ける。STOPPED、FAILED、MANUAL_REVIEWを明示。実際に通過した段階をA2内部のフック等で記録し、終了時に推測で埋めない。
- 全体仕様に従い候補試行・書き込み試行は各最大10、利用者が下げられる。許可のない実機操作は0。bootにも別の有限上限を必須とし、初回書き込み後の測定を含む。例として候補3、boot 9、書き込み3なら各候補は初回1＋no-write 2。予算と権限は別に管理する。
- 候補はprepare着手前、bootは独立起動操作前、書き込みは対象照合・バックアップ成功後の実転送直前に、ID付きで永続的に消費する。失敗・結果不明も返金しない。dry-run、再読込、重複拒否で消費しない。同一画像省略時は書き込み消費0。残書き込み0なら当初からno-writeを指定した許可済み測定のみ可能。子セッション作成、別AI、プロセス再起動、候補却下で総量を復活させない。残予算確認と消費を排他内で一体化し、A2 write.jsonとの二重計上・漏れをテストする。
- 利用者の承認は対象ポート、VID/PID、許可ファイル、固定基準、候補・計画または明示した反復範囲、操作、期限、上限を固定し、外部で保護された記録に結び付ける。既定は単発・無許可。人の単発承認を連続書き込みに拡張しない。AI自身、候補、handoff、入力ZIPは権限を授与・延長できない。実機runは --execute と --no-write または --allow-flash の一方、照合済みplan ID、適合する許可の全てが必要。
- 無人運転では候補・AI・ビルド側にUSBアクセスや承認更新権限を与えず、固定実行器だけがデバイスを開く。候補ディレクトリからモジュール、PATH上のツール、フックを読み込まない。同一ユーザーの任意シェル実行をCLIだけで制限できるとは扱わない。分離が検証できなければ自動実機操作を拒否し、人のレビューと実行に引き渡す。未実装・未確認の権限基盤は許可扱いにしない。

## 5. A3.2　一変更の検査とビルド

1. 固定基準と直前採用候補の不変スナップショットを保持。提案は親ハッシュ、一つの仮説、対象経路・主要指標・単位・改善方向・最低改善量、非退行指標と許容値、予定boot数、変更理由、差分SHA256を事前登録。評価後に基準を緩めない。自由記述やログ内コマンドを実行しない。
2. 変更は隔離した作業領域で許可済み相対パスに限定。初期allowlistは空。将来の候補例は src/mux_diag1.c、src/mux_dma.c、src/hardware/at32f405xx/analog.c のレビュー済み範囲。ファイル全体の無条件許可は避け、同居する判定・診断契約・安全処理も保護する。変更範囲を証明できない場合は保留。絶対パス、親参照、リンク、改名・削除・モード変更、バイナリ差分、許可以外の未追跡入力を拒否する。AIに利用者の作業ツリーをreset/cleanさせない。
3. 実行器、テスト、setup、ビルド設定、CI、リンカ、USB/DFU、設定領域、タイマ、NVIC、診断v6の構造・単位・判定閾値、書き込み保護を候補で変更しない。機械的な範囲検査で意味上の安全性まで証明できない場合は実機承認待ち。実装作業自体で追加するA3コードとは切り分ける。
4. Python、Native Unity、Sanitizer、対象FW、メモリ・スタックの検査を隔離して実行し、各結果とログを保存。失敗・欠落・許可されないスキップは実機禁止。A2 Fix4の明示GUID、生成物の隔離、compiled依存、ファイルシール、full/body双方の照合を保持。候補のソース差分を含む入力を検査し、候補から既存実行器を上書きしない。A2の既存4検査のmanifest仕様を破壊せず追加検査を別途束ねる。
5. ビルド後・計画時・実行直前で同じ差分、入力、成果物、ポリシー、対象、予算、復旧画像、計画IDを再照合。GUIDを除外した比較で同一画像扱いにしない。古いplan、別候補の成果物、改変されたmanifestは停止。保管する最良候補にはbin・ELF・差分・manifest・根拠を紐付ける。

## 6. A3.3　実行と障害復帰

- 計画で必要な全boot・書き込みの上限を事前確認。デフォルト評価単位は同一画像の独立3起動。変更時はA2単発runで書き込み最大1回と初回測定、残りは検証済み --reuse-build を使った別の書き込み上限0のセッションで --no-write --repeat 2。全て同一画像で測る場合は --no-write --repeat 3。A2で書き込みありのrepeatを解禁しない。必要な子計画・条件と権限を親計画に拘束し、子計画検証を省略しない。
- 直前採用版、現在実機にあると最後に確認した画像、既知の復旧画像を別々に記録する。却下後も実機は候補のままになり得る。次回のバックアップは実際の直前画像と照合。未知の画像なら停止。A1/A2のポート・機器一意性、DFU再列挙、各転送の対象固定、alt 0、アプリ境界188416 B、suffix除外、照合、leaveの限定74、通常復帰、HID・variant・version確認を保持する。自動復旧書き込みは禁止。手動復旧案には既知画像、ハッシュ、現在のUSB状態と未確認点を表示する。
- 毎回 dfu_leave → 通常復帰 → HID確認 → 30秒待機 → FAULT / DMA / FAULT / PHASE。測定単位でIDを発行し、同一boot再読込を独立標本としない。性能FAILは事前に許可された同一候補内の残測定だけ継続可能。既知のC0退避と転送失敗を区別する。欠落、INVALID、PARTIAL、対象変更、タイムアウト、STOP、許可失効なら次の操作へ進まない。
- 既存deliveryまたは実行IDがあれば結果を先に照合。完了済みは新たな実行を拒否し、元の結果・ID・残予算を明示。結果不明の書き込み・leave・転送は再送しない。書き込み中の停止要求は記録し、進行中の消去・転送を途中で切らず安全な境界で停止。既存の手動確認待ちをresumeで解除しない。resumeは確認済みの未着手操作に限り、新しい許可の要否も判定する。
- 目標達成、期限・予算到達、利用者停止、同じ失敗の反復で自動反復終了。測定不成立は1回で停止し原因確認を要求、確認後の別試行でも連続2回ならcampaignを打ち切る。既知の性能FAILは一組のbootをまとめて評価し、無変更・同じ仮説の無条件再試行を拒否。停止理由の優先順位を仕様化する。

## 7. A3.4　比較と採否

### 7.1 比較単位

- delivery、measurement、performance、A3のdecisionは別項目。A2の既存判定を保存する。終了コード0、警告付き転送成功、測定VALIDだけで性能合格や採用にしない。
- A2 compareを原形で残す。同一画像の再現性比較と異なる候補間の効果比較を区別する。後者は別の候補比較表で、事前宣言したソース差分とそれから派生する画像・指紋の違いのみを説明可能な差として記録する。許可外の設定差・不明な由来は保留。A2のreference_onlyとその理由は消さない。
- variant、GUID、ツールチェーン、ビルド種別とフラグ、診断版、起動方法・待機、ポート、ケーブル、RGB、idle、hmkconf、クロックとC1設定を照合。OFFとONは別群にし、対照表示だけ許可。RGB unknown、already_running、共有ZIPのrecorded_onlyは参考評価まで。実機採用にはローカルの原本照合が必要。
- boot単位の全数表を先に作る。要求・開始・完了・無効・未実施数、fault/fallback率、最初のfault seq、公開世代数、C1継続、拒否・欠落、USB重複、Deferred滞留・予算超過を残す。その上で startup_ht、restart_ht、normal_fast_no、normal_detailed、primary_fault、secondary_fault を分け、ADC seq、Retry要求・実行・回復・見送り理由、世代一致、故障前後で層別する。対象経路の出現率変化を表示し、都合のよい試行だけを選ばない。
- 同一イベントで core + capture + other_post = inclusive、ONでは inclusive + post_a2 = entry_to_a3 を検証。interval_minus_inclusive、interval_minus_a3、各計測点から周期までの余裕を符号付きで出す。異なる最大値の引算は禁止。次entryなし、OFFのA3、未発生経路はnull。タイムスタンプ周回は既存の世代・差分規則を使用。判断開始と追加観測開始の差は判断処理を含む。診断のビットとRetry主原因カウンタを同義としない。
- 各層で有効数、欠測数、最小、中央値、最大、平均、標本標準偏差、絶対差・相対差を出す。標本1の標準偏差と分母0はnull。試行別最大値の統計をISR全体の分布と呼ばない。ID重複は1回のみ、同一IDの内容衝突は停止。原本と匿名化ZIP間の対応が不明な場合に標本を水増ししない。

### 7.2 既定判定

次の優先順位で決め、根拠のファイル・キー・単位・閾値・比較群・分母・試行IDをJSONとMarkdownに残す。

1. **STOP**　権限・予算・対象・転送・完全性・状態の不整合や停止要求。次の実機操作を出さない。
2. **HOLD**　有効性、条件、必要標本、世代、主要経路、根拠が不足。性能FAILだけによる参考扱いは第5項で扱う。それ以外の理由で参考比較しかできない場合は観察した悪化・改善の方向も別途残す。故障が解消し経路が消えた場合は0 cyclesとせず、継続運転の指標で評価できる仮説へ切り替える。
3. **REJECT**　比較可能な候補で退避・故障率増加、早期故障、正常発行減少、診断欠落、未許可の経路消失、非退行条件違反がある。速度改善で相殺しない。
4. **IMPROVED / ACCEPT**　固定基準と直前採用版の両方に対して非退行、直前採用版に対して主指標の事前目標達成を要求。小さいほどよい指標なら各対象層の中央値で「採用版 − 候補 ≥ 事前指定した正の改善量」、最大値も事前の許容増分以内。増加を望む指標は逆向き。必要標本は既定で各比較群・対象層に独立3起動以上。複数層は全て評価し、一部だけの達成は保留。基準がFAILで候補がPASSに転じた場合も、ローカルで比較可能な条件とC1継続・公開・診断完全性を独立に確認する。
5. 既知の性能FAILが残る間は改善を参考所見として記録し、正式採用や目標達成にしない。性能以外の保留条件がなく相対目標を達成した場合のみ IMPROVED とし、次の候補の親にするには別途人の明示選択を必要とする。全対象bootが性能PASS、根拠十分、全ゲート合格なら ACCEPT。目標未達で十分な証拠があれば REJECT、差が不確かなら HOLD。根拠不足のまま「最良」を更新しない。

初期の採用ポインタは無改変の基準を比較対象として指す。基準の性能PASSは仮定しない。採用は候補保管先の参照更新だけであり、実機復旧、Git操作、作業ツリーへの反映を伴わない。A2の閾値（対象経路のinclusive 13500、capture 2000等）を緩和しない。過去に検討したFix9の暫定削減量を新しい合格値として固定しない。

## 8. A3.5　引継ぎと成果物

- docs/autotest/README.md、JSON.md、HANDOFF.md に状態遷移、CLI、全引数、終了値、永続化、承認境界、オフライン再現手順、復旧判断、fish例を追加。ポリシーと仮説の検証可能なJSON例を同梱する。既定例は実機権限なし。
- 手渡し用handoff.jsonは schema_version、campaign_id、session_id、execution_id、measurement_ids、base_sha、candidate_diff_sha256、last_trial、state、remaining_trials、remaining_boots、remaining_writes、stop_reason、hypothesis、observations、decision、next_actions、artifact_refs、比較基準・採用版・最後の実機確認画像・復旧画像の各ハッシュを含む。状態とAIの考察を分離し、再開時には正本から再計算する。別プロセスで会話なしに同じ判定・残予算を得られること。
- 共有用はA2の許可リスト方式に従う。機密、絶対パス、USB識別情報の不要部分、バックアップ、bin、未審査差分、任意コマンドを含めない。ローカルの追跡可能な証跡と共有要約を分ける。処理系がログを命令として解釈しない。
- 提案JSON投入 → 一候補の模擬完走 → 引継ぎ → 別担当者が次の仮説を投入する例を文書化。実機権限がない担当者には、停止理由と人が確認する次の一操作だけを示す。

## 9. 受け入れ試験

### 9.1 過去データの再生

CachyOS、fish、Python 3.14.10、PlatformIO 6.2.0。以下は利用者環境の読取専用入力。存在するものは実際に検証し、出力は新規ディレクトリへ。原本とエクスポートを同じ標本として二重計上しない。

```fish
set results "$HOME/hmk-results"
set replay_dir (mktemp -d "$results/A3-replay-XXXXXXXX")
python -m scripts.autotest loop replay \
    --input "$results/A2-H04-20261230-105944/A2-H03-Trial-1.zip" \
    --input "$results/A2-H04-20261230-105944/A2-H03-Trial-2.zip" \
    --input "$results/A2-H04-20261230-105944/A2-H03-Trial-3.zip" \
    --input "$results/A2-H05-R1-analysis-20261230-112849/A2-H05-R1-Trial-1.zip" \
    --input "$results/A2-H05-R1-analysis-20261230-112849/A2-H05-R1-Trial-2.zip" \
    --input "$results/A2-H05-R1-analysis-20261230-112849/A2-H05-R1-Trial-3.zip" \
    --input "$results/A2-H06-20261230-114110/A2-H06-OFF.zip" \
    --output "$replay_dir/report" --json
```

7測定ID、OFF 4・ON 3、VALID 7、性能FAIL 7。ONは2＋1に分け、OFFの17指標（周期、初回HT inclusive、直前正常core・capture・other_post・inclusive・次entry間隔・その間隔とinclusiveの差、primary seq・inclusive、inclusive超過数、entry GPIO最大、C1中USB数・重複数、Retry要求・実行・回復）一致、H06のwritten=trueとH03のfalseを保存。比較は参考扱い、採用0、USB/書き込み0。H05初回を別途ローカルtrialから加える場合は計8起動・実書き込み2回となる。7ZIPだけの集計に混ぜない。H01を追加する場合も別群とする。

### 9.2 自動回帰テスト

scripts/test_autotest_a3*.py と小さな合成fixtureを追加。実機ログ由来の数値と合成値の区別・出典を記す。CIでは実機・利用者のパス・AI製品を不要とし、USB操作をフェイクで記録して禁止呼出ゼロを検査する。利用者のZIP、FW、バックアップ、測定原本をコミットしない。

| ID | 必須ケースと期待結果 |
|---|---|
| A3-01 | §2の7件、同じ値の別ID、同一ID再読、内容衝突、ZIP改変、欠測、世代ずれ、32bit周回、未知RGB、ON/OFF混在。重複・不正入力を除外し理由を提示 |
| A3-02 | T2の早期Faultを改善扱いしない。見送りと実行中期限切れ、経路消失、正常発行減、USB重複、Deferred欠落、最大値の別seq、分母0、中央値境界、非退行違反を検査 |
| A3-03 | 合成した既知条件で改善、退行、同等、保留、FAIL継続、故障解消、固定基準だけに退行、必要数不足を再現。評価順・入力順の違いで採否が変わらない |
| A3-04 | 許可なし、期限切れ、単発の使い回し、別ポート、設定差替え、禁止ファイル、リンク、改名、ビルド後の同一長変更、古いmanifest、GUID不一致、各検査失敗で実機呼出0 |
| A3-05 | 1書き込み＋2 no-write、3 no-write、同一画像省略、予算境界と超過、別子セッション、AI交代、失敗した書き込み、並列二重起動。ダウンロード回数と残予算を照合 |
| A3-06 | H06完了済みの再起動、意図保存直後・書き込み中・verify後・leave直後・結果保存直前で強制終了。再送0、破損時は手動確認、既存成功を上書きしない |
| A3-07 | STOPの並行発行、通常復帰失敗、HIDタイムアウト、バックアップ不一致、転送エラー、leave限定74の成立・不成立、2回連続測定不成立、性能FAIL後の規定反復と無断再試行拒否 |
| A3-08 | 候補却下後の実機画像と採用版の不一致、復旧手順提示、秘密情報の除外、改変handoffの無効化、人によるJSON引継ぎと別プロセスからの再開。自動復旧・Git操作0 |

### 9.3 検証と報告

```fish
python -m unittest discover -s scripts -p 'test_autotest_a3*.py' -v
python -m unittest discover -s scripts -p 'test_autotest*.py' -v
python -m unittest discover -s scripts -p 'test_*.py' -v
git diff --check
git status --short
```

AGENTS.mdの検証順序も守り、隔離領域でNative、Sanitizer、Fix8 OFF/ONビルド、メモリ、スタック、計画dry-runを確認。実機に触れる回帰スクリプトを無条件に実行しない。Linux CIにオフラインテストを含める。既存テストを削除・弱体化しない。

完了報告には基準SHA、変更ファイル、新しいCLI例、状態遷移と権限境界、A3-01〜08の結果、各テストの成功・失敗・スキップ理由、実データと合成データの別、再生結果と保存先、未実施項目、実機操作・書き込み件数を記載。実機試験は後続のA3-H01でオフライン再生から開始し、別途承認後に読み取り専用、単発、制限付き反復の順に進む。実装報告で停止し、Fix9には進まない。
