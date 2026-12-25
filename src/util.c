#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---- file / sysfs access -------------------------------------------- */

const char *ut_sys_root(void)
{
    const char *r = getenv("CTRON_SYSFS_ROOT");
    if (!r || r[0] != '/')
        return NULL;
    return r;
}

const char *ut_sys_path(const char *path, char *out, size_t n)
{
    if (!path)
        return NULL;
    const char *root = ut_sys_root();
    if (!root)
        return path;
    if (strncmp(path, "/sys/", 5) != 0 &&
        strncmp(path, "/proc/", 6) != 0 &&
        strncmp(path, "/etc/asusd/", 11) != 0 &&
        strncmp(path, "/run/thermald/", 14) != 0)
        return path;
    if (!out || n == 0)
        return NULL;
    size_t rlen = strlen(root);
    while (rlen > 0 && root[rlen - 1] == '/')
        rlen--;
    int w = snprintf(out, n, "%.*s%s", (int)rlen, root, path);
    if (w < 0 || (size_t)w >= n)
        return NULL;
    return out;
}

const char *ut_sys_unroot(const char *path)
{
    if (!path)
        return NULL;
    const char *root = ut_sys_root();
    if (!root)
        return path;
    size_t rlen = strlen(root);
    while (rlen > 0 && root[rlen - 1] == '/')
        rlen--;
    if (rlen == 0)
        return path;
    if (strncmp(path, root, rlen) == 0 && path[rlen] == '/') {
        const char *rest = path + rlen;
        if (strncmp(rest, "/sys/", 5) == 0 ||
            strncmp(rest, "/proc/", 6) == 0 ||
            strncmp(rest, "/etc/asusd/", 11) == 0 ||
            strncmp(rest, "/run/thermald/", 14) == 0)
            return rest;
    }
    return path;
}

int ut_read_file(const char *path, char *out, size_t n)
{
    if (!path || !out || n == 0) {
        errno = EINVAL;
        return -1;
    }
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof rp);
    if (!p) {
        errno = ENAMETOOLONG;
        return -1;
    }
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    out[0] = '\0';
    if (!fgets(out, (int)n, f)) {
        int saved = errno;
        fclose(f);
        errno = saved ? saved : EIO;
        return -1;
    }
    fclose(f);
    out[strcspn(out, "\r\n")] = '\0';
    return 0;
}

int ut_read_file_all(const char *path, char *out, size_t n)
{
    if (!path || !out || n == 0)
        return -1;
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof rp);
    if (!p)
        return -1;
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    size_t off = 0;
    out[0] = '\0';
    while (off + 1 < n && fgets(out + off, (int)(n - off), f))
        off += strlen(out + off);
    fclose(f);
    if (off == 0)
        return -1;
    out[off] = '\0';
    while (off > 0 && (out[off - 1] == '\n' || out[off - 1] == '\r'))
        out[--off] = '\0';
    return 0;
}

int ut_fgets_full(char *out, size_t n, FILE *f)
{
    if (!out || n < 2 || !f)
        return 0;
    if (!fgets(out, (int)n, f))
        return 0;
    size_t len = strlen(out);
    if (len > 0 && out[len - 1] != '\n') {
        /* buffer filled without a newline: the line continues unless
         * the next byte is EOF (exact final fit) or the newline itself */
        int c = fgetc(f);
        if (c == EOF || c == '\n')
            return 1;
        while ((c = fgetc(f)) != EOF && c != '\n')
            ;
        return -1;
    }
    return 1;
}

/* ---- atomic config writes --------------------------------------------- */

/* Config-file durability (AUDIT J1): write to a sibling temp file,
 * fsync, then rename over the target — a crash mid-write leaves the
 * OLD file intact instead of a truncated one. ut_atomic_begin opens
 * the temp (O_EXCL: a stale temp from a crashed run is never appended
 * to), the caller writes through the FILE*, ut_atomic_commit syncs
 * and renames; any failure unlinks the temp and leaves the target
 * untouched. */
