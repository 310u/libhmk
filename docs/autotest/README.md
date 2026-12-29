# Mochiko40HE AutoTest A1

Fix8、Linux、Python 3.14 venv、PlatformIO 6.2、dfu-util 0.11、
hidraw、標準の ~/.platformio/packages/toolchain-gccarmnoneeabi を想定。
リポジトリ直下で実行する。以下は送信しない確認手順。

```fish
set root "$HOME/hmk-results/fix8-001"
python -m scripts.autotest doctor --json
python -m scripts.autotest init --session "$root" --port 1-4
python -m scripts.autotest build --session "$root" --variant off
python -m scripts.autotest plan --session "$root" --variant off --json
python -m scripts.autotest run --session "$root" --plan-id ID --json
```

ID は plan_id に置き換える。ON は variant に on を指定する。
init は新規のみ。max-trials、max-writes は各 1〜10（既定10）。
build は毎回1試行を使う。trial-NNNN の manifest.json に本体と配布binの
SHA256、検査終了値、ファイル別ハッシュを保存する。同じ時刻の .argv、
.log、.json は引数、結合出力、終了記録。Git差分やバックアップを外部共有しない。
検査失敗時も計画は表示できる。blocked が空になるまで実行不可。
JSON v1 は command、session_id、trial_id、status、reason_code、artifacts、
next_actions を返す。終了値は成功0、設定2、安全停止3、ビルド検査4、
DFU・復帰5、上限8。DRY_RUN は計画表示だけの成功を示す。

実機使用は未検証。既知の現行配布binを独立に確認し、plan に
--recovery で指定する。ポート、ハッシュ、予算、変更範囲を確認し、
明示承認がある場合に限り run に --execute と --allow-flash の両方を付ける。
hmkconf を終了し、直結・無操作で使用する。実行中に機器やファイルを変更しない。
A1 は信頼できるローカル作業ツリーとセッションを前提とする。自動反復や
権限分離は行わない。復帰後30秒待ち、既存診断を fault、dma、fault、phase
の順で取得して版とvariantのみを確認する。性能判定は行わない。

失敗時は再実行せず、接続を維持して delivery のログと write.json を保全する。
通常機とDFUの列挙を確認し、転送中断時は書き込み結果不明として扱う。
手動復旧は別途承認後、同じポートと alt 0 の内部 Flash を再確認し、
既知の recovery.bin のハッシュと suffix を検証してアプリ領域だけを復元する。
本体長の読戻し一致後にのみ leave し、再列挙を確認する。backup.raw は
配布binとして使わない。復旧元が不明なら書き込まず担当者に引き継ぐ。
