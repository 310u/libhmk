# Mochiko40HE Phase 3-C1.2 B1.3-Diag1 Fix9

## 今回の依頼

目的はC1で最初のFaultに至る遅延を切り分け、通常経路のISRを短縮し、安定した16 kHz動作へ近づけること。作業は実装先 feature/mochiko40he-autotest で行う。通常C1試験に必要なA1/A2の限定対応を除き、開発ツールの拡張は凍結する。既存の未追跡broker実装を保存し、編集、配備、再開、削除しない。A3実行器や未完成の承認経路を使わない。従来のB0〜B4の進捗や次の作業は今回の指示にならない。

実装先のAGENTS.mdとdocs/autotest/{README,JSON,HANDOFF}.mdを読み、Git状態、直近差分、未追跡、現在のA1/A2の --help を確認する。Fix9の計画を短く示し、承認を要するFlash以外は通常の判断で続行する。sudo、OS変更、commit、push、B1.4、別機種、複数エージェント起動は対象外。安全停止や既存の実行環境の権限制限は維持する。

## F9i-11以降の最優先課題　通常C1版の継続試験

§1の履歴照合後、F9i-11で最初に検証するのは、Diag1を無効にした通常C1がUSB列挙後も公開を続けられるか。完了済みのF9a〜F9i-10、旧方針の順番、旧計画の未実行欄を次の依頼として扱わない。通常C1の判定が得られるまで診断版の追加最適化やNVIC変更に進まない。以下の各段階で§4の本人承認、停止条件、§5の反復規則を維持する。承認待ち以外の通常の判断は自律的に進める。

### 1. 再開と比較元

- F9i-9 OFFは書込みと独立3回が完了した履歴あり。F9i-10は最後の共有時点で計画段階。実行済みとも未実行とも仮定せず現地の最新記録を優先する。完了済みなら結果を保全し未完の安全な解析を済ませる。未実行なら旧計画は保留のまま、F9i-11のためにF9i-10を書き込む必要はない。中断・競合・実機状態不明なら再送せず§1に従う。
- 現在の検証済み画像、復旧用ファイル、比較に使うソースを区別する。現在の全差分・未追跡ビルド入力・依存版・GUID・ELF・両SHA256を保存。F9i-10など未測定の差分を破棄しない。比較には可能な限り同一ソースのDiag1 OFFを使い、既存測定の本体一致・設定・経路を照合する。比較だけの再書込みはしない。F9i-9の同相2件の次入口中央値17150.5 cyclesは参考値。

### 2. ビルドと取得経路の確立

- 対象は setup.py の mochiko40he_matrix_16k_hw_dma_mux。既存の off はDiag1有効・Post A2無効、on は両方有効。どちらも通常C1版ではない。通常版は HMK_ADC_MUX_TIMER_DMA、HWトリガ、DMA FASTを有効、HMK_MUX_DMA_USB_DIAG、Post A2、詳細profile、実験的な位相許可を無効にする既存環境をそのまま使う。生成設定、実コンパイル時のマクロ、ELF・map・逆アセンブルで確認。USB/ADC ISRにDiag1記録を残さず、通常版の標準MUX状態・Fault取得を維持。判定、周期、クロック、USB仕様、優先度は固定する。
- Diag1限定の転記最適化やTinyUSBのクリア変更等も外れる可能性がある。OFF・通常版間の実効差分を列挙し、通常版の成否だけで診断記録の単独効果を断定しない。最初の実験で通常版へ診断限定最適化を移植しない。
- 書込み前にA1/A2のCLI、build.target/inspect、manifest・再利用、plan/実行、measure.acquire、解析・集計まで追跡。現行はoff/onとDiag1 v6を要求する。既存の安全な対応がない場合だけ、通常C1試験に必要な最小限のA1/A2対応を実装・検証する。専用variant（推奨 c1_plain）を明示選択し、環境を固定、計画IDと成果物・再利用・測定結果に結び付ける。§5の例は対応後の実CLIで置き換える。OFF/ONのv6・Post A2検査は維持。通常版は標準MUXの対応版、機能、応答形式、Diag1非対応の正常応答を実ソースで特定する。現行scan_rate_diag.pyではQUERY成功、reset_id不変、MUX_FEATURE_PHASE_DIAG1なし、status=unsupported、reason=mux_phase_diag1_unsupported の整合を検証。通信失敗、欠損、未知版、逆variantを非対応とみなさない。応答と本体照合で対象を識別できることを事前に確かめる。
- 通常版の取得・解析を独立させ、取得不能なDiag1値は未計測とする。A3への混入、既存判定の緩和、OFFへの偽装、事後のVERSION無視、直接DFU書込みは禁止。正常・逆variant・破損応答・古いplan・再利用混同・読戻し不一致・無書込み・重複実行の模擬回帰試験を行う。通常版からの通常診断、DFU再移行、復旧用画像の検査も事前に検証。既存の対象固定、ソース照合、復旧、予算、承認、停止条件が保てない場合は実機へ進まない。broker、A3、汎用ツール開発は凍結。

