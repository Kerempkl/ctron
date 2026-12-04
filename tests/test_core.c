#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "cmds.h"
#include "control.h"
#include "daeboard.h"
#include "fan.h"
#include "hw.h"
#include "modes.h"
#include "profile.h"
#include "settings.h"
#include "telem.h"
#include "tinput.h"
#include "util.h"
#include "display/display.h"

static int failures = 0;

#define CHECK(cond, name)                                                   \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__);         \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static void check_fan_csv(void)
{
    fan_curve_t fc = {0};
    CHECK(fan_from_csv(&fc, "70,40,40", "180,80,90") == 3, "csv count");
    CHECK(fc.temp_c[0] == 40, "csv sorted[0]");
    CHECK(fc.temp_c[1] == 41, "csv unique[1]");
    CHECK(fc.temp_c[2] == 70, "csv sorted[2]");

    char t[64], p[64];
    fan_to_csv(&fc, t, sizeof(t), p, sizeof(p));
    CHECK(!strcmp(t, "40,41,70"), "csv roundtrip temps");
    CHECK(!strcmp(p, "80,90,180"), "csv roundtrip pwms");
}

static void check_fan_edit(void)
{
    fan_curve_t fc = {0};
    fan_default(&fc);
    CHECK(fc.n == FAN_POINTS, "default n");

    CHECK(fan_add_point(&fc, -1, -1) == -1, "add rejected on full curve");
    CHECK(fc.n == FAN_POINTS, "full curve stays at max");

    fan_del_point(&fc, fc.n - 1);
    int idx = fan_add_point(&fc, -1, -1);
    CHECK(idx >= 0, "add after delete");
    CHECK(fc.temp_c[idx] > 20 && fc.temp_c[idx] < 105, "auto temp in range");

    idx = fan_set_point(&fc, 0, 95, 250);
    CHECK(fc.temp_c[idx] == 95 || fc.n == 1, "set abs");
    for (int i = 1; i < fc.n; i++)
        CHECK(fc.temp_c[i] > fc.temp_c[i - 1], "strictly increasing");
}

/* ut_fgets_full: full-line-or-skip contract for config parsing */
static void check_fgets_full(void)
{
    char b[6]; /* room for 5 chars + NUL */
    int r;

    /* mixed battery (each scenario gets its own file: a w+ stream
     * needs fseek between reading and writing) */
    FILE *f = tmpfile();
    CHECK(f != NULL, "fgets_full tmpfile");
    if (f) {
        fputs("ab\nabcd\nabcdef\nef\n", f);
        rewind(f);
        r = ut_fgets_full(b, sizeof b, f);
        CHECK(r == 1 && !strcmp(b, "ab\n"), "fgets_full short line");
        r = ut_fgets_full(b, sizeof b, f);
        CHECK(r == 1 && !strcmp(b, "abcd\n"), "fgets_full exact fit with nl");
        r = ut_fgets_full(b, sizeof b, f);
        CHECK(r == -1, "fgets_full overlong rejected");
        r = ut_fgets_full(b, sizeof b, f);
        CHECK(r == 1 && !strcmp(b, "ef\n"), "fgets_full resync after overlong");
        CHECK(ut_fgets_full(b, sizeof b, f) == 0, "fgets_full eof");
        fclose(f);
    }

    f = tmpfile(); /* final line without newline, exact fit */
    CHECK(f != NULL, "fgets_full tmpfile 2");
    if (f) {
        fputs("abcde", f);
        rewind(f);
        r = ut_fgets_full(b, sizeof b, f);
        CHECK(r == 1 && !strcmp(b, "abcde"), "fgets_full exact final fit");
        fclose(f);
    }

    f = tmpfile(); /* final line overlong, no trailing newline */
    CHECK(f != NULL, "fgets_full tmpfile 3");
    if (f) {
        fputs("abcdef", f);
        rewind(f);
        CHECK(ut_fgets_full(b, sizeof b, f) == -1, "fgets_full final overlong");
        CHECK(ut_fgets_full(b, sizeof b, f) == 0, "fgets_full eof after drain");
        fclose(f);
    }
}

static void check_settings_roundtrip(void)
{
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    fan_from_csv(&hw.fan_cpu, "40,60,80", "80,140,220");
    fan_from_csv(&hw.fan_gpu, "45,75", "60,200");
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = false;
    hw.cpu_mhz_limit = 4500;
    g_prefs.startup_view = 4; /* Telemetry */
    CHECK(settings_save(&hw) == 0, "settings save");

    g_prefs.startup_view = 0;
    hw_state_t loaded;
    memset(&loaded, 0, sizeof(loaded));
    fan_default(&loaded.fan_cpu);
    CHECK(settings_load(&loaded) == 0, "settings load");
    CHECK(g_prefs.startup_view == 4, "startup_view roundtrip");
    g_prefs.startup_view = 0;
    CHECK(loaded.fan_cpu.n == 3, "fan cpu n");
    CHECK(loaded.fan_cpu.temp_c[0] == 40, "fan cpu t0");
    CHECK(loaded.fan_cpu.pwm[2] == 220, "fan cpu p2");
    CHECK(loaded.fan_gpu.n == 2, "fan gpu n");
    CHECK(loaded.fan_gpu.pwm[1] == 200, "fan gpu p1");
    CHECK(loaded.fan_cpu_on, "fan cpu flag");
    CHECK(!loaded.fan_gpu_on, "fan gpu flag");
    CHECK(loaded.cpu_mhz_limit == 4500, "cpu limit");

    /* an overlong line is skipped whole; keys after it still load
     * (a silently cut value would read as a valid-but-wrong setting) */
    {
        char spath[500];
        settings_file(spath, sizeof(spath));
        FILE *g = fopen(spath, "a");
        CHECK(g != NULL, "settings append open");
        if (g) {
            fprintf(g, "junk = %0300d\n", 1);
            fputs("theme = 2\n", g);
            fclose(g);
        }
        CHECK(settings_load(&loaded) == 0, "settings load with junk line");
        CHECK(g_prefs.theme == 2, "key after overlong line loads");
    }
}

static void check_modes(void)
{
    mode_def_t modes[MODES_MAX];
    int n = modes_load(modes, MODES_MAX);
    CHECK(n >= 5, "default modes seeded");
    int t = mode_find(modes, n, "turbo");
    CHECK(t >= 0, "turbo exists");
    CHECK(strstr(modes[t].steps, "profile performance") != NULL, "turbo steps");

    /* modes.ini section-header safety: a name carrying the section
     * delimiters or a newline cannot round-trip (the parser cuts at
     * the first ']' / reads lines whole) */
    CHECK(mode_name_ok("turbo"), "plain name ok");
    CHECK(mode_name_ok("my-mode_2.x"), "dotted name ok");
    CHECK(!mode_name_ok(""), "empty name rejected");
    CHECK(!mode_name_ok("a]b"), "']' name rejected");
    CHECK(!mode_name_ok("a[b"), "'[' name rejected");
    CHECK(!mode_name_ok("a\nb"), "newline name rejected");

    /* steps share the round-trip rule: a newline would inject fresh
     * modes.ini lines on save ([bogus] sections, rewritten keys) */
    CHECK(mode_steps_ok("profile performance, fan stock"), "plain steps ok");
    CHECK(mode_steps_ok(""), "empty steps ok");
    CHECK(!mode_steps_ok("hz 60\n[hijack]\nsteps = profile quiet"),
          "newline steps rejected");
    CHECK(!mode_steps_ok("hz 60\r\n"), "CR steps rejected");

    /* persist roundtrip */
    snprintf(modes[0].name, MODE_NAME_MAX, "zz-test");
    snprintf(modes[0].steps, MODE_STEPS_MAX, "profile quiet, fan stock");
    CHECK(modes_save(modes, n) == 0, "modes save");
    mode_def_t again[MODES_MAX];
    int n2 = modes_load(again, MODES_MAX);
    CHECK(n2 == n, "modes count stable");
    int z = mode_find(again, n2, "zz-test");
    CHECK(z >= 0, "edited mode persists");
    CHECK(!strcmp(again[z].steps, "profile quiet, fan stock"), "edited steps persist");

    /* an overlong steps line is skipped whole: its section never
     * materializes, later sections still load */
    {
        char mpath[500];
        modes_path(mpath, sizeof(mpath));
        FILE *g = fopen(mpath, "a");
        CHECK(g != NULL, "modes append open");
        if (g) {
            fprintf(g, "\n[zz-long]\nsteps = hz %0600d\n", 6);
            fputs("[zz-ok]\nsteps = hz 60\n", g);
            fclose(g);
        }
        mode_def_t m3[MODES_MAX];
        int n3 = modes_load(m3, MODES_MAX);
        int ok = mode_find(m3, n3, "zz-ok");
        CHECK(ok >= 0 && !strcmp(m3[ok].steps, "hz 60"),
              "section after overlong line loads");
        CHECK(mode_find(m3, n3, "zz-long") < 0,
              "overlong-steps section dropped");
    }
}

static void check_profiles(void)
{
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    snprintf(hw.model, sizeof(hw.model), "test");
    hw.profile = HW_PERFORMANCE;
    hw.bat_limit = 80;
    fan_from_csv(&hw.fan_cpu, "40,70", "90,200");

    CHECK(profile_export("test-round", &hw) == 0, "export");

    char list[MAX_PROFILES][PROFILE_NAME_MAX];
    int n = profile_list(list, MAX_PROFILES);
    bool seen = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], "test-round"))
            seen = true;
    CHECK(seen, "exported file listed");

    char sum[128];
    CHECK(profile_summary("test-round", sum, sizeof(sum)) == 0, "summary");
    CHECK(strstr(sum, "Performance") != NULL, "summary has profile");

    CHECK(profile_delete("test-round") == 0, "delete");
    CHECK(profile_delete("test-round") != 0, "double delete fails");

    /* import roundtrip from a hand-written file (harmless keys only —
     * curves + flags are handled specially, cmd_run is never called):
     * the '=' split leaves the fan side in the KEY, the old parser
     * never matched it and snapshot curves silently never applied */
    {
        char tmp2[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmp2) != NULL, "roundtrip mkdtemp");
        setenv("CTRON_CONFIG", tmp2, 1);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmp2);
        CHECK(ut_mkdir_p(pdir) == 0, "roundtrip mkdir");
        char pth[460];
        snprintf(pth, sizeof(pth), "%s/rt.ctr", pdir);
        FILE *g = fopen(pth, "w");
        CHECK(g != NULL, "roundtrip open");
        if (g) {
            fputs("# ctron snapshot\n"
                  "[perf]\n"
                  "[power]\n"
                  "fan_cpu = 1\n"
                  "fan_gpu = 1\n"
                  "fan-curve cpu = 40,70 90,200\n"
                  "fan-curve gpu = 45,75 60,220\n"
                  "[light]\n", g);
            fclose(g);
        }
        fan_curve_t keep = hw.fan_cpu;
        fan_default(&hw.fan_cpu);
        fan_default(&hw.fan_gpu);
        hw.fan_cpu_on = hw.fan_gpu_on = false;
        char err2[128];
        CHECK(profile_import("rt", &hw, err2, sizeof(err2)) == 0, "import");
        CHECK(hw.fan_cpu.n == 2 && hw.fan_cpu.temp_c[0] == 40 &&
                  hw.fan_cpu.pwm[1] == 200, "cpu curve restored from file");
        CHECK(hw.fan_gpu.n == 2 && hw.fan_gpu.temp_c[1] == 75 &&
                  hw.fan_gpu.pwm[1] == 220, "gpu curve restored");
        CHECK(hw.fan_cpu_on && hw.fan_gpu_on, "fan flags restored");
        CHECK(hw.fan_staged, "import stages curves for the write");
        hw.fan_cpu = keep;
        unlink(pth);
        rmdir(pdir);
        rmdir(tmp2);
    }

    /* per-core freq limits: export writes "freq = core <id> <mhz>",
     * profile_meta_parse must keep the aggregate m.freq intact (not
     * overwrite it with atoi("core ...") == 0), and profile_import must
     * actually dispatch both new "freq = core ..." and legacy
     * "freq core ..." lines instead of silently dropping them */
    {
        char tmpc[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmpc) != NULL, "percore mkdtemp");
        setenv("CTRON_CONFIG", tmpc, 1);

        hw_state_t phw;
        memset(&phw, 0, sizeof(phw));
        snprintf(phw.model, sizeof(phw.model), "test");
        phw.profile = HW_PERFORMANCE;
        phw.cpu_n = 2;
        phw.cpu_ids[0] = 0;
        phw.cpu_ids[1] = 4;
        phw.cpu_mhz_limit = 5386;
        phw.cpu_mhz_core[0] = 5386;
        phw.cpu_mhz_core[4] = 2400;
        fan_default(&phw.fan_cpu);
        fan_default(&phw.fan_gpu);

        CHECK(profile_export("percore", &phw) == 0, "percore export");
        char pth[460], body[2048] = {0};
        snprintf(pth, sizeof(pth), "%s/profiles/percore.ctr", tmpc);
        CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0, "percore read");
        CHECK(strstr(body, "freq = 5386\n") != NULL, "percore has aggregate");
        CHECK(strstr(body, "freq = core 4 2400\n") != NULL,
              "percore exports '=' syntax");

        profile_meta_t pm;
        CHECK(profile_meta_parse("percore", &pm) == 0 && pm.freq == 5386,
              "percore meta preserves aggregate freq (not 0)");
        char msum[128], fsum[128];
        profile_meta_summary(&pm, msum, sizeof(msum));
        CHECK(profile_summary("percore", fsum, sizeof(fsum)) == 0 &&
                  strcmp(msum, fsum) == 0,
              "profile_meta_summary matches profile_summary");

        /* import dispatch check: cpu 999 is not present in phw, so cmd_run
         * rejects it before touching sysfs — proving both formats dispatch
         * rather than being silently skipped */
        char pnew[460], pleg[460], ierr[128];
        snprintf(pnew, sizeof(pnew), "%s/profiles/pc-new.ctr", tmpc);
        snprintf(pleg, sizeof(pleg), "%s/profiles/pc-leg.ctr", tmpc);
        CHECK(ut_write_file(pnew, "[perf]\nfreq = core 999 2400\n") == 0,
              "write new percore ctr");
        CHECK(ut_write_file(pleg, "[perf]\nfreq core 999 2400\n") == 0,
              "write legacy percore ctr");
        CHECK(profile_import("pc-new", &phw, ierr, sizeof(ierr)) != 0,
              "import dispatches freq = core");
        CHECK(profile_import("pc-leg", &phw, ierr, sizeof(ierr)) != 0,
              "import dispatches legacy freq core");

        unlink(pth);
        unlink(pnew);
        unlink(pleg);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmpc);
        rmdir(pdir);
        rmdir(tmpc);
    }

    /* oversized .ctr must not smash the stack through set_note's
     * offset arithmetic (ASan-proven 2026-10-28); since 2026-11-17 the
     * rewrite REFUSES instead of shortening: the file stays
     * byte-identical and the note is simply not set */
    {
        char tmp3[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmp3) != NULL, "note mkdtemp");
        setenv("CTRON_CONFIG", tmp3, 1);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmp3);
        CHECK(ut_mkdir_p(pdir) == 0, "note mkdir");
        char pth[460];
        snprintf(pth, sizeof(pth), "%s/notebig.ctr", pdir);
        FILE *g = fopen(pth, "w");
        CHECK(g != NULL, "note open");
        if (g) {
            fputs("# ctron snapshot\n[perf]\n", g);
            for (int i = 0; i < 24; i++)
                fprintf(g, "# pad %04d %0500d\n", i, i); /* ~12 KB */
            fputs("profile = performance\n", g);
            fclose(g);
        }
        long orig_sz = -1;
        struct stat st;
        CHECK(stat(pth, &st) == 0, "note stat");
        orig_sz = st.st_size;
        CHECK(profile_set_note("notebig", "regression") == -1,
              "set_note refuses oversized profile");
        CHECK(stat(pth, &st) == 0 && st.st_size == orig_sz,
              "refused rewrite leaves file byte-identical");
        profile_meta_t m;
        CHECK(profile_meta_parse("notebig", &m) == 0,
              "oversized profile still parseable");
        CHECK(m.note[0] == '\0', "note not set on refuse");

        /* a >511-byte line cannot round-trip either: same refusal */
        g = fopen(pth, "w");
        CHECK(g != NULL, "note reopen");
        if (g) {
            fputs("# ctron snapshot\nprofile = performance\n", g);
            fprintf(g, "pad = %0600d\n", 7);
            fclose(g);
        }
        CHECK(profile_set_note("notebig", "x") == -1,
              "set_note refuses overlong line");

        /* a small profile round-trips normally */
        g = fopen(pth, "w");
        CHECK(g != NULL, "note reopen 2");
        if (g) {
            fputs("# ctron snapshot\n# saved: 2026-11-17 10:00\n"
                  "profile = performance\n", g);
            fclose(g);
        }
        CHECK(profile_set_note("notebig", "hello") == 0, "set_note small ok");
        CHECK(profile_meta_parse("notebig", &m) == 0, "small parse");
        CHECK(!strcmp(m.note, "hello"), "small note round-trip");
        CHECK(profile_set_note("notebig", "") == 0, "note cleared ok");
        CHECK(profile_meta_parse("notebig", &m) == 0, "small parse 2");
        CHECK(m.note[0] == '\0', "note cleared");
        unlink(pth);
        rmdir(pdir);
        rmdir(tmp3);
    }
}

/* D2 hostile-config battery: every malformed shape must parse, clamp
 * or skip — never crash, never hang. Completion of this function is
 * itself part of the proof. */
static void check_hostile_config(void)
{
    const char *old_cfg = getenv("CTRON_CONFIG");
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "hostile mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);
    ut_mkdir_p(tmp);

    /* --- settings.ini hostile shapes --- */
    {
        char sp[500];
        settings_file(sp, sizeof sp);
        FILE *g = fopen(sp, "w");
        CHECK(g != NULL, "hostile settings open");
        if (g) {
            fputs("poll_ms = -50\r\n"            /* negative -> clamp 100 */
                  "theme = 99\n"                 /* over range -> clamp 4 */
                  "theme = abc\n"                /* garbage -> 0 (valid)   */
                  "left_pct = 30\n"
                  "left_pct = 40\n"              /* duplicate: last wins   */
                  "noequals\n"                   /* no '=': skipped        */
                  "=reversed\n"                  /* empty key: skipped     */
                  "novalue=\n"                   /* empty value -> atoi 0  */
                  "poll_ms = 5 abc\n",           /* trailing junk -> clamp */
                  g);
            fclose(g);
        }
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        CHECK(settings_load(&hw) == 0, "hostile settings load");
        CHECK(g_prefs.poll_ms == 100, "negative poll_ms clamped");
        CHECK(g_prefs.theme <= 4, "theme over-range clamped");
        CHECK(g_prefs.left_pct == 40, "duplicate key last wins");
        CHECK(g_prefs.poll_ms >= 100 && g_prefs.poll_ms <= 2000,
              "junk-tail value clamped in range");
        unlink(sp);
    }

    /* --- modes.ini hostile shapes --- */
    {
        char mp[500];
        modes_path(mp, sizeof mp);
        FILE *g = fopen(mp, "w");
        CHECK(g != NULL, "hostile modes open");
        if (g) {
            fputs("steps = hz 60\n"          /* sectionless: ignored */
                  "[unterminated\nsteps = hz 60\n" /* no ']': ignored */
                  "[dup]\nsteps = hz 60\n"
                  "[dup]\nsteps = hz 90\n"   /* fill-the-found: 90 wins */
                  "[]\nsteps = hz 1\n"       /* empty name: harmless */
                  "[ok]\nsteps =\n",         /* empty steps: valid */
                  g);
            fclose(g);
        }
        mode_def_t m[MODES_MAX];
        int n = modes_load(m, MODES_MAX);
        CHECK(n >= 1, "hostile modes load");
        int d = mode_find(m, n, "dup");
        CHECK(d >= 0 && !strcmp(m[d].steps, "hz 90"),
              "duplicate section filled, later steps win");
        CHECK(mode_find(m, n, "ok") >= 0, "empty steps section loads");
        int orphan = -1;
        for (int i = 0; i < n; i++)
            if (!strcmp(m[i].steps, "hz 60"))
                orphan = i;
        CHECK(orphan < 0, "sectionless/unterminated steps dropped");
        unlink(mp);
    }

    /* --- .ctr hostile shapes (meta parse only, nothing executes) --- */
    {
        char pdir[400], pth[460];
        snprintf(pdir, sizeof pdir, "%s/profiles", tmp);
        CHECK(ut_mkdir_p(pdir) == 0, "hostile profile mkdir");
        snprintf(pth, sizeof pth, "%s/hostile.ctr", pdir);
        FILE *g = fopen(pth, "w");
        CHECK(g != NULL, "hostile ctr open");
        if (g) {
            fprintf(g, "# ctron snapshot\n# saved:\n# note: %0100d\n",
                    7); /* empty saved, 100-char note */
            fputs("garbage without equals\n"
                  "freq core 0 5386\n"          /* skipped by meta */
                  "fan-curve cpu = 1,2,3,4,5,6,7,8,9,10 1,2\n"
                  "fan-curve nonsense = x y z\n"
                  "profile = nonsense\n",
                  g);
            fclose(g);
        }
        profile_meta_t mt;
        CHECK(profile_meta_parse("hostile", &mt) == 0, "hostile ctr parse");
        CHECK(mt.note[0] == '0', "long note kept (truncated to field)");
        CHECK(mt.saved[0] == '\0', "empty saved stays empty");
        CHECK(mt.fan_cpu_on == -1 || mt.fan_cpu_on == 1,
              "fan flag from hostile curve stays in range");
        unlink(pth);
        rmdir(pdir);
    }

    /* --- fan curve hostile input (pure model) --- */
    {
        fan_curve_t fc;
        CHECK(fan_from_csv(&fc, "abc", "def") == -1, "non-numeric curve");
        CHECK(fan_from_csv(&fc, "", "") == -1, "empty curve");
        CHECK(fan_from_csv(&fc, "40,60,80", "80") == 1,
              "mismatched counts take the min");
        CHECK(fan_from_csv(&fc, "-40,-60", "-5,600") == 2,
              "out-of-range points clamp");
        CHECK(fc.temp_c[0] >= 0 && fc.pwm[1] <= 255,
              "clamped curve in range");
        int t[4];
        CHECK(ut_parse_ints("5,,7,,9x", t, 4) >= 1,
              "degenerate int list parses partially");
    }

    /* --- mode_apply hostile steps (guards fire before any write) --- */
    {
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        char err[128];
        CHECK(mode_apply(&hw, "nosuch-key 5", err, sizeof err) != 0,
              "unknown step key rejected");
        CHECK(mode_apply(&hw, "hz abc", err, sizeof err) != 0,
              "garbage hz value rejected");
        CHECK(mode_apply(&hw, "hz 5", err, sizeof err) != 0,
              "out-of-range hz rejected");
    }

    if (old_cfg)
        setenv("CTRON_CONFIG", old_cfg, 1);
    else
        unsetenv("CTRON_CONFIG");
    rmdir(tmp);
}

/* J1 atomic writes: commit replaces the target; a never-committed
 * begin leaves the target and cleans the temp */
static void check_atomic_write(void)
{
    char tmpd[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmpd) != NULL, "atomic mkdtemp");
    char pth[300], tmp[320];
    snprintf(pth, sizeof pth, "%s/cfg.ini", tmpd);

    FILE *g = fopen(pth, "w");
    CHECK(g != NULL, "atomic seed open");
    if (g) {
        fputs("old = 1\n", g);
        fclose(g);
    }

    /* commit path: full write lands atomically */
    FILE *f = ut_atomic_begin(pth, tmp, sizeof tmp);
    CHECK(f != NULL, "atomic begin");
    if (f) {
        fputs("new = 2\n", f);
        CHECK(ut_atomic_commit(f, tmp, pth) == 0, "atomic commit");
    }
    char buf[64] = {0};
    CHECK(ut_read_file(pth, buf, sizeof buf) == 0 &&
              !strcmp(buf, "new = 2"),
          "atomic commit replaced content");

    /* abandoned write: target keeps the committed content; the temp
     * lingers exactly as a real crash would leave it — the NEXT begin
     * must replace it, never append (unlink-first before O_EXCL) */
    f = ut_atomic_begin(pth, tmp, sizeof tmp);
    CHECK(f != NULL, "atomic begin 2");
    if (f) {
        fputs("half-written garbage", f);
        fclose(f); /* no commit — simulates a crash mid-write */
    }
    CHECK(ut_read_file(pth, buf, sizeof buf) == 0 &&
              !strcmp(buf, "new = 2"),
          "abandoned write leaves old content");
    CHECK(ut_path_exists(tmp) == true, "abandoned temp lingers like a crash");
    /* the next begin replaces a stale temp instead of appending */
    f = ut_atomic_begin(pth, tmp, sizeof tmp);
    CHECK(f != NULL, "atomic begin over stale temp");
    if (f) {
        fputs("again = 3\n", f);
        CHECK(ut_atomic_commit(f, tmp, pth) == 0, "commit after stale");
    }
    CHECK(ut_path_exists(tmp) == false, "commit renamed the temp away");
    CHECK(ut_read_file(pth, buf, sizeof buf) == 0 &&
              !strcmp(buf, "again = 3"),
          "recovery write lands");

    unlink(pth);
    rmdir(tmpd);
}

/* kscreen-doctor output parser, offline. */
extern int disp_kde_test_parse(const char *text, char *name, size_t nn,
                               int *hz_cur, int *hz_out, int hz_max);

