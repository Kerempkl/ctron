#include "test_harness.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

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

        /* NULL hw loads g_prefs only without dereferencing hardware state */
        g_prefs.theme = 0;
        g_prefs.startup_view = 0;
        CHECK(settings_load(NULL) == 0, "settings_load(NULL) succeeds");
        CHECK(g_prefs.theme == 2 && g_prefs.startup_view == 4,
              "settings_load(NULL) restores prefs cleanly");
        g_prefs.startup_view = 0;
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

    /* Non-numeric, empty, and trailing-garbage sysfs files must return -1,
     * never 0 (critical for inverted 0=ON nodes like intel_pstate/no_turbo). */
    f = fopen(path, "w");
    if (f) { fputs("abc\n", f); fclose(f); }
    CHECK(ut_read_int(path) == -1, "read_int non-numeric -> -1");
    f = fopen(path, "w");
    if (f) { fputs("   \n", f); fclose(f); }
    CHECK(ut_read_int(path) == -1, "read_int whitespace -> -1");
    f = fopen(path, "w");
    if (f) { fputs("0garbage\n", f); fclose(f); }
    CHECK(ut_read_int(path) == -1, "read_int trailing garbage -> -1");
    f = fopen(path, "w");
    if (f) { fputs("0\n", f); fclose(f); }
    CHECK(ut_read_int(path) == 0, "read_int honest 0 stays 0");

    /* ut_parse_int_exact: strict integer parser for CLI / cmds.c */
    int pv = -999;
    CHECK(ut_parse_int_exact("42", &pv) == 0 && pv == 42, "parse_int_exact plain");
    CHECK(ut_parse_int_exact("  -7\t", &pv) == 0 && pv == -7, "parse_int_exact trimmed neg");
    CHECK(ut_parse_int_exact("0", &pv) == 0 && pv == 0, "parse_int_exact zero");
    CHECK(ut_parse_int_exact("80abc", &pv) != 0, "parse_int_exact rejects trailing letters");
    CHECK(ut_parse_int_exact("60 70", &pv) != 0, "parse_int_exact rejects second token");
    CHECK(ut_parse_int_exact("", &pv) != 0 && ut_parse_int_exact("   ", &pv) != 0,
          "parse_int_exact rejects empty/blank");
    CHECK(ut_parse_int_exact("99999999999999", &pv) != 0 && errno == ERANGE,
          "parse_int_exact rejects overflow with ERANGE");
    CHECK(ut_parse_int_exact("-99999999999999", &pv) != 0 && errno == ERANGE,
          "parse_int_exact rejects underflow with ERANGE");
    CHECK(ut_parse_int_exact(NULL, &pv) != 0 && ut_parse_int_exact("1", NULL) != 0,
          "parse_int_exact rejects NULL");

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

    /* custom timeout helper */
    const char *av7[] = { "sleep", "2", NULL };
    CHECK(ut_exec_argv_both_timeout(av7, buf, sizeof(buf), 1) == 124,
          "argv custom timeout kills child with 124");
    const char *av8[] = { "echo", "fast", NULL };
    CHECK(ut_exec_argv_both_timeout(av8, buf, sizeof(buf), 10) == 0 &&
          strstr(buf, "fast") != NULL,
          "argv custom timeout fast command ok");

    /* RFC 4648 Base64 encoding (used for Event Log OSC 52 copy) */
    char b64[32];
    CHECK(ut_base64_encode("", 0, b64, sizeof(b64)) == 0 && b64[0] == '\0',
          "base64 empty");
    CHECK(ut_base64_encode("f", 1, b64, sizeof(b64)) == 4 && !strcmp(b64, "Zg=="),
          "base64 1-byte");
    CHECK(ut_base64_encode("fo", 2, b64, sizeof(b64)) == 4 && !strcmp(b64, "Zm8="),
          "base64 2-byte");
    CHECK(ut_base64_encode("foo", 3, b64, sizeof(b64)) == 4 && !strcmp(b64, "Zm9v"),
          "base64 3-byte");
    CHECK(ut_base64_encode("foobar", 6, b64, sizeof(b64)) == 8 && !strcmp(b64, "Zm9vYmFy"),
          "base64 6-byte");
    CHECK(ut_base64_encode("foobar", 6, b64, 8) == 0 && b64[0] == '\0',
          "base64 rejects undersized dst");
}