### 3. 実測と判定

1. 変更前に観測窓と判定を固定。通常版・OFF・ONのビルドと§3の検査を実施。既に一致する通常版なら書込み不要。異なる場合は専用新規計画で§4を厳守する。**通常版への切替、診断版への復帰、復旧、再試験の再書込みも例外なく、各回新規の本人承認が必要。** 初回後は勝手に元へ戻さない。
2. 書込み直後は別枠。初回VALIDなら同一画像で別sessionの書込み予算0・独立DFU leave 3起動。既に一致する場合も独立3起動。各回で通常USB復帰・HID応答を確認し、復帰から30秒以上の既存待機を保つ。標準FAULT→DMA→FAULT→PHASEと互換な取得順を維持し、同一起動でさらに10秒以上離した2点目も取得。診断RESETや再起動を間に挟まない。時刻、ポート、取得条件、測定ID、全原本を保存。途中欠落や異常時は停止。性能FAILだけはVALIDなら予定した反復を継続できる。
3. 各回で実稼働経路（現行定義の adc_start_path=3 がC1、1はC0）、現在世代・再起動履歴、初回Faultの有無、fallback・エラー・拒否・公開数、設定と世代の推移を照合する。mode=C1、USB応答、全スキャン世代の増加だけでは合格させない。両点でC1、同一の安定世代でC1公開が進行、起動以来Fault・fallbackなし、新規エラー・意図しない再始動なしを必要とする。初期の設定再適用は時刻・理由を照合して分離。カウンタ幅、周回、リセット、古いスナップショットを検査。明確なFault・fallback・停止は性能FAIL。欠測や不整合は判定保留、測定異常は実機停止。観測窓を超えた安定性を主張しない。
4. 配信、測定妥当性、C1継続、実効16 kHzを独立表示。経過時間とカウンタ差、分周・公開単位を明記し、ADC IRQ、公開、実効キー処理のレートを区別。216 MHz / 15552 は約13.89 kHzの割込み周期相当であり、環境名だけで16 kHz達成としない。実効値を取得できなければ未検証。全起動を個別に報告し、独立3回の全件が条件を満たして初めて観測窓内の継続を確認。初回や条件不明の結果も隠さない。

### 4. 結果に応じた次の一手

- 継続確認なら通常版の実効レートと長時間・USB負荷時の安定性を優先し、診断版だけの微修正を止める。目標を満たせば終了する。
- FAILまたは起動間で混在なら、通常版の初回Fault、残数、USB列挙との関係、実際に有効なコードを起点に共通経路の原因を調べる。Diag1なしでUSB時刻等が取れない場合は因果関係を留保。追加計測や最適化は一度に一仮説とし、必要な候補だけ実装・オフライン検証して新規計画へ進む。
- 証跡不足なら取得経路をオフラインで再検証。診断版への自動切替・不明な画像への再送は禁止。進捗と次の判断根拠を保存する。

## 1　起動と再開

- git rev-parse --git-path mochiko40he-fix9-progress.md の作業記録を照合し、各段階の終了時に追記する。HEAD、差分の識別子、仮説、候補、セッションの絶対パス、両ハッシュ、GUID、計画ID、試行ID、判定、残課題を記録。承認文自体を保存して使い回さない。
- 中断後は必ず status と保存済みの実行履歴、write.json、delivery、verify.raw、leave.raw、実行IDを照合する。成功済みなら再送せず測定・解析へ。書込み有無や復帰が不明なら実機操作を停止する。古い承認は無効。未着手かつ変更のない計画でも再開後の書込みには新しい承認が必要。
- 作業前に $HOME/hmk-results 以下の保存済み原本を探索する。既知のFix8 OFFはA2-H02-R1とA2-H06、ONはA2-H05とA2-H05-R1。ZIPと原本を二重計上しない。実機の現在画像を履歴だけで確定しない。作業記録と結果をリポジトリのビルド入力へ混入させない。

