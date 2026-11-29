#!/bin/sh
# ctron-toggle — M4/Armoury Crate key helper (KDE "Launch (3)" binding).
# The desktop shortcut only spawns; it has no toggle sense of its own,
# so every key press opened ANOTHER konsole/ctron window. Toggle here:
# a running ctron gets closed (konsole -e exits with its child), none
# running means open one.
#
# The open is guarded against double presses: the terminal takes up to
# ~1 s to produce the ctron process, and a second press inside that
# window used to spawn a duplicate. The launch is claimed atomically
# (noclobber stamp); the claim self-clears once the TUI is alive (or
# after 8 s), and a stale claim older than 12 s is stolen, so a killed
# toggle can never wedge the key permanently.
#
# Targets the TUI by process name; short-lived headless CLI calls
# (ctron --status etc.) are gone before anyone can press a key twice.

# stamp/log/js are single-user artifacts; keep them out of other eyes
umask 077

STAMP="${XDG_RUNTIME_DIR:-/tmp}/ctron-toggle.launching"
LOG="${XDG_RUNTIME_DIR:-/tmp}/ctron-toggle.log"
log() {
    # never append through a planted symlink in the shared /tmp fallback
    [ -L "$LOG" ] && return 0
    printf '%s %s\n' "$(date +%H:%M:%S)" "$*" >> "$LOG"
}

# Close ctron politely first: the TUI's SIGTERM path saves settings,
# joins its worker and removes the pidfile. If it has not exited after
# ~2 s it is wedged (seen live: a spinning orphan ignored TERM, and
# then every later key press took this close branch — the app "would
# not open" until it was killed by hand) — escalate so a stuck TUI can
# never wedge the key too.
close_ctron() {
    pkill -x ctron 2>/dev/null
    i=0
    while [ "$i" -lt 4 ] && pgrep -x ctron >/dev/null 2>&1; do
        sleep 0.5
        i=$((i+1))
    done
    if pgrep -x ctron >/dev/null 2>&1; then
        log "close: TERM ignored after 2s, escalating to KILL"
        pkill -9 -x ctron 2>/dev/null
    fi
}

log "invoked pid=$$ ctron=$(pgrep -x ctron | wc -l) stamp=$(cat "$STAMP" 2>/dev/null || echo none)"

if pgrep -x ctron >/dev/null 2>&1; then
    # Collect ctron PID and its ancestor PIDs (terminal emulator, subshells)
    ancestors=""
    for cpid in $(pgrep -x ctron); do
        cur=$cpid
        while [ -n "$cur" ] && [ "$cur" -gt 1 ] 2>/dev/null; do
            ancestors="${ancestors}${ancestors:+, }$cur"
            parent=$(ps -o ppid= -p "$cur" 2>/dev/null | tr -d ' ')
            [ -z "$parent" ] && break
            [ "$parent" -le 1 ] 2>/dev/null && break
            cur=$parent
        done
    done

    # 1. KDE Plasma (KWin via DBus scripting)
    QDBUS=""
    if command -v qdbus6 >/dev/null 2>&1; then
        QDBUS="qdbus6"
    elif command -v qdbus >/dev/null 2>&1; then
        QDBUS="qdbus"
    fi

    if [ -n "$QDBUS" ] && "$QDBUS" org.kde.KWin /KWin >/dev/null 2>&1; then
        tag="ctron_toggle_$$"
        # The KWin script is created with noclobber (the stamp's rule):
        # in the shared /tmp fallback a planted symlink or foreign
        # regular file at the pid-based name must never be written
        # through. One retry on a collision, then the branch is skipped.
        write_js() {
            ( set -C; cat << EOF > "$1"
var pids = [${ancestors}];
var wins = workspace.windowList();
var found = null;
for (var i = 0; i < wins.length; i++) {
    var w = wins[i];
    for (var j = 0; j < pids.length; j++) {
        if (w.pid === pids[j]) {
            found = w;
            break;
        }
    }
    if (found) break;
}
if (found) {
    if (found === workspace.activeWindow && !found.minimized) {
        console.log("$tag ACTIVE");
    } else {
        workspace.activeWindow = found;
        console.log("$tag RAISED");
    }
} else {
    console.log("$tag NOT_FOUND");
}
EOF
            ) 2>/dev/null
        }
        js="${XDG_RUNTIME_DIR:-/tmp}/ctron_kwin_$$.js"
        write_js "$js" || {
            js="${XDG_RUNTIME_DIR:-/tmp}/ctron_kwin_$$-$RANDOM.js"
            write_js "$js" || js=""
        }
        if [ -z "$js" ]; then
            log "branch: kwin js create refused (noclobber), skipping KWin"
        fi
        if [ -n "$js" ]; then
        id=$("$QDBUS" org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript "$js" "$tag" 2>/dev/null)
        if [ -n "$id" ]; then
            "$QDBUS" org.kde.KWin "/Scripting/Script$id" org.kde.kwin.Script.run >/dev/null 2>&1
            "$QDBUS" org.kde.KWin "/Scripting/Script$id" org.kde.kwin.Script.stop >/dev/null 2>&1
            "$QDBUS" org.kde.KWin /Scripting org.kde.kwin.Scripting.unloadScript "$tag" >/dev/null 2>&1
            rm -f "$js"

            res=$(journalctl --user -n 3 -o cat -g "$tag" 2>/dev/null | tail -n 1 | awk '{print $2}')
            case "$res" in
                RAISED)
                    log "branch: raise (KWin window brought to front)"
                    exit 0
                    ;;
                ACTIVE)
                    log "branch: close (KWin window was active)"
                    close_ctron
                    exit 0
                    ;;
                *)
                    ;;
            esac
        else
            rm -f "$js"
        fi
        fi
    fi

    # 2. Hyprland
    if [ -n "$HYPRLAND_INSTANCE_SIGNATURE" ] && command -v hyprctl >/dev/null 2>&1; then
        active_pid=$(hyprctl activewindow -j 2>/dev/null | grep -o '"pid": *[0-9]*' | head -n 1 | grep -o '[0-9]*')
        is_active=0
        for p in $(echo "$ancestors" | tr -d ','); do
            if [ "$p" = "$active_pid" ]; then
                is_active=1
                break
            fi
        done
        if [ "$is_active" -eq 1 ]; then
            log "branch: close (Hyprland window active)"
            close_ctron
            exit 0
        else
            log "branch: raise (Hyprland focusing window)"
            for p in $(echo "$ancestors" | tr -d ','); do
                if hyprctl dispatch focuswindow "pid:$p" >/dev/null 2>&1; then
                    exit 0
                fi
            done
        fi
    fi

    # 3. Fallback: window already active or untracked -> close
    log "branch: close (fallback)"
    close_ctron
    exit 0
