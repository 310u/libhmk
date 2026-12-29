# Mochiko40HE Phase 3-C1.2 AutoTest A1〜A3 実装指示書

対象は 310u/libhmk の main、基準は Fix8 `fd609ceb095ba89d05638d1567c724148fe2735f`。この文書のある docs ブランチは指示書の保管先。実装は main の内容を確認して独立した作業ツリーで行う。先にリポジトリの AGENTS.md を読む。本書は実装の依頼仕様であり、実機への書き込みやコミット、push の許可を含まない。

## 1. 目的と範囲

任意のコーディングAIまたは人が、同じ手順でビルド、実機試験、結果比較、次の一変更を進められるようにする。CachyOS、fish、Python 3.14 の venv、PlatformIO 6.2.0、dfu-util 0.11、USB直結のMochiko40HEを初期対象とする。別OSの実機対応は今回の範囲外。A1 → A2 → A3 の順に一単位ずつテストする。Fix9のISR変更は別作業。

- 共通の入口はPython CLI。AI製品のCLI、SDK、APIキー、チャット履歴、特定の自動読込ファイル、シェル関数を必須にしない。AIサービスへの通信、ログの外部送信、モデルの自動起動を実装しない。
- CLIを実行できるAIは直接呼び出す。チャットのみのAIは人が渡した要約JSONを読んで修正案と次のコマンドを返す。実行権限がない場合に実行済みと報告しない。
- AIは仮説、変更、考察を担当する。対象選択、試行上限、書き込み可否、測定順序、合否、停止と再開はホスト側コードが決める。ログやAIの自由記述をシェルとして実行しない。

## 2. 成果物と操作契約

既存の setup.py、scripts/scan_rate_diag.py、scripts/run_regression.py、メモリ・スタック検査を調査し、重複実装を避ける。Python標準ライブラリと既存依存を優先する。

| 成果物案 | 責務 |
|---|---|
| scripts/autotest/__main__.py、__init__.py | 引数、実行モード、JSON出力 |
| build.py、device.py、dfu.py | A1 ビルド、対象の特定、バックアップ、書き込み、照合、復帰 |
| measure.py、analyze.py | A2 取得、v6検証、比較、判定 |
| session.py、policy.py | A3 排他、状態保存、回数制限、停止、引継ぎ |
| scripts/test_autotest_*.py、匿名化fixture | 実機不要の単体・統合テスト |
| docs/autotest/README.md、HANDOFF.md、schemas/ | 人とAI共通の操作手順、引継ぎテンプレート、JSON仕様と例 |

既存AGENTS.mdは保持する。共通手順への短いリンクだけを必要に応じて追記し、他製品専用ファイルを要求しない。下記は実装後のfish用インターフェース。リポジトリ直下、venv有効化済みを想定する。

```fish
set -l root "$HOME/hmk-results/fix8-001"
python -m scripts.autotest doctor --json
python -m scripts.autotest init --session "$root" --port 1-4 --max-trials 10 --max-writes 10
python -m scripts.autotest build --session "$root" --variant off
python -m scripts.autotest plan --session "$root" --variant off --json
python -m scripts.autotest status --session "$root" --json
python -m scripts.autotest analyze --session "$root" --trial 1 --json
python -m scripts.autotest compare --session "$root" --baseline 1 --trial 2 --json
```

- doctor は依存、USB列挙、権限、Git、空き容量を確認する。設定変更やHID送信をしない。init は新規のみ。build は対象環境の生成とビルドだけ。plan は明示した成果物のハッシュ、ポート、予定操作、書き込み予算、停止条件を表示する。通常のplan、status、analyze、compareはデバイスに送信しない。
- 実行入口は `run --session DIR --plan-id ID`。既定は計画表示のみ。実機操作には `--execute`、Flash変更にはさらに `--allow-flash` と明示承認の範囲に一致する計画が必要。IDは成果物・ソース差分・対象・条件・上限に結び付ける。変更時は失効。未承認の例をコピペで書き込めない構成とする。測定のみの `measure --session DIR --variant off --execute` はDFU移行・書き込み・リセット禁止。起動条件不明は参考値扱い。
- `--json` はstdoutにUTF-8 JSONを1件のみ出し、経過表示はstderrへ。全コマンドに schema_version、command、session_id、trial_id、status、reason_code、artifacts、next_actions を定義し、非該当は null または空配列。次の操作は列挙値で返す。終了値は0=操作成功、2=引数/設定、3=安全条件不成立、4=ビルド/テスト、5=DFU/復帰、6=測定不成立、7=性能不合格、8=停止/上限。run は全段の結果を保存してから返す。性能保留は明示的に INCONCLUSIVE とし、合格に数えない。

## 3. A1 ビルドと実機制御

### 3.1 再現条件