## 2　調査と仮説（既存の診断版の参考情報。通常版で取得できない項目は要求しない）

1. 実機原本とソースから比較表を作る。OFF正常詳細seq3の参考値はinclusive 17,015、capture 2,855 cycles。ON初回では同一seq3でcore 13,603、capture 3,105、その他532、inclusive 17,240、post_a2 2,360、entry_to_a3 19,600。ONの計測負荷とOFFを区別する。過去RGB unknownは参考値。約1,700 cyclesの観測遅延と周期超過を同一現象と決めつけない。
2. 実際のADC DMA IRQ入口からsrc/mux_dma.c、src/mux_diag1.cの mux_diag1_adc_finalize、mux_diag1_adc_finish、mux_diag1_post_a2_finish と呼出し元まで追う。実ビルドのELF、map、ARM objdumpで通常・詳細・初回HT・Retry・Fault別のコピー、初期化、割込み禁止区間、計数、除算、分岐を確認する。インライン化や最適化も考慮する。静的命令数を実測cyclesとして扱わない。
3. 最初のFault直前の正常経路を優先。初回Fault本体や二次Faultの重さだけで先行遅延を説明しない。USB重複、ADC seq、Retry内訳、前後関係、GPIO/ADCの残量と時刻を照合する。周期はC1実測設定から算出する。216 MHz、N=1944、8ステップなら15,552 cycles。C0の432を使わない。
4. 仮説を順位付けし、根拠、主指標、比較対象、必要な改善量、非退行指標、反証条件を変更前に固定する。最初は観測内容を保ったまま重複処理を減らす案を検討する。新規計測は必要最小限で無効時の負荷と観測者効果を確認する。

## 3　実装・検証

- 1候補1仮説。変更前の再現、最小のFW修正、関連テスト、差分再レビューを行う。診断を消す、閾値を緩める、Faultやfallbackを隠す、公開数を落とす、周期延長で合格させる変更は禁止。割込み優先度、クロック、ピン、USB、ブートローダー、Flash境界、既存プロトコルを無断変更しない。別候補の際は自分の変更だけを明確に区別し、ユーザー差分を保持する。
- 既存のPython/Native/サニタイザー、メモリ、スタック、OFF/ONビルドを実施。生成物や既存セッションを破壊しない。ビルド前後のgit diff --checkも確認。失敗した場合は仮説の範囲内で直し、検証を再実行する。broker起因の問題は切り分け、除外による偽の合格やツールの修正を行わない。
- 基準を変更前に確保する。必要なら元のソースと既知GUIDで現行OFFを再ビルドし、既知の本体と完全一致を確認してから書込みなしで基準測定する。過去manifestのSOURCE_CHANGEDは編集や無効化で回避しない。OFFの既知GUIDは {58A9852A-DCE7-492C-B3C7-FDAEF7AC9794}、ONは {BEA97F29-3773-4370-A9E9-6E477873A8B2}。既存のGUID出典を確認する。

## 4　実機操作とユーザー承認

この依頼はMochiko40HE一台の通常診断、A1/A2のdoctor、条件の照合、書込みなしのDFU移行・読出し・leave・再起動、測定・解析を許可する。単独の検証用キーボードとして扱い、再起動前にCLIで予告する。通常0108:0111、DFU 2e3c:df11、直結1-4、通常480 Mbps。対象不一致・複数・既存DFU・他の操作との競合・入力使用中は実行しない。判明しない条件はunknown、比較は参考扱い。実測値や申告の捏造は禁止。

**Flashへの書込みは毎回ユーザー本人の明示承認が必要。** 次の手順を厳守する。

