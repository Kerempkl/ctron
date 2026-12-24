#!/bin/sh
# ctron security invariant checks (offline, zero hardware required).
#
# Verifies:
#   1. Zero system()/popen()/pclose() symbols in the linked binary
#   2. Zero mutable static BSS/data symbols in build/hw*.o
#   3. ELF exploit mitigations (NX stack always; PIE + Full RELRO +
#      stack canary when CHECK_ELF=1 / HARDEN=1)
#   4. POSIX sh -n syntax on all shell scripts
#   5. contrib/ctron-ppt adversarial input rejection + binary SMU payload
#   6. scripts/ctron-toggle.sh pidfile/symlink/bashism invariants
#   7. udevadm verify contrib/99-ctron.rules & shellcheck (when installed)
set -eu
LC_ALL=C
export LC_ALL

BIN="${1:-build/ctron}"
CHECK_ELF="${CHECK_ELF:-0}"
FAIL=0
CHECKS=0

ok() {
    CHECKS=$((CHECKS + 1))
}

fail() {
    CHECKS=$((CHECKS + 1))
    FAIL=$((FAIL + 1))
    printf 'FAIL: %s\n' "$*" >&2
}

if [ ! -x "$BIN" ]; then
    printf 'check-security: binary not found: %s\n' "$BIN" >&2
    exit 2
fi

# 1. Zero shell / popen symbols (and zero locale-sensitive strcasecmp) in binary
if command -v nm >/dev/null 2>&1; then
    bad_syms=$(nm -u "$BIN" 2>/dev/null | awk '$NF ~ /^(system|popen|pclose|strcasecmp|strncasecmp|strcasestr)(@.*)?$/ { print $NF }')
    if [ -n "$bad_syms" ]; then
        fail "forbidden symbol(s) in $BIN: $bad_syms"
    else
        ok
    fi
else
    fail "nm not found (cannot verify forbidden symbols)"
fi

# 2. Zero mutable static state (.bss / .data / common) in build/hw*.o
hw_objs=""
for o in build/hw.o build/hw_parse.o build/hw_topo.o build/hw_sensors.o build/hw_asusd.o; do
    [ -f "$o" ] && hw_objs="$hw_objs $o"
