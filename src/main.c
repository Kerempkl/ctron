#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>

#include "cli_status.h"
#include "cmds.h"
#include "control.h"
#include "daeboard.h"
#include "hw.h"
#include "modes.h"
#include "profile.h"
#include "settings.h"
#include "ui/ui.h"
#include "util.h"
#include "display/display.h"

#define PROG "ctron"
/* Passed in by the Makefile from the root VERSION file — the one place
 * the version is written down (make check-version verifies the copies
 * that cannot read it: README badge, flake.nix, PKGBUILD). */
#ifndef CTRON_VERSION
#define CTRON_VERSION "dev"
#endif
#define VERSION CTRON_VERSION

/* ---- output helpers ----------------------------------------------------- */

static void print_version(void)
{
    printf("%s %s — ASUS laptop control center\n", PROG, VERSION);
}

static void print_usage(const char *prog)
{
    printf("Usage: %s [flags] | %s mode <sub> | %s snapshot <sub> | %s fancurve <sub>\n\n",
           prog, prog, prog, prog);
    printf("No arguments opens the fullscreen TUI (needs a terminal).\n\n");
    printf("Information:\n");
    printf("  --status, -s [--json]   live hardware snapshot\n");
    printf("  --watch, -w             rolling one-line telemetry (Ctrl-C stops)\n");
    printf("  --csv <file>            append telemetry rows to a CSV (Ctrl-C stops)\n");
    printf("  --doctor [--json]       capability report\n");
    printf("  --help, -h              this help\n");
    printf("  --version, -V           version\n\n");
    printf("Modes, snapshots & fan curves:\n");
    printf("  --mode <name> [--dry-run]   apply (or preview) a shortcut bundle\n");
    printf("  --apply-startup [--dry-run] apply configured Boot snapshot (no-op if off)\n");
    printf("  mode list|show <name>|add <name> <steps>|delete <name> [--dry-run]\n");
    printf("  snapshot list   (alias: profile)\n");
    printf("  snapshot apply|delete [--dry-run]|diff|export <name>\n");
    printf("  fancurve list|apply|delete [--dry-run]|diff|export <name>\n\n");
    printf("Hardware (key = value pairs, same as mode steps):\n");
    printf("  --profile quiet|balanced|performance\n");
    printf("  --ac-profile off|quiet|balanced|performance\n");
    printf("  --battery-profile off|quiet|balanced|performance\n");
    printf("  --epp power|balance_power|balance_performance|performance|default\n");
    printf("  --freq <mhz>                 every thread\n");
    printf("  --freq core <cpu-id> <mhz>   one physical core (+SMT sibling)\n");
    printf("  --freq group <name|n> <mhz>  every thread in that core group\n");
    printf("  --hz <rate|max>         display refresh (compositor backend)\n");
    printf("  --battery <20..100>     charge limit\n");
    printf("  --battery-oneshot       charge to full once\n");
    printf("  --pl Q45|B60|P80|<pl1>,<pl2>[,<pl3>]|off|on\n");
    printf("  --cpu-temp <C|off>      CPU thermal limit (AMD 60..95; Intel TCC)\n");
    printf("  --nv-boost <5..25 W>    NVIDIA dynamic boost\n");
    printf("  --nv-temp <75..87 C>    NVIDIA temp target\n");
    printf("  --gpu-clock <mhz>|reset NVIDIA core-clock lock\n");
    printf("  --panel-od on|off       panel overdrive\n");
    printf("  --cpu-boost on|off      cpufreq boost\n");
    printf("  --kbd off|low|med|high  keyboard backlight\n");
    printf("  --follow            run ctron actions from daeboard binds\n");
    printf("  --daeboard-start    start the daemon (sudo -n systemd-run)\n");
    printf("  --daeboard-stop     ask the daemon to quit\n");
    printf("  --daeboard-reload   recompile ~/.config/ctron/daeboard.binds\n");
    printf("  --aura <effect> [color|hex]\n");
    printf("  --aura-power <on|off|awake|b,a,s>  TUF keyboard boot/awake/sleep LEDs\n");
    printf("  --fan stock|silent|cool|full|on|off|cpu|gpu|mid on|off|<curve>\n");
    printf("  --fan-curve cpu|gpu|mid <temps> <pwms>\n");
    printf("  --fan-write             write in-memory curve to the EC\n");
    printf("  --dry-run               validate flags/mode/snapshot without writing\n\n");
    printf("Config: %s [--config-dir DIR]\n", prog);
    printf("Exit codes: 0 ok · 1 runtime/verify error · 2 usage error · 3 permission/sudo denied\n");
}