static void check_kde_parser(void)
{
    /* shaped like real kscreen-doctor -o output (ANSI already stripped) */
    const char *sample =
        "Output: 1 eDP-2 38c0a9e2-cc2a-4185\n"
        "\tenabled\n"
        "\tconnected\n"
        "Modes:  1:2560x1600@165.00*!  2:2560x1600@60.00  3:1920x1200@59.88  4:640x480@60.00 \n"
        "Geometry: 0,0 1707x1067\n";

    char name[64] = {0};
    int hz[16];
    int rc = disp_kde_test_parse(sample, name, sizeof(name), NULL, hz, 16);
    /* 165.00*, 60.00, 59.88, 60.00 -> 59.88 rounds to 60 and dedups */
    CHECK(rc == 2, "kde modes dedup+round");
    CHECK(!strcmp(name, "eDP-2"), "kde name");
    CHECK(hz[0] == 60, "kde sorted[0]");
    CHECK(hz[rc - 1] == 165, "kde sorted[last]");

    int cur = -1;
    disp_kde_test_parse(sample, name, sizeof(name), &cur, hz, 16);
    CHECK(cur == 165, "kde current hz (marked with *)");

    /* multi-monitor listing: an external HDMI output comes FIRST — the
     * panel (eDP*) must be chosen and only ITS modes parsed */
    const char *multi =
        "Output: 1 HDMI-A-1 1111-2222\n"
        "\tenabled\n"
        "\tconnected\n"
        "Modes:  1:1920x1080@60.00*  2:1920x1080@120.00 \n"
        "Geometry: 1920,0 1920x1080\n"
        "Output: 2 eDP-1 3333-4444\n"
        "\tenabled\n"
        "\tconnected\n"
        "Modes:  1:2560x1600@165.00*!  2:2560x1600@60.00 \n"
        "Geometry: 0,0 2560x1600\n";
    rc = disp_kde_test_parse(multi, name, sizeof(name), &cur, hz, 16);
    CHECK(!strcmp(name, "eDP-1"), "kde multi: panel picked over first HDMI");
    CHECK(rc == 2 && hz[0] == 60 && hz[1] == 165, "kde multi: panel modes only");
    CHECK(cur == 165, "kde multi: current from panel block");
}

static void check_hypr_parser(void)
{
    extern int disp_hypr_test_parse(const char *json, int *hz_out, int hz_max);

    /* two monitors, external listed FIRST and NOT focused: the focused
     * panel's availableModes must win */
    const char *two =
        "[{ \"name\":\"HDMI-A-1\", \"width\":1920, \"height\":1080, "
        "\"refreshRate\":60.00, \"x\":1920, \"y\":0, \"scale\":1.00, "
        "\"focused\":false, "
        "\"availableModes\":[\"1920x1080@60.00Hz\",\"1920x1080@120.00Hz\"] }, "
        "{ \"name\":\"eDP-1\", \"width\":1920, \"height\":1080, "
        "\"refreshRate\":144.06, \"x\":0, \"y\":0, \"scale\":1.00, "
        "\"focused\":true, "
        "\"availableModes\":[\"1920x1080@60.06Hz\",\"1920x1080@144.06Hz\"] }]";
    int hz[16];
    int rc = disp_hypr_test_parse(two, hz, 16);
    CHECK(rc == 2 && hz[0] == 60 && hz[1] == 144,
          "hypr multi: focused monitor's modes only");

    /* no focused flag anywhere -> first monitor (HDMI) is the fallback */
    const char *nofocus =
        "[{ \"name\":\"HDMI-A-1\", \"width\":1920, \"height\":1080, "
        "\"refreshRate\":60.00, \"availableModes\":[\"1920x1080@60.00Hz\"] }, "
        "{ \"name\":\"eDP-1\", \"width\":1920, \"height\":1080, "
        "\"refreshRate\":144.00, \"availableModes\":[\"1920x1080@144.00Hz\"] }]";
    rc = disp_hypr_test_parse(nofocus, hz, 16);
    CHECK(rc == 1 && hz[0] == 60, "hypr no-focus: first monitor fallback");

    rc = disp_hypr_test_parse("[]", hz, 16);
    CHECK(rc == -1, "hypr empty array honest failure");
}

static void check_power_fmt(void)
{
    char b[32];
    hw_fmt_power(b, sizeof(b), false, 0);
    CHECK(!strcmp(b, "--"), "power unknown");
    hw_fmt_power(b, sizeof(b), true, 31558);
    CHECK(!strcmp(b, "dis 31.6W"), "discharge watts");
    hw_fmt_power(b, sizeof(b), true, -12040);
    CHECK(!strcmp(b, "chg 12.0W"), "charge watts");
    hw_fmt_power(b, sizeof(b), true, 40);
    CHECK(!strcmp(b, "0.0W"), "idle watts");
}

static void check_cpu_list_parse(void)
{
    int ids[64];

    int n = hw_cpu_list_parse("0-31", ids, 64);
    CHECK(n == 32, "single range count");
    CHECK(ids[0] == 0 && ids[31] == 31, "single range bounds");

    n = hw_cpu_list_parse("0-15,32-47", ids, 64);
    CHECK(n == 32, "comma list count");
    CHECK(ids[15] == 15 && ids[16] == 32 && ids[31] == 47, "comma list ids");

    n = hw_cpu_list_parse("4", ids, 64);
    CHECK(n == 1 && ids[0] == 4, "single id");

    n = hw_cpu_list_parse("", ids, 64);
    CHECK(n == 0, "empty list");

    n = hw_cpu_list_parse("garbage", ids, 64);
    CHECK(n == 0, "garbage list");
}

static void check_topology_group(void){
    int cc[8], cs[8], cg[8], ccd_n;
    bool odd;
    int n;

    /* SMT pairs across two L3 domains (the FA608PP shape, shrunk) */
    {
        int ids[] = {0, 1, 2, 3};
        const char *sib[] = {"0,2", "1,3", "0,2", "1,3"};
        const char *l3[] = {"0,2", "1,3", "0,2", "1,3"};
        n = hw_topology_group(ids, sib, l3, 4, cc, cs, cg, &ccd_n, &odd);
        CHECK(!odd, "topo smt ok");
        CHECK(n == 2, "topo smt core count");
        CHECK(cc[0] == 0 && cs[0] == 2, "topo core0 pair");
        CHECK(cc[1] == 1 && cs[1] == 3, "topo core1 pair");
        CHECK(cg[0] != cg[1], "topo two ccds");
        CHECK(ccd_n == 2, "topo ccd count");
    }

    /* SMT off: every cpu its own core, single cluster */
    {
        int ids[] = {0, 1, 2};
        const char *sib[] = {"0", "1", "2"};
        const char *l3[] = {"0-2", "0-2", "0-2"};
        n = hw_topology_group(ids, sib, l3, 3, cc, cs, cg, &ccd_n, &odd);
        CHECK(!odd && n == 3, "topo smt-off count");
        CHECK(cs[0] == -1 && cs[2] == -1, "topo smt-off no sib");
        CHECK(ccd_n == 1, "topo smt-off one ccd");
    }

    /* no L3 info at all -> single group */
    {
        int ids[] = {0, 1};
        const char *sib[] = {"0,1", "0,1"};
        const char *l3[] = {NULL, NULL};
        n = hw_topology_group(ids, sib, l3, 2, cc, cs, cg, &ccd_n, &odd);
        CHECK(!odd && n == 1 && ccd_n == 1, "topo no-l3");
    }

    /* offline sibling: the pair lists 16, but 16 is not present */
    {
        int ids[] = {0};
        const char *sib[] = {"0,16"};
        const char *l3[] = {"0"};
        n = hw_topology_group(ids, sib, l3, 1, cc, cs, cg, &ccd_n, &odd);
        CHECK(!odd && n == 1 && cs[0] == -1, "topo offline sib");
    }

    /* more than two present threads per core -> odd fallback */
    {
        int ids[] = {0, 1, 2};
        const char *sib[] = {"0-2", "0-2", "0-2"};
        const char *l3[] = {"0-2", "0-2", "0-2"};
        n = hw_topology_group(ids, sib, l3, 3, cc, cs, cg, &ccd_n, &odd);
        CHECK(odd && n == 0, "topo odd >2 threads");
    }
}

static void check_model_sanitize(void)
{
    char m[64];

    hw_sanitize_model("ASUS TUF Gaming A16 FA608PP_FA608PP", m, sizeof(m));
    CHECK(!strcmp(m, "ASUS TUF Gaming A16 FA608PP"), "model dedupe space-bound");

    hw_sanitize_model("GA402X_GA402X", m, sizeof(m));
    CHECK(!strcmp(m, "GA402X"), "model dedupe whole-string");

    hw_sanitize_model("TUF_A16_A16", m, sizeof(m));
    CHECK(!strcmp(m, "TUF_A16"), "model dedupe underscore-bound");

    hw_sanitize_model("FA507NVR", m, sizeof(m));
    CHECK(!strcmp(m, "FA507NVR"), "model no underscore unchanged");

    hw_sanitize_model("Zenbook_Duo", m, sizeof(m));
    CHECK(!strcmp(m, "Zenbook_Duo"), "model distinct tokens unchanged");

    hw_sanitize_model("14X_14XV", m, sizeof(m));
    CHECK(!strcmp(m, "14X_14XV"), "model longer suffix unchanged");

    hw_sanitize_model("AB14X_14X", m, sizeof(m));
    CHECK(!strcmp(m, "AB14X_14X"), "model mid-word repeat unchanged");

    hw_sanitize_model("", m, sizeof(m));
    CHECK(!m[0], "model empty stays empty");
}

static void check_ppt_order(void)
{
    /* staging SPL above the others pulls the chain up, like the write */
    int spl = 80, sppt = 60, fppt = 60;
    ctrl_ppt_order(&spl, &sppt, &fppt, 15, 90, 35, 120, 35, 120);
    CHECK(spl == 80 && sppt == 80 && fppt == 80, "order pulls up");

    /* out-of-window values clamp to the firmware limits */
    spl = 5; sppt = 60; fppt = 200;
    ctrl_ppt_order(&spl, &sppt, &fppt, 15, 90, 35, 120, 35, 120);
    CHECK(spl == 15 && sppt == 60 && fppt == 120, "clamp to limits");

    /* clamping happens before ordering: the chain stays sorted */
    spl = 45; sppt = 30; fppt = 20;
    ctrl_ppt_order(&spl, &sppt, &fppt, 15, 90, 35, 120, 35, 120);
    CHECK(spl == 45 && sppt == 45 && fppt == 45, "clamp then order");

    /* an ordered triple inside the windows passes untouched */
    spl = 45; sppt = 55; fppt = 55;
    ctrl_ppt_order(&spl, &sppt, &fppt, 15, 90, 35, 120, 35, 120);
    CHECK(spl == 45 && sppt == 55 && fppt == 55, "ordered stays");
}

static void check_asusd_enforced(void)
{
    hw_state_t hw = {0};

    /* AC source: what asusd enforces there is what comes back */
    hw.ac_online = true;
    hw.asusd_ac = HW_PERFORMANCE;
    hw.asusd_bat = -1;
    CHECK(hw_asusd_enforced(&hw) == HW_PERFORMANCE, "asusd enforced on AC");

    /* battery source picks the battery branch */
    hw.ac_online = false;
    hw.asusd_bat = HW_QUIET;
    CHECK(hw_asusd_enforced(&hw) == HW_QUIET, "asusd enforced on battery");

    /* takeover off (-1) or unknown (-2) on the current source -> none */
    hw.asusd_bat = -1;
    CHECK(hw_asusd_enforced(&hw) == -1, "asusd off -> none");
    hw.asusd_bat = -2;
    CHECK(hw_asusd_enforced(&hw) == -1, "asusd unknown -> none");

    /* off on the current source but armed on the other -> still none:
     * only the live power source's takeover can revert you */
    hw.asusd_ac = HW_PERFORMANCE;
    CHECK(hw_asusd_enforced(&hw) == -1, "other source armed -> none");

    /* conflict rule: enforced profile differing from the live one */
    hw.ac_online = true;
    hw.profile = HW_QUIET;
    CHECK(hw_asusd_enforced(&hw) == HW_PERFORMANCE, "conflict visible");
}

static void check_asusd_ron_parse(void)
{
    int ac = 9, bat = 9;

    /* both takeovers armed with their profiles */
    hw_asusd_ron_parse(
        "(\n"
        "    change_platform_profile_on_ac: true,\n"
        "    change_platform_profile_on_battery: true,\n"
        "    platform_profile_on_ac: Performance,\n"
        "    platform_profile_on_battery: Quiet,\n"
        ")\n", &ac, &bat);
    CHECK(ac == HW_PERFORMANCE, "ron ac armed");
    CHECK(bat == HW_QUIET, "ron bat armed");

    /* AC off, battery armed — off means -1, not unknown */
    hw_asusd_ron_parse(
        "(\n"
        "    change_platform_profile_on_ac: false,\n"
        "    change_platform_profile_on_battery: true,\n"
        "    platform_profile_on_battery: Balanced,\n"
        ")\n", &ac, &bat);
    CHECK(ac == -1, "ron ac off");
    CHECK(bat == HW_BALANCED, "ron bat armed 2");

    /* no takeover keys at all: both off */
    hw_asusd_ron_parse("(\n    charge_control_end_threshold: 70,\n)\n", &ac, &bat);
    CHECK(ac == -1 && bat == -1, "ron no keys -> off");

    /* armed but the profile name is unreadable: unknown, not off */
    hw_asusd_ron_parse(
        "(\n"
        "    change_platform_profile_on_ac: true,\n"
        "    platform_profile_on_ac: Whatever,\n"
        ")\n", &ac, &bat);
    CHECK(ac == -2, "ron unknown profile");

    /* NULL body: off, no crash */
    hw_asusd_ron_parse(NULL, &ac, &bat);
    CHECK(ac == -1 && bat == -1, "ron null body");

    /* D7 hostile shapes: armed but the profile key is MISSING entirely
     * -> unknown (-2), never silently "off" */
    hw_asusd_ron_parse(
        "(\n    change_platform_profile_on_ac: true,\n)\n", &ac, &bat);
    CHECK(ac == -2, "ron armed without profile key -> unknown");

    /* empty and non-ron garbage: both off, no crash */
    hw_asusd_ron_parse("", &ac, &bat);
    CHECK(ac == -1 && bat == -1, "ron empty body");
    hw_asusd_ron_parse("ENOENT: no such file\ncore dumped\n", &ac, &bat);
    CHECK(ac == -1 && bat == -1, "ron garbage body");

    /* type drift: bool written as a number reads as off (the safe
     * side — the profile key below is then ignored) */
    hw_asusd_ron_parse(
        "(\n    change_platform_profile_on_ac: 1,\n"
        "    platform_profile_on_ac: Perfor,\n)\n", &ac, &bat);
    CHECK(ac == -1, "ron bool-as-number reads off");
}

static void check_read_file_all(void)
{
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "read_all mkdtemp");

    char path[300];
    snprintf(path, sizeof(path), "%s/ron.txt", tmp);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "read_all open");
    if (f) {
        fputs("(\n    platform_profile_on_ac: Performance,\n    b: 70,\n)\n", f);
        fclose(f);
    }

    char buf[256];
    CHECK(ut_read_file_all(path, buf, sizeof(buf)) == 0, "read_all ok");
    CHECK(!strcmp(buf, "(\n    platform_profile_on_ac: Performance,\n    b: 70,\n)"),
          "read_all whole body");

    /* single-line file behaves like ut_read_file's trim */
    FILE *g = fopen(path, "w");
    if (g) {
        fputs("hello\n", g);
        fclose(g);
    }
    CHECK(ut_read_file_all(path, buf, sizeof(buf)) == 0, "read_all single");
    CHECK(!strcmp(buf, "hello"), "read_all trimmed");

    /* missing and empty files fail */
    unlink(path);
    CHECK(ut_read_file_all(path, buf, sizeof(buf)) != 0, "read_all missing");
    f = fopen(path, "w");
    if (f)
        fclose(f);
    CHECK(ut_read_file_all(path, buf, sizeof(buf)) != 0, "read_all empty");
    unlink(path);
    rmdir(tmp);
}

static void check_int_parse_clamps(void)
{
    char tmp[] = "/tmp/ctron2-ip-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "intparse mkdtemp");

    char path[300];
    snprintf(path, sizeof(path), "%s/v", tmp);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "intparse open");
    if (f) {
        fputs("99999999999999\n", f);
        fclose(f);
    }
    CHECK(ut_read_int(path) == INT_MAX, "read_int clamps huge to INT_MAX");

    f = fopen(path, "w");
    if (f) {
        fputs("-99999999999999\n", f);
        fclose(f);
    }
    CHECK(ut_read_int(path) == INT_MIN, "read_int clamps huge-neg to INT_MIN");

    f = fopen(path, "w");
    if (f) {
        fputs("2400\n", f);
        fclose(f);
    }
    CHECK(ut_read_int(path) == 2400, "read_int plain value");
    CHECK(ut_read_int("/nonexistent-ctron2-test") == -1, "read_int missing -> -1");

    int out[4] = {0};
    int n = ut_parse_ints("99999999999999,-99999999999999,42", out, 4);
    CHECK(n == 3, "parse_ints count");
    CHECK(out[0] == INT_MAX && out[1] == INT_MIN && out[2] == 42,
          "parse_ints clamps instead of wrapping");

    unlink(path);
    rmdir(tmp);
}

static long count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d)
        return -1;
    long n = 0;
    while (readdir(d))
        n++;
    closedir(d);
    return n;
}

static void check_util_write(void)
{
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "write mkdtemp");

    char path[300];
    snprintf(path, sizeof(path), "%s/w.txt", tmp);
    CHECK(ut_write_file(path, "42") == 0, "write ok");
    char buf[64];
    CHECK(ut_read_file(path, buf, sizeof(buf)) == 0 && !strcmp(buf, "42"),
          "write roundtrip");
    unlink(path);

    /* fopen succeeds on /dev/full but the write fails — exactly the path
     * where the old code short-circuited past fclose and leaked the fd. */
    long fds0 = count_fds();
    for (int i = 0; i < 50; i++)
        ut_write_file("/dev/full", "42");
    long fds1 = count_fds();
    if (fds0 >= 0 && fds1 >= 0)
        CHECK(fds1 - fds0 <= 4, "failed writes leak no fds");

    /* the sudo fallback is a pure argv exec: quotes are no longer
     * rejected pre-exec; unwritable paths must fail cleanly through
     * the real child (no sudo rule for the test runner) */
    snprintf(path, sizeof(path), "%s/nodir/w.txt", tmp);
    CHECK(ut_priv_write(path, "4'2") != 0, "unwritable path fails cleanly");
    CHECK(ut_priv_write("/no'such/dir/w", "42") != 0,
          "quoted path survives the exec path");

    /* argv-fed child plumbing without sudo: a real tee writes verbatim */
    snprintf(path, sizeof(path), "%s/tee.txt", tmp);
    const char *av[] = { "tee", path, NULL };
    CHECK(ut_write_via_argv(av, "V'Q\"") == 0, "argv tee writes");
    CHECK(ut_read_file(path, buf, sizeof(buf)) == 0 &&
              !strcmp(buf, "V'Q\""), "tee roundtrip quotes verbatim");
    unlink(path);

    /* a child that exits before reading must not SIGPIPE the runner */
    const char *av_early[] = { "true", NULL };
    ut_write_via_argv(av_early, "x");
    CHECK(1, "early-exit child does not kill the writer");

    int saved_pref = g_prefs.write_pref;
    char locked[300];
    FILE *f;
    snprintf(locked, sizeof(locked), "%s/locked.txt", tmp);
    f = fopen(locked, "w");
    CHECK(f != NULL, "nosudo file");
    if (f) {
        fputs("old\n", f);
        fclose(f);
    }
    chmod(locked, 0444);
    g_prefs.write_pref = PREF_NO_SUDO;
    CHECK(ut_priv_write(locked, "new") != 0, "no sudo skips tee");
    CHECK(ut_read_file(locked, buf, sizeof(buf)) == 0 && !strcmp(buf, "old"),
          "no sudo left the file alone");
    g_prefs.write_pref = saved_pref;
    chmod(locked, 0644);
    unlink(locked);

    rmdir(tmp);
}

static void check_argv_exec(void)
{
    char buf[64];
    const char *av1[] = { "echo", "hello", "world", NULL };
    CHECK(ut_exec_argv(av1, buf, sizeof(buf)) == 0, "argv echo rc");
    CHECK(!strcmp(buf, "hello world"), "argv echo first line");

    const char *av2[] = { "false", NULL };
    CHECK(ut_exec_argv(av2, buf, sizeof(buf)) != 0, "argv false rc");

    const char *av3[] = { "/no/such/binary", NULL };
    CHECK(ut_exec_argv(av3, buf, sizeof(buf)) == 127, "argv missing 127");

    /* raw mode keeps everything but strips ANSI escapes */
    const char *av4[] = { "printf", "\033[31mhi\033[0m\n", NULL };
    CHECK(ut_exec_argv_raw(av4, buf, sizeof(buf)) == 0, "argv raw rc");
    CHECK(!strcmp(buf, "hi\n"), "argv raw strips ansi");

    /* both mode merges stderr into the capture */
    const char *av5[] = { "sh", "-c", "echo out; echo err >&2", NULL };
    CHECK(ut_exec_argv_both(av5, buf, sizeof(buf)) == 0, "argv both rc");
    CHECK(strstr(buf, "out") && strstr(buf, "err"), "argv both merges stderr");

    /* a child writing far more than the buffer must not die on SIGPIPE
     * (a truncated read would fake rc=141 = failed write) */
    const char *av6[] = { "seq", "1", "100000", NULL };
    char small[32];
    CHECK(ut_exec_argv_raw(av6, small, sizeof(small)) == 0, "argv drain rc");
    CHECK(strlen(small) == sizeof(small) - 1, "argv drain keeps first bytes");
}

static void check_telem(void)
{
    telem_reset();
    CHECK(telem_tick(0) == 1, "telem first tick");
    CHECK(telem_tick(100) == 0, "telem gate holds");
    CHECK(telem_tick(250) == 1, "telem gate opens at 250ms");

    telem_reset();
    CHECK(telem_last(TS_CPU_TEMP) < 0, "telem empty last");
    char sp[64];
    telem_spark(TS_CPU_TEMP, sp, sizeof sp, 8);
    CHECK(!strcmp(sp, "--"), "telem empty spark");

    /* fixed range 0..100: 0 -> lowest block, 50 -> mid, 100 -> full */
    telem_push(TS_CPU_TEMP, 0);
    telem_push(TS_CPU_TEMP, 50);
    telem_push(TS_CPU_TEMP, 100);
    CHECK(telem_last(TS_CPU_TEMP) == 100, "telem last");
    CHECK(telem_count(TS_CPU_TEMP) == 3, "telem count");
    telem_spark(TS_CPU_TEMP, sp, sizeof sp, 3);
    CHECK(!strcmp(sp, "\xE2\x96\x81\xE2\x96\x84\xE2\x96\x88"),
          "telem spark 0/50/100 fixed scale");

    telem_push(TS_CPU_TEMP, 150); /* above the fixed range: clipped */
    telem_spark(TS_CPU_TEMP, sp, sizeof sp, 4);
    CHECK(!strncmp(sp + strlen(sp) - 3, "\xE2\x96\x88", 3),
          "telem spark clips above range");

    telem_push(TS_CPU_TEMP, -1); /* unknown: skipped, ring unchanged */
    CHECK(telem_count(TS_CPU_TEMP) == 4, "telem -1 skipped");

    /* flat AUTO window draws the mid block everywhere */
    telem_reset();
    for (int i = 0; i < 5; i++)
        telem_push(TS_CPU_MHZ, 4200);
    telem_spark(TS_CPU_MHZ, sp, sizeof sp, 5);
    CHECK(!strcmp(sp,
                  "\xE2\x96\x84\xE2\x96\x84\xE2\x96\x84\xE2\x96\x84\xE2\x96\x84"),
          "telem flat auto mid");

    /* wrap: oldest samples drop, window min/max follow */
    telem_reset();
    for (int i = 0; i < TELEM_N + 10; i++)
        telem_push(TS_FAN_CPU, i);
    CHECK(telem_count(TS_FAN_CPU) == TELEM_N, "telem ring caps");
    CHECK(telem_last(TS_FAN_CPU) == TELEM_N + 9, "telem newest after wrap");
    double mn, mx;
    telem_minmax(TS_FAN_CPU, &mn, &mx);
    CHECK(mn == 10 && mx == TELEM_N + 9, "telem window minmax");
    char big[TELEM_N * 3 + 2];
    telem_spark(TS_FAN_CPU, big, sizeof big, TELEM_N);
    CHECK(!strncmp(big, "\xE2\x96\x81", 3) &&
              !strncmp(big + strlen(big) - 3, "\xE2\x96\x88", 3),
          "telem auto endpoints oldest-low newest-high");

    /* telem_at: back-indexed access used by the detail charts */
    telem_reset();
    double av;
    CHECK(!telem_at(TS_CPU_TEMP, 0, &av) && av < 0, "telem_at empty false");
    telem_push(TS_CPU_TEMP, 10);
    telem_push(TS_CPU_TEMP, 20);
    telem_push(TS_CPU_TEMP, -1); /* unknown tick: never stored */
    telem_push(TS_CPU_TEMP, 30);
    CHECK(telem_at(TS_CPU_TEMP, 0, &av) && av == 30, "telem_at newest");
    CHECK(telem_at(TS_CPU_TEMP, 1, &av) && av == 20, "telem_at back 1");
    CHECK(telem_at(TS_CPU_TEMP, 2, &av) && av == 10, "telem_at back 2");
    CHECK(!telem_at(TS_CPU_TEMP, 3, &av), "telem_at beyond window false");
    CHECK(!telem_at(-1, 0, &av) && !telem_at(TS_COUNT, 0, &av),
          "telem_at bad index false");

    /* telem_avg: window mean, -1 when empty */
    telem_reset();
    CHECK(telem_avg(TS_CPU_TEMP) < 0, "telem_avg empty -1");
    telem_push(TS_CPU_TEMP, 10);
    telem_push(TS_CPU_TEMP, 20);
    telem_push(TS_CPU_TEMP, 30);
    CHECK(telem_avg(TS_CPU_TEMP) == 20, "telem_avg mean");
    telem_push(TS_CPU_TEMP, 40);
    CHECK(telem_avg(TS_CPU_TEMP) == 25, "telem_avg follows pushes");
    telem_reset();

    /* telem_since: lifetime stats, cleared by reset, outlive window */
    double smn = -9, smx = -9, sav = -9;
    telem_reset();
    CHECK(telem_since_n(TS_CPU_TEMP) == 0, "since empty count 0");
    telem_since(TS_CPU_TEMP, &smn, &smx, &sav);
    CHECK(smn == -1 && smx == -1 && sav == -1, "since empty -1s");
    telem_push(TS_CPU_TEMP, 40.0);
    telem_push(TS_CPU_TEMP, -1); /* unknown ticks are not counted */
    telem_push(TS_CPU_TEMP, 60.0);
    telem_push(TS_CPU_TEMP, 50.0);
    telem_since(TS_CPU_TEMP, &smn, &smx, &sav);
    CHECK(telem_since_n(TS_CPU_TEMP) == 3 && smn == 40 && smx == 60 &&
              sav == 50,
          "since min/max/avg over all samples");
    telem_reset();
    telem_since(TS_CPU_TEMP, &smn, &smx, &sav);
    CHECK(telem_since_n(TS_CPU_TEMP) == 0 && smn == -1 && sav == -1,
          "since cleared by reset");
    telem_reset();
    for (int i = 0; i < 300; i++) /* window is 240 samples */
        telem_push(TS_GPU_TEMP, 50);
    telem_since(TS_GPU_TEMP, &smn, &smx, &sav);
    CHECK(telem_count(TS_GPU_TEMP) == 240 &&
              telem_since_n(TS_GPU_TEMP) == 300,
          "since outlives the 60 s window");

    /* CCD1 / CCD2 series keys, fractional 0.1 C precision & unknown skips */
    telem_reset();
    CHECK(telem_key(TS_CPU_CCD1) && !strcmp(telem_key(TS_CPU_CCD1), "cpu_ccd1_temp"),
          "telem ccd1 key");
    CHECK(telem_key(TS_CPU_CCD2) && !strcmp(telem_key(TS_CPU_CCD2), "cpu_ccd2_temp"),
          "telem ccd2 key");
    CHECK(telem_key(TS_CPU_CORES_MW) && !strcmp(telem_key(TS_CPU_CORES_MW), "cpu_cores_mw"),
          "telem cpu_cores_mw key");
    CHECK(telem_key(TS_CPU_SOC_MW) && !strcmp(telem_key(TS_CPU_SOC_MW), "cpu_soc_mw"),
          "telem cpu_soc_mw key");
    telem_push(TS_CPU_CCD1, 82.5);
    telem_push(TS_CPU_CCD1, 84.5);
    telem_push(TS_CPU_CCD1, -1);
    telem_push(TS_CPU_CCD2, 79.25);
    CHECK(telem_count(TS_CPU_CCD1) == 2 && telem_last(TS_CPU_CCD1) == 84.5,
          "telem ccd1 fractional last");
    CHECK(telem_avg(TS_CPU_CCD1) == 83.5, "telem ccd1 fractional avg");
    telem_since(TS_CPU_CCD2, &smn, &smx, &sav);
    CHECK(smn == 79.25 && smx == 79.25 && sav == 79.25,
          "telem ccd2 since stats");
    telem_reset();
}

