# Mochiko40HE Phase 3-C1.2 AutoTest A2 Fix4 実装指示書

2026-12-30 ／ [310u/libhmk](https://github.com/310u/libhmk)

| 項目 | 指定 |
|---|---|
| 実装先 | `feature/mochiko40he-autotest` |
| レビュー基準 | [b4aec7b01bca817517e973e4371a6549e50678f0](https://github.com/310u/libhmk/commit/b4aec7b01bca817517e973e4371a6549e50678f0) |
| 指示書保管先 | `docs/mochiko40he-b13-diag1` |
| 前提 | [A2](./Mochiko40HE_Phase3-C1.2_AutoTest_A2.md) ・ [Fix3](./Mochiko40HE_Phase3-C1.2_AutoTest_A2_Fix3.md) ・実装先の `docs/autotest/` |

## 1. 目的と実測根拠

AutoTestの新規ビルド時にMicrosoft OS 2.0のDeviceInterfaceGUIDsを明示指定できるようにする。同一入力・同一ツール環境で既知のOFF版を再現し、A2-H03の書き込み禁止反復に使える成果物を用意する。通常ビルドとAutoTestの指定省略時は既存のランダム生成を維持する。

| 項目 | A1-H05で書き込んだA1-H02 OFF | A2-H02 OFF |
|---|---|---|
| GUID | `{58A9852A-DCE7-492C-B3C7-FDAEF7AC9794}` | `{55A4E2A2-FC0D-448C-974D-AE5733914DC7}` |
| 本体サイズ | 131180 B | 131180 B |
| 本体SHA256 | `13fbafa55f3fcef7b7e9a460de2b87601568594e7eaca8ad187d06da94926e02` | `9e0b45a2f3b38159287dc93e2b8c0e86f7bd5af15b10aad3f20ed6eb3e90dab8` |
| 16 B suffix付きサイズ | 131196 B | 131196 B |
| 配布ファイルSHA256 | `2187ba57de67dbdc24126eb7a8035edc91f73dbe670aba65da251c9614cd8854` | `62a19f5338962b45570441b06b50731aca1cd65c65c0947fd5f01a976f445151` |

実測ではGUID文字列の先頭は本体オフセット128808（Flash 0x0801F728）。UTF-16LEの38文字＝76 Bの範囲内だけに27 Bの差があり、範囲外の差は0 B。文字列を除外した診断用SHA256は両者とも `5d85b95e337e3869823f5755bc16831407e94481ac6b3c38f3dd6f733730016a`。これは原因切り分けの記録に限る。

**合格条件はGUIDを含む本体の完全一致。** GUIDの無視・マスク、比較対象の短縮、ハッシュの置換、既存binやELFのパッチ、過去のmetadata.hの上書き利用は禁止。上表のGUID・オフセット・ハッシュを製品処理に固定しない。H05は過去のReadbackであり、現在接続中の実機内容を保証しない。

## 2. 作業範囲

1. 開始時にブランチ、HEAD、作業差分を記録する。既存の変更、未追跡の指示書、測定原本、仮想環境、共有生成物を保持する。基準以降の変更を巻き戻さない。
2. **ホスト側の生成処理、AutoTest、テスト、文書、隔離ビルド、オフライン照合まで。** 実機列挙、doctor、measure、HID送信、DFU、リセット、Flash操作、実機反復、実行許可付きrunは行わない。USB依存部はモック化する。ローカルbinへのdfu-suffix検査は可。
3. FWのCコード、USB記述子のレイアウト、VID/PID、USBシリアル、診断v6、タイミング、性能閾値を変更しない。既存のDFU対象固定、完全一致、入力固定、書き込み予算、排他、STOP、再送防止を保持する。A3、Fix9、実装のコミット・push・マージは別作業。

## 3. A2-12　明示指定と生成経路

### CLI仕様

`python -m scripts.autotest build` に任意の `--ms-os-20-guid GUID` を追加する。off / onの両方で使用可能。明示指定は新規buildのみ。plan、run、measure、init等には追加しない。

| 入力 | 動作 |
|---|---|
| 省略 | 現行のuuid4()によるランダム生成。全利用者共通の固定値を設けない |
| 8-4-4-4-12桁のASCII十六進文字列、外側の波括弧は両方ありまたは両方なし | 大小文字を受理し、大文字・波括弧付き38文字に正規化 |
| 不正入力、重複指定、オプション名省略、`--reuse-build` との併用 | 引数エラー2。試行枠を確保せず、ビルド・機器操作を開始しない |
| `--reuse-build` 単独 | 検証済み元ビルドの実効GUIDと生成方式を保持。再生成しない |

- 完全一致で検証する。空、前後空白・改行、片側括弧、ハイフンなし、桁違い、非ASCII、非16進、URN、パス、引用符やCコード断片を受理しない。UUID変換でversionビット等を書き換えない。ユーザーの入力を直接Cマクロに展開しない。
- `generate_metadata.py` の `ms_os_20_guid_def()` にあるuuid4()が生成元。既存の `render_metadata()`、`write_metadata()` と通常呼出元の互換性を保つ。設定なしの生成順序と他のメタデータ内容を維持する。
- `setup.py` での事前生成と、`scripts/metadata.py` から呼ぶPlatformIO pre-scriptの両方を確認する。`scripts/autotest/build.py` の隔離workspace内で、指定された場合は両経路が同じ正規化値を使う。cleanやテスト中に再生成する場合も含め、生成後の検証が成立すること。SConsのトップレベルimportとPythonのパッケージimportの両方に対応する。
- 渡し方は実装側で選べる。例として、AutoTest専用の子プロセス環境で隔離workspaceの絶対パスとGUIDを対にし、生成側で対象ルート・対象キーボードを確認して使う。親の環境を変更しない。外部から同名変数が設定済みでも、通常のsetup・pio・AutoTest省略時・他workspace・別の試行へ指定が漏れないこと。孤立した環境変数だけで通常ビルドを固定しない。実装方式、適用範囲、異常時の停止を文書化する。
- 指定した場合に値が不正・消失・不一致ならランダム値への暗黙の切替は禁止。setup直後と最終生成物を検証する。通常の生成と同じ `U16_TO_U8S_LE` 形式、波括弧を含む38文字と末尾のUTF-16 NUL 2個（合計80 B）を保持する。圧縮キーボード情報、RGB、ボード定義を変更しない。

## 4. A2-13　成果物の照合と来歴

対象は `scripts/autotest/__main__.py`、`build.py`、`reuse.py` および必要な共通処理。

- 成功時のbuild JSONとmanifestに生成方式（例 `guid_mode=explicit|random`）と正規化された実効値（例 `ms_os_20_guid`）を記録する。指定値をそのまま成功報告に使わず、最終生成物から確認する。ランダム時のsetupとpre-scriptで値が変わり得るため、最終的に組み込まれた値を記録する。
- 既存の `build.body()`、suffix CRC・対象・サイズ・ベクタ、ELFからのobjcopy一致を維持する。生成ヘッダの該当マクロと、suffix除去後の本体にあるDeviceInterfaceGUIDsを独立に照合する。`src/usb_descriptors.c` のプロパティ名、型REG_MULTI_SZ、長さ、UTF-16LE、終端を手掛かりに対象を特定する。無関係なGUID様文字列を採用しない。対象なし、複数、破損、指定値不一致は失敗。オフセットはビルドごとに検出する。
- 明示指定時は指定値、setup生成値、最終ヘッダ、実際の本体の一致が必要。ビルド後の不一致は理由付きビルド失敗（終了4）とし、成功manifestや実行可能なplanを残さない。ソース検査・生成物のハッシュ・ELF検査・メモリ・スタック検査を省略しない。
- planで方式と実効値を確認可能にし、manifest識別子とplan_idに結び付ける。run時の再構築、反復用コピー、再利用の各段階で同じ来歴を確認する。GUIDや成果物、manifest、planを改変した場合は実行前に拒否し、USB操作、deliver呼出し、書き込み予算消費を0にする。新しい保存ファイルを追加するなら隔離・コピーの許可リストと検証対象も更新する。
- 旧ログはオフライン解析可能なままにする。GUID来歴が確認できない旧成果物の実行・再利用は再ビルドを案内する。旧manifestに実効値を後付けしない。既存の `--reuse-build` に必要な検証済み元plan、source一致、variant、各検査の条件を維持する。
- 既存の `sha256` はsuffix付き全体、`body_sha256` はGUIDを含む本体全体のまま。比較時のビルド同一性や共有ZIPの許可リストを緩めない。生の環境変数やローカルパスを共有しない。

## 5. 回帰テスト

新規ファイルは `scripts/test_autotest_a2_fix4.py` を推奨。Linux CIの `test_autotest_a2*.py` で検出する。まず修正前に新オプションが未対応であることと、異なるuuid4を与えた生成差を確認する。既存114件の検証目的を維持する。CIは実機、個人のログ、実際のPIOビルドに依存させない。

| 試験 | 必須確認 |
|---|---|
| CLI | off / on、括弧・大小文字、重複・省略・不正値、他コマンド、reuse併用。拒否時は試行数不変 |
| 生成 | 指定時はuuid4に依存せず同じマクロを生成。省略時は異なるモックUUIDを順に返しランダム経路を確認。偶然の値差に依存しない |
| 隔離 | setup・PIO pre-scriptへの伝播、環境汚染、連続する異なる指定→省略、他workspace、通常生成、例外後の後始末 |
| 記述子 | 正規の80 B、位置変更、ダミー文字列、誤ったプロパティ、欠落、重複、長さ・終端異常、ヘッダと本体の不一致 |
| 来歴 | build出力・manifest・plan・コピー・再利用の一致、旧形式、改変、失敗後の実行拒否。既存の入力固定とno-writeを検証 |
| 完全照合 | GUIDだけ違う本体も従来どおりモックでREAD_ONLY_MISMATCH。転送の書き込み0回、再送なし。GUID以外の1 B差も拒否 |

合成fixtureは既存の成功条件を保つよう正規の記述子・来歴を追加する。テスト専用の本番検査回避は禁止。既存のA2-10、A2-11とログ共有往復を維持する。

## 6. ローカル実ビルドと照合

CachyOS、fish、Python 3.14.10、PlatformIO 6.2.0を基準とする。作業ディレクトリは `~/ドキュメント/git/libhmk-autotest`。仮想環境は `~/ドキュメント/git/libhmk/.venv`。次の原本は読取専用。

- `$HOME/hmk-results/A1-H05-20261229-160920/trial-0001/` の `firmware.bin`、`delivery/verify.raw`、`delivery/leave.raw`
- `$HOME/hmk-results/A2-H02-20261230-095337/trial-0001/firmware.bin`

### 6.1 検証手順

1. テスト・文書変更を終え、同一ソース状態で比較する。生成物を再利用せず、新規の外部セッションでビルドする。各セッションはmax-writes=0。H05指定OFFは独立した2回、A2-H02指定OFFは1回、H05指定ONは1回。通常生成と指定省略の互換性も確認する。
2. 各ビルドは既存のPython・Native・メモリ・スタック検査が全て成功すること。H05指定OFFの2本は本体・suffix付き全体とも相互に完全一致し、表のサイズ・両SHA256を満たすこと。過去のverify.rawとleave.rawも本体とバイト単位で一致させる。A2-H02指定OFFは同じ方法でA2-H02原本と一致させる。
3. 異なるGUIDのOFF同士は本体の差分位置と差分数を報告し、今回の2値なら文字列内27 B、外側0 Bを確認する。suffixのCRCは本体に伴い変化する。ONはvariant、実効GUID、記述子と検査結果を確認し、OFFとの一致を要求しない。
4. 反復用の計画確認は新規の3枠セッションで `plan --no-write --repeat 3` と実行許可なしのrunによるDRY_RUNまで。既知の性能FAILでの続行を計画する場合も、測定無効・転送失敗の停止を維持する。実機コマンドを実行しない。
5. 一致しない場合は、生成ヘッダ、実効GUID、圧縮メタデータ、ツール版、ビルド入力、差分位置を順に調べる。原因未確定のまま合格にしない。原本・依存が利用できなければ相互再現と実測照合の結果を分ける。既存binを書き換えない。

### 6.2 fish例（H05指定OFFの1回分）

```fish
source ~/ドキュメント/git/libhmk/.venv/bin/activate.fish
set guid '{58A9852A-DCE7-492C-B3C7-FDAEF7AC9794}'
set root "$HOME/hmk-results/A2-Fix4-OFF1-"(date +%Y%m%d-%H%M%S)
python -m scripts.autotest init --session "$root" --port 1-4 --max-trials 3 --max-writes 0 --json
and python -m scripts.autotest build --session "$root" --variant off --ms-os-20-guid "$guid" --json
```

各回で異なる新規パスを使い、既存セッションに追記しない。コミット後はHEADが変わるので、実機試験に使うセッションは最終コミットのソースから改めて作る。検証済みplanを手で書き換えない。

### 6.3 オフライン試験

```fish
python -m unittest discover -s scripts -p 'test_autotest_a2_fix4*.py' -v
python -m unittest discover -s scripts -p 'test_autotest*.py' -v
python -m unittest discover -s scripts -p 'test_*.py' -v
git diff --check
git status --short
```

## 7. 完了報告

`docs/autotest/README.md`、`JSON.md`、`HANDOFF.md` に指定方法、通常ビルドとの違い、入力・失敗条件、来歴、再利用、実機前の照合手順を反映する。

ベースSHA、変更・新規ファイル、GUIDの伝播と隔離手段、テスト件数・失敗・スキップ理由、各セッションのパス、方式・実効GUID・variant・サイズ・両SHA256、H05とA2-H02の照合結果、GUID内外の差分、残課題を報告する。実機操作・書き込み0回、実装のコミット・pushなしを確認して停止する。A2-H03の実行は後続の別指示とする。
