# Source once from the implementation worktree after fetching the pinned commit.
function __hmk_install_unified --argument-names rev
    set -l repo "$HOME/ドキュメント/git/libhmk-autotest"
    set -l venv "$HOME/ドキュメント/git/libhmk/.venv"
    set -l dest "$HOME/.local/share/hmkdev"
    set -l spec docs/autotest/launcher/hmkdev.py
    test -x "$venv/bin/python"; or return 1
    test -n "$rev"; or return 1
    git -C "$repo" cat-file -e "$rev:$spec"; or return 1
    mkdir -p "$dest"; or return 1
    set -l tmp (mktemp -d "$dest/install.XXXXXXXX"); or return 1
    git -C "$repo" show "$rev:$spec" > "$tmp/hmkdev.py"; or return 1
    test (git -C "$repo" hash-object "$tmp/hmkdev.py") = (git -C "$repo" rev-parse "$rev:$spec"); or return 1
    for name in hmkdev hmkbroker
        if functions -q $name
            functions $name > "$tmp/$name.fish"; or return 1
        end
    end
    mv -T "$tmp/hmkdev.py" "$dest/hmkdev.py"; or return 1
    function hmkdev
        set -l repo "$HOME/ドキュメント/git/libhmk-autotest"
        set -l venv "$HOME/ドキュメント/git/libhmk/.venv"
        set -lx VIRTUAL_ENV "$venv"
        set -lx PATH "$venv/bin" $PATH
        env -u GIT_DIR -u GIT_WORK_TREE -u GIT_COMMON_DIR -u GIT_INDEX_FILE \
            -C "$repo" "$venv/bin/python" -I "$HOME/.local/share/hmkdev/hmkdev.py" $argv
    end
    function hmkbroker
        hmkdev broker $argv
    end
    funcsave hmkdev; or return 1
    funcsave hmkbroker; or return 1
    echo "旧関数の保存先 $tmp"
    echo "他のfish端末は再起動してから使用してください。"
end
__hmk_install_unified $argv