/* ---- mode / profile subcommands ------------------------------------------ */

static int cmd_mode(int argc, char **argv, bool dry_run)
{
    if (argc < 3) {
        fprintf(stderr, "usage: ctron mode list|show <name>|add <name> <steps>|delete <name>\n");
        return 2;
    }
    const char *sub = argv[2];

    mode_def_t *modes = calloc(MODES_MAX, sizeof(*modes));
    if (!modes)
        return 1;
    int n = modes_load(modes, MODES_MAX);
    int rc = 2;

    if (!strcmp(sub, "list")) {
        for (int i = 0; i < n; i++)
            printf("%-12s %s\n", modes[i].name, modes[i].steps);
        rc = 0;
    } else if (!strcmp(sub, "show") && argc > 3) {
        int i = mode_find(modes, n, argv[3]);
        if (i < 0) {
            fprintf(stderr, "no such mode: %s\n", argv[3]);
            rc = 1;
        } else {
            printf("[%s]\nsteps = %s\n", modes[i].name, modes[i].steps);
            rc = 0;
        }
    } else if (!strcmp(sub, "add") && argc > 4) {
        if (!mode_name_ok(argv[3])) {
            fprintf(stderr, "ctron: bad mode name '%s' (empty, [ ] or newline)\n", argv[3]);
            rc = 1;
        } else if (mode_find(modes, n, argv[3]) >= 0) {
            fprintf(stderr, "mode exists: %s (delete it first)\n", argv[3]);
            rc = 1;
        } else if (n >= MODES_MAX) {
            fprintf(stderr, "ctron: mode table full (max %d)\n", MODES_MAX);
            rc = 1;
        } else {
            char steps[MODE_STEPS_MAX] = {0};
            for (int i = 4; i < argc; i++) {
                strncat(steps, argv[i], sizeof(steps) - strlen(steps) - 2);
                if (i + 1 < argc)
                    strncat(steps, " ", sizeof(steps) - strlen(steps) - 2);
            }
            /* a newline in steps would inject fresh modes.ini lines (bogus
             * sections / a rewritten steps key) on the next save — same
             * round-trip class mode_name_ok guards the name against */
            if (!mode_steps_ok(steps)) {
                fprintf(stderr, "ctron: bad mode steps (newline not allowed)\n");
                rc = 1;
            } else if (dry_run) {
                printf("dry-run: would add mode '%s' (steps: %s)\n", argv[3], steps);
                rc = 0;
            } else {
                snprintf(modes[n].name, MODE_NAME_MAX, "%s", argv[3]);
                snprintf(modes[n].steps, MODE_STEPS_MAX, "%s", steps);
                n++;
                modes_save(modes, n);
                printf("added mode '%s'\n", argv[3]);
                rc = 0;
            }
        }
    } else if (!strcmp(sub, "delete") && argc > 3) {
        int i = mode_find(modes, n, argv[3]);
        if (i < 0) {
            fprintf(stderr, "no such mode: %s\n", argv[3]);
            rc = 1;
        } else if (dry_run) {
            printf("dry-run: would delete mode '%s'\n", argv[3]);
            rc = 0;
        } else {
            for (; i + 1 < n; i++)
                modes[i] = modes[i + 1];
            n--;
            modes_save(modes, n);
            printf("deleted mode '%s'\n", argv[3]);
            rc = 0;
        }
    } else {
        fprintf(stderr, "unknown mode subcommand\n");
    }
    free(modes);
    return rc;
}