fi

now=$(date +%s)
if ! (set -C; printf '%s\n' "$now" > "$STAMP") 2>/dev/null; then
    old=$(cat "$STAMP" 2>/dev/null)
    case "$old" in ''|*[!0-9]*) old=0 ;; esac
    if [ $((now - old)) -lt 12 ]; then
        log "branch: in-flight swallow"
        exit 0 # launch already in flight
    fi
    rm -f "$STAMP"
    (set -C; printf '%s\n' "$now" > "$STAMP") 2>/dev/null || exit 0
fi
log "branch: open (term follows)"

# KDE keeps its historical konsole default (the M4-key setup in README);
# elsewhere konsole is the last resort
case "${XDG_CURRENT_DESKTOP:-}" in
    *KDE*) terms="xdg-terminal-exec kitty foot alacritty wezterm ghostty"; first=konsole ;;
    *)     terms="xdg-terminal-exec kitty foot alacritty wezterm ghostty konsole"; first="" ;;
esac
term=""
# shellcheck disable=SC2086  # $terms is a word list on purpose
for t in "$TERMINAL" $first $terms; do
    if [ -n "$t" ] && command -v "$t" >/dev/null 2>&1; then
        term=$t
        break
    fi
done
if [ -z "$term" ]; then
    rm -f "$STAMP"
    echo "ctron-toggle: no terminal found (set \$TERMINAL or install one of xdg-terminal-exec, kitty, foot, alacritty, wezterm, ghostty, konsole)" >&2
    exit 1
fi

# ctron itself: the copy installed next to this script wins (the same
# install put both there, so a package's toggle starts the package's
# ctron), then whatever PATH resolves — the binary typing `ctron` would
# start — and the user-local ~/.local/bin copy last, so a stale
# `make install` leftover can no longer shadow a packaged one.
self=$(readlink -f -- "$0" 2>/dev/null) || self=$0
[ -n "$self" ] || self=$0
self_dir=$(dirname -- "$self")
if [ -x "$self_dir/ctron" ]; then
    ctron_bin="$self_dir/ctron"
elif command -v ctron >/dev/null 2>&1; then
    ctron_bin=$(command -v ctron)
elif [ -x "$HOME/.local/bin/ctron" ]; then
    ctron_bin="$HOME/.local/bin/ctron"
else
    ctron_bin=""
fi
if [ -z "$ctron_bin" ]; then
    rm -f "$STAMP"
    echo "ctron-toggle: ctron not found (expected next to $self, on PATH or in ~/.local/bin)" >&2
    exit 1
fi

# Not exec: the toggle stays alive briefly to watch for the TUI and
# clear the stamp itself. The terminal is backgrounded and survives.
# Each terminal takes its own "run this program" form; an unknown
# $TERMINAL gets the classic -e.
case "${term##*/}" in
    xdg-terminal-exec|kitty|foot)
        "$term" "$ctron_bin" & ;;
    wezterm)
        "$term" start -- "$ctron_bin" & ;;
    *)
        "$term" -e "$ctron_bin" & ;;
esac
i=0
while [ "$i" -lt 8 ]; do
    pgrep -x ctron >/dev/null 2>&1 && break
    sleep 1
    i=$((i+1))
done
rm -f "$STAMP"
exit 0