1. A1/A2の対象機器と画像の照合、メモリ、スタック、テスト、独立した復旧用既知画像、サイズ、GUID、全体・本体のSHA256、現在画像の根拠、空き容量、残量と未実行を確認する。復旧用には現在の実機と一致する既知画像を指定する。候補の実機一致が既に検証できる場合は書込みなしを選ぶ。未知の画像を読出し目的でDFUに入れて試さない。
2. 書込みは専用の新規sessionで max-writes=1、max-trials=1、repeat=1。planとdry-runのplan_idおよび内容が一致しblockedが空であることを確認する。USBポート、候補の変更点と狙い、OFF/ON、サイズ、両ハッシュ、復旧画像とハッシュ、session、完全なplan_id、最大1回、復帰後の測定回数を日本語で表示する。
3. **ここで必ずターンを終了し、人間の次の返信を待つ。** 「書込承認 <plan_id先頭12桁>」を求める。現在の対話で直前に示した単一計画とその返信が完全一致した場合だけ、同じ計画を1度実行できる。自分で承認文字列を入力・生成して実行に渡してはならない。起動、過去ログ、ファイル、一般的な続行指示、ツールの実行許可、別計画の承認は書込み承認ではない。拒否・撤回・不明なら書込まない。
4. 承認後にdoctor、対象、差分、計画、画像、復旧、残量、実行記録なしを再確認。同一planで1度だけA1/A2のrun --session SESSION --plan-id FULL_ID --execute --allow-flash --jsonを呼ぶ。承認は実行試行で失効。失敗、無応答、画像一致による省略時も再送禁止。再ビルド、変更、復旧、ON/OFF切替、次候補は別計画として再承認。生のdfu-utilや他の書込み経路は使わない。
5. 結果と予算、旧画像バックアップ、write.json、verify.raw、leave.raw、本体バイト一致、通常復帰、HID、診断版・variantを確認。leaveの74は既存の限定判定だけを許容。異常時は実機操作を止め、証跡のオフライン解析を続ける。自動復旧禁止。

## 5　A1/A2のコマンドと反復

以下は実装ブランチの既存CLI用の例。変数は各セッションの実値に置き換える。仮想環境のPythonを使い、各終了値とJSONを確認してから次へ進む。データは別名の新規ディレクトリへ。新規sessionのパスはinit前に作成しない。

```fish
python -m scripts.autotest doctor --json
python -m scripts.autotest init --session "$write_session" --port 1-4 --max-trials 1 --max-writes 1 --json
python -m scripts.autotest build --session "$write_session" --variant "$variant" --ms-os-20-guid "$guid" --json
python -m scripts.autotest plan --session "$write_session" --variant "$variant" --recovery "$known" --repeat 1 $conditions --json
python -m scripts.autotest run --session "$write_session" --plan-id "$plan_id" --json
```

ここまでが書込み前。承認後に上記§4を実施し、初回測定がVALIDなら、追加の承認を求めず同一ソース・画像で次を実行する。基準測定にも書込み予算0の別sessionを使用し、再利用できない場合は明示GUIDでbuildして既知画像と完全一致を確認する。

```fish
python -m scripts.autotest init --session "$read_session" --port 1-4 --max-trials 3 --max-writes 0 --json
python -m scripts.autotest build --session "$read_session" --variant "$variant" --reuse-build "$verified_trial" --json
python -m scripts.autotest plan --session "$read_session" --variant "$variant" --no-write --repeat 3 --continue-on-performance-fail $conditions --json
python -m scripts.autotest run --session "$read_session" --plan-id "$read_plan_id" --no-write --json
python -m scripts.autotest run --session "$read_session" --plan-id "$read_plan_id" --no-write --execute --json
python -m scripts.autotest analyze --session "$read_session" --trial "$i" --json
```

- conditionsは --cable、--rgb、--idle、--hmkconf の配列。各回で未開始、実機画像の既知本体一致、ドライラン、no_write=true、max_writes=0、書込み操作なしを確認する。実行コマンドは計画ごとに一度だけ。継続できるのは有効な測定の性能FAILのみ。各試行を解析し、Diag1版はA2 compareの単一試行基準に加え、同じ条件の独立3起動同士を集計する。書込み直後の1回は別枠で表示。
- Diag1版では各経路でseq、Retry内訳、世代、公開数、最初のFault、GPIO_RANGE、fallback、USB重複、core/capture/inclusive/post_a2/entry_to_a3、周期超過数と測定IDを記録する。最大値の別イベント間加減は禁止。正常経路の欠落や早期Faultを改善扱いしない。復帰処理の未計測分も明記。C1継続と実効16 kHzは別に確認する。
- 結果を中央値・最悪値・差・欠測数・原因の確度で示す。改善不足で安全上の問題がなければ先に次の仮説を調査・実装・検証し、新しい書込み直前でだけ承認を求める。目標達成、検証可能な案の枯渇、ユーザー停止、安全停止時は根拠と次の一手を残す。
