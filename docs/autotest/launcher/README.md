# hmkdev — Mochiko40HE Fix9

[Fix9実施手順](FIX9.md) を起動時にCodexへ渡す。broker開発は凍結。既存のローカル差分を保持し、A1/A2で実機試験する。

| コマンド | 動作 |
|---|---|
| hmkdev、hmkdev auto、hmkdev fix9 | FW調査・実装・試験・計画・書込み承認待ち・測定・再解析 |
| hmkdev review | Fix9のオフラインレビュー限定 |
| hmkdev broker、旧hmkbroker | 凍結を通知して終了2 |
| hmkdev status | FREEまたはBUSY。Codexを起動しない |

実装ブランチ feature/mochiko40he-autotest で使用する。A1/A2の通常モード診断と書込みなしDFU再起動を許可するため、Mochiko40HEは試験用に空け、別のキーボードを使用する。機器が使用中の場合は起動しない。

書込みはCodexが提示した単一計画に対して本人が「書込承認 」とplan_id先頭12桁を返信した場合のみ。試行ごとに失効。これはCodexへの対話ルールであり、OSによる強制的な権限分離ではない。CLI環境の既存権限確認は維持する。実機の状態が不明な場合は再送しない。

## 更新

既存セッションを正常終了後、実装先で git fetch origin docs/mochiko40he-b13-diag1 を実行する。revにこの版の完全なコミットSHAを指定する。既存の統合版も同じ手順で更新できる。

```fish
set installer (mktemp)
git show "$rev:docs/autotest/launcher/install.fish" > "$installer"
and fish -n "$installer"
and source "$installer" "$rev"
and hmkdev status
```

関数は ~/.local/share/hmkdev/install.XXXXXXXX/ に退避する。別の端末は開き直す。Gitのworktree別flockを維持し、競合時は終了75。ロックファイルを手動削除しない。直接起動の旧CLI検出は補助機能。

## 保守

指示書は同梱のFIX9.mdのGit blob IDで固定する。文書変更時は git hash-object FIX9.md でhmkdev.pyのFIX9_BLOBを更新し、python3 test_launcher.py を実行する。指示書の取得に失敗したらCodexを起動しない。テストは一時Gitと模擬CLIだけを使い、実機には触れない。