done
if [ -n "$hw_objs" ]; then
    if command -v nm >/dev/null 2>&1; then
        # shellcheck disable=SC2086
        bad_bss=$(nm $hw_objs 2>/dev/null | awk '$2 ~ /^[bBC]$/ { print }')
        if [ -n "$bad_bss" ]; then
            fail "mutable static BSS/common symbol in hw*.o: $bad_bss"
        else
            ok
        fi
    fi
    if command -v readelf >/dev/null 2>&1; then
        # Verify ELF .data and .bss section sizes are 0 (ignores read-only .data.rel.ro)
        # shellcheck disable=SC2086
        bad_sec=$(readelf -W -S $hw_objs 2>/dev/null | awk '
            /^File:/ { f=$2 }
            {
                for (i = 1; i <= NF; i++) {
                    if ($i == ".data" || $i == ".bss") {
                        sz = $(i + 4)
                        if (sz != "" && sz !~ /^0+$/)
                            print f ":" $i "=" sz
                    }
                }
            }')
        if [ -n "$bad_sec" ]; then
            fail "non-zero .data/.bss section in hw*.o: $bad_sec"
        else
            ok
        fi
    fi
fi

# 3. ELF exploit mitigations
if command -v readelf >/dev/null 2>&1; then
    phdrs=$(readelf -W -l "$BIN" 2>/dev/null)
    if printf '%s\n' "$phdrs" | grep -Eq 'GNU_STACK.*RWE'; then
        fail "executable stack (GNU_STACK RWE) in $BIN"
    else
        ok
    fi
    if [ "$CHECK_ELF" = "1" ]; then
        ehdr=$(readelf -W -h "$BIN" 2>/dev/null)
        dyn=$(readelf -W -d "$BIN" 2>/dev/null)
        syms=$(readelf -W -s "$BIN" 2>/dev/null)
        if printf '%s\n' "$ehdr" | grep -q 'Type:[[:space:]]*DYN' && \
           printf '%s\n' "$phdrs" | grep -q 'INTERP'; then
            ok
        else
            fail "HARDEN=1 binary is not PIE: $BIN"
        fi
        if printf '%s\n' "$phdrs" | grep -q 'GNU_RELRO' && \
           printf '%s\n' "$dyn" | grep -Eq 'BIND_NOW|Flags:.*NOW|Flags_1:.*NOW'; then
            ok
        else
            fail "HARDEN=1 binary lacks Full RELRO (GNU_RELRO + BIND_NOW): $BIN"
        fi
        if printf '%s\n' "$syms" | grep -q '__stack_chk_fail'; then
            ok
        else
            fail "HARDEN=1 binary lacks stack canary (__stack_chk_fail): $BIN"
        fi
    fi
else
    fail "readelf not found (cannot verify ELF mitigations)"
fi

# 4. POSIX sh -n syntax on all maintained shell scripts
for s in contrib/ctron-ppt scripts/ctron-toggle.sh scripts/check-version.sh scripts/check-help.sh scripts/check-security.sh; do
    if sh -n "$s" 2>/dev/null; then
        ok
    else
        fail "sh -n syntax error in $s"
    fi
done

# 5. contrib/ctron-ppt adversarial argument rejection (must exit 2)
expect_rc2() {
    rc=0
    sh contrib/ctron-ppt "$@" >/dev/null 2>&1 || rc=$?
    if [ "$rc" -eq 2 ]; then
        ok
    else
        fail "contrib/ctron-ppt $* returned $rc (expected 2)"
    fi
}

expect_rc2
expect_rc2 45000
expect_rc2 45000 55000
expect_rc2 45000 55000 65000 75000
# Octal traps (leading zero must be rejected)
expect_rc2 tctl 070
expect_rc2 tctl 080
expect_rc2 tctl 00
expect_rc2 045000 55000 55000
expect_rc2 45000 055000 55000
expect_rc2 45000 55000 055000
# Range bounds & non-monotonic ordering
expect_rc2 tctl 59
expect_rc2 tctl 96
expect_rc2 tctl 100
expect_rc2 tctl -80
expect_rc2 tctl +80
expect_rc2 tctl 80abc
expect_rc2 0 50000 50000
expect_rc2 1 50000 50000
expect_rc2 14999 50000 50000
expect_rc2 45000 55000 150001
expect_rc2 45000 55000 999999
expect_rc2 60000 50000 55000
expect_rc2 45000 80000 75000
# Flag / shell metacharacter injection attempts
expect_rc2 -a 45000 55000
expect_rc2 tctl -f
expect_rc2 '45000;id' 55000 55000
expect_rc2 '45000' "\$(id)" '55000'

# 5b. contrib/ctron-ppt binary SMU packet + CPUID fallback + symlink guard
tmpd=$(mktemp -d "${TMPDIR:-/tmp}/ctron-sec-XXXXXX")
trap 'rm -rf "$tmpd"' EXIT
mkdir -p "$tmpd/smu"
printf '20\n' > "$tmpd/smu/codename"
printf '2\n'  > "$tmpd/smu/mp1_if_version"
: > "$tmpd/smu/smu_args"
: > "$tmpd/smu/mp1_smu_cmd"
printf 'cpu family\t: 26\nmodel\t\t: 68\n' > "$tmpd/cpuinfo"
sed -e "s|^SMU_DIR=.*|SMU_DIR=$tmpd/smu|" \
    -e "s|^CPUINFO=.*|CPUINFO=$tmpd/cpuinfo|" \
    -e "s|^RYZENADJ=.*|RYZENADJ=$tmpd/no-ryzenadj|" \
    contrib/ctron-ppt > "$tmpd/ctron-ppt-test"

if sh "$tmpd/ctron-ppt-test" tctl 80; then
    got_args=$(od -An -tx1 -v "$tmpd/smu/smu_args" | tr -d ' \n')
    got_cmd=$(od -An -tx1 -v "$tmpd/smu/mp1_smu_cmd" | tr -d ' \n')
    want_args="500000000000000000000000000000000000000000000000"
    want_cmd="3f000000"
    if [ "$got_args" = "$want_args" ] && [ "$got_cmd" = "$want_cmd" ]; then
        ok
    else
        fail "ctron-ppt tctl 80 payload mismatch (args=$got_args cmd=$got_cmd)"
    fi
else
    fail "ctron-ppt tctl 80 failed on mock SMU_DIR"
fi

if sh "$tmpd/ctron-ppt-test" 45000 55000 65000; then
    # Final write is FPPT (op=62=0x3e, arg=65000=0x0000fde8 -> e8 fd 00 00)
    got_args=$(od -An -tx1 -v "$tmpd/smu/smu_args" | tr -d ' \n')
    got_cmd=$(od -An -tx1 -v "$tmpd/smu/mp1_smu_cmd" | tr -d ' \n')
    want_args="e8fd00000000000000000000000000000000000000000000"
    want_cmd="3e000000"
    if [ "$got_args" = "$want_args" ] && [ "$got_cmd" = "$want_cmd" ]; then
        ok
    else
        fail "ctron-ppt PPT payload mismatch (args=$got_args cmd=$got_cmd)"
    fi
else
    fail "ctron-ppt 45000 55000 65000 failed on mock SMU_DIR"
fi

# Unknown codename falls back to CPUID (Fire Range 26/68 -> Group B op=0x3f)
printf '99\n' > "$tmpd/smu/codename"
if sh "$tmpd/ctron-ppt-test" tctl 82; then
    got_args=$(od -An -tx1 -v "$tmpd/smu/smu_args" | tr -d ' \n')
    got_cmd=$(od -An -tx1 -v "$tmpd/smu/mp1_smu_cmd" | tr -d ' \n')
    want_args="520000000000000000000000000000000000000000000000"
    want_cmd="3f000000"
    if [ "$got_args" = "$want_args" ] && [ "$got_cmd" = "$want_cmd" ]; then
        ok
    else
        fail "ctron-ppt CPUID fallback payload mismatch (args=$got_args cmd=$got_cmd)"
    fi
else
    fail "ctron-ppt CPUID fallback failed on unknown codename"
fi

# Symlinked smu_args must be refused (falls through to missing RYZENADJ -> exit 3)
rm -f "$tmpd/smu/smu_args"
printf 'keep' > "$tmpd/victim"
ln -s "$tmpd/victim" "$tmpd/smu/smu_args"
rc=0
sh "$tmpd/ctron-ppt-test" tctl 80 >/dev/null 2>&1 || rc=$?
if [ "$rc" -eq 3 ] && [ "$(cat "$tmpd/victim")" = "keep" ]; then
    ok
else
    fail "ctron-ppt did not refuse symlinked smu_args (rc=$rc)"
fi

# 6. scripts/ctron-toggle.sh invariants: no $RANDOM bashism, no bare pkill/pgrep -x ctron
if grep -Fq "\$RANDOM" scripts/ctron-toggle.sh; then
    fail "scripts/ctron-toggle.sh still uses bashism \$RANDOM"
else
    ok
fi
if grep -Eq '(pgrep|pkill)[[:space:]]+(-9[[:space:]]+)?-x[[:space:]]+ctron' scripts/ctron-toggle.sh; then
    fail "scripts/ctron-toggle.sh still uses unscoped pgrep/pkill -x ctron"
else
    ok
fi

# Symlinked toggle log must never be written through (active in-flight
# stamp guarantees ctron-toggle exits immediately without spawning a term)
mkdir -p "$tmpd/xdg"
printf 'untouched' > "$tmpd/log-victim"
ln -s "$tmpd/log-victim" "$tmpd/xdg/ctron-toggle.log"
date +%s > "$tmpd/xdg/ctron-toggle.launching"
XDG_RUNTIME_DIR="$tmpd/xdg" sh scripts/ctron-toggle.sh >/dev/null 2>&1 || true
if [ "$(cat "$tmpd/log-victim")" = "untouched" ]; then
    ok
else
    fail "scripts/ctron-toggle.sh wrote through symlinked log"
fi

# 6b. Binary --csv refuses symlink targets (offline under scratch mock root)
mkdir -p "$tmpd/sysroot/sys" "$tmpd/sysroot/proc"
printf 'safe' > "$tmpd/csv-victim"
ln -s "$tmpd/csv-victim" "$tmpd/csv-link.csv"
rc=0
CTRON_SYSFS_ROOT="$tmpd/sysroot" CTRON_CONFIG="$tmpd/cfg" \
    "$BIN" --csv "$tmpd/csv-link.csv" >/dev/null 2>&1 || rc=$?
if [ "$rc" -ne 0 ] && [ "$(cat "$tmpd/csv-victim")" = "safe" ]; then
    ok
else
    fail "$BIN --csv did not refuse symlink target (rc=$rc)"
fi

# 7. udevadm verify & optional shellcheck
if command -v udevadm >/dev/null 2>&1; then
    if udevadm verify contrib/99-ctron.rules >/dev/null 2>&1; then
        ok
    else
        fail "udevadm verify contrib/99-ctron.rules failed"
    fi
fi
if command -v shellcheck >/dev/null 2>&1; then
    if shellcheck scripts/ctron-toggle.sh contrib/ctron-ppt scripts/check-version.sh scripts/check-help.sh scripts/check-security.sh; then
        ok
    else
        fail "shellcheck reported findings"
    fi
fi

if [ "$FAIL" -ne 0 ]; then
    printf 'check-security: %d failure(s) in %d checks\n' "$FAIL" "$CHECKS" >&2
    exit 1
fi
printf 'check-security ok (%d checks, elf=%s)\n' "$CHECKS" "$CHECK_ELF"