static void check_telem_hw(void)
{
    const char *mi =
        "MemTotal:       32043180 kB\n"
        "MemFree:        17549508 kB\n"
        "MemAvailable:   24906408 kB\n"
        "Buffers:            2992 kB\n"
        "SwapTotal:       8388604 kB\n"
        "SwapFree:        8388600 kB\n";
    long kb;
    CHECK(hw_parse_meminfo_kb(mi, "MemTotal", &kb) == 0 && kb == 32043180,
          "meminfo total");
    CHECK(hw_parse_meminfo_kb(mi, "MemAvailable", &kb) == 0 && kb == 24906408,
          "meminfo available");
    CHECK(hw_parse_meminfo_kb(mi, "SwapFree", &kb) == 0 && kb == 8388600,
          "meminfo swapfree");
    CHECK(hw_parse_meminfo_kb(mi, "SwapCached", &kb) == -1,
          "meminfo missing key honest");
    CHECK(hw_parse_meminfo_kb(mi, "Mem", &kb) == -1,
          "meminfo needs full key+colon");

    int t, mw, mhz, util, vu, vt;
    char ps[8];
    unsigned rs;
    hw_parse_gpu_csv("44, 12.55, 210, 0, 1228, 8192", &t, &mw, &mhz, &util,
                     &vu, &vt, NULL, 0, NULL);
    CHECK(t == 44 && mw == 12550 && mhz == 210 && util == 0 && vu == 1228 &&
              vt == 8192,
          "gpu csv full row");
    hw_parse_gpu_csv("44, [N/A], 210, [N/A], 1228, 8192", &t, &mw, &mhz,
                     &util, &vu, &vt, NULL, 0, NULL);
    CHECK(t == 44 && mw == -1 && util == -1 && vu == 1228 && vt == 8192,
          "gpu csv N/A fields stay -1");
    hw_parse_gpu_csv("Failed to initialize NVML", &t, &mw, &mhz, &util, &vu,
                     &vt, NULL, 0, NULL);
    CHECK(t == -1 && mw == -1, "gpu csv garbage honest");
    /* absurd magnitudes are dropped, not cast into UB land */
    hw_parse_gpu_csv("44, 1e300, 1e300, 1e300, 1e300, 1e300", &t, &mw, &mhz,
                     &util, &vu, &vt, NULL, 0, NULL);
    CHECK(t == 44 && mw == -1 && mhz == -1 && util == -1 && vu == -1 &&
              vt == -1,
          "gpu csv absurd values stay -1");
    /* extended form: 6 numerics + "P2, Not Active, ..." reason flags —
     * fields 8.. in query order: idle, app clocks, sw power cap, ... */
    hw_parse_gpu_csv("45, 6.08, 210, 0, 8192, 16384, P2, Not Active, "
                     "Not Active, Active, Not Active, Not Active, "
                     "Not Active, Not Active, Not Active, Not Active",
                     &t, &mw, &mhz, &util, &vu, &vt, ps, sizeof ps, &rs);
    CHECK(t == 45 && mw == 6080 && util == 0 && vt == 16384,
          "gpu csv extended numeric row");
    CHECK(strcmp(ps, "P2") == 0, "gpu csv pstate token");
    CHECK(rs == (1u << 2), "gpu csv active reason bit");
    hw_parse_gpu_csv("44, 12.55, 210, 0, 1228, 8192", &t, &mw, &mhz, &util,
                     &vu, &vt, ps, sizeof ps, &rs);
    CHECK(ps[0] == '\0' && rs == 0,
          "gpu csv plain query leaves ext unknown");
    hw_parse_gpu_csv("46, 10.0, 2400, 99, 16000, 16384, P0, Active, "
                     "Not Active, Not Active, Active, Not Active, "
                     "Not Active, Active, Not Active, Not Active",
                     &t, &mw, &mhz, &util, &vu, &vt, ps, sizeof ps, &rs);
    CHECK(strcmp(ps, "P0") == 0 && rs == 0x49u,
          "gpu csv multiple reason bits");

    char th[128];
    hw_gpu_throttle_str(0, th, sizeof th);
    CHECK(strcmp(th, "none") == 0, "gpu throttle none wording");
    hw_gpu_throttle_str((1u << 3) | (1u << 6), th, sizeof th);
    CHECK(strcmp(th, "hw slowdown, hw thermal") == 0,
          "gpu throttle label join");

    CHECK(!hw_net_if_whole("lo") && !hw_net_if_whole("veth0") &&
              !hw_net_if_whole("docker0") && !hw_net_if_whole("br-a1b2c3") &&
              !hw_net_if_whole("virbr0") && !hw_net_if_whole("tap0") &&
              !hw_net_if_whole("tun0") && !hw_net_if_whole("wg0"),
          "net classifier skips plumbing");
    CHECK(hw_net_if_whole("enp3s0") && hw_net_if_whole("wlan0") &&
              hw_net_if_whole("eth0"),
          "net classifier keeps physical");

    /* /proc/net/wireless: real table shape (mac80211) */
    {
        static const char wt[] =
            "Inter-| sta-|   Quality        |  Discarded  | Missed | WE\n"
            " face | tus | link level noise | nwid crypt  | beacon |\n"
            " wlan0: 0000   53.  -57.  -256        0      0        0\n"
            " wlp1s0: 0000   70.  -42.  -256        0      0        0\n";
        int link = -9, dbm = -9;
        CHECK(hw_parse_wireless(wt, "wlan0", &link, &dbm) == 0 &&
                  link == 53 && dbm == -57,
              "wireless row link+dBm");
        CHECK(hw_parse_wireless(wt, "wlp1s0", &link, &dbm) == 0 &&
                  link == 70 && dbm == -42,
              "wireless second iface");
        link = -9;
        dbm = -9;
        CHECK(hw_parse_wireless(wt, "enp3s0", &link, &dbm) == -1 &&
                  link == -1 && dbm == 0,
              "wireless missing iface honest (dbm sentinel 0)");
        CHECK(hw_parse_wireless("wlan0: 0000   53.   42.  -256\n",
                                "wlan0", &link, &dbm) == 0 &&
                  link == 53 && dbm == 0,
              "wireless positive level scale = unknown (0)");
        CHECK(hw_parse_wireless("wlan0: 0000   53.    0.  -256\n",
                                "wlan0", &link, &dbm) == 0 &&
                  link == 53 && dbm == 0,
              "wireless zero level = unknown (0)");
        CHECK(hw_parse_wireless(NULL, "wlan0", &link, &dbm) == -1 && dbm == 0,
              "wireless NULL text");
    }

    /* /proc/loadavg first three fields */
    {
        double l1 = -9, l5 = -9, l15 = -9;
        CHECK(hw_parse_loadavg("0.52 0.58 0.59 1/123 4567",
                               &l1, &l5, &l15) == 0 &&
                  l1 == 0.52 && l5 == 0.58 && l15 == 0.59,
              "loadavg three values");
        CHECK(hw_parse_loadavg("1.5", &l1, &l5, &l15) == 0 &&
                  l1 == 1.5 && l5 == -1 && l15 == -1,
              "loadavg partial honest");
        l1 = -9;
        CHECK(hw_parse_loadavg("", &l1, &l5, &l15) == -1 && l1 == -1,
              "loadavg empty");
    }

    /* /proc/pressure: "full" line first, "some" second; we want some avg10 */
    {
        double v = -9;
        static const char psi[] =
            "full avg10=2.97 avg60=2.67 avg300=2.61 total=91033997\n"
            "some avg10=3.48 avg60=3.06 avg300=2.91 total=97500165\n";
        CHECK(hw_parse_psi(psi, &v) == 0 && v == 3.48,
              "psi some avg10, full line skipped");
        v = -9;
        CHECK(hw_parse_psi("some avg10=0.00 avg60=0.00 avg300=0.00 total=0",
                           &v) == 0 && v == 0.0,
              "psi zero is a valid reading");
        CHECK(hw_parse_psi("some avg60=1.00\n", &v) == -1 && v == -1,
              "psi some line without avg10 honest");
        CHECK(hw_parse_psi("full avg10=1.00\n", &v) == -1 && v == -1,
              "psi full-only text rejected");
        CHECK(hw_parse_psi("", &v) == -1 && hw_parse_psi(NULL, &v) == -1,
              "psi empty/null");
    }

    /* mean core utilisation over valid entries only, nearest-% rounding */
    {
        int u[6] = { 10, -1, 50, 30, -1, 25 };
        CHECK(hw_core_avg_util(u, 6) == 29, "avg skips unknown, rounds");
        int allbad[3] = { -1, -1, -1 };
        CHECK(hw_core_avg_util(allbad, 3) == -1, "avg all unknown honest");
        int half[4] = { 0, 100, 50, -1 };
        CHECK(hw_core_avg_util(half, 4) == 50, "avg plain mean");
        CHECK(hw_core_avg_util(u, 0) == -1 && hw_core_avg_util(NULL, 3) == -1,
              "avg degenerate inputs");
    }

    /* per-CCD live summary + k10temp Tccd label parser */
    {
        CHECK(hw_parse_tccd_label("Tccd1") == 1, "tccd1 label");
        CHECK(hw_parse_tccd_label("Tccd2\n") == 2, "tccd2 trailing nl");
        CHECK(hw_parse_tccd_label("Tccd8 ") == 8, "tccd8 trailing space");
        CHECK(hw_parse_tccd_label("Tctl") == -1, "tctl rejected");
        CHECK(hw_parse_tccd_label("Tccd0") == -1, "tccd0 rejected");
        CHECK(hw_parse_tccd_label("Tccd9") == -1, "tccd9 rejected");
        CHECK(hw_parse_tccd_label("Tccd10") == -1, "tccd10 rejected");
        CHECK(hw_parse_tccd_label("Tccd1x") == -1, "tccd trailing junk rejected");
        CHECK(hw_parse_tccd_label(NULL) == -1, "tccd null rejected");

        int ccd[6]  = { 0, 0, 0, 1, 1, 1 };
        int util[6] = { 10, -1, 35, 80, 100, 60 };
        int mhz[6]  = { 3200, 4950, -1, 4100, 5120, 4800 };
        int au = -9, pm = -9;
        CHECK(hw_ccd_stats(ccd, util, mhz, 6, 0, &au, &pm) == 3 &&
                  au == 23 && pm == 4950,
              "ccd0 stats skip unknown and round");
        CHECK(hw_ccd_stats(ccd, util, mhz, 6, 1, &au, &pm) == 3 &&
                  au == 80 && pm == 5120,
              "ccd1 stats mean util + peak mhz");
        CHECK(hw_ccd_stats(ccd, util, mhz, 6, 2, &au, &pm) == 0 &&
                  au == -1 && pm == -1,
              "missing ccd returns 0 and -1s");
        int u_bad[2] = { -1, -1 }, m_bad[2] = { -1, -1 }, c_one[2] = { 0, 0 };
        CHECK(hw_ccd_stats(c_one, u_bad, m_bad, 2, 0, &au, &pm) == 2 &&
                  au == -1 && pm == -1,
              "all-unknown ccd stays honest -1");
        CHECK(hw_ccd_stats(NULL, util, mhz, 6, 0, &au, &pm) == 0 &&
                  au == -1 && pm == -1,
              "ccd stats null guard");
    }

    /* ryzen_smu PM table per-core temp parser (0x00540208 version-gated) */
    {
        CHECK(hw_ryzen_smu_ver_supported(0x00540208u), "smu 0x540208 supported");
        CHECK(!hw_ryzen_smu_ver_supported(0x00540104u), "smu 0x540104 gated off");
        CHECK(!hw_ryzen_smu_ver_supported(0u), "smu 0 gated off");

        unsigned char blob[0x8d0];
        memset(blob, 0, sizeof blob);
        float sample[16] = {
            76.1f, 74.4f, 94.85f, 75.1f, 75.4f, 75.1f, 75.3f, 74.5f,
            66.9f, 67.3f, 0.0f,   -5.0f, 99.9f, 200.0f, 67.7f, 69.2f
        };
        memcpy(blob + 0x528, sample, sizeof sample);
        int out[16];
        int valid = hw_parse_ryzen_smu_core_temps(0x00540208u, blob, sizeof blob,
                                                  out, 16);
        CHECK(valid == 13, "smu skips zero/neg/over-150");
        CHECK(out[0] == 76100 && out[2] == 94850 && out[12] == 99900 &&
                  out[15] == 69200,
              "smu millidegree values");
        CHECK(out[10] == -1 && out[11] == -1 && out[13] == -1,
              "smu invalid entries stay -1");
        /* NaN rejected cleanly */
        unsigned nan_bits = 0x7fc00000u;
        memcpy(blob + 0x528, &nan_bits, 4);
        CHECK(hw_parse_ryzen_smu_core_temps(0x00540208u, blob, sizeof blob,
                                            out, 16) == 12 && out[0] == -1,
              "smu NaN rejected");
        /* wrong version or truncated buffer rejected cleanly */
        CHECK(hw_parse_ryzen_smu_core_temps(0x00540004u, blob, sizeof blob,
                                            out, 16) == 0 && out[1] == -1,
              "smu unknown version rejected");
        CHECK(hw_parse_ryzen_smu_core_temps(0x00540208u, blob, 0x560,
                                            out, 16) == 0,
              "smu short blob rejected");
        CHECK(hw_parse_ryzen_smu_core_temps(0x00540208u, NULL, sizeof blob,
                                            out, 16) == 0,
              "smu null blob rejected");

        /* full PM table struct: rails (0x050/0x054/0x068) + CORE_POWER[16] @ 0x4a8 */
        memset(blob, 0, sizeof blob);
        float v_cores = 28.13f, v_soc = 11.08f, v_pkg = 49.81f;
        memcpy(blob + 0x050, &v_cores, 4);
        memcpy(blob + 0x054, &v_soc, 4);
        memcpy(blob + 0x068, &v_pkg, 4);
        float pwr[16] = {
            2.92f, 2.13f, 9.81f, 0.0f, -1.0f, 150.0f, 0.84f, 2.13f,
            0.05f, 0.05f, 0.05f, 0.05f, 9.96f, 1.25f, 0.06f, 0.05f
        };
        memcpy(blob + 0x4a8, pwr, sizeof pwr);
        memcpy(blob + 0x528, sample, sizeof sample);
        hw_smu_pm_t pm_out;
        CHECK(hw_parse_ryzen_smu_pm(0x00540208u, blob, sizeof blob, &pm_out) == 0,
              "smu pm parse ok");
        CHECK(pm_out.cores_mw == 28130 && pm_out.soc_mw == 11080 &&
                  pm_out.pkg_mw == 49810,
              "smu pm power rails");
        CHECK(pm_out.valid_pwrs == 14 && pm_out.core_pwr_mw[2] == 9810 &&
                  pm_out.core_pwr_mw[3] == 0 && pm_out.core_pwr_mw[12] == 9960,
              "smu pm per-core watts");
        CHECK(pm_out.core_pwr_mw[4] == -1 && pm_out.core_pwr_mw[5] == -1,
              "smu pm invalid core power rejected");
        CHECK(pm_out.valid_temps == 13 && pm_out.core_temp_mc[0] == 76100,
              "smu pm temps parsed alongside power");
    }

    /* /proc/stat per-cpu jiffies: busy = user+nice+system+irq+softirq+
     * steal, total = busy+idle+iowait; the aggregate cpu line skipped */
    {
        long long b[16] = {0}, t[16] = {0};
        static const char st[] =
            "cpu  4700 150 1100 38000 800 90 130 0 0 0\n"
            "cpu0 100 0 50 1000 10 5 5 10 0 0\n"
            "cpu1 200 10 40 900 20 0 0 0\n"
            "intr ...\n"
            "cpu7 5 5 5 5\n";
        int top = hw_parse_cpu_stat(st, b, t, 8);
        CHECK(top == 8, "cpu_stat top id+1");
        CHECK(b[0] == 100 + 0 + 50 + 5 + 5 + 10 && t[0] == b[0] + 1000 + 10,
              "cpu_stat busy/total full row");
        CHECK(b[1] == 250 && t[1] == 250 + 900 + 20,
              "cpu_stat busy/total missing tail fields");
        CHECK(b[7] == 15 && t[7] == 20, "cpu_stat four-field row");
        top = hw_parse_cpu_stat("cpu0 1 1 1 1\ncpu9 1 1 1 1",
                                b, t, 8);
        CHECK(top == 1 && b[9] == 0, "cpu_stat clamps at max_cpu");
        CHECK(hw_parse_cpu_stat(NULL, b, t, 8) == 0 &&
                  hw_parse_cpu_stat("", b, t, 8) == 0,
              "cpu_stat null/empty honest");
    }

    /* /proc/<pid>/mounts: whole-disk filter + per-device dedupe */
    {
        static const char mt[] =
            "/dev/nvme0n1p2 / btrfs rw,relatime 0 0\n"
            "proc /proc proc rw 0 0\n"
            "tmpfs /run tmpfs rw 0 0\n"
            "/dev/nvme0n1p2 /home btrfs rw,relatime 0 0\n"
            "/dev/nvme0n1p1 /boot/efi vfat rw 0 0\n"
            "/dev/loop0 /var/lib/squash squashfs ro 0 0\n"
            "/dev/sda1 /mnt/my\\040dir ext4 rw 0 0\n";
        hw_mount_t m[HW_MOUNT_MAX];
        int dup = -1;
        int n = hw_parse_mounts(mt, m, HW_MOUNT_MAX, &dup);
        CHECK(n == 3 && dup == 1, "mounts filter + dedupe counts");
        CHECK(strcmp(m[0].dev, "/dev/nvme0n1p2") == 0 &&
                  strcmp(m[0].point, "/") == 0 &&
                  strcmp(m[0].fs, "btrfs") == 0,
              "mounts first row");
        CHECK(strcmp(m[1].point, "/boot/efi") == 0 &&
                  strcmp(m[1].fs, "vfat") == 0,
              "mounts order follows the table");
        CHECK(strcmp(m[2].point, "/mnt/my dir") == 0,
              "mounts octal escape decoded");
        n = hw_parse_mounts(mt, m, 2, &dup);
        CHECK(n == 2, "mounts max respected");
        CHECK(hw_parse_mounts(NULL, m, HW_MOUNT_MAX, &dup) == 0,
              "mounts NULL text");
        CHECK(!hw_mount_whole("tmpfs", "tmpfs") &&
                  !hw_mount_whole("/dev/loop2", "ext4") &&
                  !hw_mount_whole("/dev/zram0", "ext4") &&
                  !hw_mount_whole("/dev/nvme0n1p2", "squashfs") &&
                  hw_mount_whole("/dev/mapper/cryptroot", "ext4"),
              "mount classifier");
    }

    /* pp_dpm_sclk: real driver output shape, '*' marks the active level */
    int dn, da, dm;
    hw_parse_pp_dpm("0: 400Mhz \n1: 2000Mhz *\n2: 2200Mhz \n",
                    &dn, &da, &dm);
    CHECK(dn == 3 && da == 1 && dm == 2000, "pp_dpm three levels, active 1");
    hw_parse_pp_dpm("0: 400MHz\n1: 600 MHz *\n2: 2200mhz\n",
                    &dn, &da, &dm);
    CHECK(dn == 3 && da == 1 && dm == 600,
          "pp_dpm case-insensitive MHz/mhz with optional space");
    hw_parse_pp_dpm("0: 400kHz *\n1: 400foo *\n", &dn, &da, &dm);
    CHECK(dn == 0 && da == -1 && dm == -1, "pp_dpm rejects non-MHz units");
    hw_parse_pp_dpm("0: 400Mhz \n1: 2000Mhz \n", &dn, &da, &dm);
    CHECK(dn == 2 && da == -1, "pp_dpm no active marker honest");
    hw_parse_pp_dpm("", &dn, &da, &dm);
    CHECK(dn == 0 && da == -1 && dm == -1, "pp_dpm empty");
    hw_parse_pp_dpm("garbage line\nstill not a level\n", &dn, &da, &dm);
    CHECK(dn == 0, "pp_dpm garbage ignored");

    /* gpu_metrics parser retired 2026-10-29: u32@28 proved to be gfx
     * ACTIVITY (centi-percent), not watts — see hw.c note */

    char fb[24];
    hw_fmt_bytes(fb, sizeof fb, -1);
    CHECK(strcmp(fb, "--") == 0, "fmt bytes unknown");
    hw_fmt_bytes(fb, sizeof fb, 512 * 1024 * 1024);
    CHECK(strcmp(fb, "512 MB") == 0, "fmt bytes MB");
    hw_fmt_bytes(fb, sizeof fb, 32LL * 1024 * 1024 * 1024 + 300 * 1000 * 1000);
    CHECK(strcmp(fb, "32.3 GB") == 0, "fmt bytes GB");

    const char *ds =
        "   1       0 loop0 0 0 0 0 0 0 0 0 0 0\n"
        " 259       0 nvme0c0n1 12345 5 100000 500 678 7 90000 400 0 0 0\n"
        " 259       1 nvme0c0n1p1 12340 5 99500 498 670 7 89800 398 0 0 0\n"
        "   8       0 sda 10 1 2000 30 5 2 3000 20 0 0 0\n"
        "   8       1 sda1 10 1 2000 30 5 2 3000 20 0 0 0\n";
    long long rd, wr;
    CHECK(hw_parse_diskstats(ds, &rd, &wr) == 0 && rd == 102000 && wr == 93000,
          "diskstats whole disks only (no parts/loops)");
}

static void check_mode_split(void)
{
    char got[8][MODE_STEPS_MAX];
    int n = mode_split_steps(
        "profile performance, ppt 45,55,55, fan-curve cpu 40,50 80,90, hz 144",
        got, 8);
    CHECK(n == 4, "split count");
    CHECK(!strcmp(got[0], "profile performance"), "split profile");
    CHECK(!strcmp(got[1], "ppt 45,55,55"), "split ppt commas");
    CHECK(!strcmp(got[2], "fan-curve cpu 40,50 80,90"), "split fan commas");
    CHECK(!strcmp(got[3], "hz 144"), "split hz");
    CHECK(cmd_is_key("fan-curve") == 1, "fan-curve is a key");
    CHECK(cmd_is_key("55") == 0, "a number is not a key");
}

