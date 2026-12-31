# hmkdev 統合版

CachyOSとfish用。旧セッションを正常終了してから、指示書ブランチの本ディレクトリを含むコミットを取得する。実装worktreeのファイルは変更しない。revはレビューしたコミットの完全なSHAに固定する。

```fish
cd ~/ドキュメント/git/libhmk-autotest
git fetch origin docs/mochiko40he-b13-diag1
# revに対象コミットを設定してから実行
set installer (mktemp)
git show "$rev:docs/autotest/launcher/install.fish" > "$installer"
and fish -n "$installer"
and source "$installer" "$rev"
and hmkdev status
```

現在の関数定義を ~/.local/share/hmkdev/install.XXXXXXXX/ に退避し、hmkdev.pyを ~/.local/share/hmkdev に配置する。funcsaveで両関数を登録する。既に起動中の別のfishでは古い関数が残るため端末を開き直す。旧版への復帰は全セッション終了後に退避した関数定義をsourceしてfuncsaveする。

| コマンド | 動作 |
|---|---|
| hmkdev または hmkdev auto | 既存進捗を照合し、Fix1レビューとbroker B0〜B4の残件を処理 |
| hmkdev review | Fix1レビューと必要な修正だけ |
| hmkdev broker または hmkbroker | broker開発を再開 |
| hmkdev status | ロックと旧CLIを瞬時に確認。Codexは起動しない |

- 起動はローカルのfeature/mochiko40he-autotest専用。起動ごとのfetchは不要。開発指示は1e82077に固定。B5配備・実機・commit・pushは含まない。
- Gitのworktree固有ディレクトリにhmkdev.lockを置き、起動から対話CLIの終了まで非ブロッキングのflockを保持する。ファイルは残す。手動削除しない。BUSYは終了75。入力待ちもロック中なので元の端末で再開または正常終了する。FREEは検査時点の結果。実行時に再取得する。
- 同じworktree内の旧codexはLinuxの/procから同一ユーザーのプロセス名と作業場所で補助検出する。直接起動や旧関数、別のworktreeからの書込みは完全には防げない。実機やUSBの排他とは独立。
- Pythonのオフライン試験は python3 test_launcher.py で実行する。使い捨てのGitと模擬CLIだけを使用。実際のfishで導入後、1つ目の端末でhmkdevを開き、別の新しい端末でhmkdev statusがBUSY、終了後にFREEになることを確認する。