static int cmd_profile(int argc, char **argv, hw_state_t *hw, bool dry_run)
{
    if (argc < 3) {
        fprintf(stderr, "usage: ctron snapshot list|apply|diff|export|delete <name> (alias: profile)\n");
        return 2;
    }
    const char *sub = argv[2];

    if (!strcmp(sub, "list")) {
        char list[MAX_PROFILES][PROFILE_NAME_MAX];
        int n = profile_list(list, MAX_PROFILES);
        for (int i = 0; i < n; i++)
            printf("%s\n", list[i]);
        return 0;
    }
    if (argc < 4) {
        fprintf(stderr, "snapshot %s needs a name\n", sub);
        return 2;
    }
    const char *name = argv[3];

    if (!strcmp(sub, "diff")) {
        hw_refresh_live(hw);
        profile_meta_t m;
        if (profile_meta_parse(name, &m) != 0) {
            fprintf(stderr, "ctron: no such snapshot: %s\n", name);
            return 1;
        }
        char diff[192];
        profile_meta_diff(hw, &m, diff, sizeof(diff));
        printf("%s: %s\n", name, diff);
        return 0;
    }
    if (!strcmp(sub, "apply")) {
        char err[128];
        if (dry_run) {
            int rc = profile_dry_run(name, hw, stdout, err, sizeof(err));
            if (rc != 0)
                fprintf(stderr, "ctron: %s\n", err[0] ? err : "dry-run failed");
            return rc == 0 ? 0 : 1;
        }
        ut_priv_denied_clear();
        hw->fan_staged = false;
        int rc = profile_import(name, hw, err, sizeof(err));
        if (rc == 0 && hw->fan_staged) {
            if (ctrl_fan_write(hw) != 0) {
                rc = -1;
                snprintf(err, sizeof(err), "fan curve write failed");
            }
        }
        if (rc != 0)
            fprintf(stderr, "%s\n", err[0] ? err : "apply failed");
        if (rc == 0) {
            settings_save(hw);
            return 0;
        }
        return ut_priv_denied() ? 3 : 1;
    }
    if (!strcmp(sub, "export")) {
        hw_refresh_live(hw);
        return profile_export(name, hw) == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "delete")) {
        if (dry_run) {
            if (!profile_exists(name)) {
                fprintf(stderr, "ctron: no such snapshot: %s\n", name);
                return 1;
            }
            printf("dry-run: would delete snapshot '%s'\n", name);
            return 0;
        }
        int rc = profile_delete(name);
        if (rc != 0)
            fprintf(stderr, "ctron: could not delete snapshot '%s'\n", name);
        return rc == 0 ? 0 : 1;
    }

    fprintf(stderr, "unknown snapshot subcommand: %s\n", sub);
    return 2;
}

static int cmd_fancurve(int argc, char **argv, hw_state_t *hw, bool dry_run)
{
    if (argc < 3) {
        fprintf(stderr, "usage: ctron fancurve list|apply|diff|export|delete <name>\n");
        return 2;
    }
    const char *sub = argv[2];

    if (!strcmp(sub, "list")) {
        char list[MAX_FCURVES][FCURVE_NAME_MAX];
        int n = fcurve_list(list, MAX_FCURVES);
        for (int i = 0; i < n; i++)
            printf("%s\n", list[i]);
        return 0;
    }
    if (argc < 4) {
        fprintf(stderr, "fancurve %s needs a name\n", sub);
        return 2;
    }
    const char *name = argv[3];

    if (!strcmp(sub, "diff")) {
        hw_refresh_live(hw);
        fcurve_meta_t m;
        if (fcurve_parse(name, &m) != 0) {
            fprintf(stderr, "ctron: no such fan curve: %s\n", name);
            return 1;
        }
        char diff[160];
        fcurve_diff(hw, &m, diff, sizeof(diff));
        printf("%s: %s\n", name, diff);
        return 0;
    }
    if (!strcmp(sub, "apply")) {
        char err[128];
        if (dry_run) {
            int rc = fcurve_dry_run(name, stdout, err, sizeof(err));
            if (rc != 0)
                fprintf(stderr, "ctron: %s\n", err[0] ? err : "dry-run failed");
            return rc == 0 ? 0 : 1;
        }
        ut_priv_denied_clear();
        int rc = fcurve_apply(name, hw, err, sizeof(err));
        if (rc != 0)
            fprintf(stderr, "%s\n", err[0] ? err : "apply failed");
        if (rc == 0) {
            settings_save(hw);
            return 0;
        }
        return ut_priv_denied() ? 3 : 1;
    }
    if (!strcmp(sub, "export")) {
        hw_refresh_live(hw);
        return fcurve_export(name, hw) == 0 ? 0 : 1;
    }
    if (!strcmp(sub, "delete")) {
        if (dry_run) {
            fcurve_meta_t m;
            if (fcurve_parse(name, &m) != 0) {
                fprintf(stderr, "ctron: no such fan curve: %s\n", name);
                return 1;
            }
            printf("dry-run: would delete fan curve '%s'\n", name);
            return 0;
        }
        int rc = fcurve_delete(name);
        if (rc != 0)
            fprintf(stderr, "ctron: could not delete fan curve '%s'\n", name);
        return rc == 0 ? 0 : 1;
    }

    fprintf(stderr, "unknown fancurve subcommand: %s\n", sub);
    return 2;
}