static void check_fan_enable(void)
{
    CHECK(fan_enable_raw(1) == 1, "curve on writes 1");
    CHECK(fan_enable_raw(0) == 2, "curve off writes 2");
    CHECK(fan_raw_is_on(1) == 1, "read 1 is on");
    CHECK(fan_raw_is_on(2) == 0, "read 2 is automatic");
    CHECK(fan_raw_is_on(0) == 0, "read 0 is not on");
    CHECK(fan_raw_is_on(3) == 0, "read 3 is not on");
}

static void check_fan_write_verdict(void)
{
    /* hwmon present, everything verified (asusctl attempted or not) */
    CHECK(fan_write_verdict(0, 8, 8, -1) == FAN_W_VERIFIED, "verdict verified");
    CHECK(fan_write_verdict(0, 8, 8, 1) == FAN_W_VERIFIED, "verdict verified+asusctl");
    /* read-back mismatch keeps staging */
    CHECK(fan_write_verdict(0, 6, 8, 1) == FAN_W_VERIFY_FAIL, "verdict mismatch");
    CHECK(fan_write_verdict(0, 6, 8, -1) == FAN_W_VERIFY_FAIL, "verdict mismatch no-asusctl");
    /* no fan hwmon: the asusctl outcome is everything (the old code
     * claimed plain success here for all three) */
    CHECK(fan_write_verdict(0, -1, -1, 1) == FAN_W_ASUSCTL, "verdict no-hwmon asusctl ok");
    CHECK(fan_write_verdict(0, -1, -1, 0) == FAN_W_FAILED, "verdict no-hwmon asusctl errored");
    CHECK(fan_write_verdict(0, -1, -1, -1) == FAN_W_FAILED, "verdict no-hwmon no-asusctl");
    /* sysfs failed: asusctl rescues or not */
    CHECK(fan_write_verdict(-1, -1, -1, 1) == FAN_W_ASUSCTL, "verdict sysfs-dead asusctl ok");
    CHECK(fan_write_verdict(-1, 6, 8, 0) == FAN_W_FAILED, "verdict sysfs-dead asusctl errored");
    CHECK(fan_write_verdict(-1, 6, 8, -1) == FAN_W_FAILED, "verdict sysfs-dead no-asusctl");
}

static void check_gpu_temp_gate(void)
{
    CHECK(hw_gpu_temp_allowed(0, "active") == 0, "gpu pref off");
    CHECK(hw_gpu_temp_allowed(1, "suspended") == 0, "gpu suspended");
    CHECK(hw_gpu_temp_allowed(1, "suspending") == 0, "gpu suspending");
    CHECK(hw_gpu_temp_allowed(1, "active") == 1, "gpu active");
    CHECK(hw_gpu_temp_allowed(1, NULL) == 1, "gpu without a runtime node");
}

static void check_cell_join(void)
{
    char marked[64], plain[64];
    char *mv, *pv;
    ut_cell_join(marked, sizeof(marked), "▸ hi ", 8, "V");
    ut_cell_join(plain, sizeof(plain), "  hi ", 8, "V");
    mv = strchr(marked, 'V');
    pv = strchr(plain, 'V');
    CHECK(mv != NULL && pv != NULL, "value marker present");
    if (mv)
        *mv = '\0';
    if (pv)
        *pv = '\0';
    CHECK(ut_cells(marked) == 8 && ut_cells(plain) == 8,
          "selected marker does not shift the value");
}

static void check_singleton(void)
{
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "single mkdtemp");
    const char *old = getenv("XDG_RUNTIME_DIR");
    setenv("XDG_RUNTIME_DIR", tmp, 1);
    /* earlier tests leak CTRON_CONFIG into the process env (they set
     * it and never restore); the guard's bypass must not fire here */
    const char *old_cfg = getenv("CTRON_CONFIG");
    const char *old_test = getenv("CTRON_TEST");
    unsetenv("CTRON_CONFIG");
    unsetenv("CTRON_TEST");

    /* decision helper: every unreadable shape is stale */
    CHECK(ut_singleton_stale("", getpid(), "test_core"), "stale empty");
    CHECK(ut_singleton_stale("garbage", getpid(), "test_core"), "stale garbage");
    CHECK(ut_singleton_stale("12x4", getpid(), "test_core"), "stale partial");
    char self[24];
    snprintf(self, sizeof self, "%ld", (long)getpid());
    CHECK(ut_singleton_stale(self, getpid(), "test_core"), "stale self");
    CHECK(ut_singleton_stale("999999999", getpid(), "test_core"), "stale dead");
    CHECK(ut_singleton_stale("1\n", getpid(), "test_core"), "stale init");

    /* live other: a forked child shares our comm */
    pid_t ch = fork();
    CHECK(ch >= 0, "single fork");
    if (ch == 0) {
        pause();
        _exit(0);
    }
    char chp[24];
    snprintf(chp, sizeof chp, "%ld", (long)ch);
    CHECK(!ut_singleton_stale(chp, getpid(), "test_core"), "live child");
    char path[300];
    snprintf(path, sizeof(path), "%s/ctron-tui.pid", tmp);
    CHECK(ut_write_file(path, chp) == 0, "single write child pid");
    CHECK(ut_singleton_enter("test_core") == (int)ch, "enter defers to child");
    kill(ch, SIGTERM);
    waitpid(ch, NULL, 0);

    /* stale after the child dies: claim, verify the file, leave */
    CHECK(ut_singleton_enter("test_core") == 0, "enter claims after death");
    char buf[64];
    CHECK(ut_read_file(path, buf, sizeof(buf)) == 0 &&
              atol(buf) == (long)getpid(), "pidfile holds us");
    ut_singleton_leave();
    CHECK(!ut_path_exists(path), "leave removes");

    /* hardened claim: a planted symlink is never followed — the victim
     * file survives and the slot is retaken by a regular 0600 file */
    char victim[320];
    snprintf(victim, sizeof(victim), "%s/victim", tmp);
    CHECK(ut_write_file(victim, "VICTIM") == 0, "victim written");
    CHECK(symlink(victim, path) == 0, "pidfile symlink planted");
    CHECK(ut_singleton_enter("test_core") == 0, "enter replaces symlink");
    struct stat st;
    CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode), "pidfile regular");
    CHECK((st.st_mode & 0777) == 0600, "pidfile mode 0600");
    char vbuf[32];
    CHECK(ut_read_file(victim, vbuf, sizeof(vbuf)) == 0 &&
              strcmp(vbuf, "VICTIM") == 0, "victim untouched");
    ut_singleton_leave();
    CHECK(!ut_path_exists(path), "leave removes (post-symlink)");

    /* fallback dir without XDG_RUNTIME_DIR must scope pidfile by UID */
    {
        const char *old_tmp = getenv("TMPDIR");
        unsetenv("XDG_RUNTIME_DIR");
        setenv("TMPDIR", tmp, 1);
        char upath[320];
        snprintf(upath, sizeof(upath), "%s/ctron-tui-%lu.pid",
                 tmp, (unsigned long)geteuid());
        CHECK(ut_singleton_enter("test_core") == 0,
              "fallback enter creates uid-scoped pidfile");
        CHECK(ut_path_exists(upath), "fallback pidfile includes uid");
        ut_singleton_leave();
        CHECK(!ut_path_exists(upath), "fallback leave removes uid pidfile");
        if (old_tmp)
            setenv("TMPDIR", old_tmp, 1);
        else
            unsetenv("TMPDIR");
    }

    if (old)
        setenv("XDG_RUNTIME_DIR", old, 1);
    else
        unsetenv("XDG_RUNTIME_DIR");
    if (old_cfg)
        setenv("CTRON_CONFIG", old_cfg, 1);
    else
        unsetenv("CTRON_CONFIG");
    if (old_test)
        setenv("CTRON_TEST", old_test, 1);
    else
        unsetenv("CTRON_TEST");
    rmdir(tmp);
}

static void check_mode_touch_mask(void)
{
    unsigned m = mode_touch_mask(
        "profile quiet, fan cool, hz 60, epp power, ppt Q45, battery 80, "
        "kbd low, cpu-boost off, panel-od on, nv-boost 15, nv-temp 80, "
        "freq 3000, gpu-clock 1400, fan-curve cpu 40,50 80,90, "
        "fan-curve gpu 40,50 80,90, "
        "aura static red, ac-profile off, battery-profile quiet, fan-write");
    CHECK(m == (MS_PROFILE | MS_FAN_CPU | MS_FAN_GPU | MS_HZ | MS_EPP |
                MS_PPT | MS_BAT | MS_KBD | MS_BOOST | MS_OD | MS_NVB |
                MS_NVT | MS_FREQ | MS_GPUCLOCK),
          "touch mask full");

    CHECK(mode_touch_mask("fan-curve gpu 40,50 80,90") == MS_FAN_GPU,
          "touch mask fan-curve gpu");
    CHECK(mode_touch_mask("profile quiet") == MS_PROFILE, "touch mask single");
    CHECK(mode_touch_mask("aura static red") == 0, "aura untracked");
    CHECK(mode_touch_mask("ac-profile off, battery-profile quiet") == 0,
          "asusd rows untracked");
    CHECK(mode_touch_mask("fan-write, battery-oneshot") == 0, "flush untracked");
    CHECK(mode_touch_mask("") == 0, "empty steps");
    CHECK(mode_touch_mask(NULL) == 0, "null steps");
}

static void check_mode_drift(void)
{
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.profile = HW_QUIET;
    hw.epp = HW_EPP_POWER;
    hw.ppt_spl = 45;
    hw.ppt_sppt = 55;
    hw.ppt_fppt = 55;
    hw.hz_cur = 60;
    hw.bat_limit = 80;
    hw.kbd = HW_KBD_LOW;
    hw.cpu_boost = false;
    hw.panel_od = false;
    hw.nv_boost = 15;
    hw.nv_temp = 80;
    hw.cpu_mhz_limit = 3000;
    fan_default(&hw.fan_cpu);
    fan_default(&hw.fan_gpu);

    unsigned mask = mode_touch_mask(
        "profile quiet, ppt Q45, hz 60, epp power, battery 80, kbd low, "
        "cpu-boost off, panel-od on, nv-boost 15, nv-temp 80, freq 3000, "
        "gpu-clock 1400, fan cool");
    mode_snap_t snap;
    unsigned kept = mode_snapshot(&hw, mask, &snap);
    CHECK(kept == mask, "snapshot keeps every readable field");
    CHECK(mode_drift_count(&hw, kept, &snap) == 0, "no drift on unchanged");

    hw.profile = HW_BALANCED;
    CHECK(mode_drift_count(&hw, kept, &snap) == 1, "profile drift counts");
    hw.profile = HW_QUIET;

    /* the gpu clock lock is session-tracked: any change drifts */
    hw.gpu_clock_lock = 1400;
    CHECK(mode_drift_count(&hw, kept, &snap) == 1, "gpu lock drift counts");
    hw.gpu_clock_lock = 0;
    CHECK(mode_drift_count(&hw, kept, &snap) == 0, "gpu restore clears");

    /* a stale live read (0) is never drift */
    hw.ppt_spl = 0;
    CHECK(mode_drift_count(&hw, kept, &snap) == 0, "stale ppt not drift");
    hw.ppt_spl = 45;

    /* a field unreadable at apply time is dropped from the mask */
    hw.hz_cur = 0;
    unsigned kept2 = mode_snapshot(&hw, mask, &snap);
    CHECK(!(kept2 & MS_HZ), "hz dropped while unknown");
    hw.hz_cur = 165;
    CHECK(mode_drift_count(&hw, kept2, &snap) == 0, "dropped field no drift");
    hw.hz_cur = 60;

    /* the mask restricts the comparison: battery is untracked here */
    unsigned narrow = mode_snapshot(&hw, MS_PROFILE, &snap);
    CHECK(narrow == MS_PROFILE, "narrow snapshot");
    hw.bat_limit = 100;
    CHECK(mode_drift_count(&hw, narrow, &snap) == 0, "untracked field ignored");
    hw.bat_limit = 80;

    /* fan curve change counts, exact restore clears it again */
    unsigned full = mode_snapshot(&hw, mask, &snap);
    CHECK(full == mask, "snapshot full again");
    CHECK(mode_drift_count(&hw, full, &snap) == 0, "clean again");
    hw.fan_cpu.pwm[3] += 10;
    CHECK(mode_drift_count(&hw, full, &snap) == 1, "fan drift counts");
    hw.fan_cpu.pwm[3] -= 10;
    CHECK(mode_drift_count(&hw, full, &snap) == 0, "restore clears drift");
}

static void check_gpu_clock(void)
{
    /* probe 2026-10-04: -lgc 1400 -> current reads 1395 (driver grid) */
    CHECK(ctrl_gpu_clock_ok(1400, "180,1395,1395") == 1, "samples under lock");
    CHECK(ctrl_gpu_clock_ok(1400, "1395") == 1, "single sample");
    CHECK(ctrl_gpu_clock_ok(1400, "1500") == 0, "sample above lock");
    CHECK(ctrl_gpu_clock_ok(1400, "1402") == 1, "grid-rounding slack");
    CHECK(ctrl_gpu_clock_ok(1400, "1403") == 0, "slack boundary");
    CHECK(ctrl_gpu_clock_ok(1400, "") == 0, "no samples");
    CHECK(ctrl_gpu_clock_ok(1400, "garbage") == 0, "garbage samples");
}

static void check_ppt_ryzen_argv(void)
{
    const char *av[10];
    const char *wv[7];
    char bufs[3][16];

    /* name-based mapping: SPL->STAPM(-a), SPPT->SLOW(-c), FPPT->FAST(-b),
     * W in -> mW out, fixed flag order — argv words, no shell string */
    ctrl_ppt_ryzen_argv("/usr/bin/ryzenadj", 30, 50, 40, av, bufs);
    CHECK(!strcmp(av[0], "sudo") && !strcmp(av[1], "-n") &&
          !strcmp(av[2], "/usr/bin/ryzenadj") && !strcmp(av[3], "-a") &&
          !strcmp(av[4], "30000") && !strcmp(av[5], "-c") &&
          !strcmp(av[6], "50000") && !strcmp(av[7], "-b") &&
          !strcmp(av[8], "40000") && av[9] == NULL,
          "ryzen argv mapping + mW");

    ctrl_ppt_ryzen_argv(NULL, 45, 55, 55, av, bufs);
    CHECK(!strcmp(av[2], "ryzenadj") && !strcmp(av[4], "45000") &&
          !strcmp(av[6], "55000") && !strcmp(av[8], "55000") && !av[9],
          "ryzen argv bare fallback");

    /* only integers ever enter the words — no injection surface */
    ctrl_ppt_ryzen_argv("/x/r", 0, 0, 0, av, bufs);
    CHECK(!strcmp(av[2], "/x/r") && !strcmp(av[4], "0") &&
          !strcmp(av[6], "0") && !strcmp(av[8], "0"), "ryzen argv zero");

    /* wrapper variant (SECURITY.md §4.3): bare mW integers, no flags */
    ctrl_ppt_wrapper_argv(CTRON_PPT_WRAPPER, 30, 50, 40, wv, bufs);
    CHECK(!strcmp(wv[0], "sudo") && !strcmp(wv[1], "-n") &&
          !strcmp(wv[2], CTRON_PPT_WRAPPER) && !strcmp(wv[3], "30000") &&
          !strcmp(wv[4], "50000") && !strcmp(wv[5], "40000") &&
          wv[6] == NULL,
          "wrapper argv bare ints");
    ctrl_ppt_wrapper_argv(NULL, 1, 2, 3, wv, bufs);
    CHECK(!strcmp(wv[2], CTRON_PPT_WRAPPER) && !strcmp(wv[3], "1000") &&
          !strcmp(wv[4], "2000") && !strcmp(wv[5], "3000"),
          "wrapper argv default path");
}

static void check_snapshots(void)
{
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "snap mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);

    char safe[PROFILE_NAME_MAX];
    profile_sanitize_name("oyun/turbo 2", safe, sizeof(safe));
    CHECK(!strcmp(safe, "oyun/turbo-2"), "sanitize group slash");
    profile_sanitize_name("a/../b", safe, sizeof(safe));
    CHECK(!strcmp(safe, "a/--/b"), "sanitize dotdot rejected");
    profile_sanitize_name("//x//y//", safe, sizeof(safe));
    CHECK(!strcmp(safe, "x/y"), "sanitize collapse+trim");
    profile_sanitize_name("..", safe, sizeof(safe));
    CHECK(!strcmp(safe, "p"), "sanitize only dotdot");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    snprintf(hw.model, sizeof(hw.model), "test");
    hw.profile = HW_PERFORMANCE;
    hw.epp = HW_EPP_PERF;
    hw.bat_limit = 80;
    hw.hz_cur = 165;
    hw.cpu_mhz_limit = 5386;
    hw.kbd = HW_KBD_MED;
    hw.fan_cpu_on = hw.fan_gpu_on = true;
    fan_from_csv(&hw.fan_cpu, "40,70", "90,200");
    fan_default(&hw.fan_gpu);

    CHECK(profile_export("grup/t1", &hw) == 0, "export with group");

    char list[MAX_PROFILES][PROFILE_NAME_MAX];
    int n = profile_list(list, MAX_PROFILES);
    bool seen = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], "grup/t1"))
            seen = true;
    CHECK(seen, "grouped export listed");

    profile_meta_t m;
    CHECK(profile_meta_parse("grup/t1", &m) == 0, "meta parse");
    CHECK(!strcmp(m.profile, "Performance"), "meta profile");
    CHECK(m.hz == 165 && m.bat == 80, "meta hz/bat");
    CHECK(m.fan_cpu_on == 1 && m.fan_gpu_on == 1, "meta fan flags");
    CHECK(m.saved[0] != '\0', "meta saved header");

    char diff[96];
    profile_meta_diff(&hw, &m, diff, sizeof(diff));
    CHECK(!strcmp(diff, "\xe2\x89\xa1 live"), "diff none when equal");
    hw.profile = HW_QUIET;
    profile_meta_diff(&hw, &m, diff, sizeof(diff));
    CHECK(strstr(diff, "profile") != NULL, "diff profile change");
    hw.profile = HW_PERFORMANCE;
    hw.fan_cpu.pwm[0] += 1;
    profile_meta_diff(&hw, &m, diff, sizeof(diff));
    CHECK(strstr(diff, "curve-cpu") != NULL, "diff curve change");
    hw.fan_cpu.pwm[0] -= 1;

    CHECK(profile_set_note("grup/t1", "oyun ayarlari") == 0, "set note");
    CHECK(profile_meta_parse("grup/t1", &m) == 0 &&
              !strcmp(m.note, "oyun ayarlari"), "note roundtrip");
    char sum[128];
    CHECK(profile_summary("grup/t1", sum, sizeof(sum)) == 0 &&
              strstr(sum, "oyun ayarlari") && strstr(sum, "Performance"),
          "summary carries note + fields");

    /* overwriting an existing snapshot preserves its # note: header */
    hw.bat_limit = 60;
    CHECK(profile_export("grup/t1", &hw) == 0, "overwrite export ok");
    CHECK(profile_meta_parse("grup/t1", &m) == 0 &&
              !strcmp(m.note, "oyun ayarlari") && m.bat == 60,
          "overwrite export preserves existing note");
    hw.bat_limit = 80;

    /* selective snapshot via profile_save_meta: omitted fields stay omitted,
     * ppt=off, gpu-clock=reset, and per-core caps round-trip + diff cleanly */
    {
        profile_meta_t sel;
        profile_meta_init(&sel);
        snprintf(sel.note, sizeof(sel.note), "selective");
        sel.ppt_off = 1;
        sel.gpu_clock = 0; /* reset */
        sel.core_n = 1;
        sel.core_ids[0] = 4;
        sel.core_mhz[0] = 2800;
        CHECK(profile_save_meta("partial", &sel) == 0, "save_meta selective");

        profile_meta_t pm;
        CHECK(profile_meta_parse("partial", &pm) == 0, "parse selective");
        CHECK(pm.profile[0] == '\0' && pm.epp[0] == '\0' &&
                  pm.cpu_boost == -1 && pm.panel_od == -1 &&
                  pm.hz == 0 && pm.bat == 0 &&
                  pm.fan_cpu_on == -1 && pm.fan_gpu_on == -1 &&
                  pm.fan_cpu_t[0] == '\0',
              "omitted fields remain sentinel (-1/0/empty)");
        CHECK(pm.ppt_off == 1 && pm.gpu_clock == 0 &&
                  pm.core_n == 1 && pm.core_ids[0] == 4 &&
                  pm.core_mhz[0] == 2800,
              "ppt=off, gpu-clock=reset, and core_mhz round-trip");

        hw.cpu_n = 1;
        hw.cpu_ids[0] = 4;
        hw.cpu_mhz_core[4] = 5000;
        hw.ppt_off = false;
        profile_meta_diff(&hw, &pm, diff, sizeof(diff));
        CHECK(strstr(diff, "cores") != NULL && strstr(diff, "ppt") != NULL &&
                  profile_meta_diff_count(&hw, &pm) == 2,
              "diff detects per-core MHz and ppt=off");
        hw.cpu_mhz_core[4] = 2800;
        hw.ppt_off = true;
        CHECK(profile_meta_diff_count(&hw, &pm) == 0,
              "selective snapshot matches live when active fields match");
        hw.ppt_off = false;
        hw.cpu_n = 0;

        /* selective import without fan lines must NOT clobber fan flags or
         * stage fan curves, and gpu-clock=reset is skipped when unlocked */
        profile_meta_t fanless;
        profile_meta_init(&fanless);
        fanless.gpu_clock = 0;
        CHECK(profile_save_meta("fanless", &fanless) == 0, "save fanless");
        hw.gpu_clock_lock = 0;
        hw.fan_cpu_on = false;
        hw.fan_gpu_on = false;
        hw.fan_staged = false;
        char ferr[128] = "";
        CHECK(profile_import("fanless", &hw, ferr, sizeof(ferr)) == 0,
              "import fanless selective snapshot");
        CHECK(!hw.fan_cpu_on && !hw.fan_gpu_on && !hw.fan_staged,
              "selective import leaves fan flags and fan_staged untouched");
        CHECK(profile_delete("partial") == 0 && profile_delete("fanless") == 0,
              "cleanup selective test files");
    }

    CHECK(profile_rename("grup/t1", "grup/t2") == 0, "rename");
    n = profile_list(list, MAX_PROFILES);
    bool old_gone = true, new_seen = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(list[i], "grup/t1"))
            old_gone = false;
        if (!strcmp(list[i], "grup/t2"))
            new_seen = true;
    }
    CHECK(old_gone && new_seen, "rename reflected in list");
    CHECK(profile_rename("grup/t2", "grup/t2") != 0, "rename onto existing fails");

    CHECK(profile_delete("grup/t2") == 0, "delete");
    char pdir[512];
    snprintf(pdir, sizeof(pdir), "%s/profiles/grup", tmp);
    CHECK(!ut_path_exists(pdir), "empty group subdir cleaned up on last delete");
    snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
    rmdir(pdir);
    rmdir(tmp);
}

/* Snapshot scope: keyboard colour (asusd's TUF aura interface), asusd
 * AC/battery profiles and CPU-ceiling rules. The parser inputs are the
 * exact shapes asusctl 6.5.0 produced on the FA608PP. Nothing here
 * writes hardware: ctrl_set_aura_ex() is never called (it would reach a
 * running daeboard), only its pure verdict ctrl_aura_supported(). */