FILE *ut_atomic_begin(const char *path, char *tmp, size_t n)
{
    if (!path || !tmp || n == 0)
        return NULL;
    if (snprintf(tmp, n, "%s.ctron-tmp", path) >= (int)n)
        return NULL;
    unlink(tmp); /* stale temp from a crashed run: replace, never append */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0)
        return NULL;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        return NULL;
    }
    return f;
}

int ut_atomic_commit(FILE *f, const char *tmp, const char *path)
{
    if (!f)
        return -1;
    /* fclose must always run even if fflush/fsync fails, or the fd leaks */
    bool ok = (fflush(f) == 0) && (fsync(fileno(f)) == 0);
    if (fclose(f) != 0)
        ok = false;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp); /* target untouched either way */
        return -1;
    }
    return 0;
}

int ut_parse_int_exact(const char *s, int *out)
{
    if (!s || !out) {
        errno = EINVAL;
        return -1;
    }
    const char *p = s;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0') {
        errno = EINVAL;
        return -1;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) {
        errno = EINVAL;
        return -1;
    }
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0') {
        errno = EINVAL;
        return -1;
    }
    if (errno == ERANGE || v > INT_MAX || v < INT_MIN) {
        errno = ERANGE;
        return -1;
    }
    *out = (int)v;
    return 0;
}

bool ut_sysfs_path_safe(const char *path)
{
    if (!path || strncmp(path, "/sys/", 5) != 0 || path[5] == '\0')
        return false;
    const char *p = path + 5;
    while (*p) {
        const char *seg = p;
        while (*p && *p != '/') {
            unsigned char ch = (unsigned char)*p;
            if (ch < 0x20 || ch == 0x7f)
                return false;
            p++;
        }
        size_t slen = (size_t)(p - seg);
        if (slen == 0)
            return false; /* "//" */
        if ((slen == 1 && seg[0] == '.') ||
            (slen == 2 && seg[0] == '.' && seg[1] == '.'))
            return false;
        if ((size_t)(p - path) >= 512)
            return false;
        if (*p == '/') {
            p++;
            if (*p == '\0')
                return false; /* trailing "/" */
        }
    }
    return true;
}

bool ut_mode_root_exec_safe(uid_t uid, mode_t mode)
{
    return uid == 0 && S_ISREG(mode) &&
           (mode & (S_IWGRP | S_IWOTH)) == 0 &&
           (mode & S_IXUSR) != 0;
}

bool ut_trusted_root_exec(const char *path)
{
    if (!path || path[0] != '/')
        return false;
    struct stat lst, st;
    if (lstat(path, &lst) != 0)
        return false;
    if (lst.st_uid != 0 || (!S_ISREG(lst.st_mode) && !S_ISLNK(lst.st_mode)))
        return false;
    if (stat(path, &st) != 0)
        return false;
    if (!ut_mode_root_exec_safe(st.st_uid, st.st_mode))
        return false;
    return access(path, X_OK) == 0;
}

int ut_read_int(const char *path)
{
    char buf[64];
    if (ut_read_file(path, buf, sizeof(buf)) != 0)
        return -1;
    /* strtol + clamp instead of atoi: whatever a corrupt/sysadmin-typo'd
     * file holds must not be signed-overflow UB on the cast, and garbage
     * must return -1 rather than 0 (critical for 0=ON nodes like no_turbo). */
    const char *p = buf;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0') {
        errno = EINVAL;
        return -1;
    }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) {
        errno = EINVAL;
        return -1;
    }
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0') {
        errno = EINVAL;
        return -1;
    }
    if (v > INT_MAX)
        v = INT_MAX;
    if (v < INT_MIN)
        v = INT_MIN;
    return (int)v;
}

