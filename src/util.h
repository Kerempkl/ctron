#ifndef CTRON_UTIL_H
#define CTRON_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

/* ---- file / sysfs access -------------------------------------------- */

/* Test/offline mock root ($CTRON_SYSFS_ROOT): when set to an absolute path,
 * ut_sys_path() redirects /sys/, /proc/ and /etc/asusd/ paths under that
 * directory and sudo / host-daemon helpers are disabled so offline tests
 * never touch real hardware. NULL in normal operation. */
const char *ut_sys_root(void);
const char *ut_sys_path(const char *path, char *out, size_t n);
/* Inverse of ut_sys_path() for glob() results: strips the CTRON_SYSFS_ROOT
 * prefix so cached device paths stay canonical ("/sys/...") regardless of
 * how deep the mock root directory lives. */
const char *ut_sys_unroot(const char *path);

/* Read the FIRST LINE of a file, trimmed of the trailing newline.
 * Returns 0 on success, -1 if the file cannot be read. */
int ut_read_file(const char *path, char *out, size_t n);

/* Read a WHOLE file (up to n-1 bytes), trailing newline(s) trimmed.
 * Returns 0 on success, -1 on error or an empty file. */
int ut_read_file_all(const char *path, char *out, size_t n);

/* fgets for config parsing that never hands back a truncated line
 * (a silently cut "steps = hz 60" reads as "hz 6" downstream). Returns
 * 1 with one full line in out (newline kept), 0 at end of file, -1
 * when the line did not fit in n-1 bytes — the remainder is drained
 * so the next call starts at the following line. */
int ut_fgets_full(char *out, size_t n, FILE *f);

/* Atomic config write: begin opens path+".ctron-tmp" (O_EXCL, 0600),
 * the caller writes through the FILE*, commit fsyncs and renames over
 * the target. A crash mid-write leaves the OLD file intact; any
 * failure unlinks the temp. */
FILE *ut_atomic_begin(const char *path, char *tmp, size_t n);
int ut_atomic_commit(FILE *f, const char *tmp, const char *path);

/* Read an integer from a file (sysfs semantics).
 * Returns -1 on read failure or non-numeric / trailing-garbage content. */
int ut_read_int(const char *path);

/* Parse a strict base-10 signed integer (optional surrounding spaces/tabs,
 * no trailing garbage, no int overflow). Returns 0 on success, -1 on error. */
int ut_parse_int_exact(const char *s, int *out);

/* True only for canonical /sys/... paths with no ".."/".", empty segments,
 * trailing slash, or control bytes — defense-in-depth gate for sudo -n tee. */
bool ut_sysfs_path_safe(const char *path);

/* True when uid/mode describe a root-owned, regular, non-group/world-writable
 * executable (0755/0700/0555/0500). Pure predicate, unit-tested. */
bool ut_mode_root_exec_safe(uid_t uid, mode_t mode);

/* True when `path` is an absolute path to a root-owned, non-group/world-
 * writable executable (if symlink, both link and target must be root-owned). */
bool ut_trusted_root_exec(const char *path);

/* Read an unsigned 64-bit integer from a file (e.g. byte counters > 4 GiB,
 * RAPL energy_uj). Rejects negative/non-numeric/overflow values. 0 on ok. */
int ut_read_u64(const char *path, uint64_t *out);

/* Write a string to a file directly (no privilege escalation).
 * Returns 0 on success, -1 otherwise. */
int ut_write_file(const char *path, const char *val);

/* Write exact raw binary bytes in a single write() to an existing file
 * (binary sysfs attributes such as ryzen_smu smu_args / mp1_smu_cmd).
 * Returns 0 on success, -1 otherwise (errno preserved). */
int ut_write_bin(const char *path, const void *data, size_t len);

int ut_write_int(const char *path, long v);

/* Privileged write chain: direct write first, then `sudo -n tee`.
 * Returns 0 on success. Never prompts for a password.
 * The sudo step runs only when ut_sudo_fallback_allowed() is nonzero.
 * The default is allowed. settings.c replaces it so "no sudo" is real.
 * The fallback is a pure argv exec — no shell ever parses the path or
 * the value, so quotes/metacharacters are safe to write. */
int ut_priv_write(const char *path, const char *val);
int ut_priv_write_bin(const char *path, const void *data, size_t len);
int ut_sudo_fallback_allowed(void);

/* Sticky privilege-denial indicator for the CLI exit code contract
 * (exit 3 when a write failed for lack of permission / sudo). */
void ut_priv_denied_clear(void);
void ut_priv_denied_mark(void);
bool ut_priv_denied(void);

/* Feed `data` to a child's stdin and wait for it: fork + execvp of a
 * plain argv vector (no shell). Returns the child's exit status, or -1
 * when it could not be started/reaped. The writer survives a child
 * that exits before reading (EPIPE is not fatal). */
int ut_write_via_argv(const char *const argv[], const char *data);
int ut_write_via_argv_err(const char *const argv[], const char *data,
                          char *err_out, size_t err_n);