static void check_snapshot_scope(void)
{
    /* --- busctl LedModeData --- */
    int mode = 9, zone = 9, rgb = 9;
    CHECK(hw_aura_dbus_parse(
              "(uu(yyy)(yyy)ss) 0 0 0 255 255 0 0 0 \"Med\" \"Right\"",
              &mode, &zone, &rgb) == 0 &&
              mode == 0 && zone == 0 && rgb == 0x00ffff,
          "aura dbus parse: static cyan");
    CHECK(hw_aura_dbus_parse("(uu(yyy)(yyy)ss) 3 0 255 0 128 0 0 0 \"Low\" \"Left\"",
              &mode, &zone, &rgb) == 0 && mode == 3 && rgb == 0xff0080,
          "aura dbus parse: other mode + colour");
    mode = 5;
    CHECK(hw_aura_dbus_parse("u 0", &mode, NULL, &rgb) != 0 && mode == -1,
          "aura dbus parse rejects short output");
    CHECK(hw_aura_dbus_parse("(uu(yyy)(yyy)ss) 0 0 0 256 0 0 0 0 \"Med\" \"Right\"",
              NULL, NULL, &rgb) != 0 && rgb == -1,
          "aura dbus parse rejects out-of-range colour");
    CHECK(hw_aura_dbus_parse(NULL, &mode, NULL, NULL) != 0, "aura dbus parse NULL");

    /* --- busctl SupportedBasicModes --- */
    int ids[AURA_MODES_MAX];
    CHECK(hw_aura_modes_parse("au 1 0", ids, AURA_MODES_MAX) == 1 && ids[0] == 0,
          "aura modes: static-only keyboard");
    CHECK(hw_aura_modes_parse("au 5 0 1 2 3 4", ids, AURA_MODES_MAX) == 5 &&
              ids[4] == 4,
          "aura modes: five-effect keyboard");
    CHECK(hw_aura_modes_parse("au 3 0 1", ids, AURA_MODES_MAX) == -1,
          "aura modes: missing element rejected");
    CHECK(hw_aura_modes_parse("au 13 0 1 2 3 4 5 6 7 8 9 10 11 12",
                              ids, AURA_MODES_MAX) == -1,
          "aura modes: over capacity rejected");
    CHECK(hw_aura_modes_parse("au 2 0 x", ids, AURA_MODES_MAX) == -1,
          "aura modes: garbage element rejected");
    CHECK(hw_aura_modes_parse("au 0", ids, AURA_MODES_MAX) == 0,
          "aura modes: empty list parses");
    CHECK(hw_aura_modes_parse(NULL, ids, AURA_MODES_MAX) == -1 &&
              hw_aura_modes_parse("au 1 0", NULL, AURA_MODES_MAX) == -1,
          "aura modes: NULL arguments");

    /* --- /etc/asusd/aura_tuf.ron --- */
    static const char RON[] =
        "(\n    config_name: \"aura_tuf.ron\",\n    brightness: High,\n"
        "    current_mode: Static,\n    builtins: {\n        Static: (\n"
        "            mode: Static,\n            zone: r#None,\n"
        "            colour1: (\n                r: 0,\n                g: 255,\n"
        "                b: 255,\n            ),\n"
        "            colour2: (\n                r: 10,\n                g: 20,\n"
        "                b: 30,\n            ),\n"
        "            speed: Med,\n            direction: Right,\n        ),\n"
        "    },\n    multizone_on: false,\n)\n";
    mode = rgb = 9;
    CHECK(hw_aura_ron_parse(RON, &mode, &rgb) == 0 && mode == 0 &&
              rgb == 0x00ffff,
          "aura ron: static colour1 (not colour2)");
    static const char RON2[] =
        "(\n    current_mode: Breathe,\n    builtins: {\n"
        "        Static: ( mode: Static, colour1: ( r: 1, g: 2, b: 3, ), ),\n"
        "        Breathe: ( mode: Breathe, colour1: ( r: 250, g: 100, b: 5, ), ),\n"
        "    },\n)\n";
    CHECK(hw_aura_ron_parse(RON2, &mode, &rgb) == 0 && mode == 1 &&
              rgb == 0xfa6405,
          "aura ron: colour comes from the live mode's block");
    CHECK(hw_aura_ron_parse("( current_mode: Disco, builtins: { }, )\n",
                            &mode, &rgb) == -1 && mode == -1 && rgb == -1,
          "aura ron: unknown mode name rejected");
    CHECK(hw_aura_ron_parse(
              "( current_mode: \"Static\", builtins: { \"Static\": ( colour1: "
              "( r: 9, g: 8, b: 7, ) ), }, )\n", &mode, &rgb) == 0 &&
              mode == 0 && rgb == 0x090807,
          "aura ron: quoted keys parse");
    CHECK(hw_aura_ron_parse("( current_mode: Static, )\n", &mode, &rgb) == 0 &&
              mode == 0 && rgb == -1,
          "aura ron: no builtins block leaves the colour unknown");
    CHECK(hw_aura_ron_parse("( brightness: High, )\n", &mode, &rgb) == -1,
          "aura ron: missing current_mode rejected");
    CHECK(hw_aura_ron_parse(NULL, &mode, &rgb) == -1, "aura ron: NULL rejected");

    char lab[24];
    CHECK(!strcmp(hw_aura_mode_label(HW_AURA_MODE_STATIC, lab, sizeof(lab)),
                  "static") &&
              !strcmp(hw_aura_mode_label(HW_AURA_MODE_NONSTATIC, lab, sizeof(lab)),
                      "non-static") &&
              !strcmp(hw_aura_mode_label(3, lab, sizeof(lab)), "mode 3") &&
              !strcmp(hw_aura_mode_label(-1, lab, sizeof(lab)), "--"),
          "aura mode labels");

    /* --- which effects a keyboard offers --- */
    hw_state_t ahw;
    memset(&ahw, 0, sizeof(ahw));
    int breathe = ctrl_aura_effect_idx("breathe");
    int stat = ctrl_aura_effect_idx("static");
    CHECK(breathe > 0 && stat == 0, "aura effect table order");
    CHECK(ctrl_aura_supported(&ahw, breathe) == 1,
          "aura support: unknown keyboard is not judged");
    ahw.has_aura = true;
    ahw.aura_mode_n = 1;
    ahw.aura_modes[0] = 0;
    CHECK(ctrl_aura_supported(&ahw, stat) == 1 &&
              ctrl_aura_supported(&ahw, breathe) == 0,
          "aura support: static-only keyboard");
    ahw.aura_mode_n = 5;
    for (int i = 0; i < 5; i++)
        ahw.aura_modes[i] = i;
    CHECK(ctrl_aura_supported(&ahw, breathe) == 1,
          "aura support: multi-effect keyboard left to the read-back");

    char err[128] = "";
    ahw.aura_mode_n = 1;
    ahw.aura_modes[0] = 0;
    CHECK(cmd_validate(&ahw, "aura", "breathe red", err, sizeof(err)) != 0 &&
              strstr(err, "not supported") != NULL,
          "aura dry-run rejects an unsupported effect");
    CHECK(cmd_validate(&ahw, "aura", "static red", err, sizeof(err)) == 0,
          "aura dry-run accepts static");
    CHECK(cmd_validate(&ahw, "aura", "breathe ff0000", err, sizeof(err)) != 0,
          "aura dry-run: effect+hex takes the same verdict");
    CHECK(cmd_validate(&ahw, "aura", "static 1234567", err, sizeof(err)) != 0,
          "aura dry-run: 7 digits is not a colour");
    CHECK(cmd_validate(&ahw, "aura", "static nope", err, sizeof(err)) != 0,
          "aura dry-run: unknown colour name");

    /* --- snapshot form of an aura value --- */
    char a[24];
    CHECK(profile_aura_normalize("static red", a, sizeof(a)) == 0 &&
              !strcmp(a, "static ff0000"),
          "aura normalise: preset name -> hex");
    CHECK(profile_aura_normalize("STATIC FF00FF", a, sizeof(a)) == 0 &&
              !strcmp(a, "static FF00FF"),
          "aura normalise: effect lowercased, hex kept");
    CHECK(ut_ascii_ieq("ice", "Ice") && ut_ascii_ieq("ICE", "Ice") &&
              !ut_ascii_ieq("ice", "Icy") && !ut_ascii_ieq("ice", "icee") &&
              !ut_ascii_ieq(NULL, "x") && ut_ascii_ieq(NULL, NULL),
          "ASCII case-insensitive equality");
    CHECK(profile_aura_normalize("static ice", a, sizeof(a)) == 0 &&
              !strcmp(a, "static 00ffff"),
          "aura normalise: 'ice' matches regardless of the tr_TR I/i fold");
    CHECK(profile_aura_normalize("breathe", a, sizeof(a)) == 0 &&
              !strcmp(a, "breathe 00ffff"),
          "aura normalise: colour-less keeps the command default");
    CHECK(profile_aura_normalize("breathe ff0000", a, sizeof(a)) == 0 &&
              !strcmp(a, "breathe ff0000"),
          "aura normalise: effect + hex");
    CHECK(profile_aura_normalize("static red extra", a, sizeof(a)) != 0,
          "aura normalise: trailing junk rejected");
    CHECK(profile_aura_normalize("disco red", a, sizeof(a)) != 0 && a[0] == '\0',
          "aura normalise: unknown effect clears the output");
    CHECK(profile_aura_normalize("static nope", a, sizeof(a)) != 0,
          "aura normalise: unknown colour");
    char e[32] = "x", h[8] = "x";
    CHECK(profile_aura_split("static 00ffff", e, sizeof(e), h, sizeof(h)) == 0 &&
              !strcmp(e, "static") && !strcmp(h, "00ffff"),
          "aura split");
    CHECK(profile_aura_split("static", e, sizeof(e), h, sizeof(h)) != 0 &&
              e[0] == '\0' && h[0] == '\0',
          "aura split needs a colour");
    CHECK(profile_aura_split("disco 00ffff", e, sizeof(e), h, sizeof(h)) != 0,
          "aura split rejects an unknown effect");

    /* --- round-trip through a .ctr --- */
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "scope mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);
    char pth[460], body[2048] = {0};
    snprintf(pth, sizeof(pth), "%s/profiles/scope.ctr", tmp);

    profile_meta_t m, p;
    profile_meta_init(&m);
    snprintf(m.aura, sizeof(m.aura), "static 1a2b3c");
    m.asusd_ac = HW_PERFORMANCE;
    m.asusd_bat = -1;
    CHECK(profile_save_meta("scope", &m) == 0, "save_meta aura + asusd");
    /* ut_read_file_all trims the trailing newline: aura is the last line */
    CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0 &&
              strstr(body, "\nac-profile = Performance\n") != NULL &&
              strstr(body, "\nbattery-profile = off\n") != NULL &&
              strstr(body, "\n[light]\naura = static 1a2b3c") != NULL,
          ".ctr carries the three new lines");
    CHECK(profile_meta_parse("scope", &p) == 0 &&
              !strcmp(p.aura, "static 1a2b3c") &&
              p.asusd_ac == HW_PERFORMANCE && p.asusd_bat == -1,
          "parse round-trips aura + asusd");
    {
        char sum[160];
        CHECK(profile_summary("scope", sum, sizeof(sum)) == 0 &&
                  strstr(sum, "#1a2b3c") != NULL,
              "list summary shows the keyboard colour");
    }

    m.asusd_ac = -2;
    m.asusd_bat = -2;
    m.aura[0] = '\0';
    CHECK(profile_save_meta("scope", &m) == 0, "save_meta omitted fields");
    CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0 &&
              strstr(body, "ac-profile") == NULL &&
              strstr(body, "battery-profile") == NULL &&
              strstr(body, "aura =") == NULL,
          "omitted fields write no line at all");
    CHECK(profile_meta_parse("scope", &p) == 0 && p.aura[0] == '\0' &&
              p.asusd_ac == -2 && p.asusd_bat == -2,
          "parse keeps the omitted sentinels");

    CHECK(ut_write_file(pth,
                        "[light]\naura = Breathe Ice\n"
                        "[perf]\nac-profile = quiet\nbattery-profile = bogus\n") == 0,
          "write hand-edited ctr");
    CHECK(profile_meta_parse("scope", &p) == 0 &&
              !strcmp(p.aura, "breathe 00ffff") && p.asusd_ac == HW_QUIET &&
              p.asusd_bat == -2,
          "hand-written values normalise; a bad one is skipped");
    CHECK(ut_write_file(pth, "[light]\naura = disco ff0000\n") == 0,
          "write malformed ctr");
    CHECK(profile_meta_parse("scope", &p) == 0 && p.aura[0] == '\0',
          "malformed aura line is dropped, not applied");

    /* --- live capture: only the static effect has a writable number --- */
    hw_state_t lhw;
    memset(&lhw, 0, sizeof(lhw));
    lhw.has_aura = true;
    lhw.aura_mode = HW_AURA_MODE_STATIC;
    lhw.aura_rgb = 0x00ffff;
    lhw.asusd_ac = -1;
    lhw.asusd_bat = HW_QUIET;
    profile_meta_t lm;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(!strcmp(lm.aura, "static 00ffff") && lm.asusd_ac == -1 &&
              lm.asusd_bat == HW_QUIET,
          "live capture: static colour + asusd profiles");
    lhw.aura_mode = 4;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(lm.aura[0] == '\0', "live capture: other effect is not written back");
    lhw.aura_mode = HW_AURA_MODE_NONSTATIC;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(lm.aura[0] == '\0', "live capture: nameless non-static mode omitted");
    lhw.has_aura = false;
    lhw.aura_mode = HW_AURA_MODE_STATIC;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(lm.aura[0] == '\0', "live capture: no aura interface omitted");

    lhw.has_aura = true;
    lhw.aura_mode = HW_AURA_MODE_STATIC;
    lhw.aura_rgb = 0x00ffff;
    profile_meta_from_hw(&lhw, &lm);
    char d[192];
    profile_meta_diff(&lhw, &lm, d, sizeof(d));
    CHECK(profile_meta_diff_count(&lhw, &lm) == 0,
          "diff: matching aura + asusd is live");
    snprintf(lm.aura, sizeof(lm.aura), "static ff0000");
    lm.asusd_ac = HW_PERFORMANCE;
    profile_meta_diff(&lhw, &lm, d, sizeof(d));
    CHECK(strstr(d, "aura") != NULL && strstr(d, "asusd-ac") != NULL &&
              strstr(d, "asusd-bat") == NULL &&
              profile_meta_diff_count(&lhw, &lm) == 2,
          "diff: colour and AC profile changes");
    lhw.aura_mode = HW_AURA_MODE_NONSTATIC;
    CHECK(profile_meta_diff_count(&lhw, &lm) == 2,
          "diff: proven static/non-static mismatch counts once per field");
    lhw.aura_mode = 3;
    lhw.aura_rgb = 0xff0000;
    profile_meta_from_hw(&lhw, &lm);
    snprintf(lm.aura, sizeof(lm.aura), "breathe ff0000");
    CHECK(lm.aura[0] != '\0' && profile_meta_diff_count(&lhw, &lm) == 0,
          "diff: two nameless non-static effects cannot be told apart");
    lhw.aura_rgb = 0x00ff00;
    profile_meta_from_hw(&lhw, &lm);
    snprintf(lm.aura, sizeof(lm.aura), "breathe ff0000");
    CHECK(profile_meta_diff_count(&lhw, &lm) == 1, "diff: colour mismatch only");

    /* --- CPU-ceiling rules --- */
    hw_state_t chw;
    memset(&chw, 0, sizeof(chw));
    chw.cpu_n = 4;
    chw.cpu_ids[0] = 0; chw.cpu_ids[1] = 1; chw.cpu_ids[2] = 8; chw.cpu_ids[3] = 9;
    chw.cpu_mhz_min = 400;
    chw.cpu_mhz_max = 5386;
    chw.core_n = 2;
    chw.core_cpu[0] = 0; chw.core_cpu[1] = 8;
    chw.core_sib[0] = 1;  chw.core_sib[1] = 9;
    chw.core_ccd[0] = 0;  chw.core_ccd[1] = 1;
    chw.ccd_n = 2;

    profile_meta_t cm;
    profile_meta_init(&cm);
    char cerr[128] = "";
    CHECK(profile_core_rule(&cm, &chw, "4000", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 4000 && cm.core_n == 0,
          "core rule: aggregate");
    CHECK(profile_core_rule(&cm, &chw, "core 8 3000", cerr, sizeof(cerr)) == 0 &&
              cm.ccd_n == 0 && cm.core_n == 1 &&
              cm.core_ids[0] == 8 && cm.core_mhz[0] == 3000,
          "core rule: stores one canonical physical core entry");
    /* naming the SMT sibling (9) updates the same canonical core (8) */
    CHECK(profile_core_rule(&cm, &chw, "core 9 3100", cerr, sizeof(cerr)) == 0 &&
              cm.core_n == 1 && cm.core_ids[0] == 8 && cm.core_mhz[0] == 3100,
          "core rule: sibling id canonicalises to primary thread");
    CHECK(profile_core_rule(&cm, &chw, "ccd 1 2800", cerr, sizeof(cerr)) == 0 &&
              cm.ccd_n == 1 && cm.ccd_ids[0] == 1 && cm.ccd_mhz[0] == 2800 &&
              cm.core_n == 0,
          "core rule: ccd stores in ccd tier and clears prior core exceptions");
    CHECK(profile_core_rule(&cm, &chw, "core 0 3500, core 8 2600",
                            cerr, sizeof(cerr)) == 0 &&
              cm.ccd_n == 0 && cm.core_n == 2 &&
              cm.core_ids[0] == 0 && cm.core_mhz[0] == 3500 &&
              cm.core_ids[1] == 8 && cm.core_mhz[1] == 2600,
          "core rule: joined rules");
    profile_meta_t before = cm;
    CHECK(profile_core_rule(&cm, &chw, "5000, core 7 3000", cerr, sizeof(cerr)) != 0 &&
              cm.freq == before.freq && cm.core_n == before.core_n &&
              cerr[0] != '\0',
          "core rule: a bad rule leaves the model untouched");
    CHECK(profile_core_rule(&cm, &chw, "ccd 5 3000", cerr, sizeof(cerr)) != 0,
          "core rule: ccd out of range");
    CHECK(profile_core_rule(&cm, &chw, "core 8", cerr, sizeof(cerr)) != 0,
          "core rule: core without a value");
    CHECK(profile_core_rule(&cm, &chw, "abc", cerr, sizeof(cerr)) != 0,
          "core rule: garbage");
    CHECK(profile_core_rule(&cm, &chw, "", cerr, sizeof(cerr)) != 0,
          "core rule: empty");
    CHECK(profile_core_rule(&cm, &chw, "99999", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 5386,
          "core rule: clamped to cpuinfo max");
    CHECK(profile_core_rule(&cm, &chw, "10", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 400,
          "core rule: clamped to cpuinfo min");
    /* core 0 clamped to 400 == cm.freq (400), so compact strips it leaving core 8 */
    CHECK(profile_core_rule(&cm, &chw, "5000, core 0 1", cerr, sizeof(cerr)) == 0 &&
              cm.core_n == 2 && cm.core_ids[0] == 0 && cm.core_mhz[0] == 400 &&
              cm.core_ids[1] == 8 && cm.core_mhz[1] == 2600,
          "core rule: per-core clamp");
    CHECK(profile_core_rule(&cm, &chw, "max", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 5386,
          "core rule: max");
    CHECK(profile_save_meta("cores", &cm) == 0 &&
              profile_meta_parse("cores", &p) == 0 && p.core_n == cm.core_n &&
              p.core_ids[1] == cm.core_ids[1] &&
              p.core_mhz[1] == cm.core_mhz[1] && p.freq == cm.freq &&
              !strcmp(p.topo, cm.topo),
          "core rule: result + # topo: round-trip through .ctr");
    CHECK(profile_core_rule(&cm, &chw, "ccd 1 2800, clear", cerr, sizeof(cerr)) == 0 &&
              cm.ccd_n == 0 && cm.core_n == 0 && cm.freq == 5386,
          "core rule: clear drops both ccd and per-core lists");
    chw.core_n = 0; /* topology unknown: thread ids still work */
    CHECK(profile_core_rule(&cm, &chw, "core 9 2000", cerr, sizeof(cerr)) == 0 &&
              cm.core_n == 1 && cm.core_ids[0] == 9 && cm.core_mhz[0] == 2000,
          "core rule: works without topology");
    CHECK(profile_core_rule(&cm, &chw, "ccd 0 2000", cerr, sizeof(cerr)) != 0,
          "core rule: ccd needs topology");
    CHECK(profile_core_rule(NULL, &chw, "4000", cerr, sizeof(cerr)) != 0 &&
              profile_core_rule(&cm, NULL, "4000", cerr, sizeof(cerr)) != 0,
          "core rule: NULL arguments");

    CHECK(profile_delete("scope") == 0 && profile_delete("cores") == 0,
          "scope cleanup");
    char pdir[400];
    snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
    rmdir(pdir);
    rmdir(tmp);
}

static void *log_hammer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 200; i++)
        ut_log("hammer %d", i);
    return NULL;
}

static void check_progress_and_log(void)
{
    char t[96];
    int pct;

    ut_progress_clear();
    ut_progress_get(t, sizeof(t), &pct);
    CHECK(t[0] == '\0' && pct == -1, "progress cleared");

    ut_progress("step %d of %d", 3, 8);
    ut_progress_pct(42);
    ut_progress_get(t, sizeof(t), &pct);
    CHECK(!strcmp(t, "step 3 of 8") && pct == 42, "progress roundtrip");

    /* concurrent ring writes must not corrupt or exceed the ring */
    pthread_t th;
    CHECK(pthread_create(&th, NULL, log_hammer, NULL) == 0, "hammer spawn");
    for (int i = 0; i < 200; i++)
        ut_log("main %d", i);
    pthread_join(th, NULL);
    int n = ut_log_count();
    CHECK(n >= 1 && n <= 24, "log count within the ring");
    for (int i = 0; i < 3; i++) {
        const char *l = ut_log_get(i);
        CHECK(l[0] >= '0' && l[0] <= '9', "log entry has a timestamp");
    }
}

static void check_fan_presets(void)
{
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_QUIET), "Quiet"), "preset quiet name");
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_BALANCED), "Balanced"), "preset bal name");
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_PERF), "Performance"), "preset perf name");
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_ACTIVE), "Active (Live)"), "preset active name");

    /* RON parse test with sample RON text */
    static const char *SAMPLE_RON =
        "(\n"
        "    profiles: (\n"
        "        balanced: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (20, 40, 60, 80, 100, 120, 140, 160),\n"
        "                temp: (30, 40, 50, 60, 70, 80, 90, 100),\n"
        "                enabled: true,\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (15, 30, 45, 60, 75, 90, 105, 120),\n"
        "                temp: (35, 45, 55, 65, 75, 85, 95, 105),\n"
        "                enabled: true,\n"
        "            ),\n"
        "        ],\n"
        "        quiet: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (10, 20, 30, 40, 50, 60, 70, 80),\n"
        "                temp: (35, 45, 55, 65, 75, 85, 95, 105),\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (12, 22, 32, 42, 52, 62, 72, 82),\n"
        "                temp: (36, 46, 56, 66, 76, 86, 96, 105),\n"
        "            ),\n"
        "        ],\n"
        "    ),\n"
        ")\n";

    fan_curve_t cpu = {0}, gpu = {0};
    bool c_en = true, g_en = true;
    CHECK(fan_ron_parse(SAMPLE_RON, FAN_PRESET_BALANCED, &cpu, &gpu, &c_en, &g_en) == 0,
          "ron parse balanced");
    CHECK(cpu.n == 8 && cpu.temp_c[0] == 30 && cpu.pwm[0] == 20, "ron bal cpu pt 0");
    CHECK(cpu.temp_c[7] == 100 && cpu.pwm[7] == 160, "ron bal cpu pt 7");
    CHECK(gpu.n == 8 && gpu.temp_c[0] == 35 && gpu.pwm[0] == 15, "ron bal gpu pt 0");
    CHECK(gpu.temp_c[7] == 105 && gpu.pwm[7] == 120, "ron bal gpu pt 7");
    CHECK(c_en && g_en, "ron bal both enabled");

    memset(&cpu, 0, sizeof(cpu));
    memset(&gpu, 0, sizeof(gpu));
    CHECK(fan_ron_parse(SAMPLE_RON, FAN_PRESET_QUIET, &cpu, &gpu, &c_en, &g_en) == 0,
          "ron parse quiet");
    CHECK(cpu.n == 8 && cpu.pwm[0] == 10, "ron quiet cpu");
    CHECK(gpu.n == 8 && gpu.pwm[0] == 12, "ron quiet gpu");
    CHECK(c_en && g_en, "ron quiet enabled defaults true (field absent)");

    /* perf not in sample text -> returns -1 */
    CHECK(fan_ron_parse(SAMPLE_RON, FAN_PRESET_PERF, &cpu, &gpu, NULL, NULL) == -1,
          "ron parse missing perf");

    /* enabled:false parsing + per-fan attribution (GPU off, CPU on) */
    static const char *DISABLED_RON =
        "(\n"
        "    profiles: (\n"
        "        performance: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (10, 20, 30, 40, 50, 60, 70, 80),\n"
        "                temp: (40, 50, 60, 70, 80, 90, 100, 105),\n"
        "                enabled: true,\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (12, 22, 32, 42, 52, 62, 72, 82),\n"
        "                temp: (45, 55, 65, 75, 85, 95, 100, 105),\n"
        "                enabled: false,\n"
        "            ),\n"
        "        ],\n"
        "    ),\n"
        ")\n";
    c_en = g_en = true;
    CHECK(fan_ron_parse(DISABLED_RON, FAN_PRESET_PERF, &cpu, &gpu, &c_en, &g_en) == 0,
          "ron parse disabled perf");
    CHECK(c_en && !g_en, "ron disabled gpu only");

    /* built-in snapshot: Balanced was synced to the live ron on
     * 2026-10-17 (the old GPU table was a different machine's step
     * curve) — pin every point so drift is caught */
    fan_curve_t b_cpu = {0}, b_gpu = {0};
    CHECK(fan_preset_builtin(FAN_PRESET_BALANCED, &b_cpu, &b_gpu) == 0, "builtin balanced");
    static const int bal_ct[8] = { 40, 54, 61, 67, 71, 75, 80, 90 };
    static const int bal_cp[8] = { 22, 75, 80, 98, 125, 160, 190, 210 };
    static const int bal_gt[8] = { 51, 53, 59, 64, 66, 70, 74, 83 };
    static const int bal_gp[8] = { 33, 53, 73, 93, 140, 180, 215, 245 };
    bool bal_ok = b_cpu.n == 8 && b_gpu.n == 8;
    for (int i = 0; i < 8 && bal_ok; i++)
        bal_ok = b_cpu.temp_c[i] == bal_ct[i] && b_cpu.pwm[i] == bal_cp[i] &&
                 b_gpu.temp_c[i] == bal_gt[i] && b_gpu.pwm[i] == bal_gp[i];
    CHECK(bal_ok, "builtin balanced pinned (synced 2026-10-17)");
    fan_curve_t q_cpu = {0}, pfc = {0};
    CHECK(fan_preset_builtin(FAN_PRESET_QUIET, &q_cpu, NULL) == 0 &&
              q_cpu.n == 8 && q_cpu.temp_c[0] == 38 && q_cpu.pwm[7] == 100,
          "builtin quiet spot pins");
    CHECK(fan_preset_builtin(FAN_PRESET_PERF, NULL, &pfc) == 0 &&
              pfc.n == 8 && pfc.temp_c[7] == 105 && pfc.pwm[0] == 78,
          "builtin perf spot pins");
    CHECK(fan_preset_builtin(FAN_PRESET_ACTIVE, &q_cpu, &pfc) == -1,
          "builtin rejects active");

    /* fan_preset_get for Quiet, Balanced, Performance (source is the
     * real /etc/asusd file when present, else the pinned snapshot) */
    fan_curve_t p_cpu = {0}, p_gpu = {0};
    fan_preset_info_t info = {0};
    CHECK(fan_preset_get(NULL, FAN_PRESET_QUIET, &p_cpu, &p_gpu, &info) == 0, "preset get quiet");
    CHECK(p_cpu.n == 8 && p_gpu.n == 8, "quiet 8 points");
    CHECK(p_cpu.temp_c[0] < p_cpu.temp_c[7], "quiet cpu sorted");
    CHECK(p_gpu.temp_c[0] < p_gpu.temp_c[7], "quiet gpu sorted");
    CHECK(info.src == FAN_PSRC_RON || info.src == FAN_PSRC_BUILTIN, "quiet src ron|builtin");

    CHECK(fan_preset_get(NULL, FAN_PRESET_BALANCED, &p_cpu, &p_gpu, &info) == 0, "preset get balanced");
    CHECK(p_cpu.n == 8 && p_gpu.n == 8, "balanced 8 points");
    CHECK(info.src == FAN_PSRC_RON || info.src == FAN_PSRC_BUILTIN, "balanced src ron|builtin");

    CHECK(fan_preset_get(NULL, FAN_PRESET_PERF, &p_cpu, &p_gpu, NULL) == 0, "preset get perf");
    CHECK(p_cpu.n == 8 && p_gpu.n == 8, "perf 8 points");

    /* Active preset with hw: live hwmon when the machine has it, else
     * the seeded init snapshot (machine-dependent, both valid) */
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    fan_from_csv(&hw.fan_cpu_stock, "30,50,70", "40,80,120");
    fan_from_csv(&hw.fan_gpu_stock, "35,55,75", "50,90,130");
    CHECK(fan_preset_get(&hw, FAN_PRESET_ACTIVE, &p_cpu, &p_gpu, &info) == 0, "preset get active");
    CHECK(p_cpu.n >= 3 && p_cpu.temp_c[0] >= FAN_TMIN && p_cpu.temp_c[p_cpu.n - 1] <= FAN_TMAX,
          "active cpu returns valid curve points");
    CHECK(p_gpu.n >= 3 && p_gpu.temp_c[0] >= FAN_TMIN && p_gpu.temp_c[p_gpu.n - 1] <= FAN_TMAX,
          "active gpu returns valid curve points");
    CHECK(info.src == FAN_PSRC_HWMON || info.src == FAN_PSRC_STOCK, "active src hwmon|stock");

    /* Active preset with hw == NULL falls back to default curve */
    fan_curve_t d_cpu = {0}, d_gpu = {0};
    CHECK(fan_preset_get(NULL, FAN_PRESET_ACTIVE, &d_cpu, &d_gpu, &info) == 0, "active NULL hw");
    CHECK(d_cpu.n == 8 && d_cpu.temp_c[0] == 30, "active NULL falls back to default");
    CHECK(info.src == FAN_PSRC_DEFAULT, "active NULL src default");


    /* Verify startup honesty: settings_load does not overwrite live hwmon curves or set fan_staged */
    char tmp[] = "/tmp/ctron-test-staged-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp staged");
    setenv("CTRON_CONFIG", tmp, 1);

    memset(&hw, 0, sizeof(hw));
    fan_from_csv(&hw.fan_cpu, "40,60,80", "80,140,220");
    fan_from_csv(&hw.fan_gpu, "45,75", "60,200");
    CHECK(settings_save(&hw) == 0, "settings save staged test");

    /* Simulate hw_init with live hwmon curves present */
    hw_state_t live_hw;
    memset(&live_hw, 0, sizeof(live_hw));
    live_hw.has_fan_curve = true;
    fan_from_csv(&live_hw.fan_cpu, "35,65", "50,150");
    fan_from_csv(&live_hw.fan_gpu, "40,70", "60,160");
    live_hw.fan_staged = false;

    CHECK(settings_load(&live_hw) == 0, "settings load on live hw");
    CHECK(!live_hw.fan_staged, "live hw startup does not set fan_staged");
    CHECK(live_hw.fan_cpu.n == 2 && live_hw.fan_cpu.temp_c[0] == 35, "live cpu curve preserved");
    CHECK(live_hw.fan_gpu.n == 2 && live_hw.fan_gpu.temp_c[0] == 40, "live gpu curve preserved");
}