int ut_read_u64(const char *path, uint64_t *out)
{
    if (!path || !out) {
        errno = EINVAL;
        return -1;
    }
    char buf[64];
    if (ut_read_file(path, buf, sizeof(buf)) != 0)
        return -1;
    const char *p = buf;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0' || *p == '-') {
        errno = EINVAL;
        return -1;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(p, &end, 10);
    if (end == p || errno == ERANGE) {
        if (!errno)
            errno = EINVAL;
        return -1;
    }
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0') {
        errno = EINVAL;
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

int ut_write_file(const char *path, const char *val)
{
    if (!path || !val) {
        errno = EINVAL;
        return -1;
    }
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof rp);
    if (!p) {
        errno = ENAMETOOLONG;
        return -1;
    }
    FILE *f = fopen(p, "w");
    if (!f)
        return -1;
    size_t len = strlen(val);
    int ok = (fwrite(val, 1, len, f) == len) && (fflush(f) == 0);
    int saved = ok ? 0 : errno;
    /* fclose always runs — a failed write must not leak the fd. */
    if (fclose(f) != 0) {
        if (ok)
            saved = errno;
        ok = 0;
    }
    if (!ok) {
        errno = saved ? saved : EIO;
        return -1;
    }
    return 0;
}

int ut_write_bin(const char *path, const void *data, size_t len)
{
    if (!path || (!data && len > 0)) {
        errno = EINVAL;
        return -1;
    }
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof rp);
    if (!p) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = open(p, O_WRONLY | O_TRUNC);
    if (fd < 0)
        return -1;
    ssize_t w;
    do {
        w = write(fd, data, len);
    } while (w < 0 && errno == EINTR);
    int saved = errno;
    bool ok = (w >= 0 && (size_t)w == len);
    if (close(fd) != 0) {
        if (ok)
            saved = errno;
        ok = false;
    }
    if (!ok) {
        errno = saved ? saved : EIO;
        return -1;
    }
    return 0;
}

int ut_write_int(const char *path, long v)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%ld", v);
    return ut_write_file(path, buf);
}

/* Overridden by settings.c. A binary that does not link settings
 * keeps the sudo fallback (the daeboard unit test). */
__attribute__((weak)) int ut_sudo_fallback_allowed(void)
{
    return ut_sys_root() == NULL;
}