開始時に git status、HEAD、差分、未追跡一覧を記録する。既存の B13Diag1Fix* のZIP、JSON、TXT、ディレクトリ、venvを移動・削除・stageしない。実験は別worktreeで行い、必要な変更だけ取り込む。未追跡ファイルの内容を一括収集しない。出力はリポジトリ外。ビルド失敗時に古いbinを流用しない。

```fish
env LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
and pio run -e mochiko40he_matrix_16k_hw_dma_mux_diag1 -e mochiko40he_matrix_16k_hw_dma_mux_diag1_post_a2
```

OFFは末尾 diag1、ONは diag1_post_a2。各 .pio/build/<env>/firmware.bin と firmware.elf、生成設定、ツールチェーン版、ビルドログ、Git SHA・適用差分、各SHA256を試行ごとに保存する。ELFのロード領域、対象MCU、ベクタ、リンク設定と実際のアプリ上限を確認する。各環境で check_memory_budget.py と summarize_stack_usage.py を実行する。テストや予算違反は書き込み前に停止。

| Fix8の観測値 | suffix込み B | 本体 B | ファイルSHA256 |
|---|---:|---:|---|
| CI OFF | 131188 | 131172 | 6f668582a7a60da4330bf25a4fb95534aa8d60fe725cfd850d8bc49e223e774d |
| CI ON | 132628 | 132612 | f5d00106f248e053d19c75bc4a49a7eab4b025bbf455ee0a237976e1b5c10207 |
| ローカル OFF | 131196 | 131180 | c4200e0541a01431e909efb32d2fb815cc5e8828926968ee87263725152650fa |
| ローカル ON | 132636 | 132620 | d77d2cc47b78ff9b3ba01dcea1b7d219d8938ddf0880586da39c3d66b2430c11 |

両ローカル版の+8 Bの原因は未確定。比較時はELFセクション、ツールチェーン、生成メタデータを記録する。表のサイズは固定値にしない。CI版とローカル版の性能を同一母集団に混ぜない。

### 3.2 対象と書き込み制約

1. 同一ポートに排他ロックを取り、sysfsで通常機 0108:0111 が全体で一台、指定ポート 1-4、通常時480 Mbps、既存DFUなしを検証。hidraw の実パスをsysfsで照合し IF3、usage page 0xffab、usage 0xab を選ぶ。hidraw番号とUSBデバイス番号は固定しない。CachyOSでは import hid がusage 0を返した。import hidraw を明示選択できる専用子プロセスを用意し、既存CLIの他OS動作を維持する。先頭デバイスへの代替選択は禁止。
2. 承認済みrun内で scan_rate_diag.py --bootloader を一度だけ送る。通常機消失、同一ポートの 2e3c:df11 一台への遷移を期限付きで確認。dfu-util -l で intf 0、alt 0、Internal Flash、0x08000000、128×2 KiB が一致すること。serial AT32だけでは識別しない。各転送直前に再照合する。
3. 既知の対象は [0x08000000, 0x0802E000) の184 KiB。リンカとWL設定から再確認し、矛盾時は停止。消去ページ末端も上限以内とする。設定領域 [0x0802E000, 0x08040000)、alt 1、Option byte、全消去、unprotect、force、sudo、ハブ電源操作は禁止。
4. dfu-suffix -c と独自の構造検証で UFD、長さ16、VID/PID 2e3c:df11、bcdDFU 0100、bcdDevice FFFF、CRCを確認。欠落・破損・想定外形式・空本体は拒否。検証済みの末尾だけ除外して本体長と本体SHA256を求める。ファイル全体のSHA256も別に保持する。
5. dfu-util の共通引数は `-d 2e3c:df11 -p 1-4 -a 0`。以下の N は十進バイト数。書き込み前に `-s 0x08000000:188416 -U BACKUP` でアプリ領域を新規保存し、成功・長さ・ハッシュ・既知の現行本体との一致を確認。既知の復旧用配布binも別保管する。バックアップ不成立、未知の現行FWなら停止。生のバックアップを配布binとして扱わない。
6. 同一本体なら書き込みを省略。異なる場合は固定した入力を再検証し、回数を永続化した後、一度だけ `-s 0x08000000 -D FULL_BIN` を実行。終了0必須。leaveを合成しない。続いて `-s 0x08000000:N -U VERIFY` で本体長だけ読み、終了0・長さ・全バイト・本体SHA256一致を必須とする。失敗時は自動再試行、leave、自動復旧書き込みを行わず、ログと手動復旧手順を残す。
7. 照合後のみ `-s 0x08000000:N:leave -U LEAVE_READ` を別ファイルへ実行し再照合。DFU消失、15秒以内に同一ポートに通常機が一台で復帰、HID再列挙を確認。終了74は Upload done. → Submitting leave request... → Error during download get_status の既知の順序と内容に限り暫定警告。再読出し一致・復帰・A2でHID応答と期待版の確認後に限り PASS_WITH_WARNING。ほかの74や不明なエラーは失敗。生ログと終了値は残す。