static void check_no_sudo(void)
{
    int saved = g_prefs.write_pref;
    g_prefs.write_pref = PREF_NO_SUDO;
    CHECK(ut_sudo_fallback_allowed() == 0, "PREF_NO_SUDO disables sudo");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.ppt_mode = HW_PPT_RYZENADJ;
    hw.has_nvidia_smi = true;
    hw.gpu_mhz_max = 2400;

    CHECK(ctrl_set_ppt(&hw, 45, 55, 55) != 0, "no-sudo blocks ryzenadj ppt");
    CHECK(strstr(ut_log_get(0), "write_pref=no sudo") != NULL,
          "no-sudo ppt logs honest reason");

    {
        int smin, smax, pmin, pmax, fmin, fmax;
        bool bios_lim = ctrl_ppt_limits(&hw, &smin, &smax, &pmin, &pmax,
                                        &fmin, &fmax);
        char perr[128] = "";
        CHECK(ctrl_ppt_off(&hw) != 0, "ctrl_ppt_off blocked");
        if (bios_lim) {
            CHECK(strstr(ut_log_get(0), "write_pref=no sudo") != NULL,
                  "no-sudo ppt_off logs honest reason");
        } else {
            CHECK(strstr(ut_log_get(0), "BIOS exposes no safe maxima") != NULL,
                  "ppt_off refuses without BIOS max_value");
            CHECK(cmd_validate(&hw, "ppt", "off", perr, sizeof(perr)) != 0 &&
                      strstr(perr, "BIOS exposes no safe maxima") != NULL,
                  "dry-run ppt off refuses without BIOS max_value");
        }
    }

    if (ut_have_cmd("nvidia-smi")) {
        CHECK(ctrl_gpu_clock_lock(&hw, 1500) != 0, "no-sudo blocks gpu lock");
        CHECK(strstr(ut_log_get(0), "write_pref=no sudo") != NULL,
              "no-sudo gpu lock logs honest reason");
        CHECK(ctrl_gpu_clock_reset(&hw) != 0, "no-sudo blocks gpu reset");
        CHECK(strstr(ut_log_get(0), "write_pref=no sudo") != NULL,
              "no-sudo gpu reset logs honest reason");
    }

    CHECK(db_start() != 0, "no-sudo blocks db_start");
    CHECK(strstr(ut_log_get(0), "write_pref=no sudo") != NULL,
          "no-sudo db_start logs honest reason");

    g_prefs.write_pref = saved;
    CHECK(ut_sudo_fallback_allowed() != 0, "sudo fallback restored");

    long t1 = ut_mono_ms();
    long t2 = ut_mono_ms();
    CHECK(t1 > 0 && t2 >= t1, "ut_mono_ms monotonic non-decreasing");

    /* pure-C PATH lookup (no popen/shell) */
    char binp[256] = {0};
    CHECK(ut_find_in_path("sh", binp, sizeof(binp)) == 0 && binp[0] == '/',
          "ut_find_in_path resolves sh");
    CHECK(ut_have_cmd("sh"), "ut_have_cmd true for sh");
    CHECK(!ut_have_cmd("ctron-nonexistent-binary-xyz"),
          "ut_have_cmd false for missing binary");
    CHECK(ut_find_in_path("/tmp", binp, sizeof(binp)) != 0,
          "ut_find_in_path rejects directory even if +x");
    CHECK(ut_find_in_path("", binp, sizeof(binp)) != 0 &&
              ut_find_in_path(NULL, binp, sizeof(binp)) != 0,
          "ut_find_in_path rejects empty/null");

    /* dry-run validation & .ctr extended scope */
    {
        hw_state_t dhw;
        memset(&dhw, 0, sizeof(dhw));
        dhw.cpu_n = 2;
        dhw.cpu_ids[0] = 0;
        dhw.cpu_ids[1] = 2;
        dhw.panel_od = true;
        dhw.cpu_boost = false;
        dhw.gpu_clock_lock = 1800;
        dhw.ppt_spl = 60;
        dhw.ppt_sppt = 75;
        dhw.ppt_fppt = 75;
        dhw.cpu_mhz_limit = 4200;
        dhw.bat_limit = 80;
        fan_default(&dhw.fan_cpu);
        fan_default(&dhw.fan_gpu);

        char derr[128];
        CHECK(cmd_validate(&dhw, "profile", "quiet", derr, sizeof(derr)) == 0,
              "cmd_validate accepts valid profile");
        CHECK(cmd_validate(&dhw, "freq", "core 2 2400", derr, sizeof(derr)) == 0,
              "cmd_validate accepts present core freq");
        CHECK(cmd_validate(&dhw, "freq", "core 99 2400", derr, sizeof(derr)) != 0,
              "cmd_validate rejects absent core freq");
        CHECK(cmd_validate(&dhw, "gpu-clock", "1800", derr, sizeof(derr)) == 0 &&
                  cmd_validate(&dhw, "gpu-clock", "reset", derr, sizeof(derr)) == 0 &&
                  cmd_validate(&dhw, "gpu-clock", "50", derr, sizeof(derr)) != 0,
              "cmd_validate gpu-clock bounds");
        CHECK(mode_dry_run(&dhw, "profile quiet, epp power, ppt B60, gpu-clock 1800",
                           NULL, derr, sizeof(derr)) == 0,
              "mode_dry_run accepts valid multi-step mode");
        CHECK(mode_dry_run(&dhw, "profile quiet, hz 99999",
                           NULL, derr, sizeof(derr)) != 0,
              "mode_dry_run rejects invalid step");

        char tmpx[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmpx) != NULL, "scope mkdtemp");
        setenv("CTRON_CONFIG", tmpx, 1);
        CHECK(profile_export("ext", &dhw) == 0, "extended snapshot export");
        char epth[460], ebody[2048] = {0};
        snprintf(epth, sizeof(epth), "%s/profiles/ext.ctr", tmpx);
        CHECK(ut_read_file_all(epth, ebody, sizeof(ebody)) == 0, "ext read");
        CHECK(strstr(ebody, "panel-od = on\n") != NULL &&
                  strstr(ebody, "cpu-boost = off\n") != NULL &&
                  strstr(ebody, "gpu-clock = 1800\n") != NULL &&
                  strstr(ebody, "ppt = 60,75,75\n") != NULL,
              "ext export includes panel-od/cpu-boost/gpu-clock/ppt");
        CHECK(profile_dry_run("ext", &dhw, NULL, derr, sizeof(derr)) == 0,
              "profile_dry_run passes on extended snapshot");

        profile_meta_t em;
        CHECK(profile_meta_parse("ext", &em) == 0 &&
                  em.panel_od == 1 && em.cpu_boost == 0 &&
                  em.gpu_clock == 1800 && em.ppt_spl == 60,
              "ext meta parse captures new fields");
        char ediff[192];
        profile_meta_diff(&dhw, &em, ediff, sizeof(ediff));
        CHECK(strcmp(ediff, "≡ live") == 0, "ext diff matches identical live");
        dhw.panel_od = false;
        dhw.cpu_boost = true;
        dhw.gpu_clock_lock = 0;
        dhw.ppt_spl = 45;
        profile_meta_diff(&dhw, &em, ediff, sizeof(ediff));
        CHECK(strstr(ediff, "panel-od") != NULL &&
                  strstr(ediff, "cpu-boost") != NULL &&
                  strstr(ediff, "gpu-clock") != NULL &&
                  strstr(ediff, "ppt") != NULL,
              "ext diff detects all 4 new fields");
        /* stale live PPT (-1) must NOT produce a false PPT diff */
        dhw.ppt_spl = -1;
        profile_meta_diff(&dhw, &em, ediff, sizeof(ediff));
        CHECK(strstr(ediff, "ppt") == NULL, "stale live PPT omitted from diff");

        /* export with stale PPT (-1) & unlocked GPU (0) must NOT write them */
        CHECK(profile_export("stale", &dhw) == 0, "stale export");
        char spth[460], sbody[2048] = {0};
        snprintf(spth, sizeof(spth), "%s/profiles/stale.ctr", tmpx);
        CHECK(ut_read_file_all(spth, sbody, sizeof(sbody)) == 0, "stale read");
        CHECK(strstr(sbody, "ppt =") == NULL &&
                  strstr(sbody, "gpu-clock =") == NULL,
              "stale PPT and unlocked GPU omitted on export");

        unlink(epth);
        unlink(spth);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmpx);
        rmdir(pdir);
        rmdir(tmpx);
    }

    /* privilege denial indicator for exit code 3 */
    ut_priv_denied_clear();
    CHECK(!ut_priv_denied(), "priv_denied starts clear");
    g_prefs.write_pref = PREF_NO_SUDO;
    CHECK(db_start() != 0 && ut_priv_denied(),
          "no-sudo db_start marks priv_denied");
    ut_priv_denied_clear();
    g_prefs.write_pref = saved;
}

static void check_ppt_on_honesty(void)
{
    /* "ppt on" restores only what ctron applied earlier this boot: with
     * nothing saved it must refuse — with the same verdict for --dry-run
     * and the real write (both reach cmd_ppt before any hardware door) */
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    char err[192] = "";
    CHECK(cmd_validate(&hw, "ppt", "on", err, sizeof(err)) != 0 &&
              strstr(err, "nothing to restore") != NULL,
          "ppt on refuses without same-boot values");
    hw.ppt_saved_spl = 45;
    hw.ppt_saved_sppt = 55;
    hw.ppt_saved_fppt = 55;
    err[0] = '\0';
    CHECK(cmd_validate(&hw, "ppt", "on", err, sizeof(err)) == 0,
          "ppt on validates with saved values");
}

static void check_ts_add_ms(void)
{
    /* the main loop once carried tv_nsec in a single step, which left an
     * invalid timespec behind for poll_ms = 2000 and turned every
     * notcurses_get() into an immediate EINVAL */
    struct {
        struct timespec in;
        long ms;
        struct timespec want;
    } cases[] = {
        { { 10, 999999999L }, 2000, { 12, 999999999L } },
        { { 5, 500000000L }, 2000, { 7, 500000000L } },
        { { 5, 999999999L }, 1, { 6, 999999L } },
        { { 5, 250000000L }, 250, { 5, 500000000L } },
        { { 5, 750000000L }, 250, { 6, 0 } },
        { { 5, 123456789L }, 0, { 5, 123456789L } },
        { { 5, 123456789L }, 1500, { 6, 623456789L } },
        { { 5, 999999999L }, -5, { 5, 999999999L } },
    };
    bool all = true;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct timespec ts = cases[i].in;
        ut_ts_add_ms(&ts, cases[i].ms);
        if (ts.tv_sec != cases[i].want.tv_sec ||
            ts.tv_nsec != cases[i].want.tv_nsec ||
            ts.tv_nsec >= 1000000000L) {
            all = false;
            fprintf(stderr, "  ut_ts_add_ms case %zu: %ld.%09ld + %ld ms -> "
                            "%ld.%09ld, want %ld.%09ld\n",
                    i, (long)cases[i].in.tv_sec, cases[i].in.tv_nsec, cases[i].ms,
                    (long)ts.tv_sec, ts.tv_nsec,
                    (long)cases[i].want.tv_sec, cases[i].want.tv_nsec);
        }
    }
    CHECK(all, "ut_ts_add_ms keeps tv_nsec < 1e9 for every poll_ms");

    struct timespec live;
    clock_gettime(CLOCK_MONOTONIC, &live);
    long before = ut_mono_ms();
    ut_ts_add_ms(&live, 2000);
    CHECK((long)live.tv_sec * 1000L + live.tv_nsec / 1000000L >= before + 2000,
          "ut_ts_add_ms lands a real 2000 ms ahead on the monotonic clock");
}

static void check_tinput(void)
{
    tinput_t t;
    char fmt[64];

    tin_set(&t, "hello");
    CHECK(t.len == 5 && t.cur == 5 && strcmp(t.buf, "hello") == 0,
          "tin_set places cursor at end");
    tin_format(&t, fmt, sizeof(fmt), true);
    CHECK(strcmp(fmt, "hello_") == 0, "tin_format end cursor");
    tin_format(&t, fmt, sizeof(fmt), false);
    CHECK(strcmp(fmt, "hello") == 0, "tin_format inactive");

    /* Left + mid-string insert + format */
    CHECK(tin_op(&t, TIN_KEY_LEFT) && tin_op(&t, TIN_KEY_LEFT), "move left x2");
    CHECK(t.cur == 3, "cur at 3");
    tin_format(&t, fmt, sizeof(fmt), true);
    CHECK(strcmp(fmt, "hel|lo") == 0, "tin_format mid cursor");
    CHECK(tin_op(&t, 'X'), "mid insert");
    CHECK(strcmp(t.buf, "helXlo") == 0 && t.cur == 4 && t.len == 6,
          "mid insert shifts tail");

    /* Backspace at mid, Delete at mid */
    CHECK(tin_op(&t, TIN_KEY_BACKSPACE), "mid backspace");
    CHECK(strcmp(t.buf, "hello") == 0 && t.cur == 3 && t.len == 5,
          "mid backspace removes X");
    CHECK(tin_op(&t, TIN_KEY_DEL), "mid delete");
    CHECK(strcmp(t.buf, "helo") == 0 && t.cur == 3 && t.len == 4,
          "mid delete removes char under cursor");

    /* Home / End / Ctrl+A / Ctrl+E + boundary clamping */
    CHECK(tin_op(&t, TIN_KEY_HOME) && t.cur == 0, "Home -> 0");
    CHECK(tin_op(&t, TIN_KEY_LEFT) && t.cur == 0, "Left clamps at 0");
    CHECK(tin_op(&t, TIN_KEY_BACKSPACE) && strcmp(t.buf, "helo") == 0,
          "BS at 0 is no-op");
    CHECK(tin_op(&t, '>') && strcmp(t.buf, ">helo") == 0 && t.cur == 1,
          "insert at 0");
    CHECK(tin_op(&t, 0x05) && t.cur == 5, "Ctrl+E -> end");
    CHECK(tin_op(&t, TIN_KEY_RIGHT) && t.cur == 5, "Right clamps at len");
    CHECK(tin_op(&t, TIN_KEY_DEL) && strcmp(t.buf, ">helo") == 0,
          "DEL at end is no-op");
    CHECK(tin_op(&t, 0x01) && t.cur == 0, "Ctrl+A -> 0");
    CHECK(tin_op(&t, TIN_KEY_DEL) && strcmp(t.buf, "helo") == 0,
          "DEL at 0 removes '>'");

    /* Ctrl+W (delete previous word) and Ctrl+U (kill to start) and Ctrl+K */
    tin_set(&t, "profile balanced,  hz 165");
    CHECK(tin_op(&t, 0x17) && strcmp(t.buf, "profile balanced,  hz ") == 0,
          "Ctrl+W deletes last word");
    CHECK(tin_op(&t, 0x17) && strcmp(t.buf, "profile balanced,  ") == 0,
          "Ctrl+W skips trailing space then deletes word");
    CHECK(tin_op(&t, 0x17) && strcmp(t.buf, "profile ") == 0,
          "Ctrl+W deletes previous word");
    tin_set(&t, "abc def ghi");
    CHECK(tin_op(&t, TIN_KEY_HOME) && tin_op(&t, TIN_KEY_RIGHT) &&
              tin_op(&t, TIN_KEY_RIGHT) && tin_op(&t, TIN_KEY_RIGHT) &&
              tin_op(&t, TIN_KEY_RIGHT),
          "move to 'def'");
    CHECK(tin_op(&t, 0x15) && strcmp(t.buf, "def ghi") == 0 && t.cur == 0,
          "Ctrl+U kills to start");
    CHECK(tin_op(&t, TIN_KEY_RIGHT) && tin_op(&t, TIN_KEY_RIGHT) &&
              tin_op(&t, TIN_KEY_RIGHT) && tin_op(&t, 0x0b),
          "Ctrl+K kills to end");
    CHECK(strcmp(t.buf, "def") == 0 && t.cur == 3 && t.len == 3,
          "Ctrl+K result");

    /* Buffer-full guard: never overflows MODE_STEPS_MAX */
    tin_clear(&t);
    for (int i = 0; i < MODE_STEPS_MAX + 20; i++)
        CHECK(tin_op(&t, 'a'), "fill char consumed");
    CHECK(t.len == sizeof(t.buf) - 1 && t.cur == t.len &&
              t.buf[sizeof(t.buf) - 1] == '\0',
          "buffer full stays null-terminated and bounded");
    CHECK(tin_is_edit_op(TIN_KEY_LEFT) && tin_is_edit_op(0x15) &&
              !tin_is_edit_op('a'),
          "tin_is_edit_op classifies edit keys");
}

static void check_fcurves_and_fan_fixes(void)
{
    /* 1. Left-nudge cascade on tightly packed curve (no freeze) */
    fan_curve_t fc = {0};
    CHECK(fan_from_csv(&fc, "61,62,63,64,65,66,67,68",
                       "53,53,53,53,53,53,53,53") == 8,
          "packed curve parse");
    int idx = fan_nudge_point(&fc, 4, -1, 0);
    CHECK(idx == 4 && fc.temp_c[4] == 64 && fc.temp_c[3] == 63 &&
              fc.temp_c[0] == 60,
          "left nudge cascades packed neighbours left instead of freezing");
    idx = fan_nudge_point(&fc, 2, +2, 0);
    CHECK(fc.temp_c[idx] == 64 && fc.temp_c[3] == 65 && fc.temp_c[4] == 66,
          "right nudge cascades packed neighbours right");

    /* 2. Monotonic non-decreasing PWM enforcement */
    CHECK(fan_from_csv(&fc, "40,60,80", "50,100,150") == 3, "mono setup");
    idx = fan_nudge_point(&fc, 1, 0, +80); /* 100 -> 180 > 150 */
    CHECK(idx == 1 && fc.pwm[1] == 180 && fc.pwm[2] == 180 && fc.pwm[0] == 50,
          "raising middle PWM lifts higher-temp neighbours");
    idx = fan_nudge_point(&fc, 1, 0, -150); /* 180 -> 30 < 50 */
    CHECK(idx == 1 && fc.pwm[1] == 30 && fc.pwm[0] == 30 && fc.pwm[2] == 180,
          "lowering middle PWM lowers lower-temp neighbours");

    /* 3. 2-point minimum floor on delete + 8-point hardware expansion */
    CHECK(fan_del_point(&fc, 2) >= 0 && fc.n == 2, "del down to 2 points");
    CHECK(fan_del_point(&fc, 1) >= 0 && fc.n == 2, "del floor keeps 2 points");
    fan_curve_t hw8 = {0};
    fan_to_hw8(&fc, &hw8);
    CHECK(hw8.n == FAN_POINTS, "fan_to_hw8 expands 2pt to 8pt");
    for (int i = 1; i < hw8.n; i++) {
        CHECK(hw8.temp_c[i] > hw8.temp_c[i - 1], "hw8 temps strictly inc");
        CHECK(hw8.pwm[i] >= hw8.pwm[i - 1], "hw8 pwms monotonic");
    }

    /* 4. Pure helpers: pct <-> pwm, eval, equal, uncorrupted factory presets */
    CHECK(fan_pwm_to_pct(0) == 0 && fan_pwm_to_pct(255) == 100 &&
              fan_pct_to_pwm(0) == 0 && fan_pct_to_pwm(50) == 128 &&
              fan_pct_to_pwm(100) == 255,
          "fan pct<->pwm helpers");
    fan_curve_t lin = {0};
    fan_from_csv(&lin, "40,80", "50,250");
    CHECK(fan_eval_pwm(&lin, 30) == 50 && fan_eval_pwm(&lin, 60) == 150 &&
              fan_eval_pwm(&lin, 95) == 250,
          "fan_eval_pwm linear interpolation + clamp");
    fan_curve_t lin2 = lin;
    CHECK(fan_curves_equal(&lin, &lin2), "fan_curves_equal identical");
    lin2.pwm[1] = 240;
    CHECK(!fan_curves_equal(&lin, &lin2), "fan_curves_equal detects diff");

    fan_preset_info_t pinfo = {0};
    fan_curve_t p_cpu = {0}, p_gpu = {0}, b_cpu = {0}, b_gpu = {0};
    CHECK(fan_preset_get(NULL, FAN_PRESET_PERF, &p_cpu, &p_gpu, &pinfo) == 0 &&
              pinfo.src == FAN_PSRC_BUILTIN &&
              fan_preset_builtin(FAN_PRESET_PERF, &b_cpu, &b_gpu) == 0 &&
              fan_curves_equal(&p_cpu, &b_cpu) &&
              fan_curves_equal(&p_gpu, &b_gpu),
          "fan_preset_get returns uncorrupted builtin factory curves");

    /* 5. Saved Fan Curves (.fc) CRUD, diff, dry-run, and --fan validation */
    char tmp[] = "/tmp/ctron-test-fc-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp fcurves");
    setenv("CTRON_CONFIG", tmp, 1);

    char gen[FCURVE_NAME_MAX] = "";
    fcurve_gen_name(gen, sizeof(gen));
    CHECK(gen[0] != '\0' && strstr(gen, "-fan-") != NULL,
          "fcurve_gen_name generates valid fan name");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.has_fan_curve = true;
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = true;
    fan_from_csv(&hw.fan_cpu, "35,50,60,70,78,85,92,100",
                 "30,60,90,120,160,195,225,255");
    fan_from_csv(&hw.fan_gpu, "40,55,65,72,80,88,95,102",
                 "35,70,105,140,175,210,235,255");

    CHECK(fcurve_export("curve-1", &hw) == 0, "fcurve_export");
    CHECK(fcurve_set_note("curve-1", "test note") == 0, "fcurve_set_note init");

    /* Save a GPU-only curve inside a group folder */
    fcurve_meta_t gm;
    fcurve_meta_init(&gm);
    snprintf(gm.note, sizeof(gm.note), "gpu only");
    gm.cpu_on = -1;
    gm.has_cpu = false;
    gm.gpu_on = 1;
    gm.has_gpu = true;
    fan_from_csv(&gm.gpu, "45,75", "64,200");
    CHECK(fcurve_save("oyun/sessiz", &gm) == 0, "fcurve_save grouped");

    char names[16][FCURVE_NAME_MAX];
    int n = fcurve_list(names, 16);
    CHECK(n == 2 && !strcmp(names[0], "curve-1") &&
              !strcmp(names[1], "oyun/sessiz"),
          "fcurve_list sorted including group");

    fcurve_meta_t parsed;
    CHECK(fcurve_parse("curve-1", &parsed) == 0 &&
              !strcmp(parsed.note, "test note") && parsed.saved[0] != '\0' &&
              parsed.cpu_on == 1 && parsed.gpu_on == 1 &&
              fan_curves_equal(&parsed.cpu, &hw.fan_cpu) &&
              fan_curves_equal(&parsed.gpu, &hw.fan_gpu),
          "fcurve_parse roundtrip");

    fcurve_meta_t gparsed;
    CHECK(fcurve_parse("oyun/sessiz", &gparsed) == 0 &&
              gparsed.cpu_on == -1 && !gparsed.has_cpu &&
              gparsed.gpu_on == 1 && gparsed.has_gpu &&
              gparsed.gpu.n == FAN_POINTS,
          "fcurve_parse selective skip + 8pt expansion");

    /* Diff against live hw */
    char diff[128] = "";
    fcurve_diff(&hw, &parsed, diff, sizeof(diff));
    CHECK(fcurve_diff_count(&hw, &parsed) == 0 && !strcmp(diff, "≡ live"),
          "fcurve_diff matches live");
    hw.fan_gpu.pwm[3] = 155;
    fcurve_diff(&hw, &parsed, diff, sizeof(diff));
    CHECK(fcurve_diff_count(&hw, &parsed) == 1 &&
              strstr(diff, "curve-gpu") != NULL,
          "fcurve_diff detects gpu curve change");

    /* Note update + rename with empty group folder cleanup */
    CHECK(fcurve_set_note("oyun/sessiz", "updated") == 0, "fcurve_set_note");
    CHECK(fcurve_rename("oyun/sessiz", "sessiz-v2") == 0, "fcurve_rename");
    char gdir[PATH_MAX];
    snprintf(gdir, sizeof(gdir), "%s/fan_curves/oyun", tmp);
    CHECK(!ut_path_exists(gdir), "empty fan_curves group dir removed");
    CHECK(fcurve_parse("sessiz-v2", &gparsed) == 0 &&
              !strcmp(gparsed.note, "updated"),
          "renamed fcurve preserves note");

    /* Dry-run and CLI cmd_validate("fan", "<saved-curve>") */
    char err[128] = "", dry_buf[256] = "";
    FILE *dryf = tmpfile();
    CHECK(dryf != NULL, "dryf tmpfile");
    if (dryf) {
        CHECK(fcurve_dry_run("sessiz-v2", dryf, err, sizeof(err)) == 0,
              "fcurve_dry_run succeeds");
        rewind(dryf);
        size_t nr = fread(dry_buf, 1, sizeof(dry_buf) - 1, dryf);
        dry_buf[nr] = '\0';
        CHECK(strstr(dry_buf, "fan-gpu") != NULL || strstr(dry_buf, "gpu") != NULL,
              "fcurve_dry_run outputs steps");
        fclose(dryf);
    }
    CHECK(cmd_validate(&hw, "fan", "sessiz-v2", err, sizeof(err)) == 0,
          "cmd_validate accepts saved fan curve name");
    CHECK(cmd_validate(&hw, "fan", "no-such-curve", err, sizeof(err)) != 0,
          "cmd_validate rejects unknown fan curve name");

    CHECK(fcurve_delete("curve-1") == 0 && fcurve_delete("sessiz-v2") == 0,
          "fcurve_delete cleans up");
    snprintf(gdir, sizeof(gdir), "%s/fan_curves", tmp);
    rmdir(gdir);
    rmdir(tmp);
}