static int write_bytes_via_argv_impl(const char *const argv[], const void *data,
                                     size_t len, char *err_out, size_t err_n)
{
    if (err_out && err_n > 0)
        err_out[0] = '\0';
    if (!argv || !argv[0] || (!data && len > 0))
        return -1;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0)
        return -1;
    int efds[2] = { -1, -1 };
    bool cap_err = (err_out != NULL && err_n > 0);
    if (cap_err && pipe2(efds, O_CLOEXEC) != 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        if (cap_err) {
            close(efds[0]);
            close(efds[1]);
        }
        return -1;
    }
    if (pid == 0) {
        /* child: stdin = pipe read end, stdout dropped, stderr optional */
        if (dup2(fds[0], STDIN_FILENO) < 0)
            _exit(127);
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            if (!cap_err)
                dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        if (cap_err && dup2(efds[1], STDERR_FILENO) < 0)
            _exit(127);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(fds[0]);
    if (cap_err)
        close(efds[1]);
    /* A child that exits before reading would SIGPIPE us — survive it
     * and let the exit status decide (the ignore window is one write). */
    struct sigaction ign, old;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &ign, &old);
    const unsigned char *bytes = (const unsigned char *)data;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fds[1], bytes + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            break; /* EPIPE: child gone; its status decides */
        }
        off += (size_t)w;
    }
    close(fds[1]);
    sigaction(SIGPIPE, &old, NULL);

    if (cap_err) {
        size_t eoff = 0;
        char drain[256];
        for (;;) {
            ssize_t r = read(efds[0], drain, sizeof drain);
            if (r < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (r == 0)
                break;
            if (eoff + 1 < err_n) {
                size_t cp = (size_t)r;
                if (cp > err_n - 1 - eoff)
                    cp = err_n - 1 - eoff;
                memcpy(err_out + eoff, drain, cp);
                eoff += cp;
            }
        }
        close(efds[0]);
        err_out[eoff] = '\0';
        while (eoff > 0 && (err_out[eoff - 1] == '\n' || err_out[eoff - 1] == '\r'))
            err_out[--eoff] = '\0';
    }

    int st;
    pid_t w;
    do {
        w = waitpid(pid, &st, 0);
    } while (w < 0 && errno == EINTR);
    if (w != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int ut_write_bytes_via_argv(const char *const argv[], const void *data,
                            size_t len)
{
    return write_bytes_via_argv_impl(argv, data, len, NULL, 0);
}

int ut_write_via_argv(const char *const argv[], const char *data)
{
    return write_bytes_via_argv_impl(argv, data, data ? strlen(data) : 0, NULL, 0);
}

int ut_write_via_argv_err(const char *const argv[], const char *data,
                          char *err_out, size_t err_n)
{
    return write_bytes_via_argv_impl(argv, data, data ? strlen(data) : 0,
                                     err_out, err_n);
}

static bool s_priv_denied;

void ut_priv_denied_clear(void) { s_priv_denied = false; }
void ut_priv_denied_mark(void)  { s_priv_denied = true; }
bool ut_priv_denied(void)       { return s_priv_denied; }

int ut_priv_write(const char *path, const char *val)
{
    if (ut_write_file(path, val) == 0)
        return 0;
    int saved_err = errno;
    bool perm_err = (saved_err == EACCES || saved_err == EPERM);
    if (!perm_err) {
        errno = saved_err;
        return -1;
    }

    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        return -1;
    }
    if (!ut_sysfs_path_safe(path)) {
        errno = EINVAL;
        return -1;
    }

    /* No shell anywhere in the chain: the value rides a pipe into
     * `timeout 3 sudo -n tee <path>` exec'd as a pure argv vector, so
     * quotes and metacharacters in path or value are never parsed. */
    char errbuf[256];
    const char *av[] = { "timeout", "-k1", "3", "sudo", "-n", "tee", path, NULL };
    if (ut_write_via_argv_err(av, val, errbuf, sizeof errbuf) == 0)
        return 0;
    /* Only mark privilege-denied if sudo itself refused; if stderr begins
     * with "tee:", sudo succeeded and the kernel driver rejected the value. */
    if (strncmp(errbuf, "tee:", 4) != 0 && !strstr(errbuf, "\ntee:"))
        ut_priv_denied_mark();
    return -1;
}

int ut_priv_write_bin(const char *path, const void *data, size_t len)
{
    if (ut_write_bin(path, data, len) == 0)
        return 0;
    int saved_err = errno;
    bool perm_err = (saved_err == EACCES || saved_err == EPERM);
    if (!perm_err)
        return -1;

    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        return -1;
    }
    if (!ut_sysfs_path_safe(path)) {
        errno = EINVAL;
        return -1;
    }

    const char *av[] = { "timeout", "-k1", "3", "sudo", "-n", "tee", path, NULL };
    if (ut_write_bytes_via_argv(av, data, len) == 0)
        return 0;
    ut_priv_denied_mark();
    return -1;
}

/* ---- process helpers (shell-free; zero popen / sh) ------------------- */

int ut_find_in_path(const char *name, char *out, size_t n)
{
    if (!name || !name[0])
        return -1;
    if (out && n > 0)
        out[0] = '\0';

    if (strchr(name, '/')) {
        struct stat st;
        if (stat(name, &st) == 0 && S_ISREG(st.st_mode) &&
            access(name, X_OK) == 0) {
            if (out && n > 0 && snprintf(out, n, "%s", name) >= (int)n)
                return -1;
            return 0;
        }
        return -1;
    }

    const char *path = getenv("PATH");
    if (!path || !path[0])
        return -1;

    const char *p = path;
    while (p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        /* Never resolve empty or relative PATH segments (./binary hijack). */
        if (dlen == 0 || p[0] != '/') {
            p = colon ? colon + 1 : NULL;
            continue;
        }
        char cand[512];
        while (dlen > 1 && p[dlen - 1] == '/')
            dlen--;
        int w = snprintf(cand, sizeof cand, "%.*s/%s", (int)dlen, p, name);
        if (w > 0 && (size_t)w < sizeof cand) {
            struct stat st;
            if (stat(cand, &st) == 0 && S_ISREG(st.st_mode) &&
                access(cand, X_OK) == 0) {
                if (out && n > 0 && snprintf(out, n, "%s", cand) >= (int)n)
                    return -1;
                return 0;
            }
        }
        p = colon ? colon + 1 : NULL;
    }
    return -1;
}

