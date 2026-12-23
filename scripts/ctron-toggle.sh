#!/bin/sh
# ctron-toggle — M4/Armoury Crate key helper (KDE "Launch (3)" binding).
# The desktop shortcut only spawns; it has no toggle sense of its own,
# so every key press opened ANOTHER terminal/ctron window. Toggle here:
# a running ctron TUI gets raised or closed (terminal -e exits with its
# child), none running means open one.
#
# The open is guarded against double presses: the terminal takes up to
# ~1 s to produce the ctron TUI pidfile, and a second press inside that
# window used to spawn a duplicate. The launch is claimed atomically
# (noclobber stamp); the claim self-clears once the TUI is alive (or
# after 8 s), and a stale claim older than 12 s is stolen, so a killed
# toggle can never wedge the key permanently.
#
# Targets ONLY this user's live fullscreen TUI via its singleton pidfile
# ($XDG_RUNTIME_DIR/ctron-tui.pid, matching src/util.c); background
# headless CLI processes (`ctron --csv`, `--watch`, `--follow`) and other
# users' sessions are never signalled.

# stamp/log/js are single-user artifacts; keep them out of other eyes
umask 077

UID_NUM=$(id -u)
if [ -n "${XDG_RUNTIME_DIR:-}" ] && [ -d "$XDG_RUNTIME_DIR" ]; then
    RUN_DIR="$XDG_RUNTIME_DIR"
    PIDFILE="$RUN_DIR/ctron-tui.pid"
    STAMP="$RUN_DIR/ctron-toggle.launching"
    LOG="$RUN_DIR/ctron-toggle.log"
    JS_PREFIX="$RUN_DIR/ctron_kwin"
else
    RUN_DIR="${TMPDIR:-/tmp}"
    PIDFILE="$RUN_DIR/ctron-tui-${UID_NUM}.pid"
    STAMP="$RUN_DIR/ctron-toggle-${UID_NUM}.launching"
    LOG="$RUN_DIR/ctron-toggle-${UID_NUM}.log"
    JS_PREFIX="$RUN_DIR/ctron_kwin_${UID_NUM}"
fi

is_owned_reg() {
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    _owner=$(stat -c '%u' "$1" 2>/dev/null) || return 1
    [ "$_owner" = "$UID_NUM" ]
}

log() {
    # never append through a planted symlink or foreign file in /tmp
    [ -L "$LOG" ] && return 0
    if [ -e "$LOG" ]; then
        is_owned_reg "$LOG" || return 0
        _sz=$(stat -c '%s' "$LOG" 2>/dev/null || printf '0')
        case "$_sz" in
            ''|*[!0-9]*) _sz=0 ;;
        esac
        if [ "$_sz" -gt 32768 ]; then
            printf '' > "$LOG"
        fi
    fi
    printf '%s %s\n' "$(date +%H:%M:%S)" "$*" >> "$LOG"
}

# Resolve this user's live fullscreen TUI PID strictly from its singleton
# pidfile, verifying ownership and /proc/<pid>/comm == "ctron".
tui_pid() {
    is_owned_reg "$PIDFILE" || return 1
    _p=$(cat "$PIDFILE" 2>/dev/null) || return 1
    case "$_p" in
        ''|0*|*[!0-9]*) return 1 ;;
    esac
    [ "$_p" -gt 1 ] || return 1
    [ -r "/proc/$_p/comm" ] || return 1
    _puid=$(stat -c '%u' "/proc/$_p" 2>/dev/null) || return 1
    [ "$_puid" = "$UID_NUM" ] || return 1
    _comm=$(cat "/proc/$_p/comm" 2>/dev/null) || return 1
    [ "$_comm" = "ctron" ] || return 1
    printf '%s\n' "$_p"
}

# Close the TUI politely first: its SIGTERM path saves settings, joins its
# worker and removes the pidfile. If that exact PID has not exited after
# ~2 s it is wedged — escalate to KILL so a stuck TUI can never wedge M4.
close_ctron() {
    _target=$(tui_pid) || return 0
    kill -TERM "$_target" 2>/dev/null || true
    i=0
    while [ "$i" -lt 4 ]; do
        _cur=$(tui_pid) || return 0
        [ "$_cur" = "$_target" ] || return 0
        sleep 0.5
        i=$((i + 1))
    done
    _cur=$(tui_pid) || return 0
    if [ "$_cur" = "$_target" ]; then
        log "close: TERM ignored after 2s, escalating to KILL pid=$_target"
        kill -KILL "$_target" 2>/dev/null || true
    fi
}