実機でCI OFFの書き込み後に131188 Bを比較した際は末尾16 Bの扱いで不一致となり、本体131172 Bの照合は成功した。このケースを回帰試験にする。各外部プロセスは引数配列、期限、ログを持ち、失敗後の状態を推測しない。

## 4. A2 測定と判定

### 4.1 取得順

hmkconfを終了し、保存値2 µs、RGBと配線固定、無操作で測る。通常機の再列挙を単調時計の起点とし30秒待つ。待機中の疎通用診断、診断RESET、設定変更は禁止。起動種別 dfu_leave、usb_reconnect、software_reset、unknown を分け、同じ起動の再取得を独立試行にしない。自動化の初期対象はdfu_leaveのみ。最終確認は人によるUSB再接続でも行う。

| 順 | scan_rate_diag.py の引数 | 保存 |
|---|---|---|
| 1 | --mux-fault --fault-json before.json | before.json |
| 2 | --mux-dma | snapshot.txt |
| 3 | --mux-fault --fault-json after.json | after.json |
| 4 | --mux-phase --phase-json phase.json | phase.json |

パスは各試行の絶対パスとする。Raw HIDは直列実行し、毎回対象を確認する。コマンド、stdout/stderr、開始終了時刻、終了値を保存。通信断、JSON破損、欠落は測定不成立。失敗ログを上書きしない。A1単体の復帰確認にもこの順序を使い、先行プローブで測定を汚さない。

### 4.2 判定を分離する

- delivery は本体照合と復帰、HID応答、phase.json の diag1.info.version == 6 および diag1.record.diag1_post_a2.enabled がOFFでfalse、ONでtrueであることを確認。これだけで固有ビルドを識別せず、読戻しハッシュと対応付ける。
- measurement は4記録の整合、起動世代、reset_id、C1開始時と現在の設定、履歴の完全性、集計矛盾を検証。同じ測定中の故障遷移は前後両方を記録。欠落値を0に置換しない。v6の実際の出力に合わせたキー対応表とfixtureを用意し、未知版は停止。
- performance は現在経路、C1 active、正常公開継続、fallback、初回faultと直前ISR、reject内訳、retry、T0、USB重複、経路別core/post/inclusive/capture、ONのa2→a3とa3までの時間、deferredの滞留・欠落を記録する。最大値同士を別イベントから加算しない。モード表示がC1でも current_path=1 はC0。最終fault_reasonだけで一次障害を決めない。
- Fix8基準は正常公開継続、fallback 0、起動・再開HTと正常公開でinclusive最大13,500 cycles以下、capture最大2,000以下、周期以上0件。ONはa3までの周期超過も0件。C1の周期は開始時設定を使い、基準条件は216 MHz、ADC 27 MHz、N/K=1944/540、8ステップで15,552 cycles。退避後の432/0を使わない。a3以降は未測定。未発生の経路は未観測。必須証拠不足は保留、観測済みの違反はFAILのまま残す。
- 同じvariant・起動種別・ツールチェーン・クロック・測定条件のローカルFix8を比較元とする。差分は件数、分母、最大値と発生seq、試行ごとの生値を併記。条件不一致なら差分の採否判定を保留。まず各条件01で確認し、破綻や欠落時は同条件の反復を中止。問題なければ独立起動で03まで取得する。

**回帰例**　今回のCI OFFのDFU復帰後は version=6、post A2無効、current_path=1、fallback=1、正常公開2回、seq3 inclusive=14883、capture=2771、直後のseq4 primary_fault=23050、C1中USB割り込み0、T0最大289。期待は delivery=PASS_WITH_WARNING、performance=FAIL。約1700 cyclesのT0遅延は今回未再現で原因保留。この出力例は実装時に実ログまたは合成fixtureで検証し、合成を実測と表示しない。

## 5. A3 共通の改善ループと引継ぎ

### 5.1 状態と権限

セッション直下に session.json、policy.json、events.jsonl、handoff.json、trials/0001/ 以下に plan.json、manifest.json、変更差分、ビルド結果、DFU記録、4測定ファイル、summary.json、比較結果を保存。秘密情報を含む環境変数全体や認証情報は保存しない。外部AIへの共有用には個人パスとバックアップを除いた要約を作る。