bool ut_have_cmd(const char *name)
{
    return ut_find_in_path(name, NULL, 0) == 0;
}

static void strip_ansi_inplace(char *s)
{
    size_t r = strlen(s), w = 0;
    for (size_t i = 0; i < r; i++) {
        if (s[i] == 0x1b) {
            while (i < r && !isalpha((unsigned char)s[i]))
                i++;
            continue;
        }
        s[w++] = s[i];
    }
    s[w] = '\0';
}

/* ---- direct argv exec (no shell) ------------------------------------- */

/* timeout'd fork + execvp of a plain argv vector. stdout is captured
 * into out (first n-1 bytes kept); the rest is drained so a chatty
 * child cannot die on SIGPIPE and fake a failure through a truncated
 * read. stderr is dropped unless `both` merges it into the capture —
 * for privileged driver calls whose verdict text may land on either
 * stream. stdin is /dev/null. Returns the child's exit status, or -1
 * when it could not be started/reaped. */
static int argv_run(const char *const argv[], char *out, size_t n,
                    bool raw, bool both, int timeout_s)
{
    if (!argv || !argv[0])
        return -1;
    int argc = 0;
    while (argc < 24 && argv[argc])
        argc++;
    if (argv[argc] || argc + 3 > 24)
        return -1;
    int tmo = timeout_s > 0 ? ut_clamp_i(timeout_s, 1, 30) : 3;
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%d", tmo);
    char *full[26];
    full[0] = (char *)"timeout";
    full[1] = (char *)"-k1"; /* TERM at tmo s, KILL at tmo+1 s — a child
                              * stuck past its ceiling must not hold
                              * the caller's waitpid hostage */
    full[2] = tbuf;
    for (int i = 0; i < argc; i++)
        full[3 + i] = (char *)argv[i];
    full[3 + argc] = NULL;

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0)
        return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        if (dup2(fds[1], STDOUT_FILENO) < 0)
            _exit(127);
        int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        if (both) {
            dup2(STDOUT_FILENO, STDERR_FILENO);
        } else {
            int dn = open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (dn >= 0) {
                dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO)
                    close(dn);
            }
        }
        execvp(full[0], full);
        _exit(127);
    }
    close(fds[1]);

    char sink[4096];
    bool keep = out && n > 0;
    size_t kept = 0;
    if (keep)
        out[0] = '\0';
    for (;;) {
        char *dst = (keep && kept < n - 1) ? out + kept : sink;
        size_t cap = (keep && kept < n - 1) ? n - 1 - kept : sizeof sink;
        ssize_t r = read(fds[0], dst, cap);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        if (dst != sink)
            kept += (size_t)r;
    }
    close(fds[0]);
    if (keep) {
        out[kept] = '\0';
        if (raw)
            strip_ansi_inplace(out);
        else
            out[strcspn(out, "\r\n")] = '\0';
    }

    int st;
    pid_t w;
    do {
        w = waitpid(pid, &st, 0);
    } while (w < 0 && errno == EINTR);
    if (w != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int ut_exec_argv(const char *const argv[], char *out, size_t n)
{
    return argv_run(argv, out, n, false, false, 3);
}

int ut_exec_argv_raw(const char *const argv[], char *out, size_t n)
{
    return argv_run(argv, out, n, true, false, 3);
}

int ut_exec_argv_both(const char *const argv[], char *out, size_t n)
{
    return argv_run(argv, out, n, true, true, 3);
}

int ut_exec_argv_both_timeout(const char *const argv[], char *out, size_t n,
                              int timeout_s)
{
    return argv_run(argv, out, n, true, true, timeout_s);
}

/* ---- single-instance guard ------------------------------------------- */

static char s_pidfile[256];
static long s_pidfile_pid;

/* Parse the pidfile content: stale when it does not name a live
 * process with our comm. self and comm describe the would-be holder
 * (used to verify liveness via /proc). */
bool ut_singleton_stale(const char *pidstr, long self, const char *comm)
{
    if (!pidstr || !*pidstr)
        return true;
    char *end = NULL;
    long pid = strtol(pidstr, &end, 10);
    if (end == pidstr || (end && *end != '\0' && *end != '\n'))
        return true;
    if (pid <= 1 || pid == self)
        return true;
    char p[96], got[64] = {0};
    snprintf(p, sizeof p, "/proc/%ld/comm", pid);
    /* Always inspect the real kernel /proc for PID liveness. */
    FILE *f = fopen(p, "r");
    if (!f)
        return true; /* dead */
    bool ok = fgets(got, (int)sizeof got, f) != NULL;
    fclose(f);
    if (!ok)
        return true;
    got[strcspn(got, "\r\n")] = '\0';
    return strcmp(got, comm) != 0;
}

int ut_singleton_enter(const char *comm)
{
    /* An explicitly isolated config (--config-dir) is a deliberately
     * parallel instance, and CTRON_TEST marks the pty harness — a real
     * TUI running on the desktop must never make its flows bow out. */
    if (getenv("CTRON_CONFIG") || getenv("CTRON_TEST"))
        return -1;

    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (dir && *dir) {
        if (snprintf(s_pidfile, sizeof s_pidfile, "%s/ctron-tui.pid", dir)
            >= (int)sizeof s_pidfile)
            return -1;
    } else {
        dir = getenv("TMPDIR");
        if (!dir || !*dir)
            dir = "/tmp";
        if (snprintf(s_pidfile, sizeof s_pidfile, "%s/ctron-tui-%lu.pid",
                     dir, (unsigned long)geteuid()) >= (int)sizeof s_pidfile)
            return -1;
    }

    s_pidfile_pid = (long)getpid();

    /* Claim with O_EXCL|O_NOFOLLOW: in a shared fallback dir a planted
     * symlink is never followed, and only our own regular file is
     * trusted as a holder. Taking over means unlinking (which never
     * follows) and retrying the exclusive create; when the slot cannot
     * be taken (e.g. sticky /tmp foreign entry) we fail open. */
    char pidstr[24];
    snprintf(pidstr, sizeof pidstr, "%ld", s_pidfile_pid);
    for (int tries = 0; tries < 3; tries++) {
        int fd = open(s_pidfile, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW,
                      0600);
        if (fd >= 0) {
            size_t len = strlen(pidstr);
            ssize_t w = write(fd, pidstr, len);
            int rc = close(fd);
            if (w != (ssize_t)len || rc != 0) {
                unlink(s_pidfile);
                return -1;
            }
            return 0;
        }
        if (errno != EEXIST)
            return -1; /* cannot claim — fail open */
        struct stat st;
        if (lstat(s_pidfile, &st) == 0 && S_ISREG(st.st_mode) &&
            st.st_uid == geteuid()) {
            char buf[32];
            if (ut_read_file(s_pidfile, buf, sizeof buf) == 0 &&
                !ut_singleton_stale(buf, s_pidfile_pid, comm))
                return atoi(buf); /* live instance holds the slot */
        }
        if (unlink(s_pidfile) != 0 && errno != ENOENT)
            return -1; /* cannot take over — fail open */
    }
    return -1;
}

void ut_singleton_leave(void)
{
    if (!s_pidfile[0])
        return;
    struct stat st;
    char buf[32];
    if (lstat(s_pidfile, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_uid == geteuid() &&
        ut_read_file(s_pidfile, buf, sizeof buf) == 0 &&
        atol(buf) == s_pidfile_pid)
        unlink(s_pidfile);
    s_pidfile[0] = '\0';
}

/* ---- filesystem ------------------------------------------------------ */

int ut_mkdir_p(const char *path)
{
    char buf[512];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(buf))
        return -1;
    memcpy(buf, path, len + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    if (mkdir(buf, 0755) == 0 || errno == EEXIST)
        return 0;
    return -1;
}

bool ut_path_exists(const char *path)
{
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof rp);
    return p != NULL && access(p, F_OK) == 0;
}

int ut_path_join(char *out, size_t n, const char *base, const char *leaf)
{
    if (!out || n == 0)
        return -1;
    int w = snprintf(out, n, "%s/%s", base ? base : "", leaf ? leaf : "");
    if (w < 0 || (size_t)w >= n)
        return -1;
    return 0;
}

/* ---- strings --------------------------------------------------------- */

char *ut_trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    if (!*s)
        return s;
    char *end = s + strlen(s) - 1;
    while (end > s && isspace((unsigned char)*end))
        end--;
    end[1] = '\0';
    return s;
}