static int cmd_apply_startup(hw_state_t *hw, bool dry_run)
{
    if (!g_prefs.startup_snapshot[0]) {
        if (dry_run)
            printf("boot snapshot: off (nothing to apply)\n");
        return 0;
    }
    const char *name = g_prefs.startup_snapshot;
    if (!profile_exists(name)) {
        fprintf(stderr, "ctron: boot snapshot '%s' not found\n", name);
        return 1;
    }
    char err[128] = "";
    if (dry_run) {
        printf("boot snapshot: %s\n", name);
        int rc = profile_dry_run(name, hw, stdout, err, sizeof(err));
        if (rc != 0)
            fprintf(stderr, "ctron: %s\n", err[0] ? err : "dry-run failed");
        return rc == 0 ? 0 : 1;
    }
    ut_priv_denied_clear();
    hw->fan_staged = false;
    int rc = profile_import(name, hw, err, sizeof(err));
    if (rc == 0 && hw->fan_staged) {
        if (ctrl_fan_write(hw) != 0) {
            rc = -1;
            snprintf(err, sizeof(err), "fan curve write failed");
        }
    }
    settings_save(hw);
    if (rc != 0) {
        fprintf(stderr, "ctron: boot snapshot '%s': %s\n",
                name, err[0] ? err : "apply failed");
        return ut_priv_denied() ? 3 : 1;
    }
    printf("boot snapshot '%s' applied\n", name);
    return 0;
}

static bool cmd_profile_needs_hw(int argc, char **argv)
{
    if (argc < 4)
        return false;
    const char *sub = argv[2];
    return !strcmp(sub, "diff") || !strcmp(sub, "apply") || !strcmp(sub, "export");
}

static bool cmd_fancurve_needs_hw(int argc, char **argv, bool dry_run)
{
    if (argc < 4)
        return false;
    const char *sub = argv[2];
    if (!strcmp(sub, "apply"))
        return !dry_run;
    return !strcmp(sub, "diff") || !strcmp(sub, "export");
}

/* ---- flag → cmd_run bridge ------------------------------------------------ */

static int run_flag(hw_state_t *hw, const char *key, const char *val, bool dry)
{
    char err[192];
    int rc = dry ? cmd_validate(hw, key, val, err, sizeof(err))
                 : cmd_run(hw, key, val, err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "ctron: %s\n", err[0] ? err : "command failed");
    } else if (dry) {
        if (val && val[0])
            printf("dry-run: %s = %s\n", key, val);
        else
            printf("dry-run: %s\n", key);
    }
    return rc;
}

static int follow_fire(const char *key, void *ud)
{
    hw_state_t *hw = ud;
    char path[512];
    char cmd[64];
    char val[128];
    FILE *f;
    size_t n;

    db_binds_path(path, (int)sizeof path);
    f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "ctron: no %s\n", path);
        return 0;
    }
    char *text = malloc(8192);
    if (!text) {
        fclose(f);
        return 0;
    }
    n = fread(text, 1, 8191, f);
    fclose(f);
    text[n] = 0;
    int hit = db_action_in(text, key, cmd, (int)sizeof cmd, val, (int)sizeof val);
    free(text);
    if (hit != 0)
        return 0;
    fprintf(stderr, "ctron: fire %s -> %s %s\n", key, cmd, val);
    run_flag(hw, cmd, val, false);
    return 0;
}

/* ---- main ------------------------------------------------------------------ */