static void check_boot_memory_and_startup_snap(void)
{
    char tmp[] = "/tmp/ctron-test-boot-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp boot");
    setenv("CTRON_CONFIG", tmp, 1);

    /* 1. startup_snapshot validation & hostile path rejection */
    settings_set_startup_snapshot("gaming");
    CHECK(!strcmp(g_prefs.startup_snapshot, "gaming"), "valid startup_snapshot");
    settings_set_startup_snapshot("oyun/sessiz_1.2");
    CHECK(!strcmp(g_prefs.startup_snapshot, "oyun/sessiz_1.2"), "grouped startup_snapshot");
    settings_set_startup_snapshot("../../etc/passwd");
    CHECK(g_prefs.startup_snapshot[0] == '\0', "rejects .. traversal");
    settings_set_startup_snapshot("/etc/shadow");
    CHECK(g_prefs.startup_snapshot[0] == '\0', "rejects leading slash");
    settings_set_startup_snapshot("foo/bar/");
    CHECK(g_prefs.startup_snapshot[0] == '\0', "rejects trailing slash");
    settings_set_startup_snapshot("a/../b");
    CHECK(g_prefs.startup_snapshot[0] == '\0', "rejects embedded ..");
    settings_set_startup_snapshot("bad space");
    CHECK(g_prefs.startup_snapshot[0] == '\0', "rejects whitespace");

    /* 2. Same-boot PPT & GPU clock memory + cpu_mhz_limit live protection */
    char bid[SETTINGS_BOOT_ID_MAX] = "";
    CHECK(settings_boot_id(bid, sizeof(bid)) == 0 && bid[0] != '\0',
          "settings_boot_id reads kernel boot_id");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.cpu_mhz_limit = 3600;
    hw.ppt_set_valid = true;
    hw.ppt_set_spl = 60;
    hw.ppt_set_sppt = 75;
    hw.ppt_set_fppt = 75;
    hw.ppt_set_off = false;
    hw.gpu_clock_lock = 1400;
    settings_set_startup_snapshot("daily");
    g_prefs.poll_ms = 500;
    CHECK(settings_save(&hw) == 0, "settings_save with boot memory");

    /* Loading onto live hw preserves live cpu_mhz_limit while restoring
     * same-boot PPT/GPU memory without faking live hw->ppt_spl. */
    hw_state_t live;
    memset(&live, 0, sizeof(live));
    live.cpu_mhz_limit = 5386;
    live.ppt_spl = -1;
    live.ppt_sppt = -1;
    live.ppt_fppt = -1;
    g_prefs.startup_snapshot[0] = '\0';
    CHECK(settings_load(&live) == 0, "settings_load same boot");
    CHECK(!strcmp(g_prefs.startup_snapshot, "daily"), "startup_snapshot roundtrip");
    CHECK(live.cpu_mhz_limit == 5386, "settings_load preserves live cpu_mhz_limit");
    CHECK(live.ppt_spl == -1, "settings_load never fabricates live ppt_spl");
    CHECK(live.ppt_set_valid && live.ppt_set_spl == 60 &&
              live.ppt_set_sppt == 75 && live.ppt_set_fppt == 75 && !live.ppt_set_off,
          "same-boot PPT memory restored");
    CHECK(live.gpu_clock_lock == 1400 && live.gpu_clock_from_mem,
          "same-boot GPU clock memory restored");

    /* 3. Simulated reboot (different boot_id) drops volatile PPT/GPU memory
     * while preserving startup_snapshot and user prefs. */
    char spath[500];
    settings_file(spath, sizeof(spath));
    FILE *rf = fopen(spath, "r");
    CHECK(rf != NULL, "open settings.ini for boot_id rewrite");
    if (rf) {
        char buf[4096] = "";
        size_t n = fread(buf, 1, sizeof(buf) - 1, rf);
        fclose(rf);
        buf[n] = '\0';
        char *p = strstr(buf, "last_boot_id = ");
        CHECK(p != NULL, "last_boot_id written to settings.ini");
        if (p) {
            char *nl = strchr(p, '\n');
            FILE *wf = fopen(spath, "w");
            CHECK(wf != NULL, "rewrite settings.ini");
            if (wf) {
                fwrite(buf, 1, (size_t)(p - buf), wf);
                fputs("last_boot_id = 00000000-0000-0000-0000-000000000000\n", wf);
                if (nl && nl[1])
                    fputs(nl + 1, wf);
                fclose(wf);
            }
        }
    }
    hw_state_t rebooted;
    memset(&rebooted, 0, sizeof(rebooted));
    rebooted.ppt_spl = -1;
    CHECK(settings_load(&rebooted) == 0, "settings_load after reboot");
    CHECK(!rebooted.ppt_set_valid && !rebooted.ppt_off &&
              rebooted.gpu_clock_lock == 0 && !rebooted.gpu_clock_from_mem,
          "mismatched boot_id ignores stale PPT/GPU memory");
    CHECK(!strcmp(g_prefs.startup_snapshot, "daily") && g_prefs.poll_ms == 500,
          "prefs and startup_snapshot survive reboot");

    /* 4. profile_rename & profile_delete keep startup_snapshot in sync */
    CHECK(profile_export("daily", &hw) == 0, "export daily snapshot");
    CHECK(profile_exists("daily") && !profile_exists("nope"), "profile_exists");
    CHECK(profile_rename("daily", "work/daily v2") == 0, "rename boot snapshot");
    CHECK(!strcmp(g_prefs.startup_snapshot, "work/daily-v2"),
          "startup_snapshot tracks rename in memory");
    hw_state_t chk;
    memset(&chk, 0, sizeof(chk));
    g_prefs.startup_snapshot[0] = '\0';
    CHECK(settings_load(&chk) == 0 &&
              !strcmp(g_prefs.startup_snapshot, "work/daily-v2") &&
              g_prefs.poll_ms == 500,
          "renamed startup_snapshot persisted without clobbering other prefs");

    CHECK(profile_delete("work/daily-v2") == 0, "delete boot snapshot");
    CHECK(g_prefs.startup_snapshot[0] == '\0',
          "startup_snapshot cleared to off on delete");
    memset(&chk, 0, sizeof(chk));
    settings_set_startup_snapshot("stale");
    CHECK(settings_load(&chk) == 0 && g_prefs.startup_snapshot[0] == '\0',
          "cleared startup_snapshot persisted on delete");

    /* cleanup */
    g_prefs.poll_ms = 250;
    g_prefs.startup_snapshot[0] = '\0';
    unlink(spath);
    char sub[520];
    snprintf(sub, sizeof(sub), "%s/modes.ini", tmp); unlink(sub);
    snprintf(sub, sizeof(sub), "%s/profiles", tmp); rmdir(sub);
    snprintf(sub, sizeof(sub), "%s/fan_curves", tmp); rmdir(sub);
    rmdir(tmp);
}

static void check_smu_native_cputemp_and_volt(void)
{
    /* 1. Binary sysfs write helpers (embedded NUL bytes preserved) */
    char tmp[] = "/tmp/ctron-test-smu-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "smu mkdtemp");
    char bpath[320];
    snprintf(bpath, sizeof(bpath), "%s/smu_args", tmp);
    /* Missing file without O_CREAT must fail with ENOENT, never create */
    unsigned char args24[24], cmd4[4], rbuf[32];
    ctrl_smu_mp1_pack(0x4fu, 75000u, args24, cmd4);
    CHECK(ut_write_bin(bpath, args24, sizeof args24) != 0 && errno == ENOENT,
          "ut_write_bin does not create nonexistent sysfs files");
    FILE *bf = fopen(bpath, "wb");
    CHECK(bf != NULL, "pre-create smu_args file");
    if (bf) {
        fwrite("012345678901234567890123456789", 1, 30, bf);
        fclose(bf);
    }
    CHECK(ut_write_bin(bpath, args24, sizeof args24) == 0, "ut_write_bin 24B ok");
    bf = fopen(bpath, "rb");
    size_t nr = bf ? fread(rbuf, 1, sizeof rbuf, bf) : 0;
    if (bf)
        fclose(bf);
    uint32_t dec_arg0 = 0;
    memcpy(&dec_arg0, rbuf, 4);
    bool rest_zero = true;
    for (int i = 4; i < 24; i++)
        if (rbuf[i] != 0)
            rest_zero = false;
    CHECK(nr == 24 && dec_arg0 == 75000u && rest_zero,
          "ut_write_bin writes exact 24B LE smu_args and truncates trailing bytes");

    /* Binary pipe via tee preserves embedded 0x00 bytes */
    char tpath[320];
    snprintf(tpath, sizeof(tpath), "%s/mp1_cmd", tmp);
    const char *av_tee[] = { "tee", tpath, NULL };
    CHECK(ut_write_bytes_via_argv(av_tee, cmd4, sizeof cmd4) == 0,
          "ut_write_bytes_via_argv tee 4B ok");
    bf = fopen(tpath, "rb");
    nr = bf ? fread(rbuf, 1, sizeof rbuf, bf) : 0;
    if (bf)
        fclose(bf);
    uint32_t dec_cmd = 0;
    memcpy(&dec_cmd, rbuf, 4);
    CHECK(nr == 4 && dec_cmd == 0x4fu,
          "ut_write_bytes_via_argv preserves NUL-padded LE u32");
    unlink(bpath);
    unlink(tpath);

    /* 2. Codename + MP1 interface opcode gating */
    unsigned os = 0, op = 0, of = 0, ot = 0;
    CHECK(hw_ryzen_smu_mp1_ops(20, 2, &os, &op, &of, &ot) == 0 &&
              os == 0x4fu && op == 0x5fu && of == 0x3eu && ot == 0x3fu,
          "Raphael/Dragon Range (20/2) MP1 opcodes");
    CHECK(hw_ryzen_smu_mp1_ops(11, 4, &os, &op, &of, &ot) == 0 &&
              os == 0x14u && op == 0x16u && of == 0x15u && ot == 0x19u,
          "Rembrandt (11/4) MP1 opcodes");
    CHECK(hw_ryzen_smu_mp1_ops(14, 3, &os, &op, &of, &ot) == 0 &&
              os == 0x14u && op == 0x16u && of == 0x15u && ot == 0x19u,
          "Cezanne (14/3) MP1 opcodes");
    CHECK(hw_ryzen_smu_mp1_ops(21, 4, &os, NULL, NULL, &ot) == 0 &&
              os == 0x14u && ot == 0x19u,
          "Phoenix (21/4) MP1 opcodes + NULL out guards");
    CHECK(hw_ryzen_smu_mp1_ops(24, 4, &os, &op, &of, &ot) == 0,
          "HawkPoint (24/4) MP1 opcodes");
    CHECK(hw_ryzen_smu_mp1_ops(20, 4, &os, &op, &of, &ot) == -1 &&
              hw_ryzen_smu_mp1_ops(11, 2, &os, &op, &of, &ot) == -1 &&
              hw_ryzen_smu_mp1_ops(22, 4, &os, &op, &of, &ot) == -1 &&
              hw_ryzen_smu_mp1_ops(-1, -1, &os, &op, &of, &ot) == -1,
          "mismatched/unsupported codename refused without guessing");

    /* 3. PM table 0x00540208 SMU limits + rail/core voltages */
    unsigned char pm[0x8d0];
    memset(pm, 0, sizeof pm);
    float f_spl = 100.0f, f_fppt = 135.0f, f_sppt = 115.0f, f_tctl = 85.0f;
    float f_vdd = 0.815f, f_soc = 1.115f;
    memcpy(pm + 0x000, &f_spl, 4);
    memcpy(pm + 0x008, &f_fppt, 4);
    memcpy(pm + 0x010, &f_sppt, 4);
    memcpy(pm + 0x028, &f_tctl, 4);
    memcpy(pm + 0x0bc, &f_vdd, 4);
    memcpy(pm + 0x0d0, &f_soc, 4);
    float cvolts[16] = {
        0.815f, 1.077f, 1.295f, 0.910f, 0.880f, 0.865f, 0.902f, 0.844f,
        0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   0.0f,   3.1f,   -0.5f
    };
    memcpy(pm + 0x4e8, cvolts, sizeof cvolts);
    hw_smu_pm_t parsed;
    CHECK(hw_parse_ryzen_smu_pm(0x00540208u, pm, sizeof pm, &parsed) == 0,
          "pm_table parse limits + volts ok");
    CHECK(parsed.spl_w == 100 && parsed.sppt_w == 115 &&
              parsed.fppt_w == 135 && parsed.tctl_lim_c == 85,
          "pm_table live SPL/SPPT/FPPT/Tctl limits decoded");
    CHECK(parsed.vdd_mv == 815 && parsed.soc_mv == 1115,
          "pm_table VDDCR_VDD (815 mV) and VDDCR_SOC (1115 mV) rails decoded");
    CHECK(parsed.valid_volts == 8 && parsed.core_volt_mv[0] == 815 &&
              parsed.core_volt_mv[1] == 1077 && parsed.core_volt_mv[8] == -1 &&
              parsed.core_volt_mv[14] == -1 && parsed.core_volt_mv[15] == -1,
          "pm_table per-core voltages keep sleeping 0.000V / out-of-range cores as -1");

    /* 4. Tctl argv builders & cmd_validate / mode tracking / .ctr roundtrip */
    const char *tav[6];
    char tbuf[16];
    ctrl_tctl_ryzen_argv("/usr/bin/ryzenadj", 85, tav, tbuf);
    CHECK(!strcmp(tav[0], "sudo") && !strcmp(tav[1], "-n") &&
              !strcmp(tav[2], "/usr/bin/ryzenadj") && !strcmp(tav[3], "-f") &&
              !strcmp(tav[4], "85") && tav[5] == NULL,
          "ctrl_tctl_ryzen_argv");
    ctrl_tctl_wrapper_argv(CTRON_PPT_WRAPPER, 80, tav, tbuf);
    CHECK(!strcmp(tav[2], CTRON_PPT_WRAPPER) && !strcmp(tav[3], "tctl") &&
              !strcmp(tav[4], "80") && tav[5] == NULL,
          "ctrl_tctl_wrapper_argv");

    hw_state_t hw;
    memset(&hw, 0, sizeof hw);
    char err[128] = "";
    CHECK(cmd_validate(&hw, "cpu-temp", "85", err, sizeof err) == 0 &&
              cmd_validate(&hw, "cpu-temp", "60", err, sizeof err) == 0 &&
              cmd_validate(&hw, "cpu-temp", "95", err, sizeof err) == 0 &&
              cmd_validate(&hw, "cpu-temp", "off", err, sizeof err) == 0 &&
              cmd_validate(&hw, "cpu-temp", "reset", err, sizeof err) == 0,
          "cmd_validate accepts valid cpu-temp 60..95 and off/reset");
    CHECK(cmd_validate(&hw, "cpu-temp", "59", err, sizeof err) != 0 &&
              cmd_validate(&hw, "cpu-temp", "96", err, sizeof err) != 0 &&
              cmd_validate(&hw, "cpu-temp", "85x", err, sizeof err) != 0 &&
              cmd_validate(&hw, "cpu-temp", "", err, sizeof err) != 0,
          "cmd_validate rejects out-of-range or malformed cpu-temp");

    unsigned mm = mode_touch_mask("profile performance, ppt 80,95,105, cpu-temp 85");
    CHECK((mm & (MS_PROFILE | MS_PPT | MS_CPUTEMP)) ==
              (MS_PROFILE | MS_PPT | MS_CPUTEMP),
          "mode_touch_mask tracks cpu-temp alongside multi-comma ppt");
    hw.cpu_temp_lim = 85;
    mode_snap_t msnap;
    unsigned kept = mode_snapshot(&hw, MS_CPUTEMP, &msnap);
    CHECK(kept == MS_CPUTEMP && msnap.cputemp == 85 &&
              mode_drift_count(&hw, kept, &msnap) == 0,
          "mode_snapshot captures cpu-temp");
    hw.cpu_temp_lim = 95;
    CHECK(mode_drift_count(&hw, kept, &msnap) == 1,
          "mode_drift_count detects EC reset of cpu-temp to 95");

    setenv("CTRON_CONFIG", tmp, 1);
    profile_meta_t pm_in, pm_out;
    profile_meta_init(&pm_in);
    pm_in.ppt_spl = 80; pm_in.ppt_sppt = 95; pm_in.ppt_fppt = 105;
    pm_in.cpu_temp = 85;
    CHECK(profile_save_meta("cool85", &pm_in) == 0 &&
              profile_meta_parse("cool85", &pm_out) == 0 &&
              pm_out.cpu_temp == 85 && pm_out.ppt_fppt == 105,
          ".ctr round-trips cpu-temp = 85 + 105W FPPT");
    hw.ppt_spl = 80; hw.ppt_sppt = 95; hw.ppt_fppt = 105;
    hw.cpu_temp_lim = 85;
    CHECK(profile_meta_diff_count(&hw, &pm_out) == 0,
          ".ctr diff is live when cpu_temp_lim == 85");
    hw.cpu_temp_lim = 95;
    char dstr[128] = "";
    profile_meta_diff(&hw, &pm_out, dstr, sizeof dstr);
    CHECK(profile_meta_diff_count(&hw, &pm_out) == 1 &&
              strstr(dstr, "cpu-temp") != NULL,
          ".ctr diff reports cpu-temp mismatch");

    /* Same-boot last_cpu_temp persistence */
    hw.cpu_temp_set_valid = true;
    hw.cpu_temp_set_c = 82;
    CHECK(settings_save(&hw) == 0, "settings_save last_cpu_temp");
    hw_state_t hw2;
    memset(&hw2, 0, sizeof hw2);
    hw2.cpu_temp_lim = -1;
    CHECK(settings_load(&hw2) == 0 && hw2.cpu_temp_set_valid &&
              hw2.cpu_temp_set_c == 82 && hw2.cpu_temp_lim == -1,
          "settings_load restores same-boot cpu_temp_set_c without faking live");

    /* 5. contrib/ctron-ppt POSIX syntax + input rejection */
    char out[64];
    CHECK(ut_exec_argv((const char *[]){ "sh", "-n", "contrib/ctron-ppt", NULL },
                       out, sizeof out) == 0,
          "contrib/ctron-ppt passes POSIX sh -n syntax check");
    CHECK(ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", NULL },
                       out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "tctl", "59", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "tctl", "96", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "0", "50000", "50000", NULL },
                           out, sizeof out) == 2,
          "contrib/ctron-ppt rejects invalid arguments with exit 2");

    profile_delete("cool85");
    char sp[360];
    settings_file(sp, sizeof sp); unlink(sp);
    snprintf(sp, sizeof sp, "%s/modes.ini", tmp); unlink(sp);
    snprintf(sp, sizeof sp, "%s/profiles", tmp); rmdir(sp);
    snprintf(sp, sizeof sp, "%s/fan_curves", tmp); rmdir(sp);
    rmdir(tmp);
}

/* Build a synthetic Zen topology with `c0` cores on CCD0 and `c1` cores on
 * CCD1 (`c1 == 0` -> 1-CCD), SMT on (`smt == true`) or off, split-SMT
 * (`0..N-1` + `N..2N-1`) or adjacent-SMT (`2k, 2k+1`). */
static void make_synth_topo(hw_state_t *hw, int c0, int c1,
                            bool smt, bool adj_smt)
{
    memset(hw, 0, sizeof(*hw));
    snprintf(hw->model, sizeof(hw->model), "ASUS TUF Gaming A16 FA608PP");
    hw->cpu_mhz_min = 400;
    hw->cpu_mhz_max = 5386;
    hw->cpu_mhz_limit = 5386;
    hw->bat_limit = 80;
    fan_default(&hw->fan_cpu);
    fan_default(&hw->fan_gpu);

    int cores = c0 + c1;
    hw->core_n = cores;
    hw->ccd_n = (c1 > 0) ? 2 : 1;
    hw->cpu_n = smt ? (cores * 2) : cores;
    for (int i = 0; i < hw->cpu_n; i++) {
        hw->cpu_ids[i] = i;
        hw->cpu_mhz_core[i] = 5386;
    }
    for (int k = 0; k < cores; k++) {
        if (!smt) {
            hw->core_cpu[k] = k;
            hw->core_sib[k] = -1;
        } else if (adj_smt) {
            hw->core_cpu[k] = 2 * k;
            hw->core_sib[k] = 2 * k + 1;
        } else {
            hw->core_cpu[k] = k;
            hw->core_sib[k] = k + cores;
        }
        hw->core_ccd[k] = (k < c0) ? 0 : 1;
    }
}