int ut_parse_ints(const char *s, int *out, int max)
{
    int n = 0;
    const char *p = s;
    if (!s)
        return 0;
    while (*p && n < max) {
        while (*p == ',' || isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p)
            break;
        if (v > INT_MAX)
            v = INT_MAX; /* clamp, never wrap on the (int) cast */
        else if (v < INT_MIN)
            v = INT_MIN;
        out[n++] = (int)v;
        p = end;
    }
    return n;
}

int ut_clamp_i(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static inline char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

bool ut_ascii_ieq(const char *a, const char *b)
{
    if (!a || !b)
        return a == b;
    while (*a && *b) {
        if (ascii_lower(*a) != ascii_lower(*b))
            return false;
        a++;
        b++;
    }
    return *a == *b;
}

bool ut_ascii_ineq(const char *a, const char *b, size_t n)
{
    if (n == 0)
        return true;
    if (!a || !b)
        return a == b;
    for (size_t i = 0; i < n; i++) {
        if (ascii_lower(a[i]) != ascii_lower(b[i]))
            return false;
        if (a[i] == '\0')
            return true;
    }
    return true;
}

bool ut_ascii_icontains(const char *hay, const char *needle)
{
    if (!hay || !needle)
        return false;
    size_t nlen = strlen(needle);
    if (nlen == 0)
        return true;
    for (const char *p = hay; *p; p++) {
        if (ascii_lower(*p) == ascii_lower(needle[0]) &&
            ut_ascii_ineq(p, needle, nlen))
            return true;
    }
    return false;
}

int ut_cells(const char *s)
{
    int cells = 0;
    if (!s)
        return 0;
    for (; *s; s++)
        if ((*s & 0xC0) != 0x80)
            cells++;
    return cells;
}

void ut_cell_join(char *dst, size_t n, const char *left, int cells,
                  const char *right)
{
    int pad;
    if (!dst || n == 0)
        return;
    left = left ? left : "";
    right = right ? right : "";
    pad = cells - ut_cells(left);
    if (pad < 0)
        pad = 0;
    snprintf(dst, n, "%s%*s%s", left, pad, "", right);
}

size_t ut_base64_encode(const void *src, size_t len, char *dst, size_t dst_n)
{
    static const char B64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!dst || dst_n == 0)
        return 0;
    dst[0] = '\0';
    if (!src || len == 0)
        return 0;
    size_t need = ((len + 2) / 3) * 4;
    if (need + 1 > dst_n)
        return 0;
    const unsigned char *in = (const unsigned char *)src;
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        if (i + 1 < len)
            v |= (unsigned)in[i + 1] << 8;
        if (i + 2 < len)
            v |= (unsigned)in[i + 2];
        dst[j++] = B64[(v >> 18) & 0x3fu];
        dst[j++] = B64[(v >> 12) & 0x3fu];
        dst[j++] = (i + 1 < len) ? B64[(v >> 6) & 0x3fu] : '=';
        dst[j++] = (i + 2 < len) ? B64[v & 0x3fu] : '=';
    }
    dst[j] = '\0';
    return j;
}