int ut_write_bytes_via_argv(const char *const argv[], const void *data,
                            size_t len);

/* ---- process helpers (shell-free; zero popen / sh) ------------------- */

/* Shell-free fork + execvp of a plain argv vector under `timeout -k1 3`.
 * Nothing parses the arguments, so quoting/metacharacters are never a
 * concern. ut_exec_argv keeps the first line only; _raw keeps everything
 * with ANSI stripped; _both additionally merges stderr into the capture
 * (privileged driver calls whose verdict text may land on either stream).
 * Output beyond the buffer is drained, so a chatty child cannot fake a
 * SIGPIPE failure. */
int ut_exec_argv(const char *const argv[], char *out, size_t n);
int ut_exec_argv_raw(const char *const argv[], char *out, size_t n);
int ut_exec_argv_both(const char *const argv[], char *out, size_t n);
int ut_exec_argv_both_timeout(const char *const argv[], char *out, size_t n,
                              int timeout_s);

/* Pure-C PATH lookup (stat S_ISREG + X_OK; zero fork/shell). Writes the
 * resolved executable path to out (when non-NULL) and returns 0 on match. */
int ut_find_in_path(const char *name, char *out, size_t n);

/* True when `name` resolves to an executable on PATH. */
bool ut_have_cmd(const char *name);

/* ---- single-instance guard (fullscreen TUI) ----------------------------- */

/* Claim the single TUI slot for processes whose /proc comm equals
 * `comm` (the binary name). Returns:
 *    0  slot claimed for us (pidfile written, call ut_singleton_leave)
 *   >0  another live instance holds it (its pid — bow out)
 *   -1  no runtime dir / undecidable — fail open, run anyway.
 * A stale pidfile (dead pid, comm mismatch, garbage) is overwritten.
 * The pidfile is created 0600 with O_EXCL|O_NOFOLLOW; a symlink or
 * foreign-owned entry in a shared fallback dir is never followed or
 * trusted as a holder — it is replaced (or the guard fails open).
 * Pure decision part (ut_singleton_stale) is unit-tested. */
int ut_singleton_enter(const char *comm);
void ut_singleton_leave(void); /* removes the pidfile if it is ours */
bool ut_singleton_stale(const char *pidstr, long self, const char *comm);

/* ---- filesystem ------------------------------------------------------ */

int ut_mkdir_p(const char *path);
bool ut_path_exists(const char *path);
/* base + "/" + leaf into out, bounds-checked. 0 ok, -1 truncated. */
int ut_path_join(char *out, size_t n, const char *base, const char *leaf);

/* ---- strings --------------------------------------------------------- */

char *ut_trim(char *s);

/* Parse a comma/whitespace separated int list. Returns count parsed. */
int ut_parse_ints(const char *s, int *out, int max);

/* Clamp helpers. */
int ut_clamp_i(int v, int lo, int hi);

/* Case-insensitive ASCII matching, independent of LC_CTYPE: strcasecmp /
 * strncasecmp / strcasestr fold I/i differently under tr_TR.UTF-8, where
 * the TUI runs ("Ice", "Quiet", "static"). */
bool ut_ascii_ieq(const char *a, const char *b);
bool ut_ascii_ineq(const char *a, const char *b, size_t n);
bool ut_ascii_icontains(const char *hay, const char *needle);

/* Display cells in a UTF-8 string (lead bytes, not continuation). */
int ut_cells(const char *s);

/* Copy `left`, pad with spaces to `cells` display cells, then `right`. */
void ut_cell_join(char *dst, size_t n, const char *left, int cells,
                  const char *right);

/* Standard RFC 4648 Base64 encoding (no line wraps). Returns encoded length
 * (excluding NUL), or 0 on empty input / insufficient dst_n (always NUL-
 * terminates dst when dst && dst_n > 0). Pure, unit-tested. */
size_t ut_base64_encode(const void *src, size_t len, char *dst, size_t dst_n);

/* Monotonic clock in milliseconds (never steps backward on NTP updates). */
long ut_mono_ms(void);

/* Advance an absolute CLOCK_MONOTONIC deadline by whole milliseconds. */
void ut_ts_add_ms(struct timespec *ts, long ms);

/* ---- ring log (footer of the TUI, --status tail) --------------------- */

#define UT_LOG_ENTRIES 64
#define UT_LOG_LEN     128

void ut_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int ut_log_get(int idx, char *buf, size_t n); /* 0 = most recent; returns 0 on hit, -1 if empty/oob */
int ut_log_count(void);

/* ---- worker progress (TUI apply status line; CLI silent) ---------- */

/* Publish what a long write sequence is doing right now; pct -1 =
 * indeterminate. Thread-safe. */
void ut_progress(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void ut_progress_pct(int pct);
/* Copy the latest progress out (pct via *pct, may be NULL). Returns
 * an empty string after ut_progress_clear(). */
const char *ut_progress_get(char *out, size_t n, int *pct);
void ut_progress_clear(void);

#endif /* CTRON_UTIL_H */