static int run_tui(void)
{
    /* one fullscreen TUI at a time: a second instance (e.g. a stale key
     * binding that spawns `konsole -e ctron` on every press) bows out
     * instead of stacking windows */
    int other = ut_singleton_enter("ctron");
    if (other > 0) {
        fprintf(stderr,
                "ctron: TUI already running (pid %d) — closing this window\n",
                other);
        sleep(2); /* keep the note readable in the flash window */
        return 0;
    }
    hw_state_t *hw = calloc(1, sizeof(*hw));
    if (!hw) {
        ut_singleton_leave();
        return 1;
    }
    hw_init(hw);
    settings_load(hw);
    int rc = ui_run(hw);
    free(hw);
    ut_singleton_leave();
    return rc == 0 ? 0 : 1;
}

static int cmd_apply_mode(hw_state_t *hw, const char *name, bool opt_dry_run)
{
    /* documented in the help text but never wired: the generic
     * flag path would call cmd_run("mode") which is not a key */
    mode_def_t *modes = calloc(MODES_MAX, sizeof(*modes));
    if (!modes)
        return 1;
    int n = modes_load(modes, MODES_MAX);
    int i = mode_find(modes, n, name);
    if (i < 0) {
        fprintf(stderr, "ctron: no such mode: %s (ctron mode list)\n", name);
        free(modes);
        return 1;
    }
    char err[128];
    int out_rc;
    if (opt_dry_run) {
        int rc = mode_dry_run(hw, modes[i].steps, stdout, err, sizeof(err));
        if (rc != 0)
            fprintf(stderr, "ctron: mode '%s' invalid: %s\n", name,
                    err[0] ? err : "?");
        out_rc = rc == 0 ? 0 : 1;
    } else {
        ut_priv_denied_clear();
        long a = ut_mono_ms();
        int rc = mode_apply(hw, modes[i].steps, err, sizeof(err));
        double took = (double)(ut_mono_ms() - a) / 1000.0;
        if (rc == 0) {
            printf("mode '%s' applied (%.1f s)\n", name, took);
            settings_save(hw);
            out_rc = 0;
        } else {
            fprintf(stderr, "ctron: mode '%s' failed: %s\n", name,
                    err[0] ? err : "?");
            out_rc = ut_priv_denied() ? 3 : 1;
        }
    }
    free(modes);
    return out_rc;
}