/* ---- ring log -------------------------------------------------------- */

static char s_logs[UT_LOG_ENTRIES][UT_LOG_LEN];
static int s_log_head = 0;
static int s_log_count = 0;
/* the apply worker logs while the UI thread reads the ring for the
 * footer — one lock covers both (get() copies under the lock, so a
 * slot being rewritten can never tear a displayed line) */
static pthread_mutex_t s_log_mtx = PTHREAD_MUTEX_INITIALIZER;

void ut_log(const char *fmt, ...)
{
    time_t now = time(NULL);
    struct tm tm_buf;
    char stamp[16] = "--:--:--";
    if (localtime_r(&now, &tm_buf)) /* cannot fail for a real time_t;
                                     * guarded so a failure stamps, not
                                     * reads, uninitialized memory */
        strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm_buf);

    char msg[UT_LOG_LEN - 24];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    pthread_mutex_lock(&s_log_mtx);
    snprintf(s_logs[s_log_head], UT_LOG_LEN, "%s %s", stamp, msg);
    s_log_head = (s_log_head + 1) % UT_LOG_ENTRIES;
    if (s_log_count < UT_LOG_ENTRIES)
        s_log_count++;
    pthread_mutex_unlock(&s_log_mtx);
}

int ut_log_get(int idx, char *buf, size_t n)
{
    if (!buf || n == 0)
        return -1;
    int rc = -1;
    pthread_mutex_lock(&s_log_mtx);
    if (idx < 0 || idx >= s_log_count) {
        buf[0] = '\0';
    } else {
        int actual = (s_log_head - 1 - idx + UT_LOG_ENTRIES) % UT_LOG_ENTRIES;
        snprintf(buf, n, "%s", s_logs[actual]);
        rc = 0;
    }
    pthread_mutex_unlock(&s_log_mtx);
    return rc;
}