static void check_mode_split(void)
{
    char got[8][MODE_STEPS_MAX];
    int n = mode_split_steps(
        "profile performance, pl 45,55,55, fan-curve cpu 40,50 80,90, hz 144",
        got, 8);
    CHECK(n == 4, "split count");
    CHECK(!strcmp(got[0], "profile performance"), "split profile");
    CHECK(!strcmp(got[1], "pl 45,55,55"), "split pl commas");
    CHECK(!strcmp(got[2], "fan-curve cpu 40,50 80,90"), "split fan commas");
    CHECK(!strcmp(got[3], "hz 144"), "split hz");
    CHECK(cmd_is_key("fan-curve") == 1, "fan-curve is a key");
    CHECK(cmd_is_key("55") == 0, "a number is not a key");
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
        "profile quiet, fan cool, hz 60, epp power, pl Q45, battery 80, "
        "kbd low, cpu-boost off, panel-od on, nv-boost 15, nv-temp 80, "
        "freq 3000, gpu-clock 1400, fan-curve cpu 40,50 80,90, "
        "fan-curve gpu 40,50 80,90, "
        "aura static red, ac-profile off, battery-profile quiet, fan-write");
    CHECK(m == (MS_PROFILE | MS_FAN_CPU | MS_FAN_GPU | MS_HZ | MS_EPP |
                MS_PL | MS_BAT | MS_KBD | MS_BOOST | MS_OD | MS_NVB |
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
    hw.pl_n = 3;
    hw.pl1 = 45;
    hw.pl2 = 55;
    hw.pl3 = 55;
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
        "profile quiet, pl Q45, hz 60, epp power, battery 80, kbd low, "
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
    hw.pl1 = 0;
    CHECK(mode_drift_count(&hw, kept, &snap) == 0, "stale pl not drift");
    hw.pl1 = 45;

    /* 2-limit (Intel PL1/PL2) snapshot & drift check */
    {
        hw_state_t ihw = hw;
        ihw.pl_n = 2;
        ihw.pl1 = 45;
        ihw.pl2 = 55;
        ihw.pl3 = -1;
        mode_snap_t isnap;
        unsigned ik = mode_snapshot(&ihw, MS_PL, &isnap);
        CHECK(ik == MS_PL && isnap.pl1 == 45 && isnap.pl2 == 55,
              "2-limit PL snapshot keeps PL1/PL2 even with pl3=-1");
        CHECK(mode_drift_count(&ihw, ik, &isnap) == 0, "2-limit no drift");
        ihw.pl2 = 65;
        CHECK(mode_drift_count(&ihw, ik, &isnap) == 1, "2-limit PL2 drift counts");
    }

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
    CHECK(UT_LOG_ENTRIES == 64, "log ring capacity is 64 entries");
    pthread_t th;
    CHECK(pthread_create(&th, NULL, log_hammer, NULL) == 0, "hammer spawn");
    for (int i = 0; i < 200; i++)
        ut_log("main %d", i);
    pthread_join(th, NULL);
    int n = ut_log_count();
    CHECK(n >= 1 && n <= UT_LOG_ENTRIES, "log count within the ring");
    for (int i = 0; i < 3; i++) {
        char l[UT_LOG_LEN];
        CHECK(ut_log_get(i, l, sizeof(l)) == 0 && l[0] >= '0' && l[0] <= '9',
              "log entry has a timestamp");
    }
    {
        char l[UT_LOG_LEN] = "sentinel";
        CHECK(ut_log_get(999, l, sizeof(l)) != 0 && l[0] == '\0',
              "ut_log_get clears buffer and returns -1 on out-of-range");
    }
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
    hw.pl_n = 3;
    hw.pl_set_valid = true;
    hw.pl_set_1 = 60;
    hw.pl_set_2 = 75;
    hw.pl_set_3 = 75;
    hw.pl_set_off = false;
    hw.gpu_clock_lock = 1400;
    settings_set_startup_snapshot("daily");
    g_prefs.poll_ms = 500;
    CHECK(settings_save(&hw) == 0, "settings_save with boot memory");

    /* Loading onto live hw preserves live cpu_mhz_limit while restoring
     * same-boot PL/GPU memory without faking live hw->pl1. */
    hw_state_t live;
    memset(&live, 0, sizeof(live));
    live.cpu_mhz_limit = 5386;
    live.pl_n = 3;
    live.pl1 = -1;
    live.pl2 = -1;
    live.pl3 = -1;
    g_prefs.startup_snapshot[0] = '\0';
    CHECK(settings_load(&live) == 0, "settings_load same boot");
    CHECK(!strcmp(g_prefs.startup_snapshot, "daily"), "startup_snapshot roundtrip");
    CHECK(live.cpu_mhz_limit == 5386, "settings_load preserves live cpu_mhz_limit");
    CHECK(live.pl1 == -1, "settings_load never fabricates live pl1");
    CHECK(live.pl_set_valid && live.pl_set_1 == 60 &&
              live.pl_set_2 == 75 && live.pl_set_3 == 75 && !live.pl_set_off,
          "same-boot PL memory restored");
    CHECK(live.gpu_clock_lock == 1400 && live.gpu_clock_from_mem,
          "same-boot GPU clock memory restored");

    /* 2b. 2-limit (Intel PL1/PL2) same-boot persistence without last_pl3 */
    {
        hw_state_t i2, i2_rd;
        memset(&i2, 0, sizeof i2);
        memset(&i2_rd, 0, sizeof i2_rd);
        i2.pl_n = 2;
        i2.pl_set_valid = true;
        i2.pl_set_1 = 45;
        i2.pl_set_2 = 55;
        i2.pl_set_3 = -1;
        CHECK(settings_save(&i2) == 0, "settings_save 2-limit PL");
        i2_rd.pl_n = 2;
        i2_rd.pl1 = i2_rd.pl2 = i2_rd.pl3 = -1;
        CHECK(settings_load(&i2_rd) == 0 && i2_rd.pl_set_valid &&
                  i2_rd.pl_set_1 == 45 && i2_rd.pl_set_2 == 55 &&
                  i2_rd.pl_set_3 == -1,
              "settings_load restores 2-limit PL1/PL2 without fabricating PL3");
        /* Restore original 3-limit settings for the reboot check below */
        CHECK(settings_save(&hw) == 0, "re-save 3-limit settings");
    }

    /* 3. Simulated reboot (different boot_id) drops volatile PL/GPU memory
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
    rebooted.pl_n = 3;
    rebooted.pl1 = -1;
    CHECK(settings_load(&rebooted) == 0, "settings_load after reboot");
    CHECK(!rebooted.pl_set_valid && !rebooted.pl_off &&
              rebooted.gpu_clock_lock == 0 && !rebooted.gpu_clock_from_mem,
          "mismatched boot_id ignores stale PL/GPU memory");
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

static void check_read_u64(void)
{
    char p[] = "/tmp/ctron-u64-XXXXXX";
    int fd = mkstemp(p);
    CHECK(fd >= 0, "u64 mkstemp");
    if (fd < 0)
        return;
    close(fd);

    uint64_t v = 0;
    CHECK(ut_write_file(p, "16402460672\n") == 0 &&
          ut_read_u64(p, &v) == 0 && v == 16402460672ULL,
          "ut_read_u64 parses >4 GiB byte counter cleanly");
    CHECK(ut_write_file(p, "0\n") == 0 &&
          ut_read_u64(p, &v) == 0 && v == 0ULL,
          "ut_read_u64 parses honest 0");
    errno = 0;
    CHECK(ut_write_file(p, "-5\n") == 0 && ut_read_u64(p, &v) == -1 && errno == EINVAL,
          "ut_read_u64 rejects negative numbers with EINVAL");
    errno = 0;
    CHECK(ut_write_file(p, "123abc\n") == 0 && ut_read_u64(p, &v) == -1 && errno == EINVAL,
          "ut_read_u64 rejects trailing garbage with EINVAL");
    errno = 0;
    CHECK(ut_write_file(p, "99999999999999999999999999999\n") == 0 &&
          ut_read_u64(p, &v) == -1 && errno == ERANGE,
          "ut_read_u64 rejects uint64 overflow with ERANGE");
    errno = 0;
    CHECK(ut_write_file(p, "") == 0 && ut_read_u64(p, &v) == -1 &&
          (errno == EIO || errno == EINVAL),
          "ut_read_u64 rejects empty file with error errno");
    if (geteuid() != 0) {
        CHECK(ut_write_file(p, "42\n") == 0, "u64 write before chmod 0000");
        chmod(p, 0000);
        errno = 0;
        CHECK(ut_read_u64(p, &v) == -1 && errno == EACCES,
              "ut_read_u64 preserves EACCES on 0000 file (CVE-2020-8694)");
        chmod(p, 0600);
    }
    unlink(p);
    errno = 0;
    CHECK(ut_read_u64(p, &v) == -1 && errno == ENOENT,
          "ut_read_u64 preserves ENOENT on missing file");
    errno = 0;
    CHECK(ut_read_u64(NULL, &v) == -1 && errno == EINVAL,
          "ut_read_u64 rejects NULL path with EINVAL");
}

static void check_security_hardening(void)
{
    /* 1. ut_sysfs_path_safe: strict /sys/ prefix, no traversal, no control bytes */
    CHECK(ut_sysfs_path_safe("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq"),
          "sysfs_path_safe accepts cpufreq path");
    CHECK(ut_sysfs_path_safe("/sys/bus/pci/devices/0000:00:04.0/tcc_offset_degree_celsius"),
          "sysfs_path_safe accepts dotted PCI BDF");
    CHECK(ut_sysfs_path_safe("/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw"),
          "sysfs_path_safe accepts colon powercap node");
    CHECK(ut_sysfs_path_safe("/sys/class/leds/asus::kbd_backlight/brightness"),
          "sysfs_path_safe accepts double-colon led node");
    CHECK(!ut_sysfs_path_safe(NULL) && !ut_sysfs_path_safe("") &&
              !ut_sysfs_path_safe("/sys/") && !ut_sysfs_path_safe("sys/a"),
          "sysfs_path_safe rejects null/empty/root/relative");
    CHECK(!ut_sysfs_path_safe("/etc/passwd") && !ut_sysfs_path_safe("/tmp/x") &&
              !ut_sysfs_path_safe("/proc/sys/kernel/hostname"),
          "sysfs_path_safe rejects non-/sys paths");
    CHECK(!ut_sysfs_path_safe("/sys/../etc/passwd") &&
              !ut_sysfs_path_safe("/sys/devices/cpu/..") &&
              !ut_sysfs_path_safe("/sys/devices/./cpu") &&
              !ut_sysfs_path_safe("/sys/devices//cpu") &&
              !ut_sysfs_path_safe("/sys/devices/cpu/"),
          "sysfs_path_safe rejects traversal, dot, empty and trailing segments");
    CHECK(!ut_sysfs_path_safe("/sys/devices/a\nb") &&
              !ut_sysfs_path_safe("/sys/devices/a\rb") &&
              !ut_sysfs_path_safe("/sys/devices/a\tb"),
          "sysfs_path_safe rejects control characters");

    /* 2. ut_mode_root_exec_safe & ut_trusted_root_exec */
    CHECK(ut_mode_root_exec_safe(0, S_IFREG | 0755) &&
              ut_mode_root_exec_safe(0, S_IFREG | 0700) &&
              ut_mode_root_exec_safe(0, S_IFREG | 0555),
          "mode_root_exec_safe accepts root-owned 0755/0700/0555");
    CHECK(!ut_mode_root_exec_safe(1000, S_IFREG | 0755),
          "mode_root_exec_safe rejects non-root owner");
    CHECK(!ut_mode_root_exec_safe(0, S_IFREG | 0775) &&
              !ut_mode_root_exec_safe(0, S_IFREG | 0757) &&
              !ut_mode_root_exec_safe(0, S_IFREG | 0777),
          "mode_root_exec_safe rejects group/world-writable");
    CHECK(!ut_mode_root_exec_safe(0, S_IFREG | 0644) &&
              !ut_mode_root_exec_safe(0, S_IFDIR | 0755),
          "mode_root_exec_safe rejects non-exec and directories");
    CHECK(!ut_trusted_root_exec(NULL) && !ut_trusted_root_exec("sh") &&
              !ut_trusted_root_exec("/nonexistent-ctron-wrapper"),
          "trusted_root_exec rejects null/relative/missing");

    /* 3. ut_find_in_path must never resolve ./binary via empty or relative PATH */
    char tmpd[] = "/tmp/ctron-sec-XXXXXX";
    CHECK(mkdtemp(tmpd) != NULL, "sec mkdtemp");
    if (tmpd[0]) {
        char probe[300];
        snprintf(probe, sizeof probe, "%s/ctron-cwd-probe", tmpd);
        FILE *pf = fopen(probe, "w");
        CHECK(pf != NULL, "create cwd probe");
        if (pf) {
            fputs("#!/bin/sh\nexit 0\n", pf);
            fclose(pf);
            chmod(probe, 0755);
        }
        if (geteuid() != 0) {
            CHECK(!ut_trusted_root_exec(probe),
                  "trusted_root_exec rejects user-owned executable");
        }
        char saved_cwd[512] = "";
        bool have_cwd = (getcwd(saved_cwd, sizeof saved_cwd) != NULL);
        const char *old_path_env = getenv("PATH");
        char saved_path[1024] = "";
        if (old_path_env)
            snprintf(saved_path, sizeof saved_path, "%s", old_path_env);

        if (have_cwd && chdir(tmpd) == 0) {
            char resolved[256] = "";
            setenv("PATH", ":/nonexistent-ctron-dir", 1);
            CHECK(ut_find_in_path("ctron-cwd-probe", resolved, sizeof resolved) != 0,
                  "ut_find_in_path ignores leading empty PATH entry (no ./ hijack)");
            setenv("PATH", "/nonexistent-ctron-dir:", 1);
            CHECK(ut_find_in_path("ctron-cwd-probe", resolved, sizeof resolved) != 0,
                  "ut_find_in_path ignores trailing empty PATH entry (no ./ hijack)");
            setenv("PATH", ".:/nonexistent-ctron-dir", 1);
            CHECK(ut_find_in_path("ctron-cwd-probe", resolved, sizeof resolved) != 0,
                  "ut_find_in_path ignores relative '.' PATH entry");
            setenv("PATH", tmpd, 1);
            CHECK(ut_find_in_path("ctron-cwd-probe", resolved, sizeof resolved) == 0 &&
                      strcmp(resolved, probe) == 0,
                  "ut_find_in_path resolves absolute PATH entry cleanly");
            CHECK(chdir(saved_cwd) == 0, "restore cwd after PATH probe");
        }
        if (old_path_env)
            setenv("PATH", saved_path, 1);
        else
            unsetenv("PATH");
        unlink(probe);

        /* 4. ut_atomic_commit must close FILE * even when fflush/fsync fails */
        long fds0 = count_fds();
        for (int i = 0; i < 30; i++) {
            FILE *ff = fopen("/dev/full", "w");
            if (ff) {
                fputs("trigger-enospc", ff);
                CHECK(ut_atomic_commit(ff, "/tmp/ctron-no-such-tmp",
                                       "/tmp/ctron-no-such-dst") != 0,
                      "atomic_commit fails on /dev/full");
            }
        }
        long fds1 = count_fds();
        if (fds0 >= 0 && fds1 >= 0)
            CHECK(fds1 - fds0 <= 4, "failed ut_atomic_commit leaks zero fds");

        rmdir(tmpd);
    }

    /* 5. cmds.c strict integer & trailing-token validation (REVIEW.md §1.5) */
    hw_state_t hw;
    memset(&hw, 0, sizeof hw);
    hw.hz_cur = 60;
    char err[128];
    CHECK(cmd_validate(&hw, "hz", "60xyz", err, sizeof err) != 0,
          "cmd_validate rejects hz trailing garbage");
    CHECK(cmd_validate(&hw, "battery", "80abc", err, sizeof err) != 0,
          "cmd_validate rejects battery trailing garbage");
    CHECK(cmd_validate(&hw, "nv-boost", "15w", err, sizeof err) != 0,
          "cmd_validate rejects nv-boost trailing garbage");
    CHECK(cmd_validate(&hw, "nv-temp", "80c", err, sizeof err) != 0,
          "cmd_validate rejects nv-temp trailing garbage");
    CHECK(cmd_validate(&hw, "gpu-clock", "1400foo", err, sizeof err) != 0,
          "cmd_validate rejects gpu-clock trailing garbage");
    CHECK(cmd_validate(&hw, "aura", "static red bogus", err, sizeof err) != 0,
          "cmd_validate rejects aura extra trailing token");
    CHECK(cmd_validate(&hw, "fan-curve", "cpu 40,60 80,120 extra", err, sizeof err) != 0,
          "cmd_validate rejects fan-curve extra trailing token");
    CHECK(cmd_validate(&hw, "fan", "cpu on extra", err, sizeof err) != 0,
          "cmd_validate rejects fan side extra trailing token");
    /* Valid forms still pass */
    CHECK(cmd_validate(&hw, "hz", "60", err, sizeof err) == 0 &&
              cmd_validate(&hw, "battery", "80", err, sizeof err) == 0 &&
              cmd_validate(&hw, "nv-boost", "15", err, sizeof err) == 0 &&
              cmd_validate(&hw, "nv-temp", "80", err, sizeof err) == 0 &&
              cmd_validate(&hw, "gpu-clock", "1400", err, sizeof err) == 0 &&
              cmd_validate(&hw, "aura", "static red", err, sizeof err) == 0 &&
              cmd_validate(&hw, "fan", "cpu on", err, sizeof err) == 0,
          "cmd_validate accepts valid strict inputs");

    /* 6. ASCII case-folding immunity under tr_TR.UTF-8 (REVIEW.md §1.1) */
    {
        const char *prev_loc = setlocale(LC_CTYPE, NULL);
        char saved_loc[64] = "";
        if (prev_loc)
            snprintf(saved_loc, sizeof saved_loc, "%s", prev_loc);
        (void)setlocale(LC_CTYPE, "tr_TR.UTF-8");

        CHECK(ut_ascii_ieq("Ice", "ice") && ut_ascii_ieq("STATIC", "static") &&
                  ut_ascii_ieq("QUIET", "quiet") && !ut_ascii_ieq("ice", "iced"),
              "ut_ascii_ieq folds ASCII I/i cleanly under tr_TR.UTF-8");
        CHECK(ut_ascii_ineq("FREQ CORE 0 3000", "freq core ", 10) &&
                  ut_ascii_ineq("FAN-CURVE cpu", "fan-curve", 9) &&
                  !ut_ascii_ineq("freq", "frex", 4),
              "ut_ascii_ineq matches ASCII prefixes cleanly under tr_TR.UTF-8");
        CHECK(ut_ascii_icontains("tee: Device or resource BUSY", "busy") &&
                  !ut_ascii_icontains("tee: permission denied", "busy"),
              "ut_ascii_icontains matches ASCII substrings cleanly");
        CHECK(hw_profile_from_name("QUIET") == HW_QUIET &&
                  hw_kbd_from_name("HIGH") == HW_KBD_HIGH &&
                  ctrl_aura_effect_idx("STATIC") == 0 &&
                  cmd_is_key("PROFILE") == 1 &&
                  cmd_validate(&hw, "PROFILE", "QUIET", err, sizeof err) == 0 &&
                  cmd_validate(&hw, "AURA", "STATIC ICE", err, sizeof err) == 0,
              "profile/kbd/aura/cmds stay locale-independent under tr_TR.UTF-8");

        if (saved_loc[0])
            (void)setlocale(LC_CTYPE, saved_loc);
        else
            (void)setlocale(LC_CTYPE, "C");
    }

    /* 7. One-shot RNG seeding: consecutive generated names must vary */
    {
        char a[PROFILE_NAME_MAX], b[PROFILE_NAME_MAX], c[PROFILE_NAME_MAX];
        profile_gen_name(a, sizeof a);
        profile_gen_name(b, sizeof b);
        profile_gen_name(c, sizeof c);
        CHECK(strcmp(a, b) != 0 || strcmp(b, c) != 0,
              "profile_gen_name does not re-seed to identical names in one second");
        fcurve_gen_name(a, sizeof a);
        fcurve_gen_name(b, sizeof b);
        fcurve_gen_name(c, sizeof c);
        CHECK(strcmp(a, b) != 0 || strcmp(b, c) != 0,
              "fcurve_gen_name does not re-seed to identical names in one second");
    }
}

void test_util_config_run(void)
{
    check_fgets_full();
    check_settings_roundtrip();
    check_modes();
    check_hostile_config();
    check_atomic_write();
    check_kde_parser();
    check_hypr_parser();
    check_read_file_all();
    check_int_parse_clamps();
    check_util_write();
    check_argv_exec();
    check_mode_split();
    check_cell_join();
    check_singleton();
    check_mode_touch_mask();
    check_mode_drift();
    check_progress_and_log();
    check_ts_add_ms();
    check_tinput();
    check_boot_memory_and_startup_snap();
    check_read_u64();
    check_security_hardening();
}