static int run_cli_with_hw(hw_state_t *hw, int argc, char **argv,
                           bool opt_json, bool opt_dry_run)
{
    /* commands that need live hardware context */
    if (!strcmp(argv[1], "--doctor")) {
        hw_refresh_live(hw);
        return cmd_doctor(hw, opt_json);
    }
    if (!strcmp(argv[1], "--apply-startup"))
        return cmd_apply_startup(hw, opt_dry_run);
    if (!strcmp(argv[1], "--mode") && argc > 2)
        return cmd_apply_mode(hw, argv[2], opt_dry_run);
    if (!strcmp(argv[1], "snapshot") || !strcmp(argv[1], "profile"))
        return cmd_profile(argc, argv, hw, opt_dry_run);
    if (!strcmp(argv[1], "fancurve") || !strcmp(argv[1], "fan-curve"))
        return cmd_fancurve(argc, argv, hw, opt_dry_run);

    /* status / watch need a live snapshot */
    if (!strcmp(argv[1], "--follow")) {
        return db_follow(follow_fire, hw);
    }
    if (!strcmp(argv[1], "--status") || !strcmp(argv[1], "-s")) {
        if (hw->cpu_vendor == HW_CPU_INTEL && hw->cache.rapl_primed[0] &&
            hw->cpu_pkg_mw < 0 && !ut_sys_root()) {
            long rem = 40 - (ut_mono_ms() - hw->cache.rapl_prev_ms[0]);
            if (rem > 0 && rem <= 40)
                usleep((useconds_t)rem * 1000U);
        }
        hw_refresh_live(hw);
        return opt_json ? cmd_status_json(hw) : cmd_status(hw);
    }
    if (!strcmp(argv[1], "--watch") || !strcmp(argv[1], "-w")) {
        hw_refresh_fast(hw);
        return cmd_watch(hw);
    }
    if (!strcmp(argv[1], "--csv") && argc > 2) {
        hw_refresh_fast(hw);
        return cmd_csv(hw, argv[2]);
    }

    /* everything else: hardware flags applied in order */
    ut_priv_denied_clear();
    int rc = 0, ran = 0;
    for (int i = 1; i < argc; i++) {
        const char *flag = argv[i];
        if (flag[0] != '-' || flag[1] != '-') {
            fprintf(stderr, "ctron: unexpected argument '%s'\n", flag);
            return 2;
        }
        /* --flag=value */
        char key[64] = {0};
        const char *val = NULL;
        const char *eq = strchr(flag + 2, '=');
        if (eq) {
            size_t kn = (size_t)(eq - (flag + 2));
            if (kn >= sizeof(key))
                kn = sizeof(key) - 1;
            memcpy(key, flag + 2, kn);
            val = eq + 1;
        } else {
            snprintf(key, sizeof(key), "%s", flag + 2);
        }

        /* valueless flags */
        if (!strcmp(key, "fan-write") || !strcmp(key, "battery-oneshot")) {
            if (run_flag(hw, key, "", opt_dry_run) != 0)
                rc = 1;
            else
                ran++;
            continue;
        }

        /* --freq core N M / --freq group TOK M: absorb the two extra tokens */
        if (!val && !strcmp(key, "freq") && i + 1 < argc &&
            (!strcmp(argv[i + 1], "core") || !strcmp(argv[i + 1], "group"))) {
            char joined[64] = {0};
            int got = 0;
            while (got < 3 && i + 1 < argc && argv[i + 1][0] != '-') {
                if (got)
                    strncat(joined, " ", sizeof(joined) - strlen(joined) - 1);
                strncat(joined, argv[++i], sizeof(joined) - strlen(joined) - 1);
                got++;
            }
            if (run_flag(hw, key, joined, opt_dry_run) != 0)
                rc = 1;
            else
                ran++;
            continue;
        }

        /* multi-token flags: --fan-curve cpu T P (3 tokens after the flag),
         * --aura effect [color|hex] (1-2 tokens) */
        /* --fan cpu on / --fan gpu off / --fan mid on (two tokens; presets stay one) */
        if (!val && !strcmp(key, "fan") && i + 2 < argc &&
            (!strcmp(argv[i + 1], "cpu") || !strcmp(argv[i + 1], "gpu") ||
             !strcmp(argv[i + 1], "mid")) &&
            argv[i + 2][0] != '-') {
            char joined[32];
            snprintf(joined, sizeof(joined), "%s %s", argv[i + 1], argv[i + 2]);
            i += 2;
            if (run_flag(hw, key, joined, opt_dry_run) != 0)
                rc = 1;
            else
                ran++;
            continue;
        }

        if (!val && (!strcmp(key, "fan-curve") || !strcmp(key, "aura"))) {
            int want = !strcmp(key, "fan-curve") ? 3 : 1;
            char joined[256] = {0};
            int got = 0;
            while (got < want && i + 1 < argc && argv[i + 1][0] != '-') {
                if (got)
                    strncat(joined, " ", sizeof(joined) - strlen(joined) - 1);
                strncat(joined, argv[++i], sizeof(joined) - strlen(joined) - 1);
                got++;
            }
            /* --aura with a color/hex right after "effect" already grabbed
             * one token; try to also absorb a color-looking second token */
            if (want == 1 && i + 1 < argc && argv[i + 1][0] != '-') {
                strncat(joined, " ", sizeof(joined) - strlen(joined) - 1);
                strncat(joined, argv[++i], sizeof(joined) - strlen(joined) - 1);
            }
            if (got == 0) {
                fprintf(stderr, "ctron: %s needs a value\n", flag);
                return 2;
            }
            if (run_flag(hw, key, joined, opt_dry_run) != 0)
                rc = 1;
            else
                ran++;
            continue;
        }

        if (!val) {
            if (i + 1 >= argc) {
                fprintf(stderr, "ctron: %s needs a value\n", flag);
                return 2;
            }
            val = argv[++i];
        }
        if (run_flag(hw, key, val, opt_dry_run) != 0)
            rc = 1;
        else
            ran++;
    }

    if (!opt_dry_run && rc == 0 && ran > 0)
        settings_save(hw);
    if (rc != 0 && ut_priv_denied())
        return 3;
    return rc;
}