static void check_snapshot_topology_v2(void)
{
    char tmp[] = "/tmp/ctron2-topo-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "topo v2 mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);

    hw_state_t hw88, hw66, hw64, hw55, hw80, hw88_nosmt, hw88_adj;
    make_synth_topo(&hw88, 8, 8, true, false);
    make_synth_topo(&hw66, 6, 6, true, false);
    make_synth_topo(&hw64, 6, 4, true, false);
    make_synth_topo(&hw55, 5, 5, true, false);
    make_synth_topo(&hw80, 8, 0, true, false);
    make_synth_topo(&hw88_nosmt, 8, 8, false, false);
    make_synth_topo(&hw88_adj, 8, 8, true, true);

    /* 1. Topology fingerprints distinguish all BIOS downcore & SMT shapes */
    char fp88[64], fp66[64], fp64[64], fp55[64], fp80[64], fp_ns[64], fp_adj[64];
    hw_topology_fingerprint(&hw88, fp88, sizeof(fp88));
    hw_topology_fingerprint(&hw66, fp66, sizeof(fp66));
    hw_topology_fingerprint(&hw64, fp64, sizeof(fp64));
    hw_topology_fingerprint(&hw55, fp55, sizeof(fp55));
    hw_topology_fingerprint(&hw80, fp80, sizeof(fp80));
    hw_topology_fingerprint(&hw88_nosmt, fp_ns, sizeof(fp_ns));
    hw_topology_fingerprint(&hw88_adj, fp_adj, sizeof(fp_adj));

    CHECK(!strcmp(fp88, "32t/16c/8+8"), "fp: 8+8 split-SMT");
    CHECK(!strcmp(fp66, "24t/12c/6+6"), "fp: 6+6 split-SMT");
    CHECK(!strcmp(fp64, "20t/10c/6+4") && !strcmp(fp55, "20t/10c/5+5") &&
              strcmp(fp64, fp55) != 0,
          "fp: asymmetric 6+4 vs 5+5 never collide");
    CHECK(!strcmp(fp80, "16t/8c/8") && !strcmp(fp_ns, "16t/16c/8+8") &&
              strcmp(fp80, fp_ns) != 0,
          "fp: 1-CCD 8+0 vs 2-CCD SMT-off 8+8 never collide");
    CHECK(!strcmp(fp_adj, "32t/16c/8+8/adj") && strcmp(fp88, fp_adj) != 0,
          "fp: adjacent SMT distinguished from split SMT");

    /* Sparse runtime offline hole & empty/small buffer safety */
    {
        hw_state_t sp1 = hw88, sp2 = hw88, zhw;
        memset(&zhw, 0, sizeof(zhw));
        /* drop cpu4 in sp1 vs cpu12 in sp2 */
        sp1.cpu_n = 31;
        for (int i = 0, w = 0; i < 32; i++)
            if (i != 4) sp1.cpu_ids[w++] = i;
        sp2.cpu_n = 31;
        for (int i = 0, w = 0; i < 32; i++)
            if (i != 12) sp2.cpu_ids[w++] = i;
        char s1[64], s2[64], tiny[6], z[16];
        hw_topology_fingerprint(&sp1, s1, sizeof(s1));
        hw_topology_fingerprint(&sp2, s2, sizeof(s2));
        hw_topology_fingerprint(&hw88, tiny, sizeof(tiny));
        hw_topology_fingerprint(&zhw, z, sizeof(z));
        CHECK(!strcmp(s1, "31t/16c/8+8@0-3,5-31") &&
                  !strcmp(s2, "31t/16c/8+8@0-11,13-31") &&
                  strcmp(s1, s2) != 0,
              "fp: sparse runtime CPU holes distinguished");
        CHECK(strlen(tiny) == 5 && z[0] == '\0',
              "fp: bounded truncation and empty on cpu_n=0");
    }

    /* Pure core lookup helpers */
    CHECK(hw_cpu_to_core(&hw88, 24) == 8 &&
              hw_cpu_canonical(&hw88, 24) == 8 &&
              hw_cpu_sibling(&hw88, 8) == 24 &&
              hw_cpu_sibling(&hw88, 24) == 8 &&
              hw_cpu_sibling(&hw88_nosmt, 5) == -1 &&
              hw_cpu_to_core(&hw88, 99) == -1 &&
              hw_cpu_to_core(NULL, 0) == -1,
          "hw_cpu_to_core / canonical / sibling helpers");

    /* 2. 30w-silent bloat collapse: 32 equal core lines -> 1 aggregate line */
    {
        char pdir[460], pth[500], body[2048] = {0};
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
        CHECK(ut_mkdir_p(pdir) == 0, "v2 profiles dir");
        snprintf(pth, sizeof(pth), "%s/silent30.ctr", pdir);
        FILE *f = fopen(pth, "w");
        CHECK(f != NULL, "silent30 write");
        if (f) {
            fputs("[perf]\nfreq = 2401\n", f);
            for (int c = 0; c < 32; c++)
                fprintf(f, "freq = core %d 2401\n", c);
            fclose(f);
        }
        profile_meta_t m;
        CHECK(profile_meta_parse("silent30", &m) == 0 && m.core_n == 32,
              "parse keeps raw legacy lines without hw");
        profile_meta_compact(&hw88, &m);
        CHECK(m.freq == 2401 && m.ccd_n == 0 && m.core_n == 0 &&
                  !strcmp(m.topo, "32t/16c/8+8"),
              "30w-silent compacts to aggregate-only + topo");
        CHECK(profile_save_meta("silent30", &m) == 0 &&
                  ut_read_file_all(pth, body, sizeof(body)) == 0 &&
                  strstr(body, "\nfreq = 2401\n") != NULL &&
                  strstr(body, "freq = core") == NULL &&
                  strstr(body, "freq = ccd") == NULL,
              "saved 30w-silent has zero core/ccd bloat");
    }

    /* 3. 45w-turbo collapse & cross-topology behavior (8+8 -> 6+6 / 5+5 / 8+0) */
    {
        hw_state_t live = hw88;
        for (int k = 8; k < 16; k++) {
            live.cpu_mhz_core[live.core_cpu[k]] = 3686;
            live.cpu_mhz_core[live.core_sib[k]] = 3686;
        }
        CHECK(profile_export("turbo45", &live) == 0, "export turbo45");
        char pth[500], body[2048] = {0}, err[256] = "";
        snprintf(pth, sizeof(pth), "%s/profiles/turbo45.ctr", tmp);
        CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0 &&
                  strstr(body, "# topo: 32t/16c/8+8\n") != NULL &&
                  strstr(body, "\nfreq = 5386\nfreq = ccd 1 3686\n") != NULL &&
                  strstr(body, "freq = core") == NULL,
              "turbo45 exports 1 aggregate + 1 ccd line (not 16 thread lines)");

        /* Works seamlessly across 8+8, 6+6, 6+4, and 5+5! */
        CHECK(profile_dry_run("turbo45", &hw88, NULL, err, sizeof(err)) == 0 &&
                  profile_dry_run("turbo45", &hw66, NULL, err, sizeof(err)) == 0 &&
                  profile_dry_run("turbo45", &hw64, NULL, err, sizeof(err)) == 0 &&
                  profile_dry_run("turbo45", &hw55, NULL, err, sizeof(err)) == 0,
              "ccd-tier turbo45 applies cleanly across 8+8, 6+6, 6+4, 5+5");

        /* Refused cleanly on 8+0 (1-CCD: ccd 1 absent)! */
        CHECK(profile_dry_run("turbo45", &hw80, NULL, err, sizeof(err)) != 0 &&
                  strstr(err, "ccd 1") != NULL,
              "turbo45 refused on 8+0 with explicit ccd 1 error");
    }

    /* 4. Exception inside a CCD (`freq=5000, ccd 1=3600, core 8=5000`) is
     *    NEVER stripped just because core 8 == aggregate freq! */
    {
        profile_meta_t m, p;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw88, "5000, ccd 1 3600, core 8 5000",
                                err, sizeof(err)) == 0,
              "ccd + same-as-agg core exception rule parses");
        CHECK(m.freq == 5000 && m.ccd_n == 1 && m.ccd_ids[0] == 1 &&
                  m.ccd_mhz[0] == 3600 && m.core_n == 1 &&
                  m.core_ids[0] == 8 && m.core_mhz[0] == 5000,
              "compact keeps core 8 = 5000 override over ccd 1 = 3600");
        CHECK(profile_save_meta("exc", &m) == 0 &&
                  profile_meta_parse("exc", &p) == 0 &&
                  p.freq == 5000 && p.ccd_n == 1 && p.core_n == 1 &&
                  p.core_ids[0] == 8 && p.core_mhz[0] == 5000,
              "ccd + core exception round-trips losslessly");

        /* Later ccd rule clears earlier core exception in that same CCD */
        CHECK(profile_core_rule(&m, &hw88, "ccd 1 3400", err, sizeof(err)) == 0 &&
                  m.ccd_n == 1 && m.ccd_mhz[0] == 3400 && m.core_n == 0,
              "later ccd rule overrides earlier core exception in same CCD");
    }

    /* 5. Selective snapshot with freq=0 + equal per-core caps NEVER promotes
     *    to aggregate freq; full-CCD selective snapshot folds to ccd only */
    {
        profile_meta_t m;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw88, "core 0 3500, core 1 3500",
                                err, sizeof(err)) == 0 &&
                  m.freq == 0 && m.ccd_n == 0 && m.core_n == 2,
              "selective freq=0 + 2 equal cores stays 2 core lines (not agg)");

        profile_meta_init(&m);
        for (int k = 8; k < 16; k++) {
            m.core_ids[m.core_n] = hw88.core_cpu[k];
            m.core_mhz[m.core_n] = 3600;
            m.core_n++;
        }
        profile_meta_compact(&hw88, &m);
        CHECK(m.freq == 0 && m.ccd_n == 1 && m.ccd_ids[0] == 1 &&
                  m.ccd_mhz[0] == 3600 && m.core_n == 0,
              "selective freq=0 + all 8 cores of CCD1 folds to ccd 1");

        /* Setting both CCDs with freq=0 keeps 2 ccd rules (no agg promotion),
         * while setting both CCDs when freq > 0 collapses into aggregate! */
        CHECK(profile_core_rule(&m, &hw88, "ccd 0 3600", err, sizeof(err)) == 0 &&
                  m.freq == 0 && m.ccd_n == 2 && m.core_n == 0,
              "selective freq=0 + both CCDs equal stays 2 ccd lines");
        CHECK(profile_core_rule(&m, &hw88, "5386, ccd 0 3200, ccd 1 3200",
                                err, sizeof(err)) == 0 &&
                  m.freq == 3200 && m.ccd_n == 0 && m.core_n == 0,
              "owned freq>0 + all cores/CCDs equal collapses to aggregate");
    }

    /* 6. 1-CCD 6-core non-uniform patterns (5/5/5/5/4/4 and 5/4/5/4/5/4) */
    {
        hw_state_t hw60;
        make_synth_topo(&hw60, 6, 0, true, false);
        profile_meta_t m;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw60, "5000, core 4 4000, core 5 4000",
                                err, sizeof(err)) == 0 &&
                  m.freq == 5000 && m.ccd_n == 0 && m.core_n == 2,
              "6-core 5/5/5/5/4/4 stays freq + 2 core lines");
        CHECK(profile_core_rule(&m, &hw60,
                                "clear, 5000, core 1 4000, core 3 4000, core 5 4000",
                                err, sizeof(err)) == 0 &&
                  m.freq == 5000 && m.ccd_n == 0 && m.core_n == 3,
              "6-core 5/4/5/4/5/4 stays freq + 3 core lines");
    }

    /* 7. # topo: mismatch guard catches shifted core IDs even when present! */
    {
        profile_meta_t m;
        profile_meta_init(&m);
        char err[256] = "";
        CHECK(profile_core_rule(&m, &hw88, "5386, core 12 3686",
                                err, sizeof(err)) == 0 &&
                  !strcmp(m.topo, "32t/16c/8+8"),
              "8+8 per-core snapshot stamps 32t/16c/8+8");
        CHECK(profile_save_meta("pc12", &m) == 0, "save pc12");

        /* On 6+6 (0..23), cpu 12 IS present (now SMT sibling of c0 on CCD0!),
         * so presence alone would pass — # topo: guard MUST reject it! */
        CHECK(hw_cpu_present(&hw66, 12), "cpu 12 is present on 6+6");
        CHECK(profile_dry_run("pc12", &hw66, NULL, err, sizeof(err)) != 0 &&
                  strstr(err, "topology mismatch") != NULL,
              "# topo: guard rejects shifted present cpu 12 on 6+6");
        CHECK(profile_import("pc12", &hw66, err, sizeof(err)) != 0 &&
                  strstr(err, "topology mismatch") != NULL,
              "profile_import rejects shifted core before any write");

        /* Compacting pc12 while on 6+6 must preserve core 12 AND 32t/16c/8+8 */
        profile_meta_t p;
        CHECK(profile_meta_parse("pc12", &p) == 0, "parse pc12");
        profile_meta_compact(&hw66, &p);
        CHECK(p.core_n == 1 && p.core_ids[0] == 12 &&
                  !strcmp(p.topo, "32t/16c/8+8"),
              "compact on mismatched topology never drops core or forges # topo:");
    }

    /* 8. Pre-apply atomic validation: zero partial writes on bad later line */
    {
        char pth[500], err[256] = "";
        snprintf(pth, sizeof(pth), "%s/profiles/badmid.ctr", tmp);
        /* First step would stage a fan curve if executed; later lines fail */
        CHECK(ut_write_file(pth,
                            "[power]\n"
                            "fan_cpu = 1\n"
                            "fan-curve cpu = 40,70 90,200\n"
                            "profle = quiet\n"
                            "freq = core 999 3000\n") == 0,
              "write multi-error ctr");
        hw_state_t t_hw = hw88;
        t_hw.fan_cpu_on = false;
        t_hw.fan_staged = false;
        CHECK(profile_import("badmid", &t_hw, err, sizeof(err)) != 0 &&
                  strstr(err, "2 errors") != NULL &&
                  strstr(err, "profle") != NULL &&
                  strstr(err, "999") != NULL &&
                  !t_hw.fan_cpu_on && !t_hw.fan_staged,
              "profile_import rejects multi-error ctr with zero partial state");

        /* mode_apply pre-check rejects before running step 1 */
        CHECK(mode_apply(&t_hw, "fan-curve cpu 40,70 90,200, freq core 999 3000",
                         err, sizeof(err)) != 0 &&
                  !t_hw.fan_staged,
              "mode_apply pre-validates all steps before running step 1");
    }

    /* 9. 3-tier profile_cores_differ accuracy */
    {
        hw_state_t lhw = hw88;
        for (int k = 8; k < 16; k++) {
            lhw.cpu_mhz_core[lhw.core_cpu[k]] = 3600;
            lhw.cpu_mhz_core[lhw.core_sib[k]] = 3600;
        }
        lhw.cpu_mhz_core[8] = 5000;
        lhw.cpu_mhz_core[24] = 5000;

        profile_meta_t m;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw88, "5386, ccd 1 3600, core 8 5000",
                                err, sizeof(err)) == 0,
              "build 3-tier meta for diff");
        CHECK(!profile_cores_differ(&lhw, &m),
              "3-tier diff: exact match on agg + ccd + core exception is live");
        lhw.cpu_mhz_core[8] = 3600;
        lhw.cpu_mhz_core[24] = 3600;
        CHECK(profile_cores_differ(&lhw, &m),
              "3-tier diff: detects missing core 8 exception inside CCD1");
        CHECK(profile_cores_differ(&hw66, &m),
              "3-tier diff: flags incompatible topology as differing");
    }

    /* cleanup */
    (void)profile_delete("silent30");
    (void)profile_delete("turbo45");
    (void)profile_delete("exc");
    (void)profile_delete("pc12");
    (void)profile_delete("badmid");
    char pdir[460];
    snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
    rmdir(pdir);
    rmdir(tmp);
}

static void check_epp_boost_and_thermal_qos(void)
{
    /* 1. hw_eval_cpu_boost: global + per-policy boost reconciliation */
    CHECK(hw_eval_cpu_boost(1, 32, 32), "global=1 + 32/32 per-cpu -> boost on");
    CHECK(!hw_eval_cpu_boost(1, 32, 0),
          "global=1 + 0/32 per-cpu (PPD Quiet) -> boost off");
    CHECK(!hw_eval_cpu_boost(1, 32, 16), "partial per-cpu boost -> false");
    CHECK(!hw_eval_cpu_boost(0, 32, 32), "global=0 overrides per-cpu -> off");
    CHECK(hw_eval_cpu_boost(1, 0, 0), "global=1 with no per-cpu node -> on");
    CHECK(!hw_eval_cpu_boost(0, 0, 0), "global=0 with no per-cpu node -> off");
    CHECK(!hw_eval_cpu_boost(-1, 0, 0), "both boost nodes absent -> off");

    /* 2. ctrl_epp_needs_powersave_gov: amd-pstate-epp / intel_pstate unlock */
    CHECK(ctrl_epp_needs_powersave_gov("amd-pstate-epp\n", "performance\n",
                                       HW_EPP_BAL_PERF),
          "amd-pstate-epp + performance gov + bal_perf needs powersave unlock");
    CHECK(ctrl_epp_needs_powersave_gov("amd-pstate-epp", "performance",
                                       HW_EPP_POWER),
          "amd-pstate-epp + performance gov + power needs powersave unlock");
    CHECK(ctrl_epp_needs_powersave_gov("intel_pstate", "performance",
                                       HW_EPP_BAL_POWER),
          "intel_pstate + performance gov + bal_power needs powersave unlock");
    CHECK(!ctrl_epp_needs_powersave_gov("amd-pstate-epp", "performance",
                                        HW_EPP_PERF),
          "target epp=performance needs no governor switch");
    CHECK(!ctrl_epp_needs_powersave_gov("amd-pstate-epp", "powersave",
                                        HW_EPP_BAL_PERF),
          "already powersave needs no governor switch");
    CHECK(!ctrl_epp_needs_powersave_gov("acpi-cpufreq", "performance",
                                        HW_EPP_BAL_PERF),
          "passive acpi-cpufreq never switched to powersave governor");
    CHECK(!ctrl_epp_needs_powersave_gov("amd-pstate", "performance",
                                        HW_EPP_BAL_PERF),
          "passive amd-pstate never switched to powersave governor");

    /* 3. ctrl_thermal_qos_latched: kernel 7.3 processor_thermal cur_state=0 latch */
    CHECK(ctrl_thermal_qos_latched(5386000, 5386028, 2401000, 0),
          "FA608PP 2401 MHz latch detected when cpuinfo=5386 and cur_state=0");
    CHECK(ctrl_thermal_qos_latched(4000000, 5386028, 2401000, 0),
          "4000 MHz request clamped at 2401 MHz detected");
    CHECK(ctrl_thermal_qos_latched(0, 5386028, 2401000, 0),
          "boost-enable probe (req=0) detects 2401 MHz latch");
    CHECK(!ctrl_thermal_qos_latched(5386000, 5386028, 2401000, 1),
          "active passive thermal throttle (cur_state=1) is NEVER overridden");
    CHECK(!ctrl_thermal_qos_latched(5386000, 5386028, 2401000, -1),
          "missing thermal_cooling node (cur_state=-1) ignored");
    CHECK(!ctrl_thermal_qos_latched(5386000, 2401000, 2401000, 0),
          "Quiet boost-off nominal cpuinfo=2401 is not a thermal QoS latch");
    CHECK(!ctrl_thermal_qos_latched(5386000, 5386028, 5386000, 0),
          "normal unlatched 5386 MHz is not flagged");
    CHECK(!ctrl_thermal_qos_latched(4000000, 5386028, 4000000, 0),
          "intentional 4000 MHz user ceiling is not flagged");

    /* 4. ctrl_classify_tee_err: separate sudo refusal from kernel rejection */
    CHECK(ctrl_classify_tee_err(EACCES, 1, 0, "") == CPU_W_OK, "rc=0 -> OK");
    CHECK(ctrl_classify_tee_err(EBUSY, 1, -1, NULL) == CPU_W_KERNEL_BUSY,
          "direct EBUSY -> KERNEL_BUSY without sudo");
    CHECK(ctrl_classify_tee_err(EINVAL, 1, -1, NULL) == CPU_W_KERNEL_ERR,
          "direct EINVAL -> KERNEL_ERR without sudo");
    CHECK(ctrl_classify_tee_err(EACCES, 0, -1, NULL) == CPU_W_NO_SUDO,
          "EACCES + no_sudo -> NO_SUDO");
    CHECK(ctrl_classify_tee_err(
              EACCES, 1, 1,
              "tee: /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference: Device or resource busy")
              == CPU_W_KERNEL_BUSY,
          "tee EBUSY stderr -> KERNEL_BUSY (not priv denied)");
    CHECK(ctrl_classify_tee_err(
              EACCES, 1, 1,
              "tee: /sys/devices/system/cpu/cpu0/cpufreq/boost: Invalid argument")
              == CPU_W_KERNEL_ERR,
          "tee EINVAL stderr -> KERNEL_ERR (not priv denied)");
    CHECK(ctrl_classify_tee_err(EACCES, 1, 1, "sudo: a password is required")
              == CPU_W_PRIV_DENIED,
          "sudo password prompt error -> PRIV_DENIED");

    /* 5. ut_write_via_argv_err captures stderr without shell */
    {
        char ebuf[128] = {0};
        const char *av[] = { "sh", "-c", "cat >/dev/null; echo 'tee: busy' >&2; exit 1", NULL };
        int rc = ut_write_via_argv_err(av, "power", ebuf, sizeof ebuf);
        CHECK(rc == 1 && strcmp(ebuf, "tee: busy") == 0,
              "ut_write_via_argv_err captures trimmed child stderr");
    }
}

static void check_hw_cache_isolation(void)
{
    hw_cache_reset(NULL);

    hw_state_t hw1, hw2;
    memset(&hw1, 0x5a, sizeof hw1);
    memset(&hw2, 0, sizeof hw2);
    hw_cache_reset(&hw2);

    snprintf(hw1.paths.k10temp, sizeof hw1.paths.k10temp, "/sys/class/hwmon/hwmon3");
    snprintf(hw1.paths.amdgpu_dev, sizeof hw1.paths.amdgpu_dev, "/sys/class/drm/card1/device");
    snprintf(hw1.paths.gpu_rt, sizeof hw1.paths.gpu_rt, "/sys/bus/pci/devices/0000:01:00.0/power/runtime_status");
    hw1.paths.gpu_rt_looked = true;
    hw1.cache.gpu_temp = 62;
    hw1.cache.gpu_mw = 25000;
    hw1.cache.gpu_mhz = 1800;
    hw1.cache.gpu_util = 45;
    hw1.cache.gpu_vu = 1024;
    hw1.cache.gpu_vt = 8192;
    snprintf(hw1.cache.gpu_pstate, sizeof hw1.cache.gpu_pstate, "P2");
    hw1.cache.gpu_reasons = 0x3u;
    hw1.cache.gpu_ext_bad = true;
    hw1.cache.gpu_last_ms = 123456;
    hw1.cache.k10_ccd_ch[0] = 3;
    hw1.cache.k10_ccd_ch[1] = 4;
    snprintf(hw1.cache.k10_ccd_base, sizeof hw1.cache.k10_ccd_base, "/sys/class/hwmon/hwmon3");
    hw1.cache.smu_ver = 0x00540208u;
    hw1.cache.smu_retry_ms = 9999;
    hw1.cache.stat_busy[0] = 500;
    hw1.cache.stat_total[0] = 1000;
    hw1.cache.stat_primed = true;
    hw1.cache.sweep_last_full_ms = 8888;

    /* Mutating hw1 leaves hw2 untouched */
    CHECK(hw2.paths.k10temp[0] == '\0' && hw2.paths.amdgpu_dev[0] == '\0' &&
          !hw2.paths.gpu_rt_looked,
          "hw_cache_reset: second instance paths stay clean");
    CHECK(hw2.cache.gpu_temp == -1 && hw2.cache.k10_ccd_ch[0] == -1 &&
          hw2.cache.stat_busy[0] == -1 && !hw2.cache.stat_primed &&
          hw2.cache.smu_ver == 0 && hw2.cache.sweep_last_full_ms == 0,
          "hw_cache_reset: second instance cache stays isolated");

    hw_cache_reset(&hw1);
    CHECK(hw1.paths.k10temp[0] == '\0' && hw1.paths.amdgpu_dev[0] == '\0' &&
          hw1.paths.gpu_rt[0] == '\0' && !hw1.paths.gpu_rt_looked,
          "hw_cache_reset: clears all cached device paths");
    CHECK(hw1.cache.gpu_temp == -1 && hw1.cache.gpu_mw == -1 &&
          hw1.cache.gpu_mhz == -1 && hw1.cache.gpu_util == -1 &&
          hw1.cache.gpu_vu == -1 && hw1.cache.gpu_vt == -1 &&
          hw1.cache.gpu_pstate[0] == '\0' && hw1.cache.gpu_reasons == 0 &&
          !hw1.cache.gpu_ext_bad && hw1.cache.gpu_last_ms == 0,
          "hw_cache_reset: resets GPU query cache to sentinels");
    CHECK(hw1.cache.k10_ccd_ch[0] == -1 && hw1.cache.k10_ccd_ch[1] == -1 &&
          hw1.cache.k10_ccd_base[0] == '\0' &&
          hw1.cache.smu_ver == 0 && hw1.cache.smu_retry_ms == 0 &&
          hw1.cache.stat_busy[0] == -1 && hw1.cache.stat_total[0] == -1 &&
          hw1.cache.stat_busy[HW_CPU_MAX - 1] == -1 &&
          !hw1.cache.stat_primed && hw1.cache.sweep_last_full_ms == 0,
          "hw_cache_reset: resets k10temp/SMU/stat/sweep caches");
}

int main(void)
{
    check_fan_csv();
    check_fan_edit();
    check_fan_presets();
    check_fgets_full();
    check_settings_roundtrip();
    check_modes();

    check_profiles();
    check_hostile_config();
    check_atomic_write();
    check_kde_parser();
    check_hypr_parser();
    check_telem();
    check_telem_hw();
    check_power_fmt();
    check_cpu_list_parse();
    check_topology_group();
    check_model_sanitize();
    check_asusd_enforced();
    check_asusd_ron_parse();
    check_read_file_all();
    check_int_parse_clamps();
    check_util_write();
    check_argv_exec();
    check_mode_split();
    check_fan_enable();
    check_fan_write_verdict();
    check_singleton();
    check_gpu_temp_gate();
    check_cell_join();
    check_mode_touch_mask();
    check_mode_drift();
    check_ppt_order();
    check_ppt_ryzen_argv();
    check_gpu_clock();
    check_snapshots();
    check_snapshot_scope();
    check_progress_and_log();
    check_no_sudo();
    check_ppt_on_honesty();
    check_ts_add_ms();
    check_tinput();
    check_fcurves_and_fan_fixes();
    check_boot_memory_and_startup_snap();
    check_smu_native_cputemp_and_volt();
    check_snapshot_topology_v2();
    check_epp_boost_and_thermal_qos();
    check_hw_cache_isolation();

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("core tests ok\n");
    return 0;
}
