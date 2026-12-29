# Mochiko40HE Phase 3-C1.2 AutoTest A1 Fix2 実装指示書

実装先は `310u/libhmk` の `feature/mochiko40he-autotest`。基準は [Fix1 3d59067](https://github.com/310u/libhmk/commit/3d59067aaa72f8a1ea62a63bacc39b49048ffd5b)。この文書を保存する `docs/mochiko40he-b13-diag1` は指示書専用ブランチ。

[AutoTest A1〜A3](./Mochiko40HE_Phase3-C1.2_AutoTest_A1-A3.md) と [A1 Fix1](./Mochiko40HE_Phase3-C1.2_AutoTest_A1_Fix1.md) を引き継ぐ。作業前に実装先の AGENTS.md、HEAD、作業ツリー、既存テストを確認し、利用者の変更、未追跡の指示書、測定記録、venvを保持する。特定のAI製品や会話履歴への依存を追加しない。

## 1. 目的と作業範囲

| ID | 優先度 | 対象 | 合格条件 |
|---|---|---|---|
| A1-05 | 最優先 | scripts/autotest/dfu.py、device.py | バックアップ後に同じポートで再列挙された場合も書き込まない |
| A1-06 | 高 | scripts/autotest/build.py、__main__.py | Git除外設定やディレクトリ名に隠れた実入力の変更で停止する |
| A1-07 | 中 | scripts/autotest/dfu.py、実機ログfixtureを使うテスト | 終了74で転送進捗に矛盾があれば警告付き成功にしない |
| A1-08 | 最優先 | scripts/check_memory_budget.py、共通検査のテスト | Flashの実データ範囲を正しく計算し、RAM検査と既存の閾値を維持する |

修正前に各項目をテストで再現し、修正後に同一テストを実行する。A1-08は他機種にも影響するため、A1固有の変更から分離してレビューできる差分にする。既存23テストと実機ログ抜粋を維持する。

**今回の作業はオフラインに限定する。** 実機へのHID送信、DFU移行、Flash書き込み、復旧、電源操作は行わない。FW、リンカ配置、ウェアレベリング設定、予算閾値、診断判定、試行・書き込み上限を変更しない。A2、A3、Fix9への着手、コミット、push、マージは別途指示があるまで行わない。

## 2. A1-05　DFUセッション中の対象を固定する

### 再現

既存の `scripts/test_autotest_a1_fix1.py` の Offline と Delivery を利用する。最初の一覧は `dfu-list-direct.txt` の devnum=22。バックアップ後、2回目以降の一覧は両altのdevnumだけを23に置換する。ポート1-4、VID/PID、serial、形状は不変とする。Fix1では各一覧内の整合だけを検査するので、模擬転送が -U → -D → -U → -U と進み PASS_WITH_WARNING になる。

### 実装

1. 通常機からDFUへ遷移後、最初のバックアップ前に検証済みのDFU識別情報を取得する。layout() から不変の構造体等を返し、deliver() 一回の中で保持する。グローバル変数や次回起動時の固定devnumは使わない。
2. バス・物理ポート、VID/PID、devnum、cfg、intf、ver、serialを照合する。sysfsのbusnum、devnumと一覧の整合も確認する。serial=AT32だけでは個体を識別できない。alt 0の内部Flash形状は毎回検査し、alt 1併記の有無と行順は識別情報に含めない。
3. バックアップ、書き込み、通常照合、leave読出しの各転送直前に対象が一台であることと同一性を再確認する。列挙の前後でsysfsが変わった場合、欠落、再列挙、別機器混在でも停止する。対象の変化は例として `DFU_SESSION_CHANGED` とし、初回と現在の識別情報、失敗段階を記録する。
4. 現状は count_write() 後に transfer() 内の対象検査が始まる。最終照合と固定入力の検証に成功した後、-Dプロセスを起動する直前に書き込み意図を永続化する。記録失敗時は起動しない。起動後のエラーや結果不明は予算を戻さない。入力のmemfdシールは維持する。
5. 不一致後は残りの転送、leave、自動再試行を禁止する。leave後は通常機への正規の再列挙として扱い、DFU時のdevnum一致を要求しない。別プロセス起動までの交換リスクは残るため、実行中に抜き差ししない旨もREADMEに残す。

| 模擬条件 | 許される転送履歴 | 予算消費 |
|---|---|---:|
| 初回一覧とsysfsが不一致 | なし | 0 |
| バックアップ後、-Dの前に22→23 | バックアップのみ | 0 |
| -D後、通常照合前に変更 | バックアップ、書き込み | 1 |
| 通常照合後、leave前に変更 | バックアップ、書き込み、通常照合 | 1 |
| 同一本体で書き込み省略後に変更 | 変更検出前までの読出しのみ | 0 |
| 通常21→DFU22を維持→通常23 | 正規の全手順 | 異なる本体なら1 |

## 3. A1-06　ビルド入力の照合漏れを解消する

### 再現

一時Gitリポジトリで `.git/info/exclude` に `include/local.h` を登録し、コンパイル対象のCファイルから実際にincludeする。別ケースでは `src/venv/new.c` をコンパイル入力とする。plan作成後にそれぞれ同じ長さで内容を変更する。Fix1では前者はGitの除外、後者はパスの途中のvenvによって候補から消え、模擬deliver()まで進む。通常の `src/new.c` は既存の検出成功例として残す。

### 実装

- HEAD、追跡差分、CLI本体、未追跡入力の既存検査を維持する。Gitの一覧と拡張子だけに依存せず、対象envの実コンパイル入力と依存ヘッダを照合する。PlatformIOが生成する依存ファイル、コンパイル記録、リンク入力等を調査し、採用した方法とカバー範囲を記す。既存ファイルの編集に加え、次回のビルドで採用されるソースの増減も検出する。
- Gitのignoreとビルド入力の除外を分離する。src配下のvenvという名前だけで入力を捨てない。逆に、リポジトリ全体やホーム、仮想環境、測定ログ、秘密情報の一括収集は行わない。実入力のパスは正規化し、許可範囲外へのリンク、依存情報の解釈不能、必須入力の消失・読取失敗は停止する。外部ツールチェーンとプロジェクト内ファイルは明確に区分する。
- 生成前のソース、setup.py実行後の生成物、ビルド後の実依存を区別する。platformio.ini、include/metadata.h、include/rgb_coords.h、keyboards/mochiko40he/board_def.h、使用リンカスクリプト等の実入力を確認する。生成による正規の差分と、ビルド途中やplan後の変更を区別する。テストが生成設定を変える場合は対象envとの整合を検証する。
- 入力種別、安定した相対パスと内容のSHA256、対象env、照合形式の版をmanifestに記録し、plan IDに反映する。ビルド前後、plan作成、run、ポートロック取得後の実行直前で適切な段階の入力を再照合する。試行フォルダのコピーだけを再ハッシュして済ませない。古い形式は再ビルドを要求する。
- 編集・追加・削除・改名・リンク置換、空白や日本語を含むパス、無変更の再計算、関係ないログの内容変更を試験する。依存情報の模擬試験に加え、OFF/ON実ビルドで対象ヘッダやソースが記録されることを確認する。変更時は SOURCE_CHANGED、deliver 0回、予算消費0回。実行のテストは必ずモックで行う。

## 4. A1-07　終了74と転送進捗の整合性を確認する

元データは `scripts/fixtures/autotest_a1/leave-off-74.txt`。最後の進捗の `100% 131172 bytes` を `100% 1 bytes` または `22% 131172 bytes` に置換し、模擬読戻し自体は正しいままにする。Fix1ではどちらも PASS_WITH_WARNING となる。

- 既知の終了74の例外は実際の内部Flash読出し -U、:leave、既知の末尾3行、正規の状態行と既知の出力に限定する。検証済みの本体長Nを判定に渡し、転送アドレスの要求長と照合する。Nはsuffixを除いたバイト数で、固定値にしない。
- CR、LF、CRLF、空行に対応し、進捗行の割合とバイト数を整数で取得する。進捗が出ている場合は最後が100%かつN bytesであること。途中の0%、同じ値の再表示、整数丸めは許容し、後退、100%超、N超、完了後の矛盾は拒否する。割合とバイト数の厳密な比例は要求しない。
- 進捗行が一切出ない場合は、既存の進捗なしの正常fixtureとの互換性を維持する。進捗の欠落をログに明記し、既知の末尾順、読戻し実長・全バイト・SHA256、通常機復帰、HID、v6とvariantの検証は省略しない。壊れた進捗行を進捗なしとして扱わない。
- 失敗時は元の終了値、ログ、要求長、観測した最終値を保持し、再書き込み・leave再送なしで停止する。終了0の通常処理、他の転送段階での74拒否、実機抜粋そのものは維持する。
- OFFの実機抜粋、異なるNの合成ON、複数進捗、進捗なし、上記2件、バイト後退、N超過、非ゼロstatus、追加エラーをテストする。関数単体とdeliver経由の双方で確認する。

## 5. A1-08　Flash予算検査の誤加算を修正する

### 原因と検証値

[現行の共通検査](https://github.com/310u/libhmk/blob/3d59067aaa72f8a1ea62a63bacc39b49048ffd5b/scripts/check_memory_budget.py#L106-L110) はLMAの開始位置だけでセクションサイズを合算している。Fix8のELFでは .bss と ._user_heap_stack がFlash内を指すLMAを持つ一方、対応するLOADセグメントのFileSizは0。RAM上の領域がFlashにも加算されている。

| Fix8 CI版のELFで確認した値（B） | OFF | ON |
|---|---:|---:|
| アプリ上限 | 188416 | 188416 |
| Flash先頭からの第1 LOADのFileSiz | 130776 | 132216 |
| .data初期値のFileSiz | 396 | 396 |
| .bssのMemSiz | 72544 | 73376 |
| ._user_heap_stackのMemSiz | 1536 | 1536 |
| 旧検査の残量 | −16836 | −19108 |
| 修正後のFlash使用量 | 131172 | 132612 |
| 修正後のFlash残量 | 57244 | 55804 |

前回のローカル版はsuffix込み131196 / 132636 B、旧残量 −16844 / −19116 B。同じ配置であれば本体131180 / 132620 B、残量57236 / 55796 Bを見込む。ローカル値は再検証対象。固定の合否条件には使わない。

### 計算仕様

1. Flash容量、ウェアレベリング予約領域のセクタ丸め、RAM長、機種別閾値、既存CLIと出力の互換性を維持する。Mochiko40HEではアプリ領域 [0x08000000, 0x0802E000)、最低Flash残量32768 B、最低RAM残量16384 B、最大スタックフレーム320 B。共通関数にこの機種の数値を固定しない。
2. 推奨はELFの PT_LOAD で p_filesz > 0 の物理ロード範囲 [p_paddr, p_paddr + p_filesz) を使う方法。既存objdumpを使う場合はセクションのLOAD・CONTENTSとLMA、サイズを取り込み同等性を示す。新規依存の必要性と既存CIでの利用可否を確認する。RAM専用セクション名の除外リストだけで対処しない。
3. Flash先頭から配置末端までの使用範囲を求め、配置穴を空き末尾に足し戻さない。Flash使用量は最大ロード終端 − Flash先頭、残量はアプリ上限 − 使用量とする。.dataは初期値がFlashに存在するため必ず計上する。.bss、ヒープ・スタック等のファイル上に存在しない部分はFlashに含めない。DFU suffixはELF外なので加算しない。
4. 予約領域から始まるロードや、領域内から始まり終端を越えるロードを集計対象から黙って落とさない。範囲外、判定不能な配置、有効なFlashロードなし、壊れたELF、解析失敗は検査不合格。別メモリにロードする対応機種がある場合は機種のメモリマップで分類する。
5. RAMは引き続きVMAと実行時サイズで評価する。.dataと.bssを含め、._user_heap_stackの予約を一度だけ差し引く。Flash側のフィルタをRAMへ適用しない。修正前後で同一ELFのRAM使用量、予約量、判定が不変であることを記録する。
6. A1の検査失敗時の BUILD_CHECK_FAILED と実行禁止を維持する。閾値を下げる、エラーを無視する、診断ビルドだけ検査を外す等の変更は禁止。

### 回帰テスト

共通検査専用の `scripts/test_check_memory_budget.py` 等を追加する。CI版の実測配置を数値fixtureとして再現し、実物ELFのリポジトリ登録を不要にする。合成データと実ビルド結果は区別して報告する。

- OFF/ONの表の全値、FileSiz=0かつMemSiz>0、.data初期値、配置穴、同一LMAを持つRAM専用領域、別名の未初期化領域。
- 必要残量ちょうどは合格、1 B不足は不合格。Flash上限ちょうどは範囲内でも最低残量で不合格。1 B超過と予約領域だけに置かれた追加ロードは範囲異常。
- RAM不足だけのケースを正しく拒否する。破損・空出力・外部ツール失敗でも成功にしない。共通スクリプト使用機種の通常ビルドと異なる配置のfixtureでも確認する。
- A1から予算検査が失敗した場合、planのblockedに反映され、モックrunでdeliver 0回になること。メモリ検査成功だけで他の停止条件を解除しない。

## 6. 検証順序と完了報告

CachyOSの対象worktree直下、既存venvを有効にしたfishで実行する。以下は検証例。新しいテスト名を変えた場合はCIとコマンドを合わせる。各段階の失敗を記録する。

```fish
python -m unittest discover -s scripts -p 'test_autotest_a1*.py' -v
and python -m unittest discover -s scripts -p 'test_check_memory_budget*.py' -v
and python -m unittest discover -s scripts -p 'test*.py'
and python setup.py -k mochiko40he
and pio test
and env LIBHMK_NATIVE_SANITIZERS=1 python setup.py -k mochiko40he
and pio test
```

通常のスタック計測設定を再生成し、同じELFで予算とスタックを検査する。

```fish
function hmk_fix2_check_builds
    set -l off mochiko40he_matrix_16k_hw_dma_mux_diag1
    set -l on "$off"_post_a2
    env LIBHMK_STACK_USAGE=1 python setup.py -k mochiko40he
    or return 1
    pio run -e mochiko40he -e "$off" -e "$on"
    or return 1
    for target in mochiko40he "$off" "$on"
        set -l dir ".pio/build/$target"
        python scripts/check_memory_budget.py --keyboard mochiko40he --elf "$dir/firmware.elf"
        or return 1
        python scripts/summarize_stack_usage.py --keyboard mochiko40he --build-dir "$dir"
        or return 1
        readelf -lW "$dir/firmware.elf"
        or return 1
    end
end
hmk_fix2_check_builds
and git diff --check
```

さらに新規のリポジトリ外セッションを使い、OFF/ONそれぞれでA1の init → build → plan → run（許可フラグなしのDRY_RUN）を検証する。旧manifestは流用しない。復旧bin未指定なら RECOVERY_REQUIRED が残ることを確認し、実行許可は付けない。build経由でも生成ヘッダ更新等による誤停止がないことを確認する。

既存Linux CIのA1テストを残し、共通メモリ検査テストも実行対象にする。featureブランチのpushのみでは現行のBuild Workflowは起動しない。CI未実行時は未確認と明記し、トリガーの範囲は広げない。

完了報告に4件の修正前後、テスト名と成功・失敗・スキップ件数、DFU模擬転送履歴と予算消費、入力照合の対象と残る制約、OFF/ONと通常版のFlash・RAM・スタックの実測、A1のblockedとDRY_RUN結果、変更ファイル、未検証項目を含める。オフラインでの合格と実機動作確認を区別し、実機再試験前で停止する。