int ut_log_count(void)
{
    pthread_mutex_lock(&s_log_mtx);
    int n = s_log_count;
    pthread_mutex_unlock(&s_log_mtx);
    return n;
}

/* ---- worker progress --------------------------------------------------- */

static pthread_mutex_t s_prog_mtx = PTHREAD_MUTEX_INITIALIZER;
static char s_prog_text[96];
static int s_prog_pct = -1;

void ut_progress(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&s_prog_mtx);
    vsnprintf(s_prog_text, sizeof(s_prog_text), fmt, ap);
    pthread_mutex_unlock(&s_prog_mtx);
    va_end(ap);
}

void ut_progress_pct(int pct)
{
    pthread_mutex_lock(&s_prog_mtx);
    s_prog_pct = pct;
    pthread_mutex_unlock(&s_prog_mtx);
}

const char *ut_progress_get(char *out, size_t n, int *pct)
{
    pthread_mutex_lock(&s_prog_mtx);
    snprintf(out, n, "%s", s_prog_text);
    if (pct)
        *pct = s_prog_pct;
    pthread_mutex_unlock(&s_prog_mtx);
    return out;
}

void ut_progress_clear(void)
{
    pthread_mutex_lock(&s_prog_mtx);
    s_prog_text[0] = '\0';
    s_prog_pct = -1;
    pthread_mutex_unlock(&s_prog_mtx);
}

long ut_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

void ut_ts_add_ms(struct timespec *ts, long ms)
{
    if (ms < 0)
        ms = 0;
    /* whole seconds go to tv_sec so tv_nsec needs at most one carry step;
     * a value >= 1e9 left there makes pthread_cond_timedwait() fail
     * (EINVAL) instead of waiting */
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}