int main(int argc, char *argv[])
{
    /* --config-dir DIR, --json, --dry-run (remove themselves from argv) */
    bool opt_json = false, opt_dry_run = false;
    int w = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--config-dir") && i + 1 < argc) {
            setenv("CTRON_CONFIG", argv[++i], 1);
            continue;
        }
        if (!strncmp(argv[i], "--config-dir=", 13)) {
            setenv("CTRON_CONFIG", argv[i] + 13, 1);
            continue;
        }
        if (!strcmp(argv[i], "--json")) {
            opt_json = true;
            continue;
        }
        if (!strcmp(argv[i], "--dry-run")) {
            opt_dry_run = true;
            continue;
        }
        argv[w++] = argv[i];
    }
    argv[w] = NULL;
    argc = w;

    if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        print_usage(argv[0]);
        return 0;
    }
    if (argc > 1 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) {
        print_version();
        return 0;
    }

    if (argc == 1) {
        if (opt_json || opt_dry_run) {
            fprintf(stderr, "ctron: %s requires a command (e.g. --status --json, --mode <name> --dry-run)\n",
                    opt_json ? "--json" : "--dry-run");
            return 2;
        }
        /* no args: fullscreen TUI when interactive, help otherwise */
        if (isatty(0) && isatty(1))
            return run_tui();
        print_version();
        printf("No terminal attached — printing help instead of the TUI.\n\n");
        print_usage(argv[0]);
        return 2;
    }

    if (!strcmp(argv[1], "--tui") || !strcmp(argv[1], "-t")) {
        if (!isatty(0) || !isatty(1)) {
            fprintf(stderr, "ctron: --tui needs a terminal\n");
            return 2;
        }
        return run_tui();
    }

    /* Pure config / daemon-control commands: run before hw_init() so they
     * never scan sysfs or probe nvidia-smi (zero dGPU wake, instant CLI). */
    if (!strcmp(argv[1], "--setup")) {
        char dir[400];
        settings_dir(dir, sizeof(dir));
        printf("ctron config lives in %s\n", dir);
        printf("edit %s/modes.ini to manage shortcut bundles;\n", dir);
        printf("snapshots live in %s/profiles/*.ctr (group: name/sub)\n", dir);
        return 0;
    }
    if (!strcmp(argv[1], "mode"))
        return cmd_mode(argc, argv, opt_dry_run);
    if ((!strcmp(argv[1], "snapshot") || !strcmp(argv[1], "profile")) &&
        !cmd_profile_needs_hw(argc, argv)) {
        settings_load(NULL); /* keep startup_snapshot sync on delete */
        return cmd_profile(argc, argv, NULL, opt_dry_run);
    }
    if ((!strcmp(argv[1], "fancurve") || !strcmp(argv[1], "fan-curve")) &&
        !cmd_fancurve_needs_hw(argc, argv, opt_dry_run)) {
        return cmd_fancurve(argc, argv, NULL, opt_dry_run);
    }
    if (!strcmp(argv[1], "--apply-startup")) {
        settings_load(NULL);
        if (!g_prefs.startup_snapshot[0]) {
            if (opt_dry_run)
                printf("boot snapshot: off (nothing to apply)\n");
            return 0;
        }
        if (!profile_exists(g_prefs.startup_snapshot)) {
            fprintf(stderr, "ctron: boot snapshot '%s' not found\n",
                    g_prefs.startup_snapshot);
            return 1;
        }
    }
    if (!strcmp(argv[1], "--daeboard-start")) {
        settings_load(NULL); /* honor write_pref = no sudo */
        ut_priv_denied_clear();
        if (db_start() == 0)
            return 0;
        return ut_priv_denied() ? 3 : 1;
    }
    if (!strcmp(argv[1], "--daeboard-stop")) {
        return db_quit() == 0 ? 0 : 1;
    }
    if (!strcmp(argv[1], "--daeboard-reload")) {
        char err[64];
        if (db_reload(err, (int)sizeof err) == 0)
            return 0;
        fprintf(stderr, "ctron: daeboard %s\n", err[0] ? err : "reload failed");
        return 1;
    }

    hw_state_t *hw = calloc(1, sizeof(*hw));
    if (!hw)
        return 1;
    hw_init(hw);
    settings_load(hw);
    int rc = run_cli_with_hw(hw, argc, argv, opt_json, opt_dry_run);
    free(hw);
    return rc;
}
