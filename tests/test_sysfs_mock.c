#include "test_harness.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmds.h"
#include "control.h"
#include "control_internal.h"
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

static void check_pl_order(void)
{
    /* staging PL1 above the others pulls the chain up, like the write */
    int pl1 = 80, pl2 = 60, pl3 = 60;
    ctrl_pl_order(3, &pl1, &pl2, &pl3, 15, 90, 35, 120, 35, 120);
    CHECK(pl1 == 80 && pl2 == 80 && pl3 == 80, "order pulls up");

    /* out-of-window values clamp to the firmware limits */
    pl1 = 5; pl2 = 60; pl3 = 200;
    ctrl_pl_order(3, &pl1, &pl2, &pl3, 15, 90, 35, 120, 35, 120);
    CHECK(pl1 == 15 && pl2 == 60 && pl3 == 120, "clamp to limits");

    /* clamping happens before ordering: the chain stays sorted */
    pl1 = 45; pl2 = 30; pl3 = 20;
    ctrl_pl_order(3, &pl1, &pl2, &pl3, 15, 90, 35, 120, 35, 120);
    CHECK(pl1 == 45 && pl2 == 45 && pl3 == 45, "clamp then order");

    /* an ordered triple inside the windows passes untouched */
    pl1 = 45; pl2 = 55; pl3 = 55;
    ctrl_pl_order(3, &pl1, &pl2, &pl3, 15, 90, 35, 120, 35, 120);
    CHECK(pl1 == 45 && pl2 == 55 && pl3 == 55, "ordered stays");

    /* 2-limit (Intel PL1/PL2) leaves pl3 untouched and enforces pl1 <= pl2 */
    pl1 = 75; pl2 = 50; pl3 = -1;
    ctrl_pl_order(2, &pl1, &pl2, &pl3, 15, 90, 35, 120, 0, 0);
    CHECK(pl1 == 75 && pl2 == 75 && pl3 == -1, "2-limit order pulls pl2 up and leaves pl3=-1");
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

static void check_no_sudo(void)
{
    int saved = g_prefs.write_pref;
    g_prefs.write_pref = PREF_NO_SUDO;
    CHECK(ut_sudo_fallback_allowed() == 0, "PREF_NO_SUDO disables sudo");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.pl_n = 3;
    hw.pl_mode = HW_PL_RYZENADJ;
    hw.has_nvidia_smi = true;
    hw.gpu_mhz_max = 2400;

    char lbuf[UT_LOG_LEN];
    CHECK(ctrl_set_pl(&hw, 45, 55, 55) != 0, "no-sudo blocks ryzenadj pl");
    CHECK(ut_log_get(0, lbuf, sizeof(lbuf)) == 0 &&
              strstr(lbuf, "write_pref=no sudo") != NULL,
          "no-sudo pl logs honest reason");

    {
        int smin, smax, pmin, pmax, fmin, fmax;
        bool bios_lim = ctrl_pl_limits(&hw, &smin, &smax, &pmin, &pmax,
                                       &fmin, &fmax);
        char perr[128] = "";
        CHECK(ctrl_pl_off(&hw) != 0, "ctrl_pl_off blocked");
        ut_log_get(0, lbuf, sizeof(lbuf));
        if (bios_lim) {
            CHECK(strstr(lbuf, "write_pref=no sudo") != NULL,
                  "no-sudo pl_off logs honest reason");
        } else {
            CHECK(strstr(lbuf, "BIOS exposes no safe maxima") != NULL,
                  "pl_off refuses without BIOS max_value");
            CHECK(cmd_validate(&hw, "pl", "off", perr, sizeof(perr)) != 0 &&
                      strstr(perr, "BIOS exposes no safe maxima") != NULL,
                  "dry-run pl off refuses without BIOS max_value");
        }
    }

    if (ut_have_cmd("nvidia-smi")) {
        CHECK(ctrl_gpu_clock_lock(&hw, 1500) != 0, "no-sudo blocks gpu lock");
        ut_log_get(0, lbuf, sizeof(lbuf));
        CHECK(strstr(lbuf, "write_pref=no sudo") != NULL,
              "no-sudo gpu lock logs honest reason");
        CHECK(ctrl_gpu_clock_reset(&hw) != 0, "no-sudo blocks gpu reset");
        ut_log_get(0, lbuf, sizeof(lbuf));
        CHECK(strstr(lbuf, "write_pref=no sudo") != NULL,
              "no-sudo gpu reset logs honest reason");
    }

    CHECK(db_start() != 0, "no-sudo blocks db_start");
    ut_log_get(0, lbuf, sizeof(lbuf));
    CHECK(strstr(lbuf, "write_pref=no sudo") != NULL,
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
        dhw.pl_n = 3;
        dhw.pl1 = 60;
        dhw.pl2 = 75;
        dhw.pl3 = 75;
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
        CHECK(mode_dry_run(&dhw, "profile quiet, epp power, pl B60, gpu-clock 1800",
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
                  strstr(ebody, "pl = 60,75,75\n") != NULL,
              "ext export includes panel-od/cpu-boost/gpu-clock/pl");
        CHECK(profile_dry_run("ext", &dhw, NULL, derr, sizeof(derr)) == 0,
              "profile_dry_run passes on extended snapshot");

        profile_meta_t em;
        CHECK(profile_meta_parse("ext", &em) == 0 &&
                  em.panel_od == 1 && em.cpu_boost == 0 &&
                  em.gpu_clock == 1800 && em.pl1 == 60,
              "ext meta parse captures new fields");
        char ediff[192];
        profile_meta_diff(&dhw, &em, ediff, sizeof(ediff));
        CHECK(strcmp(ediff, "≡ live") == 0, "ext diff matches identical live");
        dhw.panel_od = false;
        dhw.cpu_boost = true;
        dhw.gpu_clock_lock = 0;
        dhw.pl1 = 45;
        profile_meta_diff(&dhw, &em, ediff, sizeof(ediff));
        CHECK(strstr(ediff, "panel-od") != NULL &&
                  strstr(ediff, "cpu-boost") != NULL &&
                  strstr(ediff, "gpu-clock") != NULL &&
                  strstr(ediff, "pl") != NULL,
              "ext diff detects all 4 new fields");
        /* stale live PL (-1) must NOT produce a false PL diff */
        dhw.pl1 = -1;
        profile_meta_diff(&dhw, &em, ediff, sizeof(ediff));
        CHECK(strstr(ediff, "pl") == NULL, "stale live PL omitted from diff");

        /* export with stale PL (-1) & unlocked GPU (0) must NOT write them */
        CHECK(profile_export("stale", &dhw) == 0, "stale export");
        char spth[460], sbody[2048] = {0};
        snprintf(spth, sizeof(spth), "%s/profiles/stale.ctr", tmpx);
        CHECK(ut_read_file_all(spth, sbody, sizeof(sbody)) == 0, "stale read");
        CHECK(strstr(sbody, "pl =") == NULL &&
                  strstr(sbody, "gpu-clock =") == NULL,
              "stale PL and unlocked GPU omitted on export");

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

static void check_pl_on_honesty(void)
{
    /* "pl on" restores only what ctron applied earlier this boot: with
     * nothing saved it must refuse — with the same verdict for --dry-run
     * and the real write (both reach cmd_pl before any hardware door) */
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.pl_n = 3;
    char err[192] = "";
    CHECK(cmd_validate(&hw, "pl", "on", err, sizeof(err)) != 0 &&
              strstr(err, "nothing to restore") != NULL,
          "pl on refuses without same-boot values");
    hw.pl_saved_1 = 45;
    hw.pl_saved_2 = 55;
    hw.pl_saved_3 = 55;
    err[0] = '\0';
    CHECK(cmd_validate(&hw, "pl", "on", err, sizeof(err)) == 0,
          "pl on validates with saved values");

    /* Strict 2-vs-3 arity check: 3-limit host rejects 2 values; 2-limit host rejects 3 */
    CHECK(cmd_validate(&hw, "pl", "45,55,55", err, sizeof(err)) == 0,
          "3-limit host accepts PL1,PL2,PL3");
    CHECK(cmd_validate(&hw, "pl", "45,55", err, sizeof(err)) != 0 &&
              strstr(err, "3 limits") != NULL,
          "3-limit host rejects 2-value PL1,PL2");
    hw.pl_n = 2;
    CHECK(cmd_validate(&hw, "pl", "45,55", err, sizeof(err)) == 0,
          "2-limit host accepts PL1,PL2");
    CHECK(cmd_validate(&hw, "pl", "45,55,55", err, sizeof(err)) != 0 &&
              strstr(err, "2 limits") != NULL,
          "2-limit host rejects 3-value PL1,PL2,PL3");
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
          "2401 MHz latch detected when cpuinfo=5386 and cur_state=0");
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

/* ---- CTRON_SYSFS_ROOT mock /sys + /proc + /etc/asusd integration tests -- */

static void mock_write_str(const char *root, const char *rel, const char *val)
{
    char full[640], dir[640];
    snprintf(full, sizeof full, "%s%s", root, rel);
    snprintf(dir, sizeof dir, "%s", full);
    char *sl = strrchr(dir, '/');
    if (sl) {
        *sl = '\0';
        ut_mkdir_p(dir);
    }
    FILE *f = fopen(full, "w");
    if (f) {
        fputs(val, f);
        fclose(f);
    }
}

static void mock_write_bin(const char *root, const char *rel,
                           const void *data, size_t len)
{
    char full[640], dir[640];
    snprintf(full, sizeof full, "%s%s", root, rel);
    snprintf(dir, sizeof dir, "%s", full);
    char *sl = strrchr(dir, '/');
    if (sl) {
        *sl = '\0';
        ut_mkdir_p(dir);
    }
    FILE *f = fopen(full, "wb");
    if (f) {
        fwrite(data, 1, len, f);
        fclose(f);
    }
}

static void mock_rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                    continue;
                char child[640];
                snprintf(child, sizeof child, "%s/%s", path, de->d_name);
                mock_rm_rf(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        chmod(path, 0644);
        unlink(path);
    }
}

static void pm_put_f(unsigned char *pm, size_t off, float v)
{
    memcpy(pm + off, &v, sizeof v);
}

/* Populate a realistic 2-CCD (8t/4c/2+2 split-SMT) mock ASUS TUF A-series sysfs/procfs tree. */
static void build_mock_tuf(const char *root, bool with_armoury, bool with_smu)
{
    mock_write_str(root, "/sys/devices/virtual/dmi/id/sys_vendor",
                   "ASUSTeK COMPUTER INC.\n");
    mock_write_str(root, "/sys/devices/virtual/dmi/id/product_name",
                   "ASUS TUF Gaming A-series TUF001_TUF001\n");
    mock_write_str(root, "/proc/cpuinfo",
                   "processor\t: 0\n"
                   "vendor_id\t: AuthenticAMD\n"
                   "model name\t: AMD Ryzen Mobile Processor with Radeon Graphics\n");
    mock_write_str(root, "/proc/sys/kernel/random/boot_id",
                   "11111111-2222-3333-4444-555555555555\n");
    mock_write_str(root, "/proc/loadavg", "1.25 0.90 0.75 2/400 1234\n");
    mock_write_str(root, "/proc/meminfo",
                   "MemTotal:       32768000 kB\n"
                   "MemAvailable:   20480000 kB\n"
                   "SwapTotal:       8192000 kB\n"
                   "SwapFree:        7168000 kB\n");
    mock_write_str(root, "/proc/pressure/cpu",
                   "some avg10=2.50 avg60=1.00 avg300=0.50 total=100\n"
                   "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n");
    mock_write_str(root, "/proc/pressure/memory",
                   "some avg10=0.20 avg60=0.10 avg300=0.05 total=10\n");
    mock_write_str(root, "/proc/pressure/io",
                   "some avg10=0.40 avg60=0.20 avg300=0.10 total=20\n");
    mock_write_str(root, "/proc/diskstats",
                   " 259 0 nvme0n1 100 0 4000 50 200 0 8000 60 0 0 0\n"
                   " 259 1 nvme0n1p1 100 0 4000 50 200 0 8000 60 0 0 0\n");
    mock_write_str(root, "/proc/self/mounts",
                   "/dev/nvme0n1p2 / ext4 rw,relatime 0 0\n"
                   "tmpfs /tmp tmpfs rw 0 0\n");
    mock_write_str(root, "/proc/stat",
                   "cpu  1000 0 500 8500 0 0 0 0 0 0\n"
                   "cpu0 100 0 50 850 0 0 0 0\n"
                   "cpu1 100 0 50 850 0 0 0 0\n"
                   "cpu2 100 0 50 850 0 0 0 0\n"
                   "cpu3 100 0 50 850 0 0 0 0\n"
                   "cpu4 100 0 50 850 0 0 0 0\n"
                   "cpu5 100 0 50 850 0 0 0 0\n"
                   "cpu6 100 0 50 850 0 0 0 0\n"
                   "cpu7 100 0 50 850 0 0 0 0\n");
    mock_write_str(root, "/proc/net/wireless",
                   "Inter-| sta-|   Quality        |   Discarded packets\n"
                   " face | tus | link level noise |\n"
                   " wlan0: 0000   56.  -58.  -256        0      0\n");

    mock_write_str(root, "/sys/devices/system/cpu/present", "0-7\n");
    mock_write_str(root, "/sys/devices/system/cpu/cpufreq/boost", "1\n");
    /* 4 physical cores across 2 CCDs with split SMT:
     * CCD0: (0,4) core_id=0, (1,5) core_id=1
     * CCD1: (2,6) core_id=2, (3,7) core_id=3 */
    for (int id = 0; id < 8; id++) {
        char rel[160], sib[16], cid[16];
        int phys = id % 4;
        const char *l3 = (phys < 2) ? "0-1,4-5\n" : "2-3,6-7\n";
        snprintf(sib, sizeof sib, "%d,%d\n", phys, phys + 4);
        snprintf(cid, sizeof cid, "%d\n", phys);

        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
        mock_write_str(root, rel, "400000\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
        mock_write_str(root, rel, "5386000\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/amd_pstate_max_freq", id);
        mock_write_str(root, rel, "5386000\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
        mock_write_str(root, rel, "5386000\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
        mock_write_str(root, rel, "3600000\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_avg_freq", id);
        mock_write_str(root, rel, "4100000\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver", id);
        mock_write_str(root, rel, "amd-pstate-epp\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", id);
        mock_write_str(root, rel, "performance\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference", id);
        mock_write_str(root, rel, "performance\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/boost", id);
        mock_write_str(root, rel, "1\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
        mock_write_str(root, rel, sib);
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
        mock_write_str(root, rel, cid);
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/level", id);
        mock_write_str(root, rel, "3\n");
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", id);
        mock_write_str(root, rel, l3);
        snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/firmware_node/thermal_cooling/cur_state", id);
        mock_write_str(root, rel, "0\n");
    }

    mock_write_str(root, "/sys/firmware/acpi/platform_profile", "performance\n");
    mock_write_str(root, "/sys/class/leds/asus::kbd_backlight/brightness", "3\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/panel_od", "1\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/nv_dynamic_boost", "15\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/nv_temp_target", "82\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/ppt_pl1_spl", "5\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/ppt_pl2_sppt", "5\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/ppt_fppt", "5\n");

    if (with_armoury) {
        const char *attrs[3] = { "ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt" };
        const char *curv[3]  = { "65\n", "80\n", "95\n" };
        const char *minv[3]  = { "15\n", "35\n", "35\n" };
        const char *maxv[3]  = { "100\n", "115\n", "135\n" };
        for (int i = 0; i < 3; i++) {
            char rel[160];
            snprintf(rel, sizeof rel,
                     "/sys/class/firmware-attributes/asus-armoury/attributes/%s/current_value",
                     attrs[i]);
            mock_write_str(root, rel, curv[i]);
            snprintf(rel, sizeof rel,
                     "/sys/class/firmware-attributes/asus-armoury/attributes/%s/min_value",
                     attrs[i]);
            mock_write_str(root, rel, minv[i]);
            snprintf(rel, sizeof rel,
                     "/sys/class/firmware-attributes/asus-armoury/attributes/%s/max_value",
                     attrs[i]);
            mock_write_str(root, rel, maxv[i]);
        }
    }

    /* hwmon0: k10temp */
    mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "k10temp\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "62500\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/temp3_label", "Tccd1\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/temp3_input", "58200\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/temp4_label", "Tccd2\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/temp4_input", "54100\n");

    /* hwmon1: asus fan RPM (fan2 = 0 RPM -> honest stopped fan) */
    mock_write_str(root, "/sys/class/hwmon/hwmon1/name", "asus\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon1/fan1_input", "3200\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon1/fan2_input", "0\n");

    /* hwmon2: asus_custom_fan_curve */
    mock_write_str(root, "/sys/class/hwmon/hwmon2/name", "asus_custom_fan_curve\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon2/pwm1_enable", "1\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon2/pwm2_enable", "2\n");
    const int ct[8] = { 37, 50, 60, 68, 75, 82, 90, 98 };
    const int cp[8] = { 40, 70, 100, 130, 165, 200, 235, 255 };
    const int gt[8] = { 45, 55, 62, 68, 74, 80, 86, 95 };
    const int gp[8] = { 0,  60, 95, 130, 165, 205, 235, 255 };
    for (int i = 0; i < 8; i++) {
        char rel[128], val[16];
        snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon2/pwm1_auto_point%d_temp", i + 1);
        snprintf(val, sizeof val, "%d\n", ct[i]);
        mock_write_str(root, rel, val);
        snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon2/pwm1_auto_point%d_pwm", i + 1);
        snprintf(val, sizeof val, "%d\n", cp[i]);
        mock_write_str(root, rel, val);
        snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon2/pwm2_auto_point%d_temp", i + 1);
        snprintf(val, sizeof val, "%d\n", gt[i]);
        mock_write_str(root, rel, val);
        snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon2/pwm2_auto_point%d_pwm", i + 1);
        snprintf(val, sizeof val, "%d\n", gp[i]);
        mock_write_str(root, rel, val);
    }

    /* hwmon3: amdgpu + DRM device */
    mock_write_str(root, "/sys/class/hwmon/hwmon3/name", "amdgpu\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon3/temp1_input", "52000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon3/freq1_input", "600000000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon3/power1_input", "24500000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon3/in0_input", "780\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon3/in1_input", "950\n");
    mock_write_str(root, "/sys/class/drm/card1/device/gpu_busy_percent", "18\n");
    mock_write_str(root, "/sys/class/drm/card1/device/vcn_busy_percent", "25\n");
    mock_write_str(root, "/sys/class/drm/card1/device/pp_dpm_sclk",
                   "0: 400Mhz\n1: 600Mhz *\n2: 2200Mhz\n");
    mock_write_str(root, "/sys/class/drm/card1/device/pp_dpm_mclk",
                   "0: 1000Mhz\n1: 2600Mhz *\n");
    mock_write_str(root, "/sys/class/drm/card1/device/pp_dpm_socclk",
                   "0: 400Mhz\n1: 1200Mhz *\n");
    mock_write_str(root, "/sys/class/drm/card1/device/pp_dpm_vclk",
                   "0: 400Mhz\n1: 1200Mhz *\n");
    mock_write_str(root, "/sys/class/drm/card1/device/pp_dpm_dclk",
                   "0: 300Mhz\n1: 1028Mhz\n");
    mock_write_str(root, "/sys/class/drm/card1/device/mem_info_vram_used", "310378496\n");
    mock_write_str(root, "/sys/class/drm/card1/device/mem_info_vram_total", "536870912\n");
    mock_write_str(root, "/sys/class/drm/card1/device/mem_info_gtt_used", "1320157184\n");
    mock_write_str(root, "/sys/class/drm/card1/device/mem_info_gtt_total", "16402460672\n");
    mock_write_str(root, "/sys/class/drm/card1/device/power_dpm_force_performance_level", "auto\n");
    mock_write_str(root, "/sys/class/drm/card1/device/power_state", "D0\n");
    mock_write_str(root, "/sys/class/drm/card1/device/vbios_version", "102-MOCK-001\n");

    /* hwmon4: spd5118 RAM */
    mock_write_str(root, "/sys/class/hwmon/hwmon4/name", "spd5118\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon4/temp1_input", "41000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon4/temp1_max", "85000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon4/temp1_crit", "95000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon4/temp1_max_alarm", "0\n");

    /* hwmon5: nvme + drive model / namespace / scheduler */
    mock_write_str(root, "/sys/class/hwmon/hwmon5/name", "nvme\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/temp1_input", "45500\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/temp1_max", "84850\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/temp1_crit", "84850\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/temp2_input", "49000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/temp3_input", "47000\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/device/model", "Mock NVMe SSD 1TB   \n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/device/nvme0n1/size", "1953525168\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon5/device/nvme0n1/queue/scheduler",
                   "none mq-deadline [kyber] bfq\n");

    /* hwmon6: acpitz */
    mock_write_str(root, "/sys/class/hwmon/hwmon6/name", "acpitz\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon6/temp1_input", "58000\n");

    /* zram0 */
    mock_write_str(root, "/sys/block/zram0/disksize", "8589934592\n");
    mock_write_str(root, "/sys/block/zram0/mm_stat", "4194304 1048576 2097152 0 4194304\n");
    mock_write_str(root, "/sys/block/zram0/comp_algorithm", "lzo [zstd] lz4\n");

    /* power_supply: BAT0, ADP0, ucsi0 (online 65W), ucsi1 (offline 5V/3A phantom guard) */
    mock_write_str(root, "/sys/class/power_supply/BAT0/type", "Battery\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/capacity", "75\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/status", "Discharging\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/power_now", "18500000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/voltage_now", "15400000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/voltage_min_design", "15400000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/current_now", "1200000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/charge_now", "3600000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/charge_full", "4800000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/charge_full_design", "5000000\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/charge_control_end_threshold", "80\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/cycle_count", "42\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/technology", "Li-ion\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/model_name", "MOCK-BAT\n");

    mock_write_str(root, "/sys/class/power_supply/ADP0/type", "Mains\n");
    mock_write_str(root, "/sys/class/power_supply/ADP0/online", "0\n");

    mock_write_str(root, "/sys/class/power_supply/ucsi0/type", "USB\n");
    mock_write_str(root, "/sys/class/power_supply/ucsi0/online", "1\n");
    mock_write_str(root, "/sys/class/power_supply/ucsi0/voltage_now", "20000000\n");
    mock_write_str(root, "/sys/class/power_supply/ucsi0/current_now", "3250000\n");

    mock_write_str(root, "/sys/class/power_supply/ucsi1/type", "USB\n");
    mock_write_str(root, "/sys/class/power_supply/ucsi1/online", "0\n");
    mock_write_str(root, "/sys/class/power_supply/ucsi1/voltage_now", "5000000\n");
    mock_write_str(root, "/sys/class/power_supply/ucsi1/current_now", "3000000\n");

    /* net: wlan0 + lo (lo must be excluded) */
    mock_write_str(root, "/sys/class/net/wlan0/statistics/rx_bytes", "10485760\n");
    mock_write_str(root, "/sys/class/net/wlan0/statistics/tx_bytes", "2097152\n");
    mock_write_str(root, "/sys/class/net/wlan0/statistics/rx_errors", "1\n");
    mock_write_str(root, "/sys/class/net/wlan0/statistics/tx_errors", "0\n");
    mock_write_str(root, "/sys/class/net/wlan0/statistics/rx_dropped", "7\n");
    mock_write_str(root, "/sys/class/net/wlan0/statistics/tx_dropped", "2\n");
    mock_write_str(root, "/sys/class/net/wlan0/mtu", "1500\n");
    mock_write_str(root, "/sys/class/net/wlan0/operstate", "up\n");
    mock_write_str(root, "/sys/class/net/lo/statistics/rx_bytes", "99999999\n");
    mock_write_str(root, "/sys/class/net/lo/statistics/tx_bytes", "99999999\n");
    mock_write_str(root, "/sys/class/net/lo/operstate", "unknown\n");

    /* /etc/asusd fallbacks */
    mock_write_str(root, "/etc/asusd/asusd.ron",
                   "(\n"
                   "    charge_control_end_threshold: 80,\n"
                   "    change_platform_profile_on_ac: true,\n"
                   "    platform_profile_on_ac: Performance,\n"
                   "    change_platform_profile_on_battery: true,\n"
                   "    platform_profile_on_battery: Quiet,\n"
                   ")\n");
    mock_write_str(root, "/etc/asusd/aura_tuf.ron",
                   "(\n"
                   "    current_mode: Static,\n"
                   "    builtins: {\n"
                   "        Static: (\n"
                   "            colour1: ( r: 0, g: 229, b: 255, ),\n"
                   "        ),\n"
                   "    },\n"
                   ")\n");

    if (with_smu) {
        mock_write_str(root, "/sys/kernel/ryzen_smu_drv/codename", "20\n");
        mock_write_str(root, "/sys/kernel/ryzen_smu_drv/mp1_if_version", "2\n");
        uint32_t ver = 0x00540208u;
        uint32_t ok_rsp = 0x01u;
        unsigned char args[24] = {0};
        mock_write_bin(root, "/sys/kernel/ryzen_smu_drv/pm_table_version",
                       &ver, sizeof ver);
        mock_write_bin(root, "/sys/kernel/ryzen_smu_drv/smu_args",
                       args, sizeof args);
        mock_write_bin(root, "/sys/kernel/ryzen_smu_drv/mp1_smu_cmd",
                       &ok_rsp, sizeof ok_rsp);

        unsigned char pm[0x8d0];
        memset(pm, 0, sizeof pm);
        pm_put_f(pm, 0x000u, 60.0f);   /* SPL */
        pm_put_f(pm, 0x008u, 80.0f);   /* FPPT */
        pm_put_f(pm, 0x010u, 75.0f);   /* SPPT */
        pm_put_f(pm, 0x028u, 85.0f);   /* Tctl limit */
        pm_put_f(pm, 0x050u, 28.5f);   /* VDDCR_VDD W */
        pm_put_f(pm, 0x054u, 9.2f);    /* VDDCR_SOC W */
        pm_put_f(pm, 0x058u, 3.1f);    /* VDDCR_MISC W */
        pm_put_f(pm, 0x05cu, 1.2f);    /* VDDIO_MEM W */
        pm_put_f(pm, 0x068u, 42.0f);   /* SOCKET_POWER W */
        pm_put_f(pm, 0x0bcu, 1.180f);  /* VDDCR_VDD V */
        pm_put_f(pm, 0x0d0u, 1.050f);  /* VDDCR_SOC V */
        for (int c = 0; c < 4; c++) {
            pm_put_f(pm, 0x4a8u + (size_t)c * 4u, 6.0f + (float)c);
            pm_put_f(pm, 0x4e8u + (size_t)c * 4u, 1.150f + 0.010f * (float)c);
            pm_put_f(pm, 0x528u + (size_t)c * 4u, 55.0f + (float)c * 2.0f);
        }
        mock_write_bin(root, "/sys/kernel/ryzen_smu_drv/pm_table",
                       pm, sizeof pm);
    }
}

static void check_mock_sysfs_read_and_renumber(void)
{
    char tmpl[] = "/tmp/ctron-mock-rd-XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL, "mock_rd: mkdtemp");
    if (!root)
        return;

    build_mock_tuf(root, false, true);
    setenv("CTRON_SYSFS_ROOT", root, 1);

    CHECK(ut_sys_root() != NULL && strcmp(ut_sys_root(), root) == 0,
          "mock_rd: ut_sys_root active");
    CHECK(ut_sudo_fallback_allowed() == 0,
          "mock_rd: sudo fallback hard-disabled under CTRON_SYSFS_ROOT");

    hw_state_t hw;
    hw_init(&hw);
    hw_refresh_live(&hw);

    CHECK(hw.is_asus && strcmp(hw.model, "ASUS TUF Gaming A-series TUF001") == 0,
          "mock_rd: DMI vendor + sanitized model");
    CHECK(strstr(hw.cpu, "Ryzen Mobile Processor") != NULL, "mock_rd: /proc/cpuinfo");
    CHECK(!hw.has_asusctl && !hw.has_nvidia_smi && hw.has_kbd_led && hw.has_fan_curve,
          "mock_rd: host daemons disabled, mock sysfs capabilities detected");
    CHECK(hw.cpu_vendor == HW_CPU_AMD && hw.cpu_temp_src == HW_TEMP_K10TEMP,
          "mock_rd: AuthenticAMD + k10temp detected");
    CHECK(hw.pl_mode == HW_PL_RYZEN_SMU && hw.pl_limits_live && hw.pl_n == 3,
          "mock_rd: ryzen_smu PL mode resolved");
    CHECK(hw.pl1 == 60 && hw.pl2 == 75 && hw.pl3 == 80 &&
          hw.cpu_temp_lim == 85,
          "mock_rd: live ryzen_smu PL1/2/3 + Tctl limits");
    CHECK(hw.cpu_pkg_mw == 42000 && hw.cpu_cores_mw == 28500 &&
          hw.cpu_core_sum_mw == 30000 &&
          hw.cpu_soc_mw == 9200 && hw.cpu_misc_mw == 3100 &&
          hw.cpu_iod_mw == 13500 &&
          hw.cpu_vdd_mv == 1180 && hw.cpu_soc_mv == 1050,
          "mock_rd: ryzen_smu power & voltage rails");
    CHECK(hw.cpu_n == 8 && hw.core_n == 4 && hw.grp_n == 2 && !hw.topo_odd,
          "mock_rd: 2-CCD 4c/8t topology");
    {
        char fp[64];
        hw_topology_fingerprint(&hw, fp, sizeof fp);
        CHECK(strcmp(fp, "8t/4c/2+2") == 0, "mock_rd: topology fingerprint 8t/4c/2+2");
    }
    CHECK(hw.has_core_temp && hw.core_temp_mc[0] == 55000 &&
          hw.core_temp_mc[3] == 61000 && hw.has_core_pwr &&
          hw.core_pwr_mw[0] == 6000 && hw.has_core_volt &&
          hw.core_volt_mv[0] == 1150,
          "mock_rd: ryzen_smu per-core temp/power/volt");
    CHECK(hw.cpu_temp == 62 && hw.cpu_temp_mc == 62500 &&
          hw.cpu_temp_ccd1 == 58 && hw.cpu_temp_ccd1_mc == 58200 &&
          hw.cpu_temp_ccd2 == 54 && hw.cpu_temp_ccd2_mc == 54100,
          "mock_rd: k10temp Tctl + Tccd1/Tccd2");
    CHECK(hw.has_fan_rpm && hw.rpm_cpu == 3200 && hw.rpm_gpu == 0,
          "mock_rd: fan RPM including honest 0 RPM");
    CHECK(hw.fan_cpu_on && !hw.fan_gpu_on && hw.fan_cpu.temp_c[0] == 37,
          "mock_rd: custom fan curve + enable flags");
    CHECK(hw.igpu_temp == 52 && hw.igpu_mhz == 600 && hw.igpu_mw == 24500 &&
          hw.igpu_vddgfx_mv == 780 && hw.igpu_vddnb_mv == 950 &&
          hw.igpu_busy == 18 && hw.igpu_vcn_busy == 25 &&
          hw.igpu_dpm == 1 && hw.igpu_dpm_n == 3 && hw.igpu_dpm_mhz == 600 &&
          hw.igpu_mclk_mhz == 2600 && hw.igpu_socclk_mhz == 1200 &&
          hw.igpu_vclk_mhz == 1200 && hw.igpu_dclk_mhz == -1 &&
          hw.igpu_vram_used_mb == 296 && hw.igpu_vram_total_mb == 512 &&
          hw.igpu_gtt_used_mb == 1259 && hw.igpu_gtt_total_mb == 15642 &&
          strcmp(hw.igpu_dpm_level, "auto") == 0 &&
          strcmp(hw.igpu_pwr_state, "D0") == 0 &&
          strcmp(hw.igpu_vbios, "102-MOCK-001") == 0,
          "mock_rd: amdgpu hwmon + DRM busy/VCN/VRAM/GTT/clocks/DPM");
    CHECK(hw_apu_ppt_mw(&hw) == 42000,
          "mock_rd: APU PPT prefers ryzen_smu SOCKET_POWER over amdgpu power1_input");
    CHECK(hw.ram_temp_n == 1 && hw.ram_temp[0] == 41 &&
          hw.ram_thresh_max == 85 && hw.ram_thresh_crit == 95 && hw.ram_alarm == 0,
          "mock_rd: spd5118 RAM sensors");
    CHECK(hw.nvme_temp_n == 1 && hw.nvme_temp[0] == 45 &&
          hw.nvme_temp_mc[0] == 45500 && hw.nvme_sensor_max[0] == 49 &&
          hw.nvme_s1[0] == 49 && hw.nvme_s2[0] == 47 &&
          hw.nvme_max_c[0] == 85 && hw.nvme_size_gb[0] == 931 &&
          strcmp(hw.nvme_model[0], "Mock NVMe SSD 1TB") == 0 &&
          strcmp(hw.nvme_sched[0], "kyber") == 0,
          "mock_rd: NVMe temps, model, size, scheduler");
    CHECK(hw.acpi_temp_mc == 58000, "mock_rd: acpitz thermal zone");
    CHECK(hw.zram_total_mb == 8192 && hw.zram_orig_mb == 4 &&
          hw.zram_compr_mb == 1 && strcmp(hw.zram_algo, "zstd") == 0,
          "mock_rd: zram0 capacity, mm_stat, algorithm");
    CHECK(hw.bat_pct == 75 && !hw.ac_online && hw.bat_mw_known &&
          hw.bat_mw == 18500 && hw.bat_health == 96 && hw.bat_limit == 80 &&
          hw.bat_v_mv == 15400 && hw.bat_a_ma == 1200 &&
          hw.bat_now_mwh == 55440 && hw.bat_full_mwh == 73920 &&
          hw.bat_design_mwh == 77000 && hw.bat_cycles == 42 &&
          strcmp(hw.bat_tech, "Li-ion") == 0 &&
          strcmp(hw.bat_model, "MOCK-BAT") == 0,
          "mock_rd: battery power, Wh energy, health, cycles, identity");
    CHECK(hw.pd_n == 2 && hw.pd_in_mw == 65000,
          "mock_rd: USB-C PD 65 W online only (offline ucsi1 5V/3A excluded)");
    CHECK(hw.net_n == 1 && strcmp(hw.net_if[0], "wlan0") == 0 &&
          hw.net_up[0] && hw.net_is_wifi[0] && hw.net_mtu[0] == 1500 &&
          hw.net_rx_err[0] == 1 && hw.net_rx_drop[0] == 7 &&
          hw.net_tx_drop[0] == 2 &&
          hw.net_rx_tot == 10485760 && hw.net_tx_tot == 2097152 &&
          hw.wifi_link_pct == 80 && hw.wifi_level_dbm == -58,
          "mock_rd: network stats, MTU, err/drop + wifi link/dBm (lo excluded)");
    CHECK(hw.mem_total_mb == 32000 && hw.mem_used_mb == 12000 &&
          hw.swap_total_mb == 8000 && hw.swap_used_mb == 1000 &&
          hw.disk_rd_sectors == 4000 && hw.disk_wr_sectors == 8000,
          "mock_rd: meminfo + diskstats");
    CHECK(hw.load1 > 1.2 && hw.load1 < 1.3 && hw.psi_cpu > 2.4 && hw.psi_cpu < 2.6,
          "mock_rd: loadavg + PSI");
    CHECK(hw.asusd_ac == HW_PERFORMANCE && hw.asusd_bat == HW_QUIET &&
          hw_asusd_enforced(&hw) == HW_QUIET,
          "mock_rd: asusd.ron fallback");
    CHECK(hw.has_aura && hw.aura_mode == HW_AURA_MODE_STATIC &&
          hw.aura_rgb == 0x00e5ff,
          "mock_rd: aura_tuf.ron fallback");
    CHECK(hw.core_util[0] == -1 && hw.busiest_util == -1 &&
          hw.core_mhz[0] == 4100,
          "mock_rd: first poll primes /proc/stat (-1 util) and reads core MHz");

    /* Tick 2: advance /proc/stat jiffies -> cpu0 +50 busy / +100 total = 50% */
    mock_write_str(root, "/proc/stat",
                   "cpu  1200 0 500 8800 0 0 0 0 0 0\n"
                   "cpu0 150 0 50 900 0 0 0 0\n"
                   "cpu1 110 0 50 940 0 0 0 0\n"
                   "cpu2 120 0 50 930 0 0 0 0\n"
                   "cpu3 100 0 50 950 0 0 0 0\n"
                   "cpu4 125 0 50 925 0 0 0 0\n"
                   "cpu5 110 0 50 940 0 0 0 0\n"
                   "cpu6 100 0 50 950 0 0 0 0\n"
                   "cpu7 100 0 50 950 0 0 0 0\n");
    hw_refresh_fast(&hw);
    CHECK(hw.core_util[0] == 50 && hw.core_util[1] == 10 &&
          hw.core_util[2] == 20 && hw.core_util[3] == 0 &&
          hw.busiest_util == 50,
          "mock_rd: second poll computes exact SMT-merged per-core util %");

    /* Simulate suspend/resume hwmon renumbering: move k10temp hwmon0 -> hwmon9 */
    {
        char oldp[640], newp[640];
        snprintf(oldp, sizeof oldp, "%s/sys/class/hwmon/hwmon0", root);
        snprintf(newp, sizeof newp, "%s/sys/class/hwmon/hwmon9", root);
        CHECK(rename(oldp, newp) == 0, "mock_rd: rename hwmon0 -> hwmon9");
        mock_write_str(root, "/sys/class/hwmon/hwmon9/temp1_input", "71000\n");
        mock_write_str(root, "/sys/class/hwmon/hwmon9/temp3_input", "66500\n");
        mock_write_str(root, "/sys/class/hwmon/hwmon9/temp4_input", "61200\n");

        /* First refresh drops stale hwmon0 and read_telem_extras immediately
         * re-probes hwmon9 + Tccd channels; second refresh reads new Tctl. */
        hw_refresh_fast(&hw);
        CHECK(strcmp(hw.paths.cpu_temp, "/sys/class/hwmon/hwmon9") == 0 &&
              strcmp(hw.paths.battery, "/sys/class/power_supply/BAT0") == 0 &&
              strcmp(hw.paths.amdgpu_dev, "/sys/class/drm/card1/device/") == 0 &&
              hw.cpu_temp_ccd1_mc == 66500 && hw.cpu_temp_ccd2_mc == 61200,
              "mock_rd: stale hwmon0 drops and re-probes canonical hwmon9 + Tccd");
        hw_refresh_fast(&hw);
        CHECK(hw.cpu_temp == 71,
              "mock_rd: Tctl reads from renumbered hwmon9");
    }

    unsetenv("CTRON_SYSFS_ROOT");
    mock_rm_rf(root);
}

static void check_sys_path_edges(void)
{
    char buf[640];

    /* CTRON_SYSFS_ROOT="/" or "///" must never produce POSIX "//sys/..." */
    setenv("CTRON_SYSFS_ROOT", "/", 1);
    CHECK(ut_sys_path("/sys/a", buf, sizeof buf) != NULL &&
          strcmp(buf, "/sys/a") == 0,
          "sys_path: root='/' yields '/sys/a' (no double slash)");
    CHECK(ut_sys_path("/proc/stat", buf, sizeof buf) != NULL &&
          strcmp(buf, "/proc/stat") == 0,
          "sys_path: root='/' yields '/proc/stat'");
    CHECK(strcmp(ut_sys_unroot("/sys/a"), "/sys/a") == 0,
          "sys_unroot: root='/' leaves '/sys/a' intact");

    setenv("CTRON_SYSFS_ROOT", "///", 1);
    CHECK(ut_sys_path("/etc/asusd/asusd.ron", buf, sizeof buf) != NULL &&
          strcmp(buf, "/etc/asusd/asusd.ron") == 0,
          "sys_path: root='///' yields '/etc/asusd/asusd.ron'");
    CHECK(ut_sys_path("/run/thermald/thermald.pid", buf, sizeof buf) != NULL &&
          strcmp(buf, "/run/thermald/thermald.pid") == 0,
          "sys_path: root='///' yields '/run/thermald/thermald.pid'");

    /* Trailing slash normalisation & sibling-prefix safety on ut_sys_unroot */
    setenv("CTRON_SYSFS_ROOT", "/tmp/ctron_m///", 1);
    CHECK(ut_sys_path("/sys/class/hwmon/hwmon0", buf, sizeof buf) != NULL &&
          strcmp(buf, "/tmp/ctron_m/sys/class/hwmon/hwmon0") == 0,
          "sys_path: strips trailing slashes from root");
    CHECK(ut_sys_path("/run/thermald/thermald.pid", buf, sizeof buf) != NULL &&
          strcmp(buf, "/tmp/ctron_m/run/thermald/thermald.pid") == 0 &&
          strcmp(ut_sys_unroot(buf), "/run/thermald/thermald.pid") == 0,
          "sys_path/unroot: /run/thermald/ round-trips cleanly");
    CHECK(strcmp(ut_sys_unroot("/tmp/ctron_m/sys/class/hwmon/hwmon0"),
                 "/sys/class/hwmon/hwmon0") == 0,
          "sys_unroot: strips root prefix back to canonical /sys/...");
    CHECK(strcmp(ut_sys_unroot("/tmp/ctron_m_other/sys/class/hwmon/hwmon0"),
                 "/tmp/ctron_m_other/sys/class/hwmon/hwmon0") == 0,
          "sys_unroot: sibling prefix is not stripped");
    CHECK(strcmp(ut_sys_unroot("/tmp/ctron_m/tmp/other"),
                 "/tmp/ctron_m/tmp/other") == 0,
          "sys_unroot: non-sysfs subtree is not stripped");

    /* Deep (>260-char) CTRON_SYSFS_ROOT: canonical hw->paths must avoid
     * 256-byte truncation across hwmon, power_supply, DRM, PD and net. */
    char base_tmpl[] = "/tmp/ctron-deep-XXXXXX";
    char *base = mkdtemp(base_tmpl);
    CHECK(base != NULL, "sys_deep: mkdtemp");
    if (base) {
        char deep[360];
        snprintf(deep, sizeof deep,
                 "%s/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                 "/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
                 "/cccccccccccccccccccccccccccccccccccccccccccccccccccc"
                 "/dddddddddddddddddddddddddddddddddddddddddddddddddddd"
                 "/eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee",
                 base);
        CHECK(strlen(deep) > 270, "sys_deep: mock root exceeds 256 bytes");
        ut_mkdir_p(deep);
        build_mock_tuf(deep, false, true);
        setenv("CTRON_SYSFS_ROOT", deep, 1);

        hw_state_t hw;
        hw_init(&hw);
        hw_refresh_fast(&hw);
        hw_refresh_live(&hw);
        CHECK(hw.cpu_temp == 62 && hw.cpu_temp_ccd1 == 58 &&
              hw.bat_pct == 75 && hw.bat_health == 96 &&
              hw.igpu_temp == 52 && hw.igpu_busy == 18 &&
              hw.pd_n == 2 && hw.pd_in_mw == 65000 &&
              hw.net_n == 1 && strcmp(hw.net_if[0], "wlan0") == 0,
              "sys_deep: >270-byte CTRON_SYSFS_ROOT reads all sensors cleanly");
        CHECK(strcmp(hw.paths.cpu_temp, "/sys/class/hwmon/hwmon0") == 0 &&
              strcmp(hw.paths.battery, "/sys/class/power_supply/BAT0") == 0 &&
              strcmp(hw.paths.amdgpu_dev, "/sys/class/drm/card1/device/") == 0,
              "sys_deep: cached paths stay canonical /sys/...");

        /* Tiny output buffer fails closed instead of truncating */
        char tiny[8] = "dirty";
        CHECK(hw_hwmon_path("k10temp", tiny, sizeof tiny) != 0 &&
              tiny[0] == '\0',
              "sys_deep: hw_hwmon_path fails closed on tiny buffer");

        unsetenv("CTRON_SYSFS_ROOT");
        mock_rm_rf(base);
    } else {
        unsetenv("CTRON_SYSFS_ROOT");
    }
}

static void check_mock_sysfs_control_and_cmds(void)
{
    char tmpl[] = "/tmp/ctron-mock-wr-XXXXXX";
    char cfg_tmpl[] = "/tmp/ctron-mock-cfg-XXXXXX";
    char *root = mkdtemp(tmpl);
    char *cfg = mkdtemp(cfg_tmpl);
    CHECK(root != NULL && cfg != NULL, "mock_wr: mkdtemp");
    if (!root || !cfg) {
        if (root) mock_rm_rf(root);
        if (cfg) mock_rm_rf(cfg);
        return;
    }

    const char *old_cfg = getenv("CTRON_CONFIG");
    char saved_cfg[512] = {0};
    if (old_cfg)
        snprintf(saved_cfg, sizeof saved_cfg, "%s", old_cfg);

    build_mock_tuf(root, true, false);
    /* Remove the asusd RON files for the pure-sysfs write/round-trip test so
     * exported snapshots contain only sysfs-writable fields (asusctl is
     * intentionally disabled under CTRON_SYSFS_ROOT). */
    {
        char rp[640];
        snprintf(rp, sizeof rp, "%s/etc/asusd/asusd.ron", root);
        unlink(rp);
        snprintf(rp, sizeof rp, "%s/etc/asusd/aura_tuf.ron", root);
        unlink(rp);
    }
    setenv("CTRON_SYSFS_ROOT", root, 1);
    setenv("CTRON_CONFIG", cfg, 1);

    hw_state_t hw;
    hw_init(&hw);
    hw_refresh_live(&hw);
    CHECK(hw.pl_mode == HW_PL_ARMOURY && hw.pl_n == 3 && hw.pl_limits_live,
          "mock_wr: armoury 3-limit PL mode detected with live read-back");

    /* AMD armoury + ryzen_smu MP1 coexistence: ctrl_has_ryzen_smu_tctl must
     * still detect ryzen_smu even when PL uses asus-armoury! */
    mock_write_str(root, "/sys/kernel/ryzen_smu_drv/codename", "20\n");
    mock_write_str(root, "/sys/kernel/ryzen_smu_drv/mp1_if_version", "2\n");
    mock_write_str(root, "/sys/kernel/ryzen_smu_drv/mp1_smu_cmd", "\x00\x00\x00\x00");
    mock_write_str(root, "/sys/kernel/ryzen_smu_drv/smu_args", "\x00\x00\x00\x00");
    hw.smu_codename = 20;
    hw.smu_mp1_ver = 2;
    CHECK(ctrl_has_ryzen_smu_tctl(&hw),
          "mock_wr: ctrl_has_ryzen_smu_tctl true when armoury + ryzen_smu coexist");

    /* 1. Direct control.c write + read-back chain across all sysfs domains */
    char buf[128] = {0};
    CHECK(ctrl_set_profile(&hw, HW_QUIET) == 0 && hw.profile == HW_QUIET,
          "mock_wr: ctrl_set_profile quiet");
    CHECK(ut_read_file("/sys/firmware/acpi/platform_profile", buf, sizeof buf) == 0 &&
          strcmp(buf, "quiet") == 0,
          "mock_wr: platform_profile file updated");

    /* EPP unlock: scaling_governor starts as "performance" under amd-pstate-epp */
    CHECK(ctrl_set_epp(&hw, HW_EPP_BAL_PERF) == 0 && hw.epp == HW_EPP_BAL_PERF,
          "mock_wr: ctrl_set_epp unlocks governor + writes balance_performance");
    CHECK(ut_read_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor",
                       buf, sizeof buf) == 0 &&
          strcmp(buf, "powersave") == 0,
          "mock_wr: scaling_governor switched to powersave");
    CHECK(ut_read_file("/sys/devices/system/cpu/cpu7/cpufreq/energy_performance_preference",
                       buf, sizeof buf) == 0 &&
          strcmp(buf, "balance_performance") == 0,
          "mock_wr: EPP written across all present CPUs");

    /* CPU boost off -> on (global + per-CPU sync) */
    CHECK(ctrl_set_cpu_boost(&hw, false) == 0 && !hw.cpu_boost,
          "mock_wr: ctrl_set_cpu_boost off");
    CHECK(ut_read_int("/sys/devices/system/cpu/cpufreq/boost") == 0 &&
          ut_read_int("/sys/devices/system/cpu/cpu3/cpufreq/boost") == 0,
          "mock_wr: global + per-CPU boost cleared");
    CHECK(ctrl_set_cpu_boost(&hw, true) == 0 && hw.cpu_boost,
          "mock_wr: ctrl_set_cpu_boost on");
    CHECK(ut_read_int("/sys/devices/system/cpu/cpufreq/boost") == 1 &&
          ut_read_int("/sys/devices/system/cpu/cpu3/cpufreq/boost") == 1,
          "mock_wr: global + per-CPU boost restored");

    /* Batched CPU ceilings: global 4500, CCD 1 = 3200, core 2 (+SMT sibling 6) = 4200 */
    CHECK(ctrl_set_cpu_max_mhz(&hw, 4500) == 0 && hw.cpu_mhz_limit == 4500,
          "mock_wr: ctrl_set_cpu_max_mhz 4500");
    {
        int ids[8], mhzs[8];
        for (int i = 0; i < 8; i++) {
            ids[i] = i;
            int phys = i % 4;
            mhzs[i] = (phys < 2) ? 4500 : (phys == 2 ? 4200 : 3200);
        }
        CHECK(ctrl_apply_cpu_ceilings(&hw, ids, mhzs, 8, false) == 0,
              "mock_wr: ctrl_apply_cpu_ceilings mixed CCD + core");
        CHECK(ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 4500000 &&
              ut_read_int("/sys/devices/system/cpu/cpu2/cpufreq/scaling_max_freq") == 4200000 &&
              ut_read_int("/sys/devices/system/cpu/cpu6/cpufreq/scaling_max_freq") == 4200000 &&
              ut_read_int("/sys/devices/system/cpu/cpu3/cpufreq/scaling_max_freq") == 3200000 &&
              ut_read_int("/sys/devices/system/cpu/cpu7/cpufreq/scaling_max_freq") == 3200000,
              "mock_wr: exact per-thread scaling_max_freq files written");
    }

    /* Battery limit, panel OD, keyboard backlight */
    CHECK(ctrl_set_battery_limit(&hw, 70) == 0 &&
          ut_read_int("/sys/class/power_supply/BAT0/charge_control_end_threshold") == 70,
          "mock_wr: ctrl_set_battery_limit 70");
    CHECK(ctrl_set_panel_od(&hw, false) == 0 &&
          ut_read_int("/sys/devices/platform/asus-nb-wmi/panel_od") == 0,
          "mock_wr: ctrl_set_panel_od off");
    CHECK(ctrl_set_kbd(&hw, HW_KBD_MED) == 0 &&
          ut_read_int("/sys/class/leds/asus::kbd_backlight/brightness") == 2,
          "mock_wr: ctrl_set_kbd med");

    /* PL write + off via asus-armoury */
    CHECK(ctrl_set_pl(&hw, 50, 65, 80) == 0 &&
          ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value") == 50 &&
          ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value") == 65 &&
          ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl3_fppt/current_value") == 80,
          "mock_wr: ctrl_set_pl via asus-armoury");
    CHECK(ctrl_pl_off(&hw) == 0 && hw.pl_off &&
          ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value") == 100 &&
          ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value") == 115 &&
          ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl3_fppt/current_value") == 135,
          "mock_wr: ctrl_pl_off writes BIOS maxima");

    /* Fan curve write + read-back verification */
    fan_from_csv(&hw.fan_cpu, "35,45,55,65,75,82,90,98", "30,60,90,125,160,195,230,255");
    fan_from_csv(&hw.fan_gpu, "42,52,62,70,76,82,88,96", "40,70,105,140,175,210,235,255");
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = true;
    hw.fan_staged = true;
    CHECK(ctrl_fan_write(&hw) == 0 && !hw.fan_staged,
          "mock_wr: ctrl_fan_write direct sysfs + read-back verified");
    CHECK(ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 1 &&
          ut_read_int("/sys/class/hwmon/hwmon2/pwm2_enable") == 1 &&
          ut_read_int("/sys/class/hwmon/hwmon2/pwm1_auto_point1_temp") == 35 &&
          ut_read_int("/sys/class/hwmon/hwmon2/pwm2_auto_point8_pwm") == 255,
          "mock_wr: hwmon fan curve points and enables match");

    /* 2. cmds.c + mode_apply + snapshot export -> mutate -> diff -> import round-trip */
    char err[128] = {0};
    CHECK(cmd_run(&hw, "freq", "core 2 4000", err, sizeof err) == 0 &&
          ut_read_int("/sys/devices/system/cpu/cpu2/cpufreq/scaling_max_freq") == 4000000 &&
          ut_read_int("/sys/devices/system/cpu/cpu6/cpufreq/scaling_max_freq") == 4000000,
          "mock_wr: cmd_run freq core expands SMT sibling");
    CHECK(cmd_run(&hw, "freq", "group ccd0 3600", err, sizeof err) == 0 &&
          ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 3600000 &&
          ut_read_int("/sys/devices/system/cpu/cpu5/cpufreq/scaling_max_freq") == 3600000,
          "mock_wr: cmd_run freq group ccd0 writes whole CCD");

    hw_refresh_live(&hw);
    CHECK(profile_export("baseline", &hw) == 0, "mock_wr: snapshot export baseline");

    /* Mutate hardware with mode_apply */
    CHECK(mode_apply(&hw, "profile balanced, epp power, battery 90, panel-od on, kbd low, freq 2800",
                     err, sizeof err) == 0,
          "mock_wr: mode_apply mutates mock hardware");
    hw_refresh_live(&hw);
    {
        profile_meta_t m;
        CHECK(profile_meta_parse("baseline", &m) == 0, "mock_wr: load baseline meta");
        CHECK(profile_meta_diff_count(&hw, &m) >= 5,
              "mock_wr: diff detects mutated mock hardware");
    }

    /* Restore via profile_import and verify diff returns to 0 */
    CHECK(profile_import("baseline", &hw, err, sizeof err) == 0,
          "mock_wr: profile_import restores mock hardware");
    hw_refresh_live(&hw);
    {
        profile_meta_t m;
        CHECK(profile_meta_parse("baseline", &m) == 0, "mock_wr: reload baseline meta");
        CHECK(profile_meta_diff_count(&hw, &m) == 0,
              "mock_wr: post-import diff == 0");
    }

    /* 3. Security negative test: unwritable mock sysfs fails without sudo */
    {
        char pp[640];
        snprintf(pp, sizeof pp, "%s/sys/firmware/acpi/platform_profile", root);
        chmod(pp, 0444);
        ut_priv_denied_clear();
        CHECK(ctrl_set_profile(&hw, HW_PERFORMANCE) != 0 && ut_priv_denied(),
              "mock_wr: read-only mock sysfs marks priv_denied without sudo");
        chmod(pp, 0644);
    }

    unsetenv("CTRON_SYSFS_ROOT");
    if (old_cfg)
        setenv("CTRON_CONFIG", saved_cfg, 1);
    else
        unsetenv("CTRON_CONFIG");
    mock_rm_rf(root);
    mock_rm_rf(cfg);
}

/* Helper: minimal procfs + platform stubs shared by the 4 hybrid mock profiles */
static void mock_write_common_stubs(const char *root, const char *model,
                                    const char *vendor_id, const char *cpu_name,
                                    int n_cpus)
{
    char buf[2048];
    mock_write_str(root, "/sys/devices/virtual/dmi/id/sys_vendor",
                   "ASUSTeK COMPUTER INC.\n");
    snprintf(buf, sizeof buf, "%s\n", model);
    mock_write_str(root, "/sys/devices/virtual/dmi/id/product_name", buf);
    snprintf(buf, sizeof buf,
             "processor\t: 0\nvendor_id\t: %s\nmodel name\t: %s\n",
             vendor_id, cpu_name);
    mock_write_str(root, "/proc/cpuinfo", buf);
    mock_write_str(root, "/proc/sys/kernel/random/boot_id",
                   "22222222-3333-4444-5555-666666666666\n");
    mock_write_str(root, "/proc/loadavg", "0.50 0.40 0.30 1/200 42\n");
    mock_write_str(root, "/proc/meminfo",
                   "MemTotal:       16384000 kB\n"
                   "MemAvailable:   12288000 kB\n");
    int pos = snprintf(buf, sizeof buf, "cpu  1000 0 500 8500 0 0 0 0 0 0\n");
    for (int i = 0; i < n_cpus && pos < (int)sizeof(buf) - 48; i++)
        pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                        "cpu%d 100 0 50 850 0 0 0 0\n", i);
    mock_write_str(root, "/proc/stat", buf);
    snprintf(buf, sizeof buf, "0-%d\n", n_cpus - 1);
    mock_write_str(root, "/sys/devices/system/cpu/present", buf);
    mock_write_str(root, "/sys/firmware/acpi/platform_profile", "balanced\n");
}

static void check_mock_hybrid_profiles(void)
{
    char err[192] = "";
    char fp[64] = "";

    /* Profile 2: AMD Strix Point (24t/12c/4Z+8Zc, 2 L3 domains, 5100/3300 MHz) */
    {
        char tmpl[] = "/tmp/ctron-strix-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "strix: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming A14 FA401WV",
                                    "AuthenticAMD", "AMD Ryzen AI 9 HX 370", 24);
            mock_write_str(root, "/sys/devices/system/cpu/cpufreq/boost", "1\n");
            for (int id = 0; id < 24; id++) {
                char rel[160], val[32];
                int phys = id % 12;
                int maxk = (phys < 4) ? 5100000 : 3300000;
                const char *l3 = (phys < 4) ? "0-3,12-15\n" : "4-11,16-23\n";
                snprintf(val, sizeof val, "%d\n", maxk);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
                mock_write_str(root, rel, "400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/amd_pstate_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
                mock_write_str(root, rel, "2400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver", id);
                mock_write_str(root, rel, "amd-pstate-epp\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", id);
                mock_write_str(root, rel, "powersave\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference", id);
                mock_write_str(root, rel, "balance_performance\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/boost", id);
                mock_write_str(root, rel, "1\n");
                snprintf(val, sizeof val, "%d,%d\n", phys, phys + 12);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
                mock_write_str(root, rel, val);
                snprintf(val, sizeof val, "%d\n", phys);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/level", id);
                mock_write_str(root, rel, "3\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", id);
                mock_write_str(root, rel, l3);
            }
            mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "k10temp\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "59000\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            hw_refresh_live(&hw);
            hw_topology_fingerprint(&hw, fp, sizeof fp);
            CHECK(hw.cpu_vendor == HW_CPU_AMD && hw.core_n == 12 && hw.grp_n == 2 &&
                  hw.grp_kind[0] == HW_CORE_ZEN && hw.grp_kind[1] == HW_CORE_ZENC &&
                  !strcmp(hw.grp_tok[0], "zen") && !strcmp(hw.grp_tok[1], "zenc") &&
                  !strcmp(fp, "24t/12c/4Z+8Zc") && hw.cpu_mhz_max == 5100 &&
                  hw.cpu_mhz_core_max[4] == 3300,
                  "strix: 4Z+8Zc topology, per-core max (5100/3300), fingerprint");
            /* Global --freq 5100 must clamp Zen5c cores to 3300 and verify cleanly */
            CHECK(cmd_run(&hw, "freq", "5100", err, sizeof err) == 0 &&
                  ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 5100000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq") == 3300000,
                  "strix: global freq 5100 clamps Zen5c to 3300 and verifies ok");
            CHECK(cmd_run(&hw, "freq", "group zenc 2800", err, sizeof err) == 0 &&
                  ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 5100000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq") == 2800000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu16/cpufreq/scaling_max_freq") == 2800000,
                  "strix: freq group zenc 2800 caps Zen5c cores+siblings only");
            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }

    /* Profile 3: AMD Phoenix 2 (12t/6c/2Z+4Zc, SINGLE shared L3, 4900/3500 MHz) */
    {
        char tmpl[] = "/tmp/ctron-phx2-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "phoenix2: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming A15 FA506",
                                    "AuthenticAMD", "AMD Ryzen 5 8540U", 12);
            mock_write_str(root, "/sys/devices/system/cpu/cpufreq/boost", "1\n");
            for (int id = 0; id < 12; id++) {
                char rel[160], val[32];
                int phys = id % 6;
                int maxk = (phys < 2) ? 4900000 : 3500000;
                snprintf(val, sizeof val, "%d\n", maxk);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
                mock_write_str(root, rel, "400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
                mock_write_str(root, rel, "2200000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver", id);
                mock_write_str(root, rel, "amd-pstate-epp\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", id);
                mock_write_str(root, rel, "powersave\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference", id);
                mock_write_str(root, rel, "balance_performance\n");
                snprintf(val, sizeof val, "%d,%d\n", phys, phys + 6);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
                mock_write_str(root, rel, val);
                snprintf(val, sizeof val, "%d\n", phys);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/level", id);
                mock_write_str(root, rel, "3\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", id);
                mock_write_str(root, rel, "0-11\n");
            }
            mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "k10temp\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "55000\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            hw_refresh_live(&hw);
            hw_topology_fingerprint(&hw, fp, sizeof fp);
            CHECK(hw.core_n == 6 && hw.grp_n == 2 &&
                  hw.grp_kind[0] == HW_CORE_ZEN && hw.grp_kind[1] == HW_CORE_ZENC &&
                  !strcmp(fp, "12t/6c/2Z+4Zc"),
                  "phoenix2: splits ZEN/ZEN-C despite single shared L3");
            CHECK(cmd_run(&hw, "freq", "group zenc 3000", err, sizeof err) == 0 &&
                  ut_read_int("/sys/devices/system/cpu/cpu2/cpufreq/scaling_max_freq") == 3000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu8/cpufreq/scaling_max_freq") == 3000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 4900000,
                  "phoenix2: freq group zenc 3000 verified");
            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }

    /* Profile 4: Intel Raptor Lake (20t/14c/6P+8E/adj, gapped core_id coretemp,
     *            no_turbo, epp=default, 2-limit armoury PL1/PL2) */
    {
        char tmpl[] = "/tmp/ctron-raptor-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "raptor: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming F16 FX607",
                                    "GenuineIntel", "13th Gen Intel(R) Core(TM) i7-13650HX", 20);
            mock_write_str(root, "/sys/devices/cpu_core/cpus", "0-11\n");
            mock_write_str(root, "/sys/devices/cpu_atom/cpus", "12-19\n");
            mock_write_str(root, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0\n");

            /* Gapped Intel core_ids: P-cores 0,4,8,12,16,20; E-cores 24..31 */
            for (int id = 0; id < 20; id++) {
                char rel[160], val[32];
                bool is_p = (id < 12);
                int maxk = is_p ? 5000000 : 3700000;
                int core_id = is_p ? (id / 2) * 4 : 24 + (id - 12);
                snprintf(val, sizeof val, "%d\n", maxk);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
                mock_write_str(root, rel, "400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
                mock_write_str(root, rel, is_p ? "3200000\n" : "2400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver", id);
                mock_write_str(root, rel, "intel_pstate\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", id);
                mock_write_str(root, rel, "performance\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference", id);
                mock_write_str(root, rel, "default\n");
                if (is_p)
                    snprintf(val, sizeof val, "%d,%d\n", (id / 2) * 2, (id / 2) * 2 + 1);
                else
                    snprintf(val, sizeof val, "%d\n", id);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
                mock_write_str(root, rel, val);
                snprintf(val, sizeof val, "%d\n", core_id);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/level", id);
                mock_write_str(root, rel, "3\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", id);
                mock_write_str(root, rel, "0-19\n");
            }
            /* coretemp with Package id 0 + gapped Core <core_id> labels */
            mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "coretemp\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "68000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_crit", "100000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_max", "90000\n");
            for (int k = 0; k < 14; k++) {
                char rel[160], lbl[32], tv[32];
                int cid = (k < 6) ? (k * 4) : (24 + (k - 6));
                int ch = k + 2;
                snprintf(lbl, sizeof lbl, "Core %d\n", cid);
                snprintf(tv, sizeof tv, "%d\n", 54000 + k * 1000);
                snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon0/temp%d_label", ch);
                mock_write_str(root, rel, lbl);
                snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon0/temp%d_input", ch);
                mock_write_str(root, rel, tv);
            }
            /* 2-limit asus-armoury (PL1 + PL2 only, no PL3) */
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "55\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/min_value", "15\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/max_value", "95\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "80\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/min_value", "35\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/max_value", "115\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            hw_refresh_live(&hw);
            hw_refresh_fast(&hw);
            hw_topology_fingerprint(&hw, fp, sizeof fp);

            CHECK(hw.cpu_vendor == HW_CPU_INTEL && hw.cpu_temp_src == HW_TEMP_CORETEMP &&
                  hw.cpu_temp == 68 && hw.cpu_tjmax_c == 100 && hw.cpu_temp_max_c == 90,
                  "raptor: GenuineIntel + coretemp Package/TjMax/max");
            CHECK(hw.has_core_temp && hw.core_temp_mc[0] == 54000 &&
                  hw.core_temp_mc[5] == 59000 && hw.core_temp_mc[6] == 60000 &&
                  hw.core_temp_mc[13] == 67000,
                  "raptor: gapped core_id per-core coretemp matched exactly");
            CHECK(hw.core_n == 14 && hw.grp_n == 2 &&
                  !strcmp(hw.grp_tok[0], "p") && !strcmp(hw.grp_tok[1], "e") &&
                  !strcmp(fp, "20t/14c/6P+8E/adj"),
                  "raptor: 6P+8E topology + v3 fingerprint");
            CHECK(hw.has_epp && hw.epp == HW_EPP_DEFAULT && hw.cpu_boost,
                  "raptor: epp=default + intel_pstate/no_turbo=0 -> boost on");
            CHECK(hw.pl_mode == HW_PL_ARMOURY && hw.pl_n == 2 &&
                  hw.pl_limits_live &&
                  hw.pl1 == 55 && hw.pl2 == 80 && hw.pl3 == -1,
                  "raptor: 2-limit armoury PL1/PL2 sets pl_limits_live=true");

            /* Stale armoury cache (<= 5 W) clears pl_limits_live honestly */
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "5\n");
            hw_refresh_live(&hw);
            CHECK(!hw.pl_limits_live && hw.pl1 == -1,
                  "raptor: stale armoury current_value (5 W) clears pl_limits_live");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "55\n");
            hw_refresh_live(&hw);
            CHECK(hw.pl_limits_live && hw.pl1 == 55 && hw.pl2 == 80,
                  "raptor: fresh armoury current_value restores pl_limits_live=true");

            /* Intel boost write via intel_pstate/no_turbo */
            CHECK(ctrl_set_cpu_boost(&hw, false) == 0 && !hw.cpu_boost &&
                  ut_read_int("/sys/devices/system/cpu/intel_pstate/no_turbo") == 1,
                  "raptor: boost off writes no_turbo=1");
            CHECK(ctrl_set_cpu_boost(&hw, true) == 0 && hw.cpu_boost &&
                  ut_read_int("/sys/devices/system/cpu/intel_pstate/no_turbo") == 0,
                  "raptor: boost on writes no_turbo=0");

            /* Intel EPP unlock from performance governor to balance_performance */
            CHECK(ctrl_set_epp(&hw, HW_EPP_BAL_PERF) == 0 && hw.epp == HW_EPP_BAL_PERF,
                  "raptor: EPP unlocks performance governor -> balance_performance");

            /* Hybrid ceilings: global 5000 clamps E to 3700; group e 3000 caps E only */
            CHECK(cmd_run(&hw, "freq", "5000", err, sizeof err) == 0 &&
                  ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 5000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu12/cpufreq/scaling_max_freq") == 3700000,
                  "raptor: global freq 5000 clamps E-cores to 3700 cleanly");
            CHECK(cmd_run(&hw, "freq", "group e 3000", err, sizeof err) == 0 &&
                  ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq") == 5000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu12/cpufreq/scaling_max_freq") == 3000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu19/cpufreq/scaling_max_freq") == 3000000,
                  "raptor: freq group e 3000 caps E-cores only");

            /* 2-limit PL write & off; Intel cpu-temp refused in BOTH dry-run and live */
            CHECK(cmd_run(&hw, "pl", "45,65", err, sizeof err) == 0 &&
                  hw.pl_limits_live && hw.pl1 == 45 && hw.pl2 == 65 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value") == 45 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value") == 65,
                  "raptor: 2-limit pl 45,65 writes & read-back verifies armoury PL1/PL2");
            CHECK(ctrl_pl_off(&hw) == 0 && hw.pl_off && hw.pl_limits_live &&
                  hw.pl1 == 95 && hw.pl2 == 115 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value") == 95 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value") == 115,
                  "raptor: ctrl_pl_off writes & read-back verifies 2-limit BIOS maxima");
            CHECK(cmd_validate(&hw, "cpu-temp", "85", err, sizeof err) != 0 &&
                  cmd_validate(&hw, "cpu-temp", "off", err, sizeof err) != 0 &&
                  ctrl_set_cpu_temp(&hw, 85) != 0 && !ctrl_has_ryzen_smu_tctl(&hw),
                  "raptor: AMD Tctl cpu-temp refused identically in dry-run and live on Intel");

            /* Missing EPP sysfs node must refuse BEFORE mutating scaling_governor */
            {
                char ep0[640], gov[32] = {0};
                snprintf(ep0, sizeof ep0,
                         "%s/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference",
                         root);
                unlink(ep0);
                mock_write_str(root,
                               "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor",
                               "performance\n");
                CHECK(ctrl_set_epp(&hw, HW_EPP_BAL_PERF) != 0 &&
                      ut_read_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor",
                                   gov, sizeof gov) == 0 &&
                      strcmp(gov, "performance") == 0,
                      "raptor: ctrl_set_epp refuses missing EPP without mutating scaling_governor");
            }

            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }

    /* Profile 5: Intel Core Ultra (22t/16c/6P+8E+2L/adj, LP-E no L3, 2-limit arity) */
    {
        char tmpl[] = "/tmp/ctron-ultra-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "ultra: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming F16 Ultra",
                                    "GenuineIntel", "Intel(R) Core(TM) Ultra 7 155H", 22);
            mock_write_str(root, "/sys/devices/cpu_core/cpus", "0-11\n");
            mock_write_str(root, "/sys/devices/cpu_atom/cpus", "12-21\n");
            mock_write_str(root, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0\n");

            for (int id = 0; id < 22; id++) {
                char rel[160], val[32];
                int maxk = (id < 12) ? 4800000 : ((id < 20) ? 3800000 : 2500000);
                snprintf(val, sizeof val, "%d\n", maxk);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
                mock_write_str(root, rel, "400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
                mock_write_str(root, rel, "1800000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver", id);
                mock_write_str(root, rel, "intel_pstate\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", id);
                mock_write_str(root, rel, "powersave\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference", id);
                mock_write_str(root, rel, "balance_performance\n");
                if (id < 12)
                    snprintf(val, sizeof val, "%d,%d\n", (id / 2) * 2, (id / 2) * 2 + 1);
                else
                    snprintf(val, sizeof val, "%d\n", id);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
                mock_write_str(root, rel, val);
                snprintf(val, sizeof val, "%d\n", id);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
                mock_write_str(root, rel, val);
                if (id < 20) {
                    /* LP-E cores 20..21 intentionally have NO L3 cache dir */
                    snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/level", id);
                    mock_write_str(root, rel, "3\n");
                    snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", id);
                    mock_write_str(root, rel, "0-19\n");
                }
            }
            mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "coretemp\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "57000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_crit", "110000\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "45\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "65\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            hw_refresh_live(&hw);
            hw_topology_fingerprint(&hw, fp, sizeof fp);

            CHECK(hw.core_n == 16 && hw.grp_n == 3 &&
                  hw.grp_kind[0] == HW_CORE_P && hw.grp_kind[1] == HW_CORE_E &&
                  hw.grp_kind[2] == HW_CORE_LPE &&
                  !strcmp(hw.grp_tok[2], "lpe") && !strcmp(hw.grp_label[2], "LP-E") &&
                  !strcmp(fp, "22t/16c/6P+8E+2L/adj") && hw.pl_n == 2,
                  "ultra: 3 groups (6P+8E+2L), LP-E detected, 2-limit PL");
            CHECK(cmd_run(&hw, "freq", "group lpe 2000", err, sizeof err) == 0 &&
                  ut_read_int("/sys/devices/system/cpu/cpu20/cpufreq/scaling_max_freq") == 2000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu21/cpufreq/scaling_max_freq") == 2000000 &&
                  ut_read_int("/sys/devices/system/cpu/cpu12/cpufreq/scaling_max_freq") == 3800000,
                  "ultra: freq group lpe 2000 caps LP-E cores only");
            CHECK(cmd_validate(&hw, "pl", "45,55,55", err, sizeof err) != 0 &&
                  cmd_validate(&hw, "pl", "45,55", err, sizeof err) == 0,
                  "ultra: 2-limit strict arity rejects 3 values and accepts 2");
            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }
}