状態は CREATED → BUILT → PLANNED → BACKED_UP → WRITING → VERIFIED → RETURNED → MEASURED → ANALYZED。書込み省略時は理由を記録し VERIFIED へ。各段階で STOPPED または FAILED へ遷移可能。原子的保存、ロック、追記履歴、実行IDで二重実行を防ぐ。副作用の直前に意図を記録する。再開時は状態、実機、成果物、予算を照合し、WRITING中断など結果不明の操作を再送しない。破損や不整合は手動確認待ちにする。

既定で最大10試行、書き込み試行も最大10回。失敗した書き込みも消費する。上限は利用者が下げられる。AI交代、プロセス再起動、別セッションの自動作成で予算をリセットしない。利用者の明示許可はポート、許可する変更範囲、回数、期間を記録し、単発許可を反復に拡張しない。許可をAI自身が作成・更新しない。停止指示は次の操作前に確認し、進行中の消去・転送を不用意に中断しない。

自動反復では検証済みの実行器とポリシーを候補コードから分離し、候補側の変更で差し替えられないようにする。候補の変更可能ファイルを限定し、ビルドスクリプト、テスト、診断判定、書き込み保護、設定領域、USB機能、上限の改変を拒否。必要なら実験を止め別途レビューする。任意のシェル権限を持つAIにはCLIだけで直接DFU操作を禁止できない。強制分離が必要な無人実行では、AIとビルド環境からUSB権限を外し、別権限の固定実行器だけがデバイスを開く。分離未確認なら人が実機操作を担当する。

### 5.2 一試行の手順

1. status と handoff.json を読み、直前の根拠、残予算、停止理由を確認。初回は無改変のローカルFix8を基準にする。
2. 一つの仮説、対象経路、期待する改善量、悪化させてはいけない値、変更ファイルを記録する。採用済み候補から一変更だけ作る。
3. 差分を検査し、ホストテスト、Native、Sanitizer、対象ビルド、メモリ・スタック検査を通す。失敗時は実機へ進まない。承認範囲内でのみA1とA2を実施する。
4. 直前採用版と固定ベースラインの双方と比較する。安全性・診断の完全性・公開継続を優先する。故障による早期停止で最大値が下がった候補を採用しない。改善の証拠が不足した場合は保留。却下時は候補を別保存し、利用者の作業ツリーを巻き戻さない。
5. 目標達成、予算到達、対象不一致、DFU異常、復帰失敗、HIDタイムアウト、権限失効、利用者停止、同じ失敗の反復で停止。測定不成立は原因確認後のみ別試行で再開し、連続2回で停止。性能FAILは原因分析に戻り、同一候補を無条件に再試行しない。自動コミット、push、PR、復旧書き込みは禁止。

### 5.3 AIに渡す共通指示文

> リポジトリの AGENTS.md と docs/autotest/README.md を読み、status --json と handoff.json から現在地を確認してください。実行権限がなければ必要な情報と人が実行する次の一操作を提示してください。許可範囲内で一つの仮説だけを検証し、共通CLIの結果を使用してください。保護条件や合否基準を変更しないでください。実測、推定、未検証を区別し、次の担当者向けに根拠と未解決点を残してください。停止状態なら勝手に再開しないでください。

handoff.json は schema_version、session_id、base_sha、candidate_diff_sha256、last_trial、state、remaining_trials、remaining_writes、stop_reason、hypothesis、observations、decision、next_actions、artifact_refs を含む。CLIが管理する状態とAIの考察を分離する。引継ぎファイルを権限の根拠に使わない。

## 6. 完了条件と報告

- A1 は模擬sysfs・hidraw・dfu-utilで正常、対象重複、ポート変更、alt誤り、suffix破損・欠落、境界ちょうど/+1、バックアップ失敗、入力差替え、照合不一致、leave限定74、その他の74、復帰遅延を検証。禁止操作が一度も発行されないことを呼出履歴で検査。
- A2 はOFF/ON、v6不一致、欠測、世代変更、履歴欠落、閾値の前後、C0退避、同一試行再読、比較条件不一致を検査。既存 scripts/scan_rate_diag.py のテストを維持。
- A3 は二重起動、計画再利用、書き込み中断、予算枯渇、禁止ファイル変更、停止後再開、状態破損を検査。AI製品未導入の環境で模擬一巡を完走し、別プロセスが会話履歴なしで引き継いでも同じ判定・残予算となること。人によるJSON受渡しも確認する。
- テスト入口は `python -m unittest discover -s scripts -p 'test*.py'`。CIは実USBに触れない。AGENTS.md の検証順序と既存CIを守る。実機試験は明示許可後に、計画確認 → 一回の書き込み・復帰・測定 → 結果レビュー → 反復の順で段階的に確認する。
- 報告には変更ファイル、実行コマンド、成功/失敗/未実施件数、出力先、試行数、実書き込み数、停止理由、復旧手段、未検証事項を記す。自動化機能の合否とC1性能の合否を別々に示す。Fix9の実装には自動移行しない。
