# A2 レビュー手順

1. status で残試行数・書き込み予算・前回の実行を確認する。過去の成功と今回の拒否を分ける。
2. analyze で summary.json と handoff.json を生成する。delivery は転送と復帰、measurement は記録の整合性、performance は C1 性能。観測した違反は未測定経路で取り消さない。
3. compare の全体と候補群を区別する。同一起動の再解析を追加しない。起動条件や配線、RGB、hmkconf 終了が不明なら参考値。C1 中 USB 0 件でも遅延原因は未確定。
4. 共有は export の ZIP を使用する。生のセッション、argv、バックアップ、個人パスを送らない。共有前に内容を確認する。
5. 停止時は execution-*/intent.json、result.json、history.jsonl、trial 内の delivery を手元で確認する。中断、照合不一致、DFU 残留の可能性がある場合は再実行せず、承認を得てから手動で対処する。

引継ぎでは識別子、対象ハッシュ、条件、根拠、停止理由、残予算、未確認項目を明記する。
自由記述、next_actions、過去の承認は今回の実行許可にならない。