static void check_mock_intel_phase_b(void)
{
    char err[128];

    /* Scenario A: Intel Raptor Lake with intel-rapl (MSR+MMIO, no armoury),
     * energy_uj (normal + wrap + 0400 EACCES), thermald, i915 + NVIDIA 0x10de */
    {
        char tmpl[] = "/tmp/ctron-intb-rapl-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "phase_b_rapl: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming F15 FX507",
                                    "GenuineIntel",
                                    "13th Gen Intel(R) Core(TM) i7-13650HX", 4);
            mock_write_str(root, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0\n");
            for (int id = 0; id < 4; id++) {
                char rel[160], val[32];
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
                mock_write_str(root, rel, "400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
                mock_write_str(root, rel, "5000000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
                mock_write_str(root, rel, "5000000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
                mock_write_str(root, rel, "2600000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver", id);
                mock_write_str(root, rel, "intel_pstate\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", id);
                mock_write_str(root, rel, "powersave\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference", id);
                mock_write_str(root, rel, "balance_performance\n");
                snprintf(val, sizeof val, "%d\n", id);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/level", id);
                mock_write_str(root, rel, "3\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", id);
                mock_write_str(root, rel, "0-3\n");
            }
            mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "coretemp\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "62000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_crit", "100000\n");

            /* intel-rapl MSR (enabled=0, PL1=55W, PL2=80W) + subdomains */
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/name", "package-0\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/enabled", "0\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_name", "long_term\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", "55000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_max_power_uw", "95000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_name", "short_term\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw", "80000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_max_power_uw", "115000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/energy_uj", "100000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/max_energy_range_uj", "262143328850\n");

            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:0/name", "core\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:0/energy_uj", "60000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:0/max_energy_range_uj", "262143328850\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:1/name", "uncore\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:1/energy_uj", "10000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:1/max_energy_range_uj", "262143328850\n");

            /* intel-rapl MMIO (tighter: PL1=45W, PL2=75W) */
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/name", "package-0\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/enabled", "1\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_name", "long_term\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_power_limit_uw", "45000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_max_power_uw", "95000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_name", "short_term\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_power_limit_uw", "75000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_max_power_uw", "115000000\n");

            /* DRM: NVIDIA card0 decoy (0x10de) + connector card1-eDP-1 + Intel i915 card1 (0x8086) */
            mock_write_str(root, "/sys/class/drm/card0/device/vendor", "0x10de\n");
            mock_write_str(root, "/sys/class/drm/card0/device/class", "0x030000\n");
            mock_write_str(root, "/sys/class/drm/card0/gt_act_freq_mhz", "9999\n");
            mock_write_str(root, "/sys/class/drm/card1-eDP-1/status", "connected\n");
            mock_write_str(root, "/sys/class/drm/card1/device/vendor", "0x8086\n");
            mock_write_str(root, "/sys/class/drm/card1/device/class", "0x030000\n");
            mock_write_str(root, "/sys/class/drm/card1/gt_act_freq_mhz", "450\n");
            mock_write_str(root, "/sys/class/drm/card1/device/power_state", "D0\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            hw_refresh_live(&hw);

            CHECK(hw.pl_mode == HW_PL_INTEL_RAPL && hw.pl_n == 2 &&
                  hw.pl_limits_live && hw.pl1 == 45 && hw.pl2 == 75 && hw.pl3 == -1,
                  "phase_b_rapl: MSR+MMIO probe picks effective min(55,45)/min(80,75)");
            CHECK(hw.igpu_drv == HW_IGPU_I915 && hw.igpu_mhz == 450 &&
                  !strcmp(hw.igpu_pwr_state, "D0"),
                  "phase_b_rapl: i915 PCI 0x8086 selected; NVIDIA 0x10de card0 skipped");

            /* Write PL1/PL2: flips MSR enabled 0->1, writes both MSR and MMIO, verifies */
            uint64_t u1 = 0, u2 = 0, mm1 = 0, mm2 = 0;
            CHECK(cmd_run(&hw, "pl", "50,85", err, sizeof err) == 0 &&
                  hw.pl1 == 50 && hw.pl2 == 85 && hw.pl_limits_live &&
                  ut_read_int("/sys/class/powercap/intel-rapl:0/enabled") == 1 &&
                  ut_read_u64("/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", &u1) == 0 &&
                  ut_read_u64("/sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw", &u2) == 0 &&
                  ut_read_u64("/sys/class/powercap/intel-rapl-mmio:0/constraint_0_power_limit_uw", &mm1) == 0 &&
                  ut_read_u64("/sys/class/powercap/intel-rapl-mmio:0/constraint_1_power_limit_uw", &mm2) == 0 &&
                  u1 == 50000000ULL && u2 == 85000000ULL &&
                  mm1 == 50000000ULL && mm2 == 85000000ULL,
                  "phase_b_rapl: pl 50,85 enables MSR & writes/verifies MSR+MMIO");

            /* ctrl_pl_off reads max_power_uw (95/115) and verifies */
            CHECK(ctrl_pl_off(&hw) == 0 && hw.pl_off && hw.pl_limits_live &&
                  hw.pl1 == 95 && hw.pl2 == 115,
                  "phase_b_rapl: ctrl_pl_off lifts to powercap max_power_uw 95/115 W");

            /* MSR lock simulation: pin MSR PL1 at 45 W read-only while MMIO stays writable */
            {
                char msr_pl1[640];
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", "45000000\n");
                snprintf(msr_pl1, sizeof msr_pl1,
                         "%s/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", root);
                chmod(msr_pl1, 0444);
                /* Lowering below MSR lock (35/60) still succeeds via MMIO */
                ut_priv_denied_clear();
                CHECK(ctrl_set_pl(&hw, 35, 60, 0) == 0 && hw.pl1 == 35 && hw.pl2 == 60 &&
                      !ut_priv_denied(),
                      "phase_b_rapl: MSR-locked lowering (35/60) succeeds via MMIO without stale priv_denied");
                /* Raising above MSR lock (70/90) fails Rule 4 verify honestly with live 45 W */
                CHECK(ctrl_set_pl(&hw, 70, 90, 0) != 0 && hw.pl1 == 45,
                      "phase_b_rapl: MSR-locked raising (70/90) fails verify honestly (live 45 W)");
                chmod(msr_pl1, 0644);

                /* Partial-domain EACCES on MMIO when MSR succeeds & effective limit matches
                 * target must not leak a stale ut_priv_denied() flag */
                char mmio_pl1[640];
                mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_power_limit_uw", "90000000\n");
                snprintf(mmio_pl1, sizeof mmio_pl1,
                         "%s/sys/class/powercap/intel-rapl-mmio:0/constraint_0_power_limit_uw", root);
                chmod(mmio_pl1, 0444);
                ut_priv_denied_clear();
                CHECK(ctrl_set_pl(&hw, 40, 60, 0) == 0 && hw.pl1 == 40 && !ut_priv_denied(),
                      "phase_b_rapl: verified MSR write clears partial MMIO EACCES priv_denied");
                chmod(mmio_pl1, 0644);
            }

            /* Nominal-TDP max_power_uw below live stock PL must NOT disable higher PL or let pl off throttle */
            {
                int nsmin = 0, nsmax = 0, npmin = 0, npmax = 0, nfmin = 0, nfmax = 0;
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", "80000000\n");
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw", "100000000\n");
                mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_power_limit_uw", "80000000\n");
                mock_write_str(root, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_power_limit_uw", "100000000\n");
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_max_power_uw", "45000000\n");
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_max_power_uw", "65000000\n");
                hw_refresh_live(&hw);
                CHECK(hw.pl1 == 80 && hw.pl2 == 100 &&
                      !ctrl_pl_limits(&hw, &nsmin, &nsmax, &npmin, &npmax, &nfmin, &nfmax) &&
                      nsmax == 115 && npmax == 150 &&
                      ctrl_pl_off(&hw) != 0,
                      "phase_b_rapl: nominal-TDP max_power_uw below live PL refuses pl off instead of throttling");
                /* Restore realistic maxima for remaining sub-checks */
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_max_power_uw", "115000000\n");
                mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_max_power_uw", "135000000\n");
            }

            /* energy_uj live watt delta (normal + wrap-around) */
            usleep(25000);
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/energy_uj", "101000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:0/energy_uj", "60600000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0:1/energy_uj", "10100000\n");
            hw_refresh_fast(&hw);
            CHECK(hw.cpu_pkg_mw > 0 && hw.cpu_pkg_mw < 200000 &&
                  hw.cpu_cores_mw > 0 && hw.cpu_soc_mw > 0 &&
                  hw_apu_ppt_mw(&hw) == hw.cpu_pkg_mw,
                  "phase_b_rapl: energy_uj computes live pkg/core/uncore mW");

            hw.cache.rapl_prev_uj[0] = 262143200000ULL;
            usleep(25000);
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/energy_uj", "500000\n");
            hw_refresh_fast(&hw);
            CHECK(hw.cpu_pkg_mw > 0 && hw.cpu_pkg_mw < 200000,
                  "phase_b_rapl: energy_uj wrap-around computes positive mW");

            /* energy_uj 0000/0400 EACCES latch (only when non-root; root bypasses DAC) */
            if (geteuid() != 0) {
                char ep[640], ep_core[640];
                snprintf(ep, sizeof ep, "%s/sys/class/powercap/intel-rapl:0/energy_uj", root);
                snprintf(ep_core, sizeof ep_core, "%s/sys/class/powercap/intel-rapl:0:0/energy_uj", root);
                chmod(ep, 0000);
                hw_state_t hw_ro;
                hw_init(&hw_ro);
                CHECK(hw_ro.cache.rapl_energy_denied[0] && hw_ro.cpu_pkg_mw == -1,
                      "phase_b_rapl: unreadable energy_uj latches rapl_energy_denied[0]");
                hw_refresh_fast(&hw_ro);
                CHECK(hw_ro.cache.rapl_energy_denied[0] && hw_ro.cpu_pkg_mw == -1,
                      "phase_b_rapl: latched rapl_energy_denied[0] stays honest -- on poll");
                chmod(ep, 0644);

                /* Partial opt-in: package-0 readable while core sub-domain is 0000 latches [1] independently */
                chmod(ep_core, 0000);
                hw_state_t hw_part;
                hw_init(&hw_part);
                CHECK(!hw_part.cache.rapl_energy_denied[0] &&
                      hw_part.cache.rapl_primed[0] &&
                      hw_part.cache.rapl_energy_denied[1] &&
                      hw_part.cpu_cores_mw == -1,
                      "phase_b_rapl: per-domain rapl_energy_denied[1] latches core EACCES independently");
                chmod(ep_core, 0644);
            }

            /* thermald zero-fork detection via /run/thermald/thermald.pid & /proc scan */
            CHECK(!hw_thermald_active(), "phase_b_rapl: thermald absent -> false");
            mock_write_str(root, "/proc/4242/comm", "thermald\n");
            mock_write_str(root, "/run/thermald/thermald.pid", "4242\n");
            CHECK(hw_thermald_active(), "phase_b_rapl: thermald pidfile + comm -> true");
            {
                char pf[640];
                snprintf(pf, sizeof pf, "%s/run/thermald/thermald.pid", root);
                unlink(pf);
            }
            CHECK(hw_thermald_active(), "phase_b_rapl: thermald /proc scan fallback -> true");
            mock_write_str(root, "/proc/4242/comm", "systemd\n");
            CHECK(!hw_thermald_active(), "phase_b_rapl: non-thermald comm -> false");

            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }

    /* Scenario B: Intel Core Ultra with armoury 2-limit + RAPL energy coexistence
     * + TCC Offset (cooling_device dual-verify, locked reject, PCI fallback, no-TjMax)
     * + xe iGPU */
    {
        char tmpl[] = "/tmp/ctron-intb-ultra-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "phase_b_ultra: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming F16 Ultra",
                                    "GenuineIntel", "Intel(R) Core(TM) Ultra 7 155H", 2);
            mock_write_str(root, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0\n");
            for (int id = 0; id < 2; id++) {
                char rel[160], val[32];
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", id);
                mock_write_str(root, rel, "400000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", id);
                mock_write_str(root, rel, "4800000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
                mock_write_str(root, rel, "4800000\n");
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", id);
                mock_write_str(root, rel, "2200000\n");
                snprintf(val, sizeof val, "%d\n", id);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", id);
                mock_write_str(root, rel, val);
                snprintf(rel, sizeof rel, "/sys/devices/system/cpu/cpu%d/topology/core_id", id);
                mock_write_str(root, rel, val);
            }
            /* coretemp TjMax=110 C, temp1_max=110 C */
            mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "coretemp\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_input", "58000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_crit", "110000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon0/temp1_max", "110000\n");

            /* 2-limit armoury + intel-rapl energy_uj coexistence */
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "45\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "65\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/name", "package-0\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_0_name", "long_term\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/constraint_1_name", "short_term\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/energy_uj", "50000000\n");
            mock_write_str(root, "/sys/class/powercap/intel-rapl:0/max_energy_range_uj", "262143328850\n");

            /* TCC Offset cooling_device */
            mock_write_str(root, "/sys/class/thermal/cooling_device1/type", "Processor\n");
            mock_write_str(root, "/sys/class/thermal/cooling_device1/max_state", "10\n");
            mock_write_str(root, "/sys/class/thermal/cooling_device1/cur_state", "0\n");
            mock_write_str(root, "/sys/class/thermal/cooling_device2/type", "TCC Offset\n");
            mock_write_str(root, "/sys/class/thermal/cooling_device2/max_state", "15\n");
            mock_write_str(root, "/sys/class/thermal/cooling_device2/cur_state", "0\n");

            /* Intel xe DRM card + optional xe hwmon */
            mock_write_str(root, "/sys/class/drm/card0/device/vendor", "0x8086\n");
            mock_write_str(root, "/sys/class/drm/card0/device/class", "0x038000\n");
            mock_write_str(root, "/sys/class/drm/card0/device/tile0/gt0/freq0/act_freq", "1200\n");
            mock_write_str(root, "/sys/class/drm/card0/device/power_state", "D0\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon1/name", "xe\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon1/temp1_input", "52000\n");
            mock_write_str(root, "/sys/class/hwmon/hwmon1/power1_input", "7500000\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            hw_refresh_live(&hw);

            int tlo = 0, thi = 0;
            CHECK(hw.pl_mode == HW_PL_ARMOURY && hw.pl_n == 2 &&
                  hw.paths.rapl_msr[0] != '\0' && hw.cache.rapl_primed[0],
                  "phase_b_ultra: armoury 2-limit coexists with intel-rapl energy_uj probe");
            CHECK(hw.tcc_iface == HW_TCC_COOLING && hw.tcc_max_offset == 15 &&
                  hw.cpu_temp_lim == 110 &&
                  ctrl_cpu_temp_range(&hw, &tlo, &thi) && tlo == 95 && thi == 110,
                  "phase_b_ultra: TCC Offset cooling_device detected (95..110 C, live 110 C)");
            CHECK(hw.igpu_drv == HW_IGPU_XE && hw.igpu_mhz == 1200 &&
                  hw.igpu_temp == 52 && hw.igpu_mw == 7500 &&
                  hw_apu_ppt_mw(&hw) == hw.cpu_pkg_mw &&
                  hw_apu_ppt_mw(&hw) != hw.igpu_mw,
                  "phase_b_ultra: xe iGPU GT=1200 MHz, hwmon temp/W read, PKG PWR stays isolated");

            /* Range validation via cmds */
            CHECK(cmd_validate(&hw, "cpu-temp", "94", err, sizeof err) != 0 &&
                  cmd_validate(&hw, "cpu-temp", "111", err, sizeof err) != 0 &&
                  cmd_validate(&hw, "cpu-temp", "95", err, sizeof err) == 0 &&
                  cmd_validate(&hw, "cpu-temp", "100", err, sizeof err) == 0 &&
                  cmd_validate(&hw, "cpu-temp", "off", err, sizeof err) == 0,
                  "phase_b_ultra: cmd_validate enforces dynamic Intel TCC 95..110 C | off");

            /* Rule 4 dual verify: temp1_max stays stuck at 110 C -> catches BIOS lock
             * AND must preserve live cpu_temp_lim == 110 C (never overwrite with unapplied 100 C)! */
            CHECK(ctrl_set_cpu_temp(&hw, 100) != 0 && hw.cpu_temp_lim == 110,
                  "phase_b_ultra: dual read-back fails on temp1_max lock and preserves live 110 C");

            /* Remove temp1_max (simulating model exposing crit only) -> cur_state verify succeeds */
            {
                char tm[640];
                snprintf(tm, sizeof tm, "%s/sys/class/hwmon/hwmon0/temp1_max", root);
                unlink(tm);
            }
            CHECK(cmd_run(&hw, "cpu-temp", "100", err, sizeof err) == 0 &&
                  hw.cpu_temp_lim == 100 &&
                  ut_read_int("/sys/class/thermal/cooling_device2/cur_state") == 10,
                  "phase_b_ultra: cpu-temp 100 writes TCC offset 10 & verifies");
            CHECK(cmd_run(&hw, "cpu-temp", "off", err, sizeof err) == 0 &&
                  hw.cpu_temp_lim == 110 &&
                  ut_read_int("/sys/class/thermal/cooling_device2/cur_state") == 0,
                  "phase_b_ultra: cpu-temp off restores TCC offset 0 (TjMax 110 C)");

            /* Read-only locked cur_state fails cleanly and sets ut_priv_denied() */
            if (geteuid() != 0) {
                char cs[640];
                snprintf(cs, sizeof cs, "%s/sys/class/thermal/cooling_device2/cur_state", root);
                chmod(cs, 0444);
                ut_priv_denied_clear();
                CHECK(ctrl_set_cpu_temp(&hw, 100) != 0 && ut_priv_denied(),
                      "phase_b_ultra: read-only TCC cur_state fails cleanly with priv_denied");
                ut_priv_denied_clear();
                chmod(cs, 0644);
            }

            /* Non-numeric garbage in TCC cur_state must be rejected (never parsed as offset 0) */
            {
                mock_write_str(root, "/sys/class/thermal/cooling_device2/cur_state", "N/A\n");
                hw_state_t hw_badtcc;
                hw_init(&hw_badtcc);
                CHECK(hw_badtcc.tcc_iface == HW_TCC_NONE && hw_badtcc.cpu_temp_lim == -1,
                      "phase_b_ultra: non-numeric TCC cur_state rejected (never parsed as 0)");
                mock_write_str(root, "/sys/class/thermal/cooling_device2/cur_state", "0\n");
            }

            /* xe iGPU without hwmon sets igpu_hwmon_looked once and stays clean */
            {
                char xh[640];
                snprintf(xh, sizeof xh, "%s/sys/class/hwmon/hwmon1", root);
                mock_rm_rf(xh);
                hw_state_t hw_nohwm;
                hw_init(&hw_nohwm);
                hw_refresh_live(&hw_nohwm);
                CHECK(hw_nohwm.igpu_drv == HW_IGPU_XE && hw_nohwm.igpu_mhz == 1200 &&
                      hw_nohwm.paths.igpu_hwmon_looked && hw_nohwm.paths.igpu_hwmon[0] == '\0' &&
                      hw_nohwm.igpu_temp == -1 && hw_nohwm.igpu_mw == -1,
                      "phase_b_ultra: xe without hwmon latches igpu_hwmon_looked cleanly");
            }

            /* PCI tcc_offset_degree_celsius fallback when cooling_device absent */
            {
                char cd[640];
                snprintf(cd, sizeof cd, "%s/sys/class/thermal/cooling_device2", root);
                mock_rm_rf(cd);
                mock_write_str(root, "/sys/bus/pci/devices/0000:00:04.0/tcc_offset_degree_celsius", "5\n");
                hw_state_t hw_pci;
                hw_init(&hw_pci);
                CHECK(hw_pci.tcc_iface == HW_TCC_PCI && hw_pci.tcc_max_offset == 63 &&
                      hw_pci.cpu_temp_lim == 105 &&
                      ctrl_cpu_temp_range(&hw_pci, &tlo, &thi) && tlo == 50 && thi == 110,
                      "phase_b_ultra: PCI tcc_offset_degree_celsius fallback (50..110 C, live 105 C)");
                CHECK(ctrl_set_cpu_temp(&hw_pci, 85) == 0 && hw_pci.cpu_temp_lim == 85 &&
                      ut_read_int("/sys/bus/pci/devices/0000:00:04.0/tcc_offset_degree_celsius") == 25,
                      "phase_b_ultra: PCI TCC writes offset 25 & verifies 85 C");
            }

            /* Missing TjMax disables TCC honestly (never fabricates 100 C) */
            {
                char tc[640];
                snprintf(tc, sizeof tc, "%s/sys/class/hwmon/hwmon0/temp1_crit", root);
                unlink(tc);
                hw_state_t hw_notj;
                hw_init(&hw_notj);
                CHECK(hw_notj.cpu_tjmax_c == -1 && hw_notj.tcc_iface == HW_TCC_NONE &&
                      !ctrl_cpu_temp_range(&hw_notj, &tlo, &thi),
                      "phase_b_ultra: missing TjMax disables TCC Offset honestly");
            }

            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }
}

/* Regression tests for v0.16.3 fixes:
 *   B1: fan_write_sysfs writes disabled (2) flags BEFORE points & enabled (1)
 *   B2: profile_import applies fan curves BEFORE PL/SMU writes
 *   B5: platform_profile low-power read/write fallback
 *   B7: battery discovery skips scope=Device & prefers charge_control_end_threshold
 *   B8: fan RPM EC glitch filter (>10400 RPM -> -1) */
static void check_mock_v0163_fixes(void)
{
    char root[] = "/tmp/ctron-v0163-sys-XXXXXX";
    char cfg[]  = "/tmp/ctron-v0163-cfg-XXXXXX";
    CHECK(mkdtemp(root) != NULL && mkdtemp(cfg) != NULL, "v0163: mkdtemp");

    const char *old_cfg = getenv("CTRON_CONFIG");
    char saved_cfg[256] = {0};
    if (old_cfg)
        snprintf(saved_cfg, sizeof saved_cfg, "%s", old_cfg);

    mock_write_common_stubs(root, "ASUS TUF Gaming A16", "AuthenticAMD",
                            "AMD Ryzen 9 Test", 2);

    /* B5: low-power only choices */
    mock_write_str(root, "/sys/firmware/acpi/platform_profile", "low-power\n");
    mock_write_str(root, "/sys/firmware/acpi/platform_profile_choices",
                   "low-power balanced performance\n");

    /* B7: peripheral Bluetooth mouse battery (lexically first!) + aux BAT0 + main BAT1 */
    mock_write_str(root, "/sys/class/power_supply/00_hidpp_mouse/type", "Battery\n");
    mock_write_str(root, "/sys/class/power_supply/00_hidpp_mouse/scope", "Device\n");
    mock_write_str(root, "/sys/class/power_supply/00_hidpp_mouse/capacity", "12\n");
    mock_write_str(root, "/sys/class/power_supply/00_hidpp_mouse/status", "Discharging\n");

    mock_write_str(root, "/sys/class/power_supply/BAT0/type", "Battery\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/scope", "System\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/capacity", "44\n");
    mock_write_str(root, "/sys/class/power_supply/BAT0/status", "Discharging\n");

    mock_write_str(root, "/sys/class/power_supply/BAT1/type", "Battery\n");
    mock_write_str(root, "/sys/class/power_supply/BAT1/scope", "System\n");
    mock_write_str(root, "/sys/class/power_supply/BAT1/capacity", "88\n");
    mock_write_str(root, "/sys/class/power_supply/BAT1/status", "Not charging\n");
    mock_write_str(root, "/sys/class/power_supply/BAT1/charge_control_end_threshold", "80\n");

    /* B8: asus hwmon fan RPM with EC glitch spike on CPU fan1 */
    mock_write_str(root, "/sys/class/hwmon/hwmon0/name", "asus\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/fan1_input", "25500\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon0/fan2_input", "3200\n");

    /* B1 & B2: asus_custom_fan_curve hwmon + 3-limit asus-armoury */
    mock_write_str(root, "/sys/class/hwmon/hwmon1/name", "asus_custom_fan_curve\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon1/pwm1_enable", "2\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon1/pwm2_enable", "2\n");
    for (int i = 1; i <= 8; i++) {
        char p[128], v[16];
        snprintf(v, sizeof v, "%d\n", 30 + (i - 1) * 10);
        snprintf(p, sizeof p, "/sys/class/hwmon/hwmon1/pwm1_auto_point%d_temp", i);
        mock_write_str(root, p, v);
        snprintf(p, sizeof p, "/sys/class/hwmon/hwmon1/pwm2_auto_point%d_temp", i);
        mock_write_str(root, p, v);
        snprintf(v, sizeof v, "%d\n", i * 25);
        snprintf(p, sizeof p, "/sys/class/hwmon/hwmon1/pwm1_auto_point%d_pwm", i);
        mock_write_str(root, p, v);
        snprintf(p, sizeof p, "/sys/class/hwmon/hwmon1/pwm2_auto_point%d_pwm", i);
        mock_write_str(root, p, v);
    }
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "45\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/min_value", "15\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/max_value", "100\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "55\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/min_value", "15\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/max_value", "115\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl3_fppt/current_value", "65\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl3_fppt/min_value", "15\n");
    mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl3_fppt/max_value", "135\n");

    setenv("CTRON_SYSFS_ROOT", root, 1);
    setenv("CTRON_CONFIG", cfg, 1);

    hw_state_t hw;
    hw_init(&hw);
    hw_refresh_live(&hw);

    /* B5 checks */
    char pbuf[64] = {0};
    CHECK(hw.profile == HW_QUIET && ctrl_active_profile_read() == HW_QUIET,
          "v0163 B5: low-power read as HW_QUIET");
    CHECK(ctrl_set_profile(&hw, HW_BALANCED) == 0 &&
          ut_read_file("/sys/firmware/acpi/platform_profile", pbuf, sizeof pbuf) == 0 &&
          !strcmp(pbuf, "balanced"),
          "v0163 B5: balanced write works with low-power choices");
    CHECK(ctrl_set_profile(&hw, HW_QUIET) == 0 &&
          ut_read_file("/sys/firmware/acpi/platform_profile", pbuf, sizeof pbuf) == 0 &&
          !strcmp(pbuf, "low-power"),
          "v0163 B5: HW_QUIET writes low-power when quiet absent from choices");
    hw.profile = HW_PERFORMANCE;
    hw_refresh_fast(&hw);
    CHECK(hw.profile == HW_QUIET,
          "v0163 B5: fast poll reads low-power back as HW_QUIET");

    /* B7 checks */
    CHECK(hw.bat_pct == 88 && hw.bat_limit == 80 &&
          strstr(hw.paths.battery, "BAT1") != NULL,
          "v0163 B7: ignores scope=Device mouse battery and prefers BAT1 with threshold");

    /* B8 checks */
    CHECK(hw.rpm_cpu == -1 && hw.rpm_gpu == 3200 && hw.paths.fan_rpm[0] != '\0',
          "v0163 B8: 25500 RPM EC glitch filtered to -1 without dropping hwmon path");

    /* B1: prove disabled fan (2) is written BEFORE points & enabled fan (1) */
    if (geteuid() != 0) {
        char en2[640];
        snprintf(en2, sizeof en2, "%s/sys/class/hwmon/hwmon1/pwm2_enable", root);
        chmod(en2, 0444);
        fan_from_csv(&hw.fan_cpu, "35,45,55,65,75,85,95,100", "40,70,100,130,160,190,220,250");
        hw.fan_cpu_on = true;
        hw.fan_gpu_on = false;
        hw.fan_sysfs_dead = false;
        CHECK(ctrl_fan_write(&hw) != 0 &&
              ut_read_int("/sys/class/hwmon/hwmon1/pwm1_auto_point1_temp") == 30 &&
              ut_read_int("/sys/class/hwmon/hwmon1/pwm1_enable") == 2,
              "v0163 B1: pwm2_enable=2 runs BEFORE cpu points and pwm1_enable=1");
        chmod(en2, 0644);
        hw.fan_sysfs_dead = false;
    }
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = false;
    CHECK(ctrl_fan_write(&hw) == 0 && !hw.fan_staged &&
          ut_read_int("/sys/class/hwmon/hwmon1/pwm1_enable") == 1 &&
          ut_read_int("/sys/class/hwmon/hwmon1/pwm2_enable") == 2 &&
          ut_read_int("/sys/class/hwmon/hwmon1/pwm1_auto_point1_temp") == 35,
          "v0163 B1: single-fan custom write succeeds (cpu=1, gpu=2)");
    CHECK(ctrl_fan_set_enabled(&hw, false, false) == 0 &&
          !hw.fan_cpu_on && !hw.fan_gpu_on &&
          ut_read_int("/sys/class/hwmon/hwmon1/pwm1_enable") == 2 &&
          ut_read_int("/sys/class/hwmon/hwmon1/pwm2_enable") == 2,
          "v0170: ctrl_fan_set_enabled disables CPU+GPU together");
    if (geteuid() != 0) {
        char en1[640];
        snprintf(en1, sizeof en1, "%s/sys/class/hwmon/hwmon1/pwm1_enable", root);
        chmod(en1, 0444);
        hw.fan_sysfs_dead = false;
        CHECK(ctrl_fan_set_enabled(&hw, true, true) != 0 &&
              !hw.fan_cpu_on && !hw.fan_gpu_on,
              "v0170: ctrl_fan_set_enabled rolls back flags on write failure");
        chmod(en1, 0644);
        hw.fan_sysfs_dead = false;
    }

    /* B2: prove profile_import writes fan curves strictly BEFORE PL/SMU */
    {
        char pdir[320], pth[384];
        snprintf(pdir, sizeof pdir, "%s/profiles", cfg);
        ut_mkdir_p(pdir);
        snprintf(pth, sizeof pth, "%s/ord.ctr", pdir);
        FILE *f = fopen(pth, "w");
        CHECK(f != NULL, "v0163 B2: open ord.ctr");
        if (f) {
            fputs("# ctron snapshot\n"
                  "profile = balanced\n"
                  "pl = 60,75,85\n"
                  "fan_cpu = 1\n"
                  "fan_gpu = 1\n"
                  "fan-curve cpu = 38,48,58,68,78,84,90,98 35,65,95,125,155,185,215,250\n"
                  "fan-curve gpu = 42,52,62,72,78,84,90,98 40,70,100,130,160,190,220,255\n",
                  f);
            fclose(f);
        }
        char err[128] = {0};
        CHECK(profile_import("ord", &hw, err, sizeof err) == 0 && !hw.fan_staged,
              "v0163 B2: profile_import applies curves + PL in one call");
        CHECK(ut_read_int("/sys/class/hwmon/hwmon1/pwm1_enable") == 1 &&
              ut_read_int("/sys/class/hwmon/hwmon1/pwm1_auto_point1_temp") == 38 &&
              ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value") == 60,
              "v0163 B2: both fan curves and armoury PL landed");
        /* ut_log_get(0) is newest-first: pl (newer, smaller idx) must appear
         * closer to index 0 than fan curves (older, larger idx), which in turn
         * must be newer than profile. */
        int idx_prof = -1, idx_fan = -1, idx_pl = -1;
        int nlog = ut_log_count();
        for (int i = 0; i < nlog && i < 10; i++) {
            char lb[256] = {0};
            if (ut_log_get(i, lb, sizeof lb) != 0)
                continue;
            if (idx_pl < 0 && strstr(lb, "pl: 60/75/85 W"))
                idx_pl = i;
            if (idx_fan < 0 && strstr(lb, "fan curves written"))
                idx_fan = i;
            if (idx_prof < 0 && strstr(lb, "profile: Balanced"))
                idx_prof = i;
        }
        CHECK(idx_pl >= 0 && idx_fan >= 0 && idx_prof >= 0 &&
              idx_pl < idx_fan && idx_fan < idx_prof,
              "v0163 B2: snapshot order is profile -> fan curves -> PL");
    }

    /* B7 edge: non-BAT* battery name (CMB0) + device-only host */
    {
        char r2[] = "/tmp/ctron-v0163-bat-XXXXXX";
        CHECK(mkdtemp(r2) != NULL, "v0163 B7b: mkdtemp");
        mock_write_common_stubs(r2, "ASUS TUF Gaming A16", "AuthenticAMD",
                                "AMD Ryzen 9 Test", 2);
        mock_write_str(r2, "/sys/class/power_supply/hidpp_0/type", "Battery\n");
        mock_write_str(r2, "/sys/class/power_supply/hidpp_0/scope", "Device\n");
        mock_write_str(r2, "/sys/class/power_supply/hidpp_0/capacity", "33\n");
        setenv("CTRON_SYSFS_ROOT", r2, 1);
        hw_state_t hw_devonly;
        hw_init(&hw_devonly);
        hw_refresh_live(&hw_devonly);
        CHECK(hw_devonly.bat_pct == -1 && hw_devonly.paths.battery[0] == '\0',
              "v0163 B7b: host with only scope=Device battery reports no laptop battery");

        mock_write_str(r2, "/sys/class/power_supply/CMB0/type", "Battery\n");
        mock_write_str(r2, "/sys/class/power_supply/CMB0/capacity", "72\n");
        mock_write_str(r2, "/sys/class/power_supply/CMB0/status", "Discharging\n");
        mock_write_str(r2, "/sys/class/power_supply/CMB0/charge_control_end_threshold", "80\n");
        hw_state_t hw_cmb;
        hw_init(&hw_cmb);
        hw_refresh_live(&hw_cmb);
        CHECK(hw_cmb.bat_pct == 72 &&
              ctrl_set_battery_limit(&hw_cmb, 75) == 0 &&
              ut_read_int("/sys/class/power_supply/CMB0/charge_control_end_threshold") == 75,
              "v0163 B7b: non-BAT* CMB0 battery discovered and limit written");
        mock_rm_rf(r2);
    }

    unsetenv("CTRON_SYSFS_ROOT");
    if (old_cfg)
        setenv("CTRON_CONFIG", saved_cfg, 1);
    else
        unsetenv("CTRON_CONFIG");
    mock_rm_rf(root);
    mock_rm_rf(cfg);
}

/* v0.17.0 hermetic mock-sysfs regression suite:
 *   1. Direct TUF kbd_rgb_mode RGB without asusd (and bypassing static-only)
 *   2. Native ryzen_smu CPUID opcode resolution (unknown fork codename) +
 *      >4 KiB Fire Range pm_table + Renoir/Rembrandt-R RSMU 0x31 fallback
 *   3. asus-armoury PL3 ppt_fppt fallback + panel_overdrive + nv_dynamic_boost
 *      / nv_temp_target dynamic bounds & ENODEV fallback to asus-nb-wmi */
static void check_mock_v0170_independence(void)
{
    /* --- 1. Direct TUF RGB (kbd_rgb_mode) without asusd --- */
    {
        char tmpl[] = "/tmp/ctron-v0170-rgb-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "v0170 rgb: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming A16 FA608PP",
                                    "AuthenticAMD", "AMD Ryzen 9 8940HX", 2);
            mock_write_str(root, "/sys/class/leds/asus::kbd_backlight/brightness", "2\n");
            mock_write_str(root, "/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode", "");
            setenv("CTRON_SYSFS_ROOT", root, 1);

            hw_state_t hw;
            hw_init(&hw);
            CHECK(hw.has_kbd_led && hw.has_kbd_rgb_mode && hw.has_aura &&
                  hw.aura_mode == -1 && hw.aura_rgb == -1 &&
                  !hw_aura_static_only(&hw),
                  "v0170 rgb: kbd_rgb_mode enables aura with zero asusd (honest --)");

            char got[64] = {0};
            int breathe = ctrl_aura_effect_idx("breathe");
            int pulse = ctrl_aura_effect_idx("pulse");
            int stars = ctrl_aura_effect_idx("stars");
            CHECK(ctrl_set_aura_ex(&hw, breathe, "112233") == 0 &&
                  hw.aura_mode == 1 && hw.aura_rgb == 0x112233 &&
                  hw.aura_direct_active &&
                  ut_read_file("/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode",
                               got, sizeof got) == 0 &&
                  !strcmp(got, "1 1 17 34 51 235"),
                  "v0170 rgb: breathe writes exact kbd_rgb_mode sysfs payload");

            /* hw_refresh_live must not clobber direct-written session state */
            hw_refresh_live(&hw);
            CHECK(hw.aura_mode == 1 && hw.aura_rgb == 0x112233,
                  "v0170 rgb: hw_refresh_live preserves direct kbd_rgb_mode state");

            /* Unlisted-board asusd static-only still allows pulse (10) via kbd_rgb_mode */
            hw.aura_mode_n = 1;
            hw.aura_modes[0] = 0;
            CHECK(ctrl_set_aura_ex(&hw, pulse, "ff00aa") == 0 &&
                  hw.aura_mode == 10 &&
                  ut_read_file("/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode",
                               got, sizeof got) == 0 &&
                  !strcmp(got, "1 10 255 0 170 235"),
                  "v0170 rgb: pulse (10) bypasses asusd static-only via kbd_rgb_mode");

            /* Non-TUF mode (stars=4) is honestly rejected */
            CHECK(ctrl_set_aura_ex(&hw, stars, "ff0000") != 0,
                  "v0170 rgb: non-TUF mode rejected cleanly");

            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }

    /* --- 2. Native ryzen_smu CPUID + >4 KiB pm_table + RSMU 0x31 fallback --- */
    {
        char tmpl[] = "/tmp/ctron-v0170-smu-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "v0170 smu: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming A16 FireRange",
                                    "AuthenticAMD", "AMD Ryzen 9 9955HX", 2);
            mock_write_str(root, "/proc/cpuinfo",
                           "processor\t: 0\n"
                           "vendor_id\t: AuthenticAMD\n"
                           "cpu family\t: 26\n"
                           "model\t\t: 68\n"
                           "model name\t: AMD Ryzen 9 9955HX\n");
            /* Unknown fork codename (99) — must resolve via CPUID (26/68)! */
            mock_write_str(root, "/sys/kernel/ryzen_smu_drv/codename", "99\n");
            mock_write_str(root, "/sys/kernel/ryzen_smu_drv/mp1_if_version", "9\n");
            mock_write_str(root, "/sys/kernel/ryzen_smu_drv/smu_args", "");
            mock_write_str(root, "/sys/kernel/ryzen_smu_drv/mp1_smu_cmd", "");

            /* 6832-byte (>4 KiB) Fire Range PM table 0x00620105 */
            uint32_t ver = 0x00620105u;
            mock_write_bin(root, "/sys/kernel/ryzen_smu_drv/pm_table_version",
                           &ver, sizeof ver);
            unsigned char *pm = calloc(1, 6832);
            CHECK(pm != NULL, "v0170 smu: alloc 6832B pm_table");
            if (pm) {
                float spl = 70.0f, fppt = 105.0f, sppt = 90.0f, tctl = 88.0f;
                memcpy(pm + 0x000, &spl, 4);
                memcpy(pm + 0x008, &fppt, 4);
                memcpy(pm + 0x010, &sppt, 4);
                memcpy(pm + 0x028, &tctl, 4);
                mock_write_bin(root, "/sys/kernel/ryzen_smu_drv/pm_table", pm, 6832);
                free(pm);
            }

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            CHECK(hw.cpu_family == 26 && hw.cpu_model == 68 &&
                  hw.pl_mode == HW_PL_RYZEN_SMU && hw.pl_n == 3 &&
                  ctrl_has_ryzen_smu_tctl(&hw) &&
                  hw.ryzen_smu_pm_ver == 0x00620105u &&
                  hw.pl1 == 70 && hw.pl2 == 90 && hw.pl3 == 105 &&
                  hw.cpu_temp_lim == 88 && hw.pl_limits_live,
                  "v0170 smu: Fire Range CPUID ops + 6832B pm_table live read");

            /* Group A RSMU 0x31 STAPM fallback when MP1 0x14 returns non-OK */
            if (geteuid() != 0) {
                mock_write_str(root, "/proc/cpuinfo",
                               "processor\t: 0\n"
                               "vendor_id\t: AuthenticAMD\n"
                               "cpu family\t: 25\n"
                               "model\t\t: 68\n"
                               "model name\t: AMD Ryzen 7 7435HS\n");
                mock_write_str(root, "/sys/kernel/ryzen_smu_drv/rsmu_cmd", "");
                /* Make rsmu_cmd write-only (0200) so read-back returns -1 (defer)
                 * while mp1_smu_cmd stays 0644 (writing 0x14 reads back 0x14 != 1,
                 * triggering the Group A RSMU 0x31 fallback!). */
                char mp1p[640], rsmup[640];
                snprintf(mp1p, sizeof mp1p, "%s/sys/kernel/ryzen_smu_drv/mp1_smu_cmd", root);
                snprintf(rsmup, sizeof rsmup, "%s/sys/kernel/ryzen_smu_drv/rsmu_cmd", root);
                chmod(mp1p, 0644);
                chmod(rsmup, 0200);
                hw_state_t rhw;
                hw_init(&rhw);
                CHECK(rhw.cpu_family == 25 && rhw.cpu_model == 68 &&
                      rhw.pl_mode == HW_PL_RYZEN_SMU,
                      "v0170 smu: Rembrandt-R (25/68) detected via CPUID");
                /* ctrl_set_pl writes SPL via MP1 0x14 -> sees rsp=0x14 (!=1) ->
                 * falls back to rsmu_cmd with 0x31; SPPT/FPPT also see mp1_smu_cmd
                 * rsp != 1 so ctrl_set_pl stops after SPL, having written 0x31 to rsmu_cmd */
                (void)ctrl_set_pl(&rhw, 45, 55, 65);
                chmod(rsmup, 0644);
                FILE *rf = fopen(rsmup, "rb");
                uint32_t rcmd = 0;
                size_t rn = rf ? fread(&rcmd, 1, sizeof rcmd, rf) : 0;
                if (rf) fclose(rf);
                CHECK(rn == 4 && rcmd == 0x31u,
                      "v0170 smu: Group A MP1 0x14 rejection falls back to rsmu_cmd 0x31");
            }

            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }

    /* --- 3. asus-armoury B6: ppt_fppt, panel_overdrive, nv_dynamic_boost/temp --- */
    {
        char tmpl[] = "/tmp/ctron-v0170-arm-XXXXXX";
        char *root = mkdtemp(tmpl);
        CHECK(root != NULL, "v0170 armoury: mkdtemp");
        if (root) {
            mock_write_common_stubs(root, "ASUS TUF Gaming A16",
                                    "AuthenticAMD", "AMD Ryzen 9 Test", 2);
            /* PL3 uses ppt_fppt (no ppt_pl3_fppt) */
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "55\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/min_value", "15\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/max_value", "100\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "70\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/min_value", "25\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/max_value", "120\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_fppt/current_value", "85\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_fppt/min_value", "25\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_fppt/max_value", "135\n");
            /* panel_overdrive + nv_dynamic_boost (dynamic max=35) + nv_temp_target */
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/panel_overdrive/current_value", "1\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/nv_dynamic_boost/current_value", "15\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/nv_dynamic_boost/min_value", "5\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/nv_dynamic_boost/max_value", "35\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/nv_temp_target/current_value", "82\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/nv_temp_target/min_value", "75\n");
            mock_write_str(root, "/sys/class/firmware-attributes/asus-armoury/attributes/nv_temp_target/max_value", "87\n");
            /* Legacy nb-wmi has different values to prove armoury takes priority */
            mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/panel_od", "0\n");
            mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/nv_dynamic_boost", "10\n");
            mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/nv_temp_target", "78\n");

            setenv("CTRON_SYSFS_ROOT", root, 1);
            hw_state_t hw;
            hw_init(&hw);
            int smin, smax, pmin, pmax, fmin, fmax;
            CHECK(hw.pl_mode == HW_PL_ARMOURY && hw.pl_n == 3 &&
                  hw.pl1 == 55 && hw.pl2 == 70 && hw.pl3 == 85 &&
                  ctrl_pl_limits(&hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax) &&
                  fmin == 25 && fmax == 135,
                  "v0170 B6: ppt_fppt fallback resolves 3-limit armoury & bounds");
            CHECK(ctrl_set_pl(&hw, 60, 75, 95) == 0 &&
                  hw.pl3 == 95 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_fppt/current_value") == 95,
                  "v0170 B6: PL3 write + verify lands on ppt_fppt");
            CHECK(hw.panel_od == true && hw.nv_boost == 15 && hw.nv_temp == 82,
                  "v0170 B6: armoury panel_overdrive & nv_* override nb-wmi");
            CHECK(ctrl_set_panel_od(&hw, false) == 0 && !hw.panel_od &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/panel_overdrive/current_value") == 0,
                  "v0170 B6: panel_overdrive write + verify lands on armoury");
            CHECK(ctrl_set_nv_boost(&hw, 30) == 0 && hw.nv_boost == 30 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/nv_dynamic_boost/current_value") == 30,
                  "v0170 B6: nv_dynamic_boost honors dynamic armoury max_value (35 W)");
            CHECK(ctrl_set_nv_temp(&hw, 85) == 0 && hw.nv_temp == 85 &&
                  ut_read_int("/sys/class/firmware-attributes/asus-armoury/attributes/nv_temp_target/current_value") == 85,
                  "v0170 B6: nv_temp_target write + verify lands on armoury");

            /* Unreadable armoury (simulating ENODEV like FA608PP nv_*) falls back to nb-wmi */
            {
                char p_nv[640];
                snprintf(p_nv, sizeof p_nv,
                         "%s/sys/class/firmware-attributes/asus-armoury/attributes/nv_dynamic_boost/current_value",
                         root);
                unlink(p_nv);
                hw_refresh_live(&hw);
                CHECK(hw.nv_boost == 10 &&
                      ctrl_set_nv_boost(&hw, 20) == 0 &&
                      ut_read_int("/sys/devices/platform/asus-nb-wmi/nv_dynamic_boost") == 20,
                      "v0170 B6: missing/ENODEV armoury falls back cleanly to asus-nb-wmi");
            }

            unsetenv("CTRON_SYSFS_ROOT");
            mock_rm_rf(root);
        }
    }
}

static void check_mock_v0180_tier1(void)
{
    char tmpl[] = "/tmp/ctron-v0180-XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL, "v0180: mkdtemp");
    if (!root)
        return;

    char cfg_tmpl[] = "/tmp/ctron-v0180-cfg-XXXXXX";
    char *cfg = mkdtemp(cfg_tmpl);
    CHECK(cfg != NULL, "v0180: mkdtemp cfg");
    if (!cfg) {
        mock_rm_rf(root);
        return;
    }

    build_mock_tuf(root, true, false);
    /* Adapter type: armoury=2 (USB-C PD) overrides nb-wmi=1 (AC barrel) */
    mock_write_str(root,
                   "/sys/class/firmware-attributes/asus-armoury/attributes/charge_mode/current_value",
                   "2\n");
    mock_write_str(root, "/sys/devices/platform/asus-nb-wmi/charge_mode", "1\n");
    /* asusd.ron conflict flags + aura_tuf.ron power states */
    mock_write_str(root, "/etc/asusd/asusd.ron",
                   "(\n"
                   "    change_platform_profile_on_ac: false,\n"
                   "    change_platform_profile_on_battery: false,\n"
                   "    platform_profile_linked_epp: true,\n"
                   "    ac_profile_tunings: {\n"
                   "        Performance: (\n"
                   "            enabled: true,\n"
                   "        ),\n"
                   "    },\n"
                   ")\n");
    mock_write_str(root, "/etc/asusd/aura_tuf.ron",
                   "(\n"
                   "    current_mode: Static,\n"
                   "    enabled: (\n"
                   "        states: [\n"
                   "            (\n"
                   "                zone: Keyboard,\n"
                   "                boot: true,\n"
                   "                awake: true,\n"
                   "                sleep: false,\n"
                   "                shutdown: true,\n"
                   "            ),\n"
                   "        ],\n"
                   "    ),\n"
                   ")\n");
    mock_write_str(root, "/sys/class/leds/asus::kbd_backlight/kbd_rgb_state", "");

    setenv("CTRON_SYSFS_ROOT", root, 1);
    setenv("CTRON_CONFIG", cfg, 1);

    hw_state_t hw;
    hw_init(&hw);
    hw_refresh_live(&hw);
    CHECK(hw.charge_mode == 2, "v0180: charge_mode prefers armoury (2 = USB-C PD)");
    CHECK(hw.asusd_linked_epp && hw.asusd_ppt_group,
          "v0180: asusd.ron conflict flags detected on hw_refresh_live");
    CHECK(hw.has_kbd_rgb_state &&
          hw.aura_pwr_boot == 1 && hw.aura_pwr_awake == 1 && hw.aura_pwr_sleep == 0,
          "v0180: kbd_rgb_state detected and aura_tuf.ron power states parsed");

    /* Fallback to nb-wmi charge_mode when armoury attribute is absent */
    {
        char cm_p[640];
        snprintf(cm_p, sizeof cm_p,
                 "%s/sys/class/firmware-attributes/asus-armoury/attributes/charge_mode/current_value",
                 root);
        unlink(cm_p);
        hw_refresh_live(&hw);
        CHECK(hw.charge_mode == 1, "v0180: charge_mode falls back to nb-wmi (1 = AC barrel)");
    }

    /* Direct kbd_rgb_state write via ctrl_set_aura_power and cmd_run("aura-power") */
    CHECK(ctrl_set_aura_power(&hw, false, true, false) == 0 &&
          hw.aura_pwr_direct_active &&
          hw.aura_pwr_boot == 0 && hw.aura_pwr_awake == 1 && hw.aura_pwr_sleep == 0,
          "v0180: ctrl_set_aura_power direct sysfs succeeds");
    char state_buf[64] = "";
    CHECK(ut_read_file("/sys/class/leds/asus::kbd_backlight/kbd_rgb_state",
                       state_buf, sizeof state_buf) == 0 &&
          !strcmp(state_buf, "1 0 1 0 0"),
          "v0180: kbd_rgb_state received exact payload '1 0 1 0 0'");
    /* Live refresh keeps direct session state instead of reverting to stale RON */
    hw_refresh_live(&hw);
    CHECK(hw.aura_pwr_boot == 0 && hw.aura_pwr_awake == 1 && hw.aura_pwr_sleep == 0,
          "v0180: hw_refresh_live preserves direct kbd_rgb_state session values");

    char err[128] = "";
    CHECK(cmd_run(&hw, "aura-power", "1,1,0", err, sizeof err) == 0 &&
          ut_read_file("/sys/class/leds/asus::kbd_backlight/kbd_rgb_state",
                       state_buf, sizeof state_buf) == 0 &&
          !strcmp(state_buf, "1 1 1 0 1"),
          "v0180: cmd_run aura-power writes '1 1 1 0 1'");

    /* Real BIOS/EC factory curve fetch (pwmN_enable = 3) */
    fan_curve_t fcpu = {0}, fgpu = {0};
    CHECK(ctrl_fan_read_factory(&hw, &fcpu, &fgpu) == 0,
          "v0180: ctrl_fan_read_factory succeeds on mock hwmon");
    CHECK(ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 3 &&
          ut_read_int("/sys/class/hwmon/hwmon2/pwm2_enable") == 3 &&
          !hw.fan_cpu_on && !hw.fan_gpu_on &&
          fcpu.n == 8 && fcpu.temp_c[0] == 37 &&
          fgpu.n == 8 && fgpu.temp_c[0] == 45,
          "v0180: ctrl_fan_read_factory writes 3 to pwm1/2_enable and reads back curves");

    /* settings.ini persistence for fan_safety_floor toggle */
    g_prefs.fan_safety_floor = false;
    CHECK(settings_save(&hw) == 0, "v0180: settings_save fan_safety_floor=0");
    g_prefs.fan_safety_floor = true;
    CHECK(settings_load(&hw) == 0 && !g_prefs.fan_safety_floor,
          "v0180: settings_load restores fan_safety_floor=0");
    g_prefs.fan_safety_floor = true;
    CHECK(settings_save(&hw) == 0 && settings_load(&hw) == 0 && g_prefs.fan_safety_floor,
          "v0180: settings_load restores fan_safety_floor=1");

    unsetenv("CTRON_SYSFS_ROOT");
    unsetenv("CTRON_CONFIG");
    mock_rm_rf(root);
    mock_rm_rf(cfg);
}

static void check_mock_3fan_mid(void)
{
    char tmpl[] = "/tmp/ctron-3fan-XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL, "3fan: mkdtemp");
    if (!root)
        return;

    char cfg_tmpl[] = "/tmp/ctron-3fan-cfg-XXXXXX";
    char *cfg = mkdtemp(cfg_tmpl);
    CHECK(cfg != NULL, "3fan: mkdtemp cfg");
    if (!cfg) {
        mock_rm_rf(root);
        return;
    }

    build_mock_tuf(root, true, false);
    /* Remove asusd RONs so pure-sysfs snapshot round-trip has no daemon steps */
    {
        char rp[640];
        snprintf(rp, sizeof rp, "%s/etc/asusd/asusd.ron", root);
        unlink(rp);
        snprintf(rp, sizeof rp, "%s/etc/asusd/aura_tuf.ron", root);
        unlink(rp);
    }

    /* 1. Verify 2-fan machine first: has_fan_mid==false, mid CLI rejected */
    setenv("CTRON_SYSFS_ROOT", root, 1);
    setenv("CTRON_CONFIG", cfg, 1);
    {
        hw_state_t hw2;
        hw_init(&hw2);
        hw_refresh_live(&hw2);
        CHECK(!hw2.has_fan_mid && !hw2.has_fan_mid_rpm && hw2.rpm_mid == -1,
              "3fan(2fan host): has_fan_mid=false, rpm_mid=-1");
        char err[128] = "";
        CHECK(cmd_run(&hw2, "fan", "mid on", err, sizeof err) != 0 &&
                  strstr(err, "mid") != NULL,
              "3fan(2fan host): cmd_run fan mid on refused cleanly");
        CHECK(cmd_run(&hw2, "fan-curve", "mid 40,60 80,120", err, sizeof err) != 0 &&
                  strstr(err, "mid") != NULL,
              "3fan(2fan host): cmd_run fan-curve mid refused cleanly");
    }

    /* 2. Add 3rd fan sysfs nodes: fan3_input + pwm3_enable + pwm3_auto_point1..8 */
    mock_write_str(root, "/sys/class/hwmon/hwmon1/fan3_input", "2400\n");
    mock_write_str(root, "/sys/class/hwmon/hwmon2/pwm3_enable", "1\n");
    const int mt[8] = { 38, 48, 58, 66, 74, 82, 90, 98 };
    const int mp[8] = { 25, 55, 85, 115, 150, 185, 220, 255 };
    for (int i = 0; i < 8; i++) {
        char rel[128], val[16];
        snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon2/pwm3_auto_point%d_temp", i + 1);
        snprintf(val, sizeof val, "%d\n", mt[i]);
        mock_write_str(root, rel, val);
        snprintf(rel, sizeof rel, "/sys/class/hwmon/hwmon2/pwm3_auto_point%d_pwm", i + 1);
        snprintf(val, sizeof val, "%d\n", mp[i]);
        mock_write_str(root, rel, val);
    }

    hw_state_t hw;
    hw_init(&hw);
    hw_refresh_fast(&hw);
    hw_refresh_live(&hw);
    CHECK(hw.has_fan_mid && hw.has_fan_mid_rpm &&
              hw.rpm_mid == 2400 && hw.fan_mid_on &&
              hw.fan_mid.n == 8 && hw.fan_mid.temp_c[0] == 38 &&
              hw.fan_mid.pwm[7] == 255,
          "3fan: auto-detects has_fan_mid, has_fan_mid_rpm, rpm_mid=2400 & pwm3 curve");

    /* Glitch spike on fan3_input (25500 RPM) filtered honestly to -1 */
    mock_write_str(root, "/sys/class/hwmon/hwmon1/fan3_input", "25500\n");
    hw_refresh_fast(&hw);
    CHECK(hw.rpm_mid == -1 && hw.has_fan_mid_rpm,
          "3fan: fan3_input glitch spike filtered to -1 without losing probe");
    mock_write_str(root, "/sys/class/hwmon/hwmon1/fan3_input", "2400\n");
    hw_refresh_fast(&hw);
    CHECK(hw.rpm_mid == 2400, "3fan: fan3_input recovers cleanly");

    /* CLI fan-curve mid + fan-write + read-back verify */
    char err[128] = "";
    CHECK(cmd_run(&hw, "fan-curve", "mid 40,52,62,70,78,84,90,96 30,60,90,120,155,190,225,255",
                  err, sizeof err) == 0 && hw.fan_staged,
          "3fan: cmd_run fan-curve mid stages curve");
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = true;
    hw.fan_mid_on = true;
    CHECK(ctrl_fan_write(&hw) == 0 && !hw.fan_staged &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm3_enable") == 1 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm3_auto_point1_temp") == 40 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm3_auto_point8_temp") == 96,
          "3fan: ctrl_fan_write writes and read-back verifies pwm3");

    /* cmd_run fan mid off leaves cpu & gpu on */
    CHECK(cmd_run(&hw, "fan", "mid off", err, sizeof err) == 0 &&
              hw.fan_cpu_on && hw.fan_gpu_on && !hw.fan_mid_on &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 1 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm2_enable") == 1 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm3_enable") == 2,
          "3fan: cmd_run fan mid off disables only pwm3_enable");

    /* BIOS/EC factory curve fetch writes 3 to pwm1/2/3_enable and reads back all 3 */
    fan_curve_t fc = {0}, fg = {0}, fm = {0};
    CHECK(ctrl_fan_read_factory_ex(&hw, &fc, &fg, &fm) == 0 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 3 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm2_enable") == 3 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm3_enable") == 3 &&
              !hw.fan_cpu_on && !hw.fan_gpu_on && !hw.fan_mid_on &&
              fm.n == 8 && fm.temp_c[0] == 40,
          "3fan: ctrl_fan_read_factory_ex resets pwm1/2/3_enable=3 and reads MID");

    /* Snapshot export -> mutate MID -> diff -> import restores MID */
    hw.fan_cpu_on = hw.fan_gpu_on = hw.fan_mid_on = true;
    CHECK(ctrl_fan_write(&hw) == 0, "3fan: re-enable all 3 fans before export");
    hw_refresh_live(&hw);
    CHECK(profile_export("snap3", &hw) == 0, "3fan: snapshot export snap3");
    CHECK(cmd_run(&hw, "fan-curve", "mid 35,45,55,65,75,82,90,98 20,40,60,80,100,140,180,220",
                  err, sizeof err) == 0 && ctrl_fan_write(&hw) == 0,
          "3fan: mutate MID curve");
    {
        profile_meta_t pm;
        char d[128] = "";
        CHECK(profile_meta_parse("snap3", &pm) == 0 && pm.fan_mid_on == 1 &&
                  pm.fan_mid_t[0] != '\0',
              "3fan: snapshot preserves fan_mid");
        profile_meta_diff(&hw, &pm, d, sizeof d);
        CHECK(strstr(d, "curve-mid") != NULL, "3fan: snapshot diff detects curve-mid");
        CHECK(profile_import("snap3", &hw, err, sizeof err) == 0,
              "3fan: snapshot import restores MID");
        hw_refresh_live(&hw);
        CHECK(profile_meta_diff_count(&hw, &pm) == 0 &&
                  ut_read_int("/sys/class/hwmon/hwmon2/pwm3_auto_point1_temp") == 40,
              "3fan: post-import diff == 0 and pwm3 restored");
    }

    /* settings_save writes fan_mid_* when has_fan_mid=true */
    CHECK(settings_save(&hw) == 0, "3fan: settings_save");
    {
        hw_state_t loaded;
        memset(&loaded, 0, sizeof loaded);
        loaded.has_fan_curve = false; /* allow settings_load to populate */
        CHECK(settings_load(&loaded) == 0 && loaded.fan_mid_on &&
                  loaded.fan_mid.temp_c[0] == 40,
              "3fan: settings_load restores fan_mid_on and fan_mid curve");
    }

    /* Cross-host tolerance: 2-fan laptop importing 3-fan snapshot succeeds cleanly */
    {
        char p3[640];
        snprintf(p3, sizeof p3, "%s/sys/class/hwmon/hwmon2/pwm3_enable", root);
        unlink(p3);
        hw_state_t hw2;
        hw_init(&hw2);
        hw_refresh_live(&hw2);
        CHECK(!hw2.has_fan_mid, "3fan->2fan: pwm3_enable removed -> has_fan_mid=false");
        CHECK(profile_import("snap3", &hw2, err, sizeof err) == 0,
              "3fan->2fan: importing 3-fan snapshot on 2-fan host succeeds cleanly");
    }

    unsetenv("CTRON_SYSFS_ROOT");
    unsetenv("CTRON_CONFIG");
    mock_rm_rf(root);
    mock_rm_rf(cfg);
}

static void check_mock_bios_factory_cache(void)
{
    char tmpl[] = "/tmp/ctron-ecfac-XXXXXX";
    char *root = mkdtemp(tmpl);
    CHECK(root != NULL, "ecfac: mkdtemp");
    if (!root)
        return;

    char cfg_tmpl[] = "/tmp/ctron-ecfac-cfg-XXXXXX";
    char *cfg = mkdtemp(cfg_tmpl);
    CHECK(cfg != NULL, "ecfac: mkdtemp cfg");
    if (!cfg) {
        mock_rm_rf(root);
        return;
    }

    build_mock_tuf(root, true, false);
    /* Test kernel 6.14+/7.x /sys/class/platform-profile/platform-profile-0 fallback */
    {
        char lp[640];
        snprintf(lp, sizeof lp, "%s/sys/firmware/acpi/platform_profile", root);
        unlink(lp);
        snprintf(lp, sizeof lp, "%s/sys/firmware/acpi/platform_profile_choices", root);
        unlink(lp);
        mock_write_str(root, "/sys/class/platform-profile/platform-profile-0/profile", "quiet\n");
        mock_write_str(root, "/sys/class/platform-profile/platform-profile-0/choices",
                       "quiet balanced performance\n");
    }

    setenv("CTRON_SYSFS_ROOT", root, 1);
    setenv("CTRON_CONFIG", cfg, 1);

    hw_state_t hw;
    hw_init(&hw);
    hw_refresh_live(&hw);
    CHECK(hw.profile == HW_QUIET && hw_read_platform_profile() == HW_QUIET,
          "ecfac: kernel 7.x platform-profile-0 read returns HW_QUIET");
    CHECK(ctrl_set_profile(&hw, HW_BALANCED) == 0 && hw.profile == HW_BALANCED,
          "ecfac: ctrl_set_profile writes to platform-profile-0");
    {
        char pb[32] = "";
        CHECK(ut_read_file("/sys/class/platform-profile/platform-profile-0/profile",
                           pb, sizeof pb) == 0 && !strcmp(pb, "balanced"),
              "ecfac: platform-profile-0 updated to balanced");
    }
    /* Fast poll detects external profile switch on platform-profile-0 */
    mock_write_str(root, "/sys/class/platform-profile/platform-profile-0/profile", "quiet\n");
    hw_refresh_fast(&hw);
    CHECK(hw.profile == HW_QUIET,
          "ecfac: hw_refresh_fast tracks external platform-profile-0 change");

    /* Stage distinct custom curves in memory while mock sysfs holds factory points (37..95 / 45..95) */
    fan_from_csv(&hw.fan_cpu, "45,55,65,75,82,88,92,98", "90,110,130,155,180,205,230,255");
    fan_from_csv(&hw.fan_gpu, "48,58,68,76,82,88,92,98", "95,115,135,160,185,210,235,255");
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = true;

    bool fac_ok = false;
    CHECK(ctrl_fan_disable_with_factory(&hw, &fac_ok) == 0 && fac_ok,
          "ecfac: ctrl_fan_disable_with_factory succeeds and fetches BIOS curve");
    CHECK(ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 3 &&
          ut_read_int("/sys/class/hwmon/hwmon2/pwm2_enable") == 3 &&
          !hw.fan_cpu_on && !hw.fan_gpu_on &&
          hw.fan_factory_valid[HW_QUIET] &&
          hw.fan_cpu_factory[HW_QUIET].temp_c[0] == 37 &&
          hw.fan_gpu_factory[HW_QUIET].temp_c[0] == 45,
          "ecfac: active profile (Quiet) BIOS factory curves cached from sysfs");
    CHECK(hw.fan_custom_preserved &&
          hw.fan_cpu.temp_c[0] == 45 && hw.fan_gpu.temp_c[0] == 48,
          "ecfac: user custom curves preserved in memory when disabling to BIOS EC");

    /* Live refresh while Custom OFF must NOT clobber preserved custom curves */
    hw_refresh_live(&hw);
    CHECK(!hw.fan_cpu_on && !hw.fan_gpu_on && hw.fan_custom_preserved &&
          hw.fan_cpu.temp_c[0] == 45 && hw.fan_gpu.temp_c[0] == 48,
          "ecfac: hw_refresh_live keeps preserved custom curves intact");

    /* Save settings -> fresh restart restores BOTH BIOS cache AND preserved custom curve */
    CHECK(settings_save(&hw) == 0, "ecfac: settings_save writes fan_fac_* cache");
    {
        hw_state_t re;
        hw_init(&re);
        CHECK(!re.fan_cpu_on && re.fan_cpu.temp_c[0] == 37 &&
              !re.fan_factory_valid[HW_QUIET],
              "ecfac: fresh hw_init reads sysfs factory table before settings_load");
        CHECK(settings_load(&re) == 0 &&
              re.fan_factory_valid[HW_QUIET] &&
              re.fan_cpu_factory[HW_QUIET].temp_c[0] == 37 &&
              re.fan_gpu_factory[HW_QUIET].temp_c[0] == 45 &&
              re.fan_custom_preserved && !re.fan_staged &&
              re.fan_cpu.temp_c[0] == 45 && re.fan_gpu.temp_c[0] == 48,
              "ecfac: restart settings_load restores BIOS cache + preserved custom curve");

        /* Re-enabling Custom ON writes preserved custom curve back to sysfs */
        CHECK(ctrl_fan_set_enabled_ex(&re, true, true, false) == 0 &&
              re.fan_cpu_on && re.fan_gpu_on && !re.fan_custom_preserved &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 1 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm1_auto_point1_temp") == 45 &&
              ut_read_int("/sys/class/hwmon/hwmon2/pwm2_auto_point1_temp") == 48,
              "ecfac: re-enabling Custom ON restores preserved custom curve to EC");
    }

    /* Rule 3 model-mismatch guard: another laptop model never loads cached BIOS curves */
    {
        hw_state_t other;
        memset(&other, 0, sizeof other);
        snprintf(other.model, sizeof other.model, "Different Laptop Model X1");
        CHECK(settings_load(&other) == 0 &&
              !other.fan_factory_valid[HW_QUIET] &&
              !other.fan_factory_valid[HW_BALANCED] &&
              !other.fan_factory_valid[HW_PERFORMANCE],
              "ecfac: mismatched model rejects cached fan_fac_* BIOS tables");
    }

    /* Passwordless asusctl fallback when sysfs pwmN_enable is read-only (0444,
     * no udev rule / no sudo -n): verifies --default read-back, custom --data
     * preservation, and --enable-fan-curves false so EC stays in factory auto. */
    if (geteuid() != 0) {
        char bin_tmpl[] = "/tmp/ctron-ecfac-bin-XXXXXX";
        char *bindir = mkdtemp(bin_tmpl);
        CHECK(bindir != NULL, "ecfac(asusctl): mkdtemp bin");
        if (bindir) {
            char script[128], logf[128], hwdir[512], p1[640], p2[640];
            snprintf(script, sizeof script, "%s/asusctl", bindir);
            snprintf(logf, sizeof logf, "%s/calls.log", bindir);
            snprintf(hwdir, sizeof hwdir, "%s/sys/class/hwmon/hwmon2", root);
            snprintf(p1, sizeof p1, "%s/pwm1_enable", hwdir);
            snprintf(p2, sizeof p2, "%s/pwm2_enable", hwdir);

            FILE *sf = fopen(script, "w");
            CHECK(sf != NULL, "ecfac(asusctl): create mock asusctl");
            if (sf) {
                fprintf(sf,
                        "#!/bin/sh\n"
                        "echo \"$*\" >> '%s'\n"
                        "case \"$*\" in\n"
                        "  *--default*)\n"
                        "    chmod 0644 '%s' '%s'\n"
                        "    printf '32\\n' > '%s/pwm1_auto_point1_temp'\n"
                        "    printf '42\\n' > '%s/pwm2_auto_point1_temp'\n"
                        "    printf '2\\n' > '%s'\n"
                        "    printf '2\\n' > '%s'\n"
                        "    chmod 0444 '%s' '%s'\n"
                        "    ;;\n"
                        "  *--data*)\n"
                        "    chmod 0644 '%s' '%s'\n"
                        "    printf '1\\n' > '%s'\n"
                        "    printf '1\\n' > '%s'\n"
                        "    chmod 0444 '%s' '%s'\n"
                        "    ;;\n"
                        "  *--enable-fan-curves\\ false*)\n"
                        "    chmod 0644 '%s' '%s'\n"
                        "    printf '2\\n' > '%s'\n"
                        "    printf '2\\n' > '%s'\n"
                        "    chmod 0444 '%s' '%s'\n"
                        "    ;;\n"
                        "esac\n"
                        "exit 0\n",
                        logf,
                        p1, p2, hwdir, hwdir, p1, p2, p1, p2,
                        p1, p2, p1, p2, p1, p2,
                        p1, p2, p1, p2, p1, p2);
                fclose(sf);
                chmod(script, 0755);
            }

            const char *old_path = getenv("PATH");
            char old_path_copy[1024] = "";
            if (old_path)
                snprintf(old_path_copy, sizeof old_path_copy, "%s", old_path);
            char new_path[1400];
            snprintf(new_path, sizeof new_path, "%s:%s", bindir, old_path_copy);
            setenv("PATH", new_path, 1);

            chmod(p1, 0444);
            chmod(p2, 0444);

            hw_state_t ahw;
            hw_init(&ahw);
            ahw.has_asusctl = true;
            fan_from_csv(&ahw.fan_cpu, "45,55,65,75,82,88,92,98",
                         "90,110,130,155,180,205,230,255");
            fan_from_csv(&ahw.fan_gpu, "48,58,68,76,82,88,92,98",
                         "95,115,135,160,185,210,235,255");
            ahw.fan_cpu_on = false;
            ahw.fan_gpu_on = false;

            fan_curve_t rcpu = {0}, rgpu = {0};
            CHECK(ctrl_fan_read_factory_ex(&ahw, &rcpu, &rgpu, NULL) == 0,
                  "ecfac(asusctl): fallback succeeds on 0444 sysfs");
            CHECK(ahw.fan_factory_valid[HW_QUIET] &&
                  rcpu.temp_c[0] == 32 && rgpu.temp_c[0] == 42 &&
                  ahw.fan_cpu_factory[HW_QUIET].temp_c[0] == 32 &&
                  ahw.fan_gpu_factory[HW_QUIET].temp_c[0] == 42,
                  "ecfac(asusctl): read back real BIOS curves from hwmon");
            CHECK(ahw.fan_cpu.temp_c[0] == 45 && ahw.fan_gpu.temp_c[0] == 48 &&
                  !ahw.fan_cpu_on && !ahw.fan_gpu_on &&
                  ut_read_int("/sys/class/hwmon/hwmon2/pwm1_enable") == 2 &&
                  ut_read_int("/sys/class/hwmon/hwmon2/pwm2_enable") == 2,
                  "ecfac(asusctl): preserved custom curves & left EC in factory auto (2)");

            char logbuf[1024] = "";
            CHECK(ut_read_file_all(logf, logbuf, sizeof logbuf) == 0 &&
                  strstr(logbuf, "--default") != NULL &&
                  strstr(logbuf, "--fan cpu --data") != NULL &&
                  strstr(logbuf, "--fan gpu --data") != NULL &&
                  strstr(logbuf, "--enable-fan-curves false") != NULL,
                  "ecfac(asusctl): ran --default, restored --data, then disabled custom mode");

            chmod(p1, 0644);
            chmod(p2, 0644);

            /* Fail-fast regression: when asusctl errors/stalls (e.g. mid
             * profile switch), fan_write_asusctl() must bail on call #1 and
             * fall straight back to direct sysfs instead of burning 4 timeouts. */
            {
                char flog[320];
                snprintf(flog, sizeof flog, "%s/asusctl-fail.log", bindir);
                FILE *sf2 = fopen(script, "w");
                if (sf2) {
                    fprintf(sf2,
                            "#!/bin/sh\n"
                            "printf '%%s\\n' \"$*\" >> '%s'\n"
                            "echo '[ERROR asusctl] DBus.Error busy'\n"
                            "exit 1\n",
                            flog);
                    fclose(sf2);
                    chmod(script, 0755);
                }
                ahw.fan_cpu_on = true;
                ahw.fan_gpu_on = true;
                ahw.fan_staged = true;
                ahw.fan_sysfs_dead = false;
                CHECK(ctrl_fan_write(&ahw) == 0 && !ahw.fan_staged,
                      "fan_write fail-fast: falls back cleanly to direct sysfs");
                char fbuf[512] = "";
                int lines = 0;
                if (ut_read_file_all(flog, fbuf, sizeof fbuf) == 0 && fbuf[0]) {
                    lines = 1;
                    for (const char *q = fbuf; *q; q++)
                        if (*q == '\n')
                            lines++;
                }
                CHECK(lines == 1,
                      "fan_write fail-fast: bails after 1st failed asusctl call (not 4)");

                /* Pure error formatter + detailed Event Log failure message */
                char why[64] = "";
                ctrl_asusctl_err_fmt(124, 10, "", why, sizeof why);
                CHECK(!strcmp(why, "timed out (>10s)"),
                      "asusctl err_fmt: rc 124 reports timeout");
                ctrl_asusctl_err_fmt(137, 10, "", why, sizeof why);
                CHECK(!strcmp(why, "timed out (>10s)"),
                      "asusctl err_fmt: rc 137 reports timeout");
                ctrl_asusctl_err_fmt(0, 10, "[ERROR asusctl] DBus.Error busy\nmore",
                                     why, sizeof why);
                CHECK(!strcmp(why, "DBus.Error busy"),
                      "asusctl err_fmt: strips [ERROR] prefix and keeps first line");
                ctrl_asusctl_err_fmt(2, 10, "", why, sizeof why);
                CHECK(!strcmp(why, "exit 2"),
                      "asusctl err_fmt: falls back to exit code");

                ahw.fan_sysfs_dead = true;
                CHECK(ctrl_fan_write(&ahw) != 0,
                      "fan_write fail: returns nonzero when asusctl fails and sysfs dead");
                char last_log[UT_LOG_LEN] = "";
                CHECK(ut_log_get(0, last_log, sizeof last_log) == 0 &&
                      strstr(last_log, "DBus.Error busy") != NULL,
                      "fan_write fail: Event Log surfaces exact asusctl failure reason");
                ahw.fan_sysfs_dead = false;
            }

            if (old_path_copy[0])
                setenv("PATH", old_path_copy, 1);
            else
                unsetenv("PATH");
            mock_rm_rf(bindir);
        }
    }

    unsetenv("CTRON_SYSFS_ROOT");
    unsetenv("CTRON_CONFIG");
    mock_rm_rf(root);
    mock_rm_rf(cfg);
}

void test_sysfs_mock_run(void)
{
    check_pl_order();
    check_ppt_ryzen_argv();
    check_no_sudo();
    check_pl_on_honesty();
    check_epp_boost_and_thermal_qos();
    check_sys_path_edges();
    check_mock_sysfs_read_and_renumber();
    check_mock_sysfs_control_and_cmds();
    check_mock_hybrid_profiles();
    check_mock_intel_phase_b();
    check_mock_v0163_fixes();
    check_mock_v0170_independence();
    check_mock_v0180_tier1();
    check_mock_3fan_mid();
    check_mock_bios_factory_cache();
}
