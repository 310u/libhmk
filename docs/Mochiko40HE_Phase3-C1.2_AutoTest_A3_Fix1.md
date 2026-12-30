# Mochiko40HE Phase 3-C1.2 AutoTest A3 Fix1 実装指示書

2026-12-30 ｜ 310u/libhmk ｜ A3-09〜A3-12　候補の誤採用防止と回帰試験

## 1. Codex CLIでの作業単位

実装先は `feature/mochiko40he-autotest`、レビュー基準は [ceeb0b0](https://github.com/310u/libhmk/commit/ceeb0b0b3206a365581ee053c90ac2caad6322cf)。指示書は `docs/mochiko40he-b13-diag1` に置く。AGENTS.md、[A3本体仕様](./Mochiko40HE_Phase3-C1.2_AutoTest_A3.md) §7〜9、実装側の docs/autotest/{README,JSON,HANDOFF}.md を読む。今回の4件は本書で具体化する。

- CLI内で現状調査、失敗テスト作成、最小修正、回帰試験、差分再レビューまで連続実行する。範囲内の問題を発見したら再現テストを足して修正し、関連試験を再実行する。途中のログをチャットに転記する必要はない。作業前のHEAD、差分、未追跡ファイルを確認し、既存作業・原本を保持する。
- 主な対象は scripts/autotest/{candidate,evaluation}.py、必要に応じて loop.py、判定記録、docs/autotest/、scripts/test_autotest_a3*.py。今回の試験はオフライン限定。実機、doctor、USB列挙、DFU、書き込み、実broker配備、FW・Fix9、計測仕様、閾値、権限・予算・承認・再送防止の変更は対象外。コミット・push・PR・マージは別指示。
- 固定基準 baseline と直前採用版 parent の双方に対する安全性、非退行を確認し、parent に対する所定の改善を評価する。delivery、measurement、performance、decisionを独立に保持する。比較不能ならHOLD、比較可能かつ明確な退行はREJECT。既存の安全停止STOPを最優先する。ACCEPT以外で採用ポインタを進めない。

## 2. A3-09　性能FAILの新規発生と悪化を検出する

evaluation.py の safety / decide / evaluate が対象。主指標の改善により、新しい性能違反でもIMPROVEDになり得る。既存の Evaluation.test_hold にもこの挙動を期待する箇所がある。

1. 各比較群から総数、PASS/FAIL件数と率、各bootの reason_codes.performance の集合、理由別の発生boot数と分母を求める。同一bootの重複コードは1件。仮説に含まれない経路も対象。比較不能な測定を黙って分母から落とさない。
2. 各基準に対し、全PASSから1件でもFAILへの転落、FAIL率上昇、新規違反、既知違反の発生率上昇はREJECT。分母が異なる場合は率で比較する。改善した別の経路で相殺しない。新規・増加・継続・消滅を記録する。
3. FAILの理由欠落・不正、PASSと違反記録の矛盾、計測不足、未知条件はHOLD。既知のFAILだけが継続し、悪化がなく全対象層で目標に達した場合に限りIMPROVED。ACCEPTは候補全bootがPASSで全ゲート成立時に限る。
4. 再現例は各3起動、normal_detailedのinclusive中央値100→80、目標10、別経路startup_htのcaptureが1700→2101で新規違反。期待値はREJECT。統合試験では各イベント内でcapture≦inclusiveを守る。旧test_holdの誤った期待値を直し、既知FAIL継続の正例を分ける。

## 3. A3-10　時間指標の改善方向を固定する

candidate.py の METRICS / proposal、evaluation.py の decide が対象。inclusive_cycles の100→115をhigher、目標10とするとACCEPTになり得る。

- 指標名、単位、改善方向、値とseqの取得元をホスト側で一元定義する。現行7指標は cycles / lower。方向フィールドは維持し定義との一致を要求。非退行指標も個別に定義を引く。next_entry_intervalの短縮で周期違反や観測喪失を正当化しない。
- 未知指標、不正な方向、非正の改善目標、boolの数値代用はproposeで状態変更・候補作成・予算消費前に拒否する（終了2）。保存済み仮説もprepare / run / evaluateで利用前に再検査。不整合なら副作用の前に停止する。直接decideに渡しても採用できないこと。暗黙の方向反転は禁止。
- 判定規則の版を記録し、旧履歴を上書きしない。旧結果の表示と新規評価を区別し、旧規則でのACCEPTを再評価なしで新規採用の根拠にしない。

## 4. A3-11　非退行指標にも固有のseqを使う

decideのsplitは主指標のseqを非退行指標にも流用し、groupsはmax_seqでまとめている。両方を同じ抽出規則に統一する。

| 指標 | 値 | 対応するADC seq |
|---|---|---|
| inclusive_cycles | max_inclusive | max_seq |
| capture_cycles | max_capture | capture_seq |
| post_a2_cycles | max_post | post_seq |
| entry_to_a3_cycles | max_a3 | a3_seq |
| core_cycles、other_post_cycles、next_entry_interval | 同一イベントのdetail | detail.adc_seq。max_seqとの一致も検査 |

- 各群を経路・指標ごとに独立に層別する。キーには対応seq、primary seq、Retry分類、比較条件を含める。世代は同一boot内のイベント関連付けで確認する。異なる最大値を加減しない。別起動を配列順で対応させない。
- 両群でinclusive@2、capture@3なら比較可能。基準capture@2に対して候補capture@3ならHOLD。片側・両側ともseq欠測でもHOLD。0とnullを区別する。
- 各必須層は各群で独立3起動以上。欠測、世代不一致、OFFでのON限定値、次entry不明、片側の層消失では共通部分だけで合格させない。既存の経路消失・早期Fault検出も維持する。
- JSONとMarkdownに指標、対応seq、出典、層キー、双方の有効数・欠測数・測定ID・中央値・最悪値・差・判定理由を残す。replayにも適用し既存のoff_equal判定を維持する。

## 5. A3-12　Retryの内訳が異なる起動を混ぜない

evaluation.py のRETRYは5項目だけで、unresolved_deadline_next_startとunresolved_stable_rejectの違いを見落とす。主指標を改善するとIMPROVEDになり得る。boot、groups、decide、レポートで共通の正規化と比較キーを使用する。A2のretry_summaryおよびsrc/mux_dma.cの計数定義を参照する。

- 総数は requested、executed、attempts、recovered、unresolved。
- skipped_ の内訳は global、not_reobservable、stable、cap、deadline_before_start、other。otherが正ならskipped_other_detailも検査・比較する。otherが0なら実機のnullを許容する。
- unresolved_ の内訳は global、deadline_during、deadline_next_start、stable_reject、cap、other。recovered_ は normal、one_step、step0。
- 非負整数を確認し、requested＝executed＋skipped内訳合計、executed＝recovered＋unresolved、unresolvedとrecoveredはそれぞれ内訳合計、executed≦attempts≦2×executedを検査する。欠測のゼロ補完は禁止。別の診断カウンタで代用しない。
- boot単位の集計を個別イベントの原因と断定しない。分類違いで比較層が欠ける、必須値不足、矛盾、不明な内訳はHOLD。理由・差分・元の値を出力する。旧ZIPは読める範囲で再生し、比較不能を明示する。

## 6. 回帰試験

scripts/test_autotest_a3_fix1.py を追加し、既存のA3テスト探索対象に含める。各件で修正前の誤判定を再現し、修正後の理由まで検査する。cohort等の正常fixtureには全seq、完全なRetry、既知条件、verified、VALID、独立IDを用意し、無関係なHOLDで陰性試験が通らないようにする。

| ID | 異常系 | 正常系・境界 |
|---|---|---|
| 09 | PASS→FAIL、既存FAILに別理由追加、同じ理由の頻度増、片方の基準だけに退行、理由欠落 | 全PASS改善、既知FAIL継続、重複理由、異なる分母で率同一 |
| 10 | 全7指標のhigher、保存後の方向改変、未知名、bool、0、負値 | lowerで100→90と100→91、目標10。許容差ちょうどと1超過 |
| 11 | 主指標seq一致で非退行seqのみ相違・欠測、detail世代違い、層内2起動 | 指標間で別seqでも群間一致、層内3起動、順序シャッフル |
| 12 | 旧5項目同一で未解決理由だけ変更、skip・回復内訳・attempts差、欠測、各等式違反 | 全0、otherなしでdetailがnull、完全一致の再試行、複数層各3起動 |

単体に加えA2解析結果→boot→groups→decide→evaluateの統合試験をモックで行う。判定の優先順位、STOP/HOLD/REJECT/IMPROVEDで採用更新なし、拒否時の実機呼び出し0、再評価の冪等性、累積予算・重複防止を検証する。JSONとMarkdownの一致も確認する。実機ZIPをCIの必須依存にしない。

## 7. ローカル検証と完了報告

リポジトリルートで実行する。実機ZIPが移動済みなら同名の原本を確認する。欠けていたら未検証として報告し、合成試験は継続する。原本や生成物をGitに追加しない。

```fish
python -m unittest discover -s scripts -p 'test_autotest_a3*.py' -v
python -m unittest discover -s scripts -p 'test_*.py'
git diff --check
git status --short

set work (mktemp -d)
set inputs
for i in 1 2 3
    set -a inputs --input "$HOME/hmk-results/A2-H04-20261230-105944/A2-H03-Trial-$i.zip"
    set -a inputs --input "$HOME/hmk-results/A2-H05-R1-analysis-20261230-112849/A2-H05-R1-Trial-$i.zip"
end
set -a inputs --input "$HOME/hmk-results/A2-H06-20261230-114110/A2-H06-OFF.zip"
python -m scripts.autotest loop replay $inputs --output "$work/replay" --json
```

- 既存のAGENTS.mdに従い、可能なオフライン検証も行う。生成ファイルは隔離し、既存の測定環境を変えない。修正前の参考値はA3が35件成功、Python全体が366件成功・1件スキップ。追加件数とスキップ理由を区別する。
- 7件の期待値はrequested / started / completedが各7、invalid 0、独立ID 7、性能FAIL・Fault・fallback各7、採用0。OFF 4件は既存17指標一致、off_equal=true。ON 3件は2＋1に分かれ、Trial 2のみEARLY_FAULT_FEWER_PUBLICATIONS。6件がdeadline_during、ON Trial 2がskipped_deadline_before_start。初回書き込みのA2-H05は含めない。
- RGB unknown、recorded_onlyの実測は全件HOLDを維持する。通常replayは終了0、別の新規出力先で --gate 付きは性能FAILにより終了7。順序を変えて再生し、IDで照合した判定・層・統計が不変であることを確認する。
- 最後に作業前との差分を読み直し、4件別の再現・修正・試験名・判定理由、変更ファイル、実行件数、実測再生、未検証項目、残課題、実機操作0を日本語でまとめる。次の作業が必要ならローカルで再開できるよう対象・根拠・次の試験を記載する。新しい仕様決定や実機操作はCLI内で利用者の判断を待つ。