ctron_pid=$(tui_pid || true)
stamp_val=$(is_owned_reg "$STAMP" && cat "$STAMP" 2>/dev/null || printf 'none')
log "invoked pid=$$ tui_pid=${ctron_pid:-none} stamp=$stamp_val"

if [ -n "$ctron_pid" ]; then
    # Collect the TUI PID and its ancestor PIDs (terminal emulator, subshells)
    ancestors=""
    cur=$ctron_pid
    while [ -n "$cur" ] && [ "$cur" -gt 1 ] 2>/dev/null; do
        ancestors="${ancestors}${ancestors:+, }$cur"
        parent=$(ps -o ppid= -p "$cur" 2>/dev/null | tr -d ' ')
        case "$parent" in
            ''|*[!0-9]*) break ;;
        esac
        [ "$parent" -le 1 ] && break
        cur=$parent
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
        # Create the KWin script atomically via mktemp (O_CREAT|O_EXCL, 0600
        # under umask 077) so a planted symlink or colliding name in /tmp
        # can never be written through.
        js=$(mktemp "${JS_PREFIX}_XXXXXX.js" 2>/dev/null || true)
        if [ -z "$js" ] || [ ! -f "$js" ] || [ -L "$js" ]; then
            log "branch: kwin js mktemp failed, skipping KWin"
            js=""
        else
            cat << EOF > "$js"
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
        fi
        if [ -n "$js" ]; then
            id=$("$QDBUS" org.kde.KWin /Scripting org.kde.kwin.Scripting.loadScript "$js" "$tag" 2>/dev/null || true)
            if [ -n "$id" ]; then
                "$QDBUS" org.kde.KWin "/Scripting/Script$id" org.kde.kwin.Script.run >/dev/null 2>&1 || true
                "$QDBUS" org.kde.KWin "/Scripting/Script$id" org.kde.kwin.Script.stop >/dev/null 2>&1 || true
                "$QDBUS" org.kde.KWin /Scripting org.kde.kwin.Scripting.unloadScript "$tag" >/dev/null 2>&1 || true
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
    if [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ] && command -v hyprctl >/dev/null 2>&1; then
        active_pid=$(hyprctl activewindow -j 2>/dev/null | grep -o '"pid": *[0-9]*' | head -n 1 | grep -o '[0-9]*')
        is_active=0
        for p in $(printf '%s\n' "$ancestors" | tr -d ','); do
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
            for p in $(printf '%s\n' "$ancestors" | tr -d ','); do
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
    old=0
    if is_owned_reg "$STAMP"; then
        old=$(cat "$STAMP" 2>/dev/null || printf '0')
    fi
    case "$old" in ''|*[!0-9]*) old=0 ;; esac
    if [ $((now - old)) -lt 12 ]; then
        log "branch: in-flight swallow"
        exit 0 # launch already in flight
    fi
    rm -f "$STAMP"
    (set -C; printf '%s\n' "$now" > "$STAMP") 2>/dev/null || exit 0
fi
log "branch: open (term follows)"

term=""
if [ -n "${TERMINAL:-}" ] && command -v "$TERMINAL" >/dev/null 2>&1; then
    term=$TERMINAL
else
    for cand in konsole kitty alacritty foot wezterm ghostty xterm; do
        if command -v "$cand" >/dev/null 2>&1; then
            term=$cand
            break
        fi
    done
fi
if [ -z "$term" ]; then
    rm -f "$STAMP"
    printf '%s\n' "ctron-toggle: no terminal found (set \$TERMINAL or install a terminal emulator)" >&2
    exit 1
fi

# ctron itself: a user install lives in ~/.local/bin and that copy wins,
# because it is the one `make install` maintains; a package installs to
# /usr/bin instead, so fall back to whatever PATH resolves — the same
# binary typing `ctron` would start.
if [ -x "${HOME:-}/.local/bin/ctron" ]; then
    ctron_bin="$HOME/.local/bin/ctron"
else
    ctron_bin=$(command -v ctron 2>/dev/null || true)
fi
if [ -z "$ctron_bin" ]; then
    rm -f "$STAMP"
    printf 'ctron-toggle: ctron not found (expected ~/.local/bin/ctron or on PATH)\n' >&2
    exit 1
fi

# Not exec: the toggle stays alive briefly to watch for the TUI pidfile and
# clear the stamp itself. The terminal is backgrounded and survives.
"$term" -e "$ctron_bin" &
i=0
while [ "$i" -lt 8 ]; do
    tui_pid >/dev/null && break
    sleep 1
    i=$((i + 1))
done
rm -f "$STAMP"
exit 0
