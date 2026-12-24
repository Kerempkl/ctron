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

    /* SMT pairs across two L3 domains (dual-CCD TUF A-series shape, shrunk) */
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

    hw_sanitize_model("ASUS TUF Gaming A-series TUF001_TUF001", m, sizeof(m));
    CHECK(!strcmp(m, "ASUS TUF Gaming A-series TUF001"), "model dedupe space-bound");

    hw_sanitize_model("GA402X_GA402X", m, sizeof(m));
    CHECK(!strcmp(m, "GA402X"), "model dedupe whole-string");

    hw_sanitize_model("TUF_MODEL_MODEL", m, sizeof(m));
    CHECK(!strcmp(m, "TUF_MODEL"), "model dedupe underscore-bound");

    hw_sanitize_model("TUF002", m, sizeof(m));
    CHECK(!strcmp(m, "TUF002"), "model no underscore unchanged");

    hw_sanitize_model("Zenbook_Duo", m, sizeof(m));
    CHECK(!strcmp(m, "Zenbook_Duo"), "model distinct tokens unchanged");

    hw_sanitize_model("14X_14XV", m, sizeof(m));
    CHECK(!strcmp(m, "14X_14XV"), "model longer suffix unchanged");

    hw_sanitize_model("AB14X_14X", m, sizeof(m));
    CHECK(!strcmp(m, "AB14X_14X"), "model mid-word repeat unchanged");

    hw_sanitize_model("", m, sizeof(m));
    CHECK(!m[0], "model empty stays empty");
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

static void check_telem(void)
{
    telem_reset();
    CHECK(telem_tick(0) == 1, "telem first tick");
    CHECK(telem_tick(100) == 0, "telem gate holds");
    CHECK(telem_tick(250) == 1, "telem gate opens at 250ms");

    telem_reset();
    CHECK(telem_last(TS_CPU_TEMP) < 0, "telem empty last");

    telem_push(TS_CPU_TEMP, 0);
    telem_push(TS_CPU_TEMP, 50);
    telem_push(TS_CPU_TEMP, 100);
    CHECK(telem_last(TS_CPU_TEMP) == 100, "telem last");
    CHECK(telem_count(TS_CPU_TEMP) == 3, "telem count");

    telem_push(TS_CPU_TEMP, 150);
    telem_push(TS_CPU_TEMP, -1); /* unknown: skipped, ring unchanged */
    CHECK(telem_count(TS_CPU_TEMP) == 4, "telem -1 skipped");

    /* wrap: oldest samples drop, window min/max follow */
    telem_reset();
    for (int i = 0; i < TELEM_N + 10; i++)
        telem_push(TS_FAN_CPU, i);
    CHECK(telem_count(TS_FAN_CPU) == TELEM_N, "telem ring caps");
    CHECK(telem_last(TS_FAN_CPU) == TELEM_N + 9, "telem newest after wrap");
    double mn, mx;
    telem_minmax(TS_FAN_CPU, &mn, &mx);
    CHECK(mn == 10 && mx == TELEM_N + 9, "telem window minmax");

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
    CHECK(telem_key(TS_CPU_PWR_MW) && !strcmp(telem_key(TS_CPU_PWR_MW), "cpu_pwr_mw"),
          "telem cpu_pwr_mw key");
    CHECK(telem_key(TS_CPU_CORES_MW) && !strcmp(telem_key(TS_CPU_CORES_MW), "cpu_cores_mw"),
          "telem cpu_cores_mw key");
    CHECK(telem_key(TS_CPU_IOD_MW) && !strcmp(telem_key(TS_CPU_IOD_MW), "cpu_iod_mw"),
          "telem cpu_iod_mw key");
    CHECK(telem_key(TS_IGPU_VCN) && !strcmp(telem_key(TS_IGPU_VCN), "igpu_vcn"),
          "telem igpu_vcn key");
    CHECK(telem_key(TS_IGPU_VRAM) && !strcmp(telem_key(TS_IGPU_VRAM), "igpu_vram_mb"),
          "telem igpu_vram_mb key");
    CHECK(telem_key(TS_IGPU_GTT) && !strcmp(telem_key(TS_IGPU_GTT), "igpu_gtt_mb"),
          "telem igpu_gtt_mb key");
    CHECK(telem_key(TS_GPU_MEM_MHZ) && !strcmp(telem_key(TS_GPU_MEM_MHZ), "gpu_mem_mhz"),
          "telem gpu_mem_mhz key");
    CHECK(telem_key(TS_GPU_MEM_UTIL) && !strcmp(telem_key(TS_GPU_MEM_UTIL), "gpu_mem_util"),
          "telem gpu_mem_util key");
    CHECK(telem_key(TS_GPU_ENC) && !strcmp(telem_key(TS_GPU_ENC), "gpu_enc_util"),
          "telem gpu_enc_util key");
    CHECK(telem_key(TS_GPU_DEC) && !strcmp(telem_key(TS_GPU_DEC), "gpu_dec_util"),
          "telem gpu_dec_util key");
    CHECK(telem_key(TS_GPU_VRAM) && !strcmp(telem_key(TS_GPU_VRAM), "gpu_vram_mb"),
          "telem gpu_vram_mb key");
    CHECK(telem_key(TS_ACPI_TEMP) && !strcmp(telem_key(TS_ACPI_TEMP), "acpi_temp"),
          "telem acpi_temp key");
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

    /* Static GPU info CSV parser */
    {
        hw_gpu_info_t gi;
        CHECK(hw_parse_gpu_info_csv(
                  "3090, 12001, 55.00, 115.00, 5, 8, 620.85.02, 98.06.5E.00.74, "
                  "NVIDIA GeForce Laptop GPU\n", &gi) == 0 &&
                  gi.mhz_max == 3090 && gi.mem_mhz_max == 12001 &&
                  gi.pwr_default_w == 55 && gi.pwr_max_w == 115 &&
                  gi.pcie_gen_max == 5 && gi.pcie_width_max == 8 &&
                  !strcmp(gi.driver, "620.85.02") &&
                  !strcmp(gi.vbios, "98.06.5E.00.74") &&
                  !strcmp(gi.name, "NVIDIA GeForce Laptop GPU"),
              "gpu info csv full row");
        CHECK(hw_parse_gpu_info_csv(
                  "2400, [N/A], N/A, [Not Supported], 4, 16, 550.90, [N/A], GPU\n",
                  &gi) == 0 &&
                  gi.mhz_max == 2400 && gi.mem_mhz_max == -1 &&
                  gi.pwr_default_w == -1 && gi.pwr_max_w == -1 &&
                  gi.pcie_gen_max == 4 && gi.pcie_width_max == 16 &&
                  !strcmp(gi.driver, "550.90") && gi.vbios[0] == '\0' &&
                  !strcmp(gi.name, "GPU"),
              "gpu info csv N/A fields honest");
        CHECK(hw_parse_gpu_info_csv("Failed to initialize NVML", &gi) == -1 &&
                  gi.mhz_max == -1 && gi.name[0] == '\0',
              "gpu info csv garbage honest");
        CHECK(hw_parse_gpu_info_csv(NULL, &gi) == -1, "gpu info csv NULL");
    }

    /* Extended 3-tier live GPU sample CSV parser */
    {
        hw_gpu_sample_t gs;
        /* Tier 0: full 26-field query with fractional temp + headroom */
        const char *row0 =
            "54.66, 19.11, 502, 8, 323, 8151, P5, "
            "Not Active, Not Active, Not Active, Not Active, Not Active, "
            "Not Active, Not Active, Not Active, Not Active, Active, "
            "810, 1305, 1, 12, 4, 115.00, 2, 8, 32\n";
        CHECK(hw_parse_gpu_sample_csv(row0, 0, &gs) == 0 &&
                  gs.temp_mc == 54660 && gs.temp == 55 &&
                  gs.mw == 19110 && gs.mhz == 502 && gs.util == 8 &&
                  gs.vram_used == 323 && gs.vram_total == 8151 &&
                  !strcmp(gs.pstate, "P5") && gs.reasons == (1u << 9) &&
                  gs.mem_mhz == 810 && gs.vid_mhz == 1305 &&
                  gs.mem_util == 1 && gs.enc_util == 12 && gs.dec_util == 4 &&
                  gs.pwr_limit_mw == 115000 &&
                  gs.pcie_gen == 2 && gs.pcie_width == 8 && gs.tlimit_c == 32,
              "gpu sample csv tier 0 full row");

        /* Tier 0: headroom 0 C is valid (at thermal target), N/A stays -1 */
        const char *row0_edge =
            "87.0, 114.5, 2500, 100, 7900, 8151, P0, "
            "Not Active, Not Active, Active, Not Active, Not Active, "
            "Not Active, Not Active, Not Active, Not Active, Not Active, "
            "12001, [N/A], 95, [N/A], N/A, 115.00, 5, 8, 0\n";
        CHECK(hw_parse_gpu_sample_csv(row0_edge, 0, &gs) == 0 &&
                  gs.temp == 87 && gs.temp_mc == 87000 &&
                  gs.reasons == (1u << 2) &&
                  gs.vid_mhz == -1 && gs.enc_util == -1 && gs.dec_util == -1 &&
                  gs.tlimit_c == 0 && gs.pcie_gen == 5,
              "gpu sample csv tier 0 headroom 0 + N/A");

        /* Tier 1: compat 23-field query (no enc/dec/tlimit) */
        const char *row1 =
            "61.0, 65.25, 2100, 72, 4096, 8151, P0, "
            "Not Active, Not Active, Not Active, Not Active, Not Active, "
            "Not Active, Not Active, Not Active, Not Active, Not Active, "
            "9000, 1800, 44, 100.00, 4, 8\n";
        CHECK(hw_parse_gpu_sample_csv(row1, 1, &gs) == 0 &&
                  gs.temp == 61 && gs.mw == 65250 && gs.mem_mhz == 9000 &&
                  gs.vid_mhz == 1800 && gs.mem_util == 44 &&
                  gs.enc_util == -1 && gs.dec_util == -1 && gs.tlimit_c == -1 &&
                  gs.pwr_limit_mw == 100000 && gs.pcie_gen == 4 &&
                  gs.pcie_width == 8,
              "gpu sample csv tier 1 compat row");

        /* Tier 2: basic 6-field fallback */
        CHECK(hw_parse_gpu_sample_csv("44, 12.55, 210, 0, 1228, 8192", 2, &gs) == 0 &&
                  gs.temp == 44 && gs.temp_mc == 44000 && gs.mw == 12550 &&
                  gs.pstate[0] == '\0' && gs.mem_mhz == -1 && gs.pwr_limit_mw == -1,
              "gpu sample csv tier 2 basic row");

        /* UB & range guards */
        CHECK(hw_parse_gpu_sample_csv("250, 1e300, 1e300, 105, -5, 1e300", 2, &gs) == 0 &&
                  gs.temp == -1 && gs.temp_mc == -1 && gs.mw == -1 &&
                  gs.mhz == -1 && gs.util == -1 && gs.vram_used == -1 &&
                  gs.vram_total == -1,
              "gpu sample csv out-of-range values stay -1");
    }

    /* Bracket token parser (zram comp_algorithm / block scheduler) */
    {
        char tok[16];
        CHECK(hw_parse_bracket_token("lzo-rle lzo [zstd] deflate\n", tok, sizeof tok) == 0 &&
                  !strcmp(tok, "zstd"),
              "bracket token extracts active zram algo");
        CHECK(hw_parse_bracket_token("none mq-deadline [kyber] bfq", tok, sizeof tok) == 0 &&
                  !strcmp(tok, "kyber"),
              "bracket token extracts active io scheduler");
        CHECK(hw_parse_bracket_token("  none \n", tok, sizeof tok) == 0 &&
                  !strcmp(tok, "none"),
              "bracket token falls back to single word");
        CHECK(hw_parse_bracket_token("   ", tok, sizeof tok) == -1 && tok[0] == '\0',
              "bracket token empty fails cleanly");
    }

    /* zram mm_stat parser */
    {
        unsigned long long ob = 0, cb = 0;
        CHECK(hw_parse_zram_mm_stat(" 2703360   625256  1740800 0 4050944\n",
                                    &ob, &cb) == 0 &&
                  ob == 2703360ULL && cb == 625256ULL,
              "zram mm_stat parses orig and compr bytes");
        CHECK(hw_parse_zram_mm_stat("garbage", &ob, &cb) == -1,
              "zram mm_stat rejects garbage");
    }

    /* Battery ETA helper */
    CHECK(hw_bat_eta_min(45000, 90000, 15000, 80) == 180,
          "bat eta discharging 45 Wh / 15 W = 180 min");
    CHECK(hw_bat_eta_min(45000, 90000, -30000, 80) == 54,
          "bat eta charging to 80% limit (72-45=27 Wh / 30 W = 54 min)");
    CHECK(hw_bat_eta_min(75000, 90000, -30000, 80) == -1,
          "bat eta already above charge limit -> -1");
    CHECK(hw_bat_eta_min(45000, 90000, 50, 80) == -1,
          "bat eta idle draw <200 mW -> -1");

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

    /* pp_dpm_* with NULL active ptr, multi-active mclk, and idle vclk */
    {
        int mhz = -9;
        CHECK(hw_parse_pp_dpm("0: 1000Mhz\n1: 1600Mhz\n2: 2600Mhz *\n3: 2600Mhz *\n",
                              NULL, NULL, &mhz) == 0 && mhz == 2600,
              "pp_dpm_mclk active_mhz works with NULL active pointer");
        mhz = -9;
        CHECK(hw_parse_pp_dpm("0: 400Mhz\n1: 1200Mhz\n", NULL, NULL, &mhz) == 0 &&
              mhz == -1,
              "pp_dpm_vclk without '*' stays honest -1");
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
        CHECK(hw_grp_stats(ccd, util, mhz, 6, 0, &au, &pm) == 3 &&
                  au == 23 && pm == 4950,
              "grp0 stats skip unknown and round");
        CHECK(hw_grp_stats(ccd, util, mhz, 6, 1, &au, &pm) == 3 &&
                  au == 80 && pm == 5120,
              "grp1 stats mean util + peak mhz");
        CHECK(hw_grp_stats(ccd, util, mhz, 6, 2, &au, &pm) == 0 &&
                  au == -1 && pm == -1,
              "missing grp returns 0 and -1s");
        int u_bad[2] = { -1, -1 }, m_bad[2] = { -1, -1 }, c_one[2] = { 0, 0 };
        CHECK(hw_grp_stats(c_one, u_bad, m_bad, 2, 0, &au, &pm) == 2 &&
                  au == -1 && pm == -1,
              "all-unknown grp stays honest -1");
        CHECK(hw_grp_stats(NULL, util, mhz, 6, 0, &au, &pm) == 0 &&
                  au == -1 && pm == -1,
              "grp stats null guard");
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

static void check_gpu_temp_gate(void)
{
    CHECK(hw_gpu_temp_allowed(0, "active") == 0, "gpu pref off");
    CHECK(hw_gpu_temp_allowed(1, "suspended") == 0, "gpu suspended");
    CHECK(hw_gpu_temp_allowed(1, "suspending") == 0, "gpu suspending");
    CHECK(hw_gpu_temp_allowed(1, "active") == 1, "gpu active");
    CHECK(hw_gpu_temp_allowed(1, NULL) == 1, "gpu without a runtime node");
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

    unsigned mm = mode_touch_mask("profile performance, pl 80,95,105, cpu-temp 85");
    CHECK((mm & (MS_PROFILE | MS_PL | MS_CPUTEMP)) ==
              (MS_PROFILE | MS_PL | MS_CPUTEMP),
          "mode_touch_mask tracks cpu-temp alongside multi-comma pl");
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
    pm_in.pl_n = 3; pm_in.pl1 = 80; pm_in.pl2 = 95; pm_in.pl3 = 105;
    pm_in.cpu_temp = 85;
    CHECK(profile_save_meta("cool85", &pm_in) == 0 &&
              profile_meta_parse("cool85", &pm_out) == 0 &&
              pm_out.cpu_temp == 85 && pm_out.pl_n == 3 && pm_out.pl3 == 105,
          ".ctr round-trips cpu-temp = 85 + 105W PL3");
    hw.pl_n = 3; hw.pl1 = 80; hw.pl2 = 95; hw.pl3 = 105;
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

    /* 5. contrib/ctron-ppt POSIX syntax + input rejection (incl. octal & bounds) */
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
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "tctl", "070", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "tctl", "080", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "0", "50000", "50000", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "1", "50000", "50000", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "045000", "55000", "55000", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "45000", "55000", "999999", NULL },
                           out, sizeof out) == 2 &&
              ut_exec_argv((const char *[]){ "sh", "contrib/ctron-ppt", "60000", "50000", "55000", NULL },
                           out, sizeof out) == 2,
          "contrib/ctron-ppt rejects invalid, octal, out-of-range & non-monotonic args with exit 2");

    /* 6. hw_apu_ppt_mw: prefer ryzen_smu SOCKET_POWER over 16-bit-wrapping
     * amdgpu power1_input, falling back honestly when SMU is absent. */
    {
        hw_state_t apu;
        memset(&apu, 0, sizeof apu);
        apu.cpu_pkg_mw = -1;
        apu.igpu_mw = -1;
        CHECK(hw_apu_ppt_mw(NULL) == -1 && hw_apu_ppt_mw(&apu) == -1,
              "hw_apu_ppt_mw: NULL and unknown return -1");

        apu.igpu_mw = 24500;
        CHECK(hw_apu_ppt_mw(&apu) == 24500,
              "hw_apu_ppt_mw: falls back to amdgpu power1_input without SMU");

        /* Simulated >65.535 W load: amdgpu wraps modulo 65,536 mW while SMU
         * reports true 123.4 W SOCKET_POWER (always >= CPU CORES). */
        apu.cpu_pkg_mw = 123400;
        apu.cpu_cores_mw = 98000;
        apu.igpu_mw = 123400 % 65536;
        CHECK(hw_apu_ppt_mw(&apu) == 123400,
              "hw_apu_ppt_mw: prefers ryzen_smu SOCKET_POWER above 65.535 W");

        apu.cpu_pkg_mw = 0;
        CHECK(hw_apu_ppt_mw(&apu) == 0,
              "hw_apu_ppt_mw: honest 0 mW from SMU wins over stale igpu_mw");

        int cp[4] = { 6000, -1, 5500, 0 };
        int all_unk[2] = { -1, -1 };
        CHECK(hw_core_pwr_sum_mw(NULL, 4) == -1 &&
              hw_core_pwr_sum_mw(cp, 0) == -1 &&
              hw_core_pwr_sum_mw(all_unk, 2) == -1,
              "hw_core_pwr_sum_mw: NULL/empty/all-unknown return -1");
        CHECK(hw_core_pwr_sum_mw(cp, 4) == 11500,
              "hw_core_pwr_sum_mw: sums valid cores and skips -1");

        /* Verify VDDCR_MISC (0x058) and total IOD sum (0x054..0x064) */
        unsigned char pm[0x580];
        memset(pm, 0, sizeof pm);
        float f;
        f = 30.0f; memcpy(pm + 0x050, &f, 4);
        f = 12.0f; memcpy(pm + 0x054, &f, 4);
        f = 5.5f;  memcpy(pm + 0x058, &f, 4);
        f = 3.3f;  memcpy(pm + 0x05c, &f, 4);
        f = 1.0f;  memcpy(pm + 0x060, &f, 4);
        f = 0.2f;  memcpy(pm + 0x064, &f, 4);
        f = 52.0f; memcpy(pm + 0x068, &f, 4);
        hw_smu_pm_t parsed;
        CHECK(hw_parse_ryzen_smu_pm(0x00540208u, pm, sizeof pm, &parsed) == 0 &&
              parsed.pkg_mw == 52000 && parsed.cores_mw == 30000 &&
              parsed.soc_mw == 12000 && parsed.misc_mw == 5500 &&
              parsed.iod_mw == 22000,
              "hw_parse_ryzen_smu_pm: parses VDDCR_MISC and total IOD sum");
    }

    profile_delete("cool85");
    char sp[360];
    settings_file(sp, sizeof sp); unlink(sp);
    snprintf(sp, sizeof sp, "%s/modes.ini", tmp); unlink(sp);
    snprintf(sp, sizeof sp, "%s/profiles", tmp); rmdir(sp);
    snprintf(sp, sizeof sp, "%s/fan_curves", tmp); rmdir(sp);
    rmdir(tmp);
}

static void check_hw_cache_isolation(void)
{
    hw_cache_reset(NULL);

    hw_state_t hw1, hw2;
    memset(&hw1, 0x5a, sizeof hw1);
    memset(&hw2, 0, sizeof hw2);
    hw_cache_reset(&hw2);

    snprintf(hw1.paths.cpu_temp, sizeof hw1.paths.cpu_temp, "/sys/class/hwmon/hwmon3");
    snprintf(hw1.paths.amdgpu_dev, sizeof hw1.paths.amdgpu_dev, "/sys/class/drm/card1/device");
    snprintf(hw1.paths.gpu_rt, sizeof hw1.paths.gpu_rt, "/sys/bus/pci/devices/0000:01:00.0/power/runtime_status");
    hw1.paths.gpu_rt_looked = true;
    hw1.cache.gpu_temp = 62;
    hw1.cache.gpu_temp_mc = 62500;
    hw1.cache.gpu_mw = 25000;
    hw1.cache.gpu_mhz = 1800;
    hw1.cache.gpu_util = 45;
    hw1.cache.gpu_vu = 1024;
    hw1.cache.gpu_vt = 8192;
    hw1.cache.gpu_mem_mhz = 9000;
    hw1.cache.gpu_vid_mhz = 1500;
    hw1.cache.gpu_mem_util = 22;
    hw1.cache.gpu_enc_util = 5;
    hw1.cache.gpu_dec_util = 10;
    hw1.cache.gpu_pwr_limit_mw = 115000;
    hw1.cache.gpu_pcie_gen = 4;
    hw1.cache.gpu_pcie_width = 8;
    hw1.cache.gpu_tlimit_c = 25;
    snprintf(hw1.cache.gpu_pstate, sizeof hw1.cache.gpu_pstate, "P2");
    hw1.cache.gpu_reasons = 0x3u;
    hw1.cache.gpu_query_tier = 2;
    hw1.cache.gpu_last_ms = 123456;
    hw1.cache.k10_ccd_ch[0] = 3;
    hw1.cache.k10_ccd_ch[1] = 4;
    snprintf(hw1.cache.k10_ccd_base, sizeof hw1.cache.k10_ccd_base, "/sys/class/hwmon/hwmon3");
    snprintf(hw1.cache.coretemp_base, sizeof hw1.cache.coretemp_base, "/sys/class/hwmon/hwmon1");
    hw1.cache.coretemp_pkg_ch = 1;
    hw1.cache.coretemp_core_n = 2;
    hw1.cache.smu_ver = 0x00540208u;
    hw1.cache.smu_retry_ms = 9999;
    hw1.cache.stat_busy[0] = 500;
    hw1.cache.stat_total[0] = 1000;
    hw1.cache.stat_primed = true;
    hw1.cache.sweep_last_full_ms = 8888;
    snprintf(hw1.paths.rapl_msr, sizeof hw1.paths.rapl_msr, "/sys/class/powercap/intel-rapl:0");
    snprintf(hw1.paths.rapl_mmio, sizeof hw1.paths.rapl_mmio, "/sys/class/powercap/intel-rapl-mmio:0");
    snprintf(hw1.paths.rapl_core, sizeof hw1.paths.rapl_core, "/sys/class/powercap/intel-rapl:0:0");
    snprintf(hw1.paths.rapl_uncore, sizeof hw1.paths.rapl_uncore, "/sys/class/powercap/intel-rapl:0:1");
    snprintf(hw1.paths.tcc_cur, sizeof hw1.paths.tcc_cur, "/sys/class/thermal/cooling_device0/cur_state");
    snprintf(hw1.paths.igpu_card, sizeof hw1.paths.igpu_card, "/sys/class/drm/card0");
    snprintf(hw1.paths.igpu_hwmon, sizeof hw1.paths.igpu_hwmon, "/sys/class/hwmon/hwmon3");
    hw1.paths.igpu_looked = true;
    hw1.cache.rapl_msr_pl1 = 0;
    hw1.cache.rapl_msr_pl2 = 1;
    hw1.cache.rapl_mmio_pl1 = 0;
    hw1.cache.rapl_mmio_pl2 = 1;
    hw1.cache.rapl_prev_uj[0] = 123456ULL;
    hw1.cache.rapl_max_uj[0] = 999999ULL;
    hw1.cache.rapl_prev_ms[0] = 7777;
    hw1.cache.rapl_primed[0] = true;
    hw1.cache.rapl_energy_denied[0] = true;
    hw1.cache.rapl_energy_denied[1] = true;
    hw1.paths.igpu_hwmon_looked = true;

    /* Mutating hw1 leaves hw2 untouched */
    CHECK(hw2.paths.cpu_temp[0] == '\0' && hw2.paths.amdgpu_dev[0] == '\0' &&
          !hw2.paths.gpu_rt_looked && hw2.paths.rapl_msr[0] == '\0' &&
          hw2.paths.tcc_cur[0] == '\0' && hw2.paths.igpu_card[0] == '\0' &&
          !hw2.paths.igpu_looked && !hw2.paths.igpu_hwmon_looked,
          "hw_cache_reset: second instance paths stay clean");
    CHECK(hw2.cache.gpu_temp == -1 && hw2.cache.k10_ccd_ch[0] == -1 &&
          hw2.cache.coretemp_pkg_ch == -1 && hw2.cache.coretemp_core_n == 0 &&
          hw2.cache.stat_busy[0] == -1 && !hw2.cache.stat_primed &&
          hw2.cache.smu_ver == 0 && hw2.cache.sweep_last_full_ms == 0 &&
          hw2.cache.rapl_msr_pl1 == -1 && hw2.cache.rapl_mmio_pl2 == -1 &&
          !hw2.cache.rapl_primed[0] && !hw2.cache.rapl_energy_denied[0] &&
          !hw2.cache.rapl_energy_denied[1],
          "hw_cache_reset: second instance cache stays isolated");

    hw_cache_reset(&hw1);
    CHECK(hw1.paths.cpu_temp[0] == '\0' && hw1.paths.amdgpu_dev[0] == '\0' &&
          hw1.paths.gpu_rt[0] == '\0' && !hw1.paths.gpu_rt_looked &&
          hw1.paths.rapl_msr[0] == '\0' && hw1.paths.rapl_mmio[0] == '\0' &&
          hw1.paths.rapl_core[0] == '\0' && hw1.paths.rapl_uncore[0] == '\0' &&
          hw1.paths.tcc_cur[0] == '\0' && hw1.paths.igpu_card[0] == '\0' &&
          hw1.paths.igpu_hwmon[0] == '\0' && !hw1.paths.igpu_looked &&
          !hw1.paths.igpu_hwmon_looked,
          "hw_cache_reset: clears all cached device paths");
    CHECK(hw1.cache.gpu_temp == -1 && hw1.cache.gpu_temp_mc == -1 &&
          hw1.cache.gpu_mw == -1 &&
          hw1.cache.gpu_mhz == -1 && hw1.cache.gpu_util == -1 &&
          hw1.cache.gpu_vu == -1 && hw1.cache.gpu_vt == -1 &&
          hw1.cache.gpu_mem_mhz == -1 && hw1.cache.gpu_vid_mhz == -1 &&
          hw1.cache.gpu_mem_util == -1 && hw1.cache.gpu_enc_util == -1 &&
          hw1.cache.gpu_dec_util == -1 && hw1.cache.gpu_pwr_limit_mw == -1 &&
          hw1.cache.gpu_pcie_gen == -1 && hw1.cache.gpu_pcie_width == -1 &&
          hw1.cache.gpu_tlimit_c == -1 &&
          hw1.cache.gpu_pstate[0] == '\0' && hw1.cache.gpu_reasons == 0 &&
          hw1.cache.gpu_query_tier == 0 && hw1.cache.gpu_last_ms == 0,
          "hw_cache_reset: resets GPU query cache to sentinels");
    CHECK(hw1.cache.k10_ccd_ch[0] == -1 && hw1.cache.k10_ccd_ch[1] == -1 &&
          hw1.cache.k10_ccd_base[0] == '\0' &&
          hw1.cache.coretemp_base[0] == '\0' &&
          hw1.cache.coretemp_pkg_ch == -1 && hw1.cache.coretemp_core_n == 0 &&
          hw1.cache.smu_ver == 0 && hw1.cache.smu_retry_ms == 0 &&
          hw1.cache.stat_busy[0] == -1 && hw1.cache.stat_total[0] == -1 &&
          hw1.cache.stat_busy[HW_CPU_MAX - 1] == -1 &&
          !hw1.cache.stat_primed && hw1.cache.sweep_last_full_ms == 0 &&
          hw1.cache.rapl_msr_pl1 == -1 && hw1.cache.rapl_msr_pl2 == -1 &&
          hw1.cache.rapl_mmio_pl1 == -1 && hw1.cache.rapl_mmio_pl2 == -1 &&
          hw1.cache.rapl_prev_uj[0] == 0 && hw1.cache.rapl_max_uj[0] == 0 &&
          hw1.cache.rapl_prev_ms[0] == 0 && !hw1.cache.rapl_primed[0] &&
          !hw1.cache.rapl_energy_denied[0] && !hw1.cache.rapl_energy_denied[1] &&
          !hw1.cache.rapl_energy_denied[2],
          "hw_cache_reset: resets k10temp/coretemp/SMU/RAPL/stat/sweep caches");
}

static void check_intel_and_hybrid_parse(void)
{
    /* 1. CPU vendor detection + temp src labels */
    CHECK(hw_parse_cpu_vendor("processor\t: 0\nvendor_id\t: GenuineIntel\n") == HW_CPU_INTEL,
          "vendor: GenuineIntel");
    CHECK(hw_parse_cpu_vendor("processor\t: 0\nvendor_id\t: AuthenticAMD\n") == HW_CPU_AMD,
          "vendor: AuthenticAMD");
    CHECK(hw_parse_cpu_vendor("processor\t: 0\nvendor_id\t: OtherCPU\n") == HW_CPU_UNKNOWN &&
          hw_parse_cpu_vendor("") == HW_CPU_UNKNOWN &&
          hw_parse_cpu_vendor(NULL) == HW_CPU_UNKNOWN,
          "vendor: unknown/empty/null");
    CHECK(!strcmp(hw_cpu_vendor_name(HW_CPU_AMD), "amd") &&
          !strcmp(hw_cpu_vendor_name(HW_CPU_INTEL), "intel") &&
          !strcmp(hw_cpu_vendor_name(HW_CPU_UNKNOWN), "unknown"),
          "vendor names");
    CHECK(!strcmp(hw_temp_src_name(HW_TEMP_K10TEMP), "k10temp") &&
          !strcmp(hw_temp_src_name(HW_TEMP_CORETEMP), "coretemp") &&
          hw_temp_src_name(HW_TEMP_NONE) == NULL,
          "temp src names");

    /* 2. coretemp hwmon label parser */
    {
        int id = -99;
        CHECK(hw_parse_coretemp_label("Package id 0", &id) == 0 && id == 0,
              "coretemp: Package id 0");
        CHECK(hw_parse_coretemp_label("Package id 1\n", &id) == 0 && id == 1,
              "coretemp: Package id 1 with newline");
        CHECK(hw_parse_coretemp_label("Core 0", &id) == 1 && id == 0,
              "coretemp: Core 0");
        CHECK(hw_parse_coretemp_label("Core 16\n", &id) == 1 && id == 16,
              "coretemp: Core 16");
        CHECK(hw_parse_coretemp_label("Core 24 ", &id) == 1 && id == 24,
              "coretemp: Core 24 trailing space");
        CHECK(hw_parse_coretemp_label("Core -1", &id) == -1 &&
              hw_parse_coretemp_label("Core 4x", &id) == -1 &&
              hw_parse_coretemp_label("Package id x", &id) == -1 &&
              hw_parse_coretemp_label("Tctl", &id) == -1 &&
              hw_parse_coretemp_label("", &id) == -1 &&
              hw_parse_coretemp_label(NULL, &id) == -1,
              "coretemp: rejects invalid/null labels");
    }

    /* 3. Intel no_turbo boost evaluation */
    CHECK(hw_eval_cpu_boost_ex(-1, 0, 0, 0), "intel no_turbo=0 -> boost on");
    CHECK(!hw_eval_cpu_boost_ex(-1, 0, 0, 1), "intel no_turbo=1 -> boost off");
    CHECK(!hw_eval_cpu_boost_ex(0, 0, 0, 0), "cpufreq/boost=0 overrides no_turbo=0");
    CHECK(!hw_eval_cpu_boost_ex(-1, 0, 0, -1), "all boost nodes absent -> off");

    /* 4. EPP default + unknown handling */
    CHECK(hw_epp_from_name("default") == HW_EPP_DEFAULT &&
          !strcmp(hw_epp_name(HW_EPP_DEFAULT), "default"),
          "epp default roundtrip");
    CHECK(hw_epp_from_name("128") == HW_EPP_UNKNOWN &&
          hw_epp_from_name("garbage") == HW_EPP_UNKNOWN &&
          hw_epp_from_name(NULL) == HW_EPP_UNKNOWN &&
          !strcmp(hw_epp_name(HW_EPP_UNKNOWN), "--"),
          "epp unknown/numeric stays honest HW_EPP_UNKNOWN -> '--'");

    /* 5. Hybrid topology classification + grouping + v3 fingerprints */
    /* 5a. Intel Raptor Lake: 6P (0..11 adj SMT) + 8E (12..19 no SMT), 1 shared L3 */
    {
        int ids[20], cpu_max[HW_CPU_MAX] = {0};
        const char *sib[20], *l3[20];
        char sbuf[20][32];
        for (int i = 0; i < 20; i++) {
            ids[i] = i;
            l3[i] = "0-19";
            if (i < 12) {
                int p = (i / 2) * 2;
                snprintf(sbuf[i], sizeof sbuf[i], "%d,%d", p, p + 1);
                cpu_max[i] = 5000;
            } else {
                snprintf(sbuf[i], sizeof sbuf[i], "%d", i);
                cpu_max[i] = 3700;
            }
            sib[i] = sbuf[i];
        }
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        hw.cpu_vendor = HW_CPU_INTEL;
        hw.cpu_n = 20;
        memcpy(hw.cpu_ids, ids, sizeof ids);
        hw.core_n = hw_topology_group_ex(
            HW_CPU_INTEL, ids, sib, l3, cpu_max, 20, "0-11", "12-19",
            hw.core_cpu, hw.core_sib, hw.core_grp, hw.core_kind,
            hw.grp_kind, hw.grp_tok, hw.grp_label, &hw.grp_n, &hw.topo_odd);
        CHECK(!hw.topo_odd && hw.core_n == 14 && hw.grp_n == 2,
              "raptor: 14 cores, 2 groups");
        CHECK(hw.grp_kind[0] == HW_CORE_P && hw.grp_kind[1] == HW_CORE_E &&
              !strcmp(hw.grp_tok[0], "p") && !strcmp(hw.grp_tok[1], "e") &&
              !strcmp(hw.grp_label[0], "P-CORES") &&
              !strcmp(hw.grp_label[1], "E-CORES"),
              "raptor: P-CORES/E-CORES tokens and labels");
        CHECK(hw_grp_resolve(&hw, "p") == 0 && hw_grp_resolve(&hw, "P") == 0 &&
              hw_grp_resolve(&hw, "0") == 0 && hw_grp_resolve(&hw, "e") == 1 &&
              hw_grp_resolve(&hw, "1") == 1 && hw_grp_resolve(&hw, "lpe") == -1 &&
              hw_grp_resolve(&hw, "ccd0") == -1 && hw_grp_resolve(&hw, "2") == -1,
              "raptor: hw_grp_resolve exact symbolic & numeric matches");
        char fp[64];
        hw_topology_fingerprint(&hw, fp, sizeof fp);
        CHECK(!strcmp(fp, "20t/14c/6P+8E/adj"), "raptor: v3 fingerprint 20t/14c/6P+8E/adj");
    }

    /* 5b. Intel Core Ultra (Meteor Lake): 6P + 8E + 2 LP-E (no L3) */
    {
        int ids[22], cpu_max[HW_CPU_MAX] = {0};
        const char *sib[22], *l3[22];
        char sbuf[22][32];
        for (int i = 0; i < 22; i++) {
            ids[i] = i;
            if (i < 12) {
                int p = (i / 2) * 2;
                snprintf(sbuf[i], sizeof sbuf[i], "%d,%d", p, p + 1);
                l3[i] = "0-19";
                cpu_max[i] = 4800;
            } else if (i < 20) {
                snprintf(sbuf[i], sizeof sbuf[i], "%d", i);
                l3[i] = "0-19";
                cpu_max[i] = 3800;
            } else {
                snprintf(sbuf[i], sizeof sbuf[i], "%d", i);
                l3[i] = ""; /* LP-E SoC tile has no shared L3 */
                cpu_max[i] = 2500;
            }
            sib[i] = sbuf[i];
        }
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        hw.cpu_vendor = HW_CPU_INTEL;
        hw.cpu_n = 22;
        memcpy(hw.cpu_ids, ids, sizeof ids);
        hw.core_n = hw_topology_group_ex(
            HW_CPU_INTEL, ids, sib, l3, cpu_max, 22, "0-11", "12-21",
            hw.core_cpu, hw.core_sib, hw.core_grp, hw.core_kind,
            hw.grp_kind, hw.grp_tok, hw.grp_label, &hw.grp_n, &hw.topo_odd);
        CHECK(!hw.topo_odd && hw.core_n == 16 && hw.grp_n == 3,
              "ultra: 16 cores, 3 groups (P/E/LP-E)");
        CHECK(hw.grp_kind[0] == HW_CORE_P && hw.grp_kind[1] == HW_CORE_E &&
              hw.grp_kind[2] == HW_CORE_LPE &&
              !strcmp(hw.grp_tok[2], "lpe") && !strcmp(hw.grp_label[2], "LP-E") &&
              hw_grp_resolve(&hw, "lpe") == 2,
              "ultra: LP-E group detected via missing L3");
        char fp[64];
        hw_topology_fingerprint(&hw, fp, sizeof fp);
        CHECK(!strcmp(fp, "22t/16c/6P+8E+2L/adj"), "ultra: v3 fingerprint 22t/16c/6P+8E+2L/adj");
    }

    /* 5c. Intel fallback without cpu_core/cpu_atom sysfs masks */
    {
        int ccpu[4] = { 0, 2, 4, 5 };
        int cmax_gap[4] = { 5000, 5000, 3700, 3700 };
        int cmax_flat[4] = { 5000, 5000, 4800, 4800 };
        bool has_l3[4] = { true, true, true, true };
        hw_core_kind_t k[4];
        hw_classify_cores(HW_CPU_INTEL, ccpu, cmax_gap, has_l3, 4, NULL, NULL, k);
        CHECK(k[0] == HW_CORE_P && k[2] == HW_CORE_E,
              "intel fallback: >=15% max gap splits P/E");
        hw_classify_cores(HW_CPU_INTEL, ccpu, cmax_flat, has_l3, 4, NULL, NULL, k);
        CHECK(k[0] == HW_CORE_STD && k[2] == HW_CORE_STD,
              "intel fallback: <15% gap stays STD");

        /* 3-tier Core Ultra fallback without cpu_core/cpu_atom:
         * P=4800, E=3800 (L3), LP-E=2500 (no L3) must NOT promote E to P! */
        int ucpu[6] = { 0, 2, 4, 5, 6, 7 };
        int umax[6] = { 4800, 4800, 3800, 3800, 2500, 2500 };
        bool ul3[6] = { true, true, true, true, false, false };
        hw_core_kind_t uk[6];
        hw_classify_cores(HW_CPU_INTEL, ucpu, umax, ul3, 6, NULL, NULL, uk);
        CHECK(uk[0] == HW_CORE_P && uk[1] == HW_CORE_P &&
              uk[2] == HW_CORE_E && uk[3] == HW_CORE_E &&
              uk[4] == HW_CORE_LPE && uk[5] == HW_CORE_LPE,
              "intel fallback: 3-tier Core Ultra separates LP-E first so E stays E");

        /* Unreadable core_max == 0 stays STD (never misclassified as E/ZEN-C) */
        int zcpu[4] = { 0, 2, 4, 5 };
        int zmax[4] = { 5000, 5000, 3500, 0 };
        bool zl3[4] = { true, true, true, true };
        hw_core_kind_t zk[4];
        hw_classify_cores(HW_CPU_INTEL, zcpu, zmax, zl3, 4, NULL, NULL, zk);
        CHECK(zk[0] == HW_CORE_P && zk[2] == HW_CORE_E && zk[3] == HW_CORE_STD,
              "intel fallback: unreadable core_max=0 stays STD");
        hw_classify_cores(HW_CPU_AMD, zcpu, zmax, zl3, 4, NULL, NULL, zk);
        CHECK(zk[0] == HW_CORE_ZEN && zk[2] == HW_CORE_ZENC && zk[3] == HW_CORE_STD,
              "amd hybrid: unreadable core_max=0 stays STD");
    }

    /* 5d. AMD Strix Point (4 Zen5 + 8 Zen5c, 2 L3 domains) */
    {
        int ids[24], cpu_max[HW_CPU_MAX] = {0};
        const char *sib[24], *l3[24];
        char sbuf[24][16];
        for (int i = 0; i < 24; i++) {
            ids[i] = i;
            int core = i % 12;
            snprintf(sbuf[i], sizeof sbuf[i], "%d,%d", core, core + 12);
            sib[i] = sbuf[i];
            if (core < 4) {
                l3[i] = "0-3,12-15";
                cpu_max[i] = 5100;
            } else {
                l3[i] = "4-11,16-23";
                cpu_max[i] = 3300;
            }
        }
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        hw.cpu_vendor = HW_CPU_AMD;
        hw.cpu_n = 24;
        memcpy(hw.cpu_ids, ids, sizeof ids);
        hw.core_n = hw_topology_group_ex(
            HW_CPU_AMD, ids, sib, l3, cpu_max, 24, NULL, NULL,
            hw.core_cpu, hw.core_sib, hw.core_grp, hw.core_kind,
            hw.grp_kind, hw.grp_tok, hw.grp_label, &hw.grp_n, &hw.topo_odd);
        CHECK(!hw.topo_odd && hw.core_n == 12 && hw.grp_n == 2 &&
              hw.grp_kind[0] == HW_CORE_ZEN && hw.grp_kind[1] == HW_CORE_ZENC &&
              !strcmp(hw.grp_tok[0], "zen") && !strcmp(hw.grp_tok[1], "zenc") &&
              !strcmp(hw.grp_label[0], "ZEN") && !strcmp(hw.grp_label[1], "ZEN-C"),
              "strix: 4Z+8Zc tokens and labels");
        char fp[64];
        hw_topology_fingerprint(&hw, fp, sizeof fp);
        CHECK(!strcmp(fp, "24t/12c/4Z+8Zc"), "strix: v3 fingerprint 24t/12c/4Z+8Zc");
    }

    /* 5e. AMD Phoenix 2 (2 Zen4 + 4 Zen4c sharing ONE L3 domain!) */
    {
        int ids[12], cpu_max[HW_CPU_MAX] = {0};
        const char *sib[12], *l3[12];
        char sbuf[12][16];
        for (int i = 0; i < 12; i++) {
            ids[i] = i;
            int core = i % 6;
            snprintf(sbuf[i], sizeof sbuf[i], "%d,%d", core, core + 6);
            sib[i] = sbuf[i];
            l3[i] = "0-11"; /* single shared L3! */
            cpu_max[i] = (core < 2) ? 4900 : 3500;
        }
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        hw.cpu_vendor = HW_CPU_AMD;
        hw.cpu_n = 12;
        memcpy(hw.cpu_ids, ids, sizeof ids);
        hw.core_n = hw_topology_group_ex(
            HW_CPU_AMD, ids, sib, l3, cpu_max, 12, NULL, NULL,
            hw.core_cpu, hw.core_sib, hw.core_grp, hw.core_kind,
            hw.grp_kind, hw.grp_tok, hw.grp_label, &hw.grp_n, &hw.topo_odd);
        CHECK(!hw.topo_odd && hw.core_n == 6 && hw.grp_n == 2 &&
              hw.grp_kind[0] == HW_CORE_ZEN && hw.grp_kind[1] == HW_CORE_ZENC &&
              !strcmp(hw.grp_tok[0], "zen") && !strcmp(hw.grp_tok[1], "zenc"),
              "phoenix2: 2Z+4Zc splits into 2 groups despite single shared L3");
        char fp[64];
        hw_topology_fingerprint(&hw, fp, sizeof fp);
        CHECK(!strcmp(fp, "12t/6c/2Z+4Zc"), "phoenix2: v3 fingerprint 12t/6c/2Z+4Zc");
    }

    /* 5f. AMD X3D (5250 vs 5450 MHz = 3.7% gap): must stay STD dual-CCD! */
    {
        int ids[16], cpu_max[HW_CPU_MAX] = {0};
        const char *sib[16], *l3[16];
        char sbuf[16][16];
        for (int i = 0; i < 16; i++) {
            ids[i] = i;
            int core = i % 8;
            snprintf(sbuf[i], sizeof sbuf[i], "%d,%d", core, core + 8);
            sib[i] = sbuf[i];
            l3[i] = (core < 4) ? "0-3,8-11" : "4-7,12-15";
            cpu_max[i] = (core < 4) ? 5250 : 5450;
        }
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        hw.cpu_vendor = HW_CPU_AMD;
        hw.cpu_n = 16;
        memcpy(hw.cpu_ids, ids, sizeof ids);
        hw.core_n = hw_topology_group_ex(
            HW_CPU_AMD, ids, sib, l3, cpu_max, 16, NULL, NULL,
            hw.core_cpu, hw.core_sib, hw.core_grp, hw.core_kind,
            hw.grp_kind, hw.grp_tok, hw.grp_label, &hw.grp_n, &hw.topo_odd);
        CHECK(!hw.topo_odd && hw.core_n == 8 && hw.grp_n == 2 &&
              hw.grp_kind[0] == HW_CORE_STD && hw.grp_kind[1] == HW_CORE_STD &&
              !strcmp(hw.grp_tok[0], "ccd0") && !strcmp(hw.grp_tok[1], "ccd1") &&
              !strcmp(hw.grp_label[0], "CCD1") && !strcmp(hw.grp_label[1], "CCD2"),
              "amd x3d: 3.7% V-Cache clock gap stays STD CCD1/CCD2 (not hybrid)");
        char fp[64];
        hw_topology_fingerprint(&hw, fp, sizeof fp);
        CHECK(!strcmp(fp, "16t/8c/4+4"), "amd x3d: fingerprint stays 16t/8c/4+4");
    }
}

static void check_intel_phase_b_parse(void)
{
    /* 1. RAPL µW -> W and dual-domain effective min */
    CHECK(hw_rapl_uw_to_w(0ULL) == -1 &&
          hw_rapl_uw_to_w(5000000ULL) == -1 &&
          hw_rapl_uw_to_w(5999999ULL) == -1 &&
          hw_rapl_uw_to_w(6000000ULL) == 6 &&
          hw_rapl_uw_to_w(45000000ULL) == 45 &&
          hw_rapl_uw_to_w(500000000ULL) == 500 &&
          hw_rapl_uw_to_w(501000000ULL) == -1 &&
          hw_rapl_uw_to_w(UINT64_MAX) == -1,
          "hw_rapl_uw_to_w bounds and overflow safety");
    CHECK(hw_rapl_effective_w(45, 65) == 45 &&
          hw_rapl_effective_w(65, 45) == 45 &&
          hw_rapl_effective_w(45, -1) == 45 &&
          hw_rapl_effective_w(-1, 65) == 65 &&
          hw_rapl_effective_w(-1, -1) == -1 &&
          hw_rapl_effective_w(0, 0) == -1,
          "hw_rapl_effective_w picks tighter valid domain");

    /* 2. RAPL energy_uj wrap-around & spike rejection */
    CHECK(hw_rapl_delta_mw(100000000ULL, 145000000ULL, 262143328850ULL, 1000) == 45000 &&
          hw_rapl_delta_mw(0ULL, 11250000ULL, 262143328850ULL, 250) == 45000 &&
          hw_rapl_delta_mw(5000ULL, 5000ULL, 262143328850ULL, 500) == 0,
          "hw_rapl_delta_mw normal and idle deltas");
    CHECK(hw_rapl_delta_mw(262140000000ULL, 10000000ULL, 262143328850ULL, 1000) == 13329,
          "hw_rapl_delta_mw counter wrap-around");
    CHECK(hw_rapl_delta_mw(262140000000ULL, 10000000ULL, 0ULL, 1000) == -1 &&
          hw_rapl_delta_mw(262140000000ULL, 10000000ULL, 262140000000ULL, 1000) == -1,
          "hw_rapl_delta_mw rejects wrap without valid max_range_uj");
    CHECK(hw_rapl_delta_mw(0ULL, 10000000ULL, 262143328850ULL, 0) == -1 &&
          hw_rapl_delta_mw(0ULL, 10000000ULL, 262143328850ULL, -10) == -1 &&
          hw_rapl_delta_mw(0ULL, 10000000ULL, 262143328850ULL, 30000) == -1 &&
          hw_rapl_delta_mw(0ULL, 600000000ULL, 262143328850ULL, 1000) == -1,
          "hw_rapl_delta_mw rejects bad dt_ms and >500 W spikes");

    /* 3. Intel TCC Offset pure conversions */
    CHECK(hw_tcc_target_to_offset(85, 100, 63) == 15 &&
          hw_tcc_target_to_offset(100, 100, 63) == 0 &&
          hw_tcc_target_to_offset(50, 100, 63) == 50 &&
          hw_tcc_target_to_offset(49, 100, 63) == -1 &&
          hw_tcc_target_to_offset(101, 100, 63) == -1,
          "hw_tcc_target_to_offset TjMax=100 max_offset=63");
    CHECK(hw_tcc_target_to_offset(110, 110, 15) == 0 &&
          hw_tcc_target_to_offset(100, 110, 15) == 10 &&
          hw_tcc_target_to_offset(95, 110, 15) == 15 &&
          hw_tcc_target_to_offset(94, 110, 15) == -1 &&
          hw_tcc_target_to_offset(111, 110, 15) == -1,
          "hw_tcc_target_to_offset TjMax=110 max_offset=15");
    CHECK(hw_tcc_target_to_offset(85, -1, 15) == -1 &&
          hw_tcc_target_to_offset(85, 100, 0) == -1 &&
          hw_tcc_target_to_offset(85, 100, 64) == -1,
          "hw_tcc_target_to_offset rejects invalid TjMax or max_offset");
    CHECK(hw_tcc_offset_to_target(10, 100) == 90 &&
          hw_tcc_offset_to_target(0, 110) == 110 &&
          hw_tcc_offset_to_target(-1, 100) == -1 &&
          hw_tcc_offset_to_target(64, 100) == -1 &&
          hw_tcc_offset_to_target(10, -1) == -1,
          "hw_tcc_offset_to_target roundtrip and guards");

    /* 4. iGPU driver names & Intel hw_apu_ppt_mw isolation */
    CHECK(!strcmp(hw_igpu_drv_name(HW_IGPU_AMDGPU), "amdgpu") &&
          !strcmp(hw_igpu_drv_name(HW_IGPU_I915), "i915") &&
          !strcmp(hw_igpu_drv_name(HW_IGPU_XE), "xe") &&
          hw_igpu_drv_name(HW_IGPU_NONE) == NULL,
          "hw_igpu_drv_name mapping");
    {
        hw_state_t hw;
        memset(&hw, 0, sizeof hw);
        hw.cpu_vendor = HW_CPU_INTEL;
        hw.cpu_pkg_mw = -1;
        hw.igpu_mw = 8000; /* Intel xe iGPU-only power must NOT become PKG PWR */
        CHECK(hw_apu_ppt_mw(&hw) == -1,
              "hw_apu_ppt_mw on Intel ignores xe igpu_mw when cpu_pkg_mw absent");
        hw.cpu_pkg_mw = 42000;
        CHECK(hw_apu_ppt_mw(&hw) == 42000,
              "hw_apu_ppt_mw on Intel returns intel-rapl cpu_pkg_mw");
    }
}

static void check_step1_fixes_parse(void)
{
    /* B3: asusctl 6.x exit-0 error output detection */
    CHECK(ctrl_asusctl_out_ok(0, "") == 0 &&
          ctrl_asusctl_out_ok(0, NULL) == 0 &&
          ctrl_asusctl_out_ok(0, "Profile set to Balanced\n") == 0,
          "ctrl_asusctl_out_ok accepts clean exit-0 output");
    CHECK(ctrl_asusctl_out_ok(1, "") == -1 &&
          ctrl_asusctl_out_ok(0, "[ERROR asusctl] org.freedesktop.DBus.Error.Failed") == -1 &&
          ctrl_asusctl_out_ok(0, "Error: NotSupported") == -1 &&
          ctrl_asusctl_out_ok(0, "Failed to connect to asusd") == -1 &&
          ctrl_asusctl_out_ok(0, "NotSupported") == -1 &&
          ctrl_asusctl_out_ok(0, "Not supported on this device") == -1 &&
          ctrl_asusctl_out_ok(0, "MethodError: invalid args") == -1,
          "ctrl_asusctl_out_ok catches non-zero rc and asusctl 6.x exit-0 errors");

    /* B5: ACPI platform_profile low-power / quiet parsing & token resolution */
    CHECK(hw_profile_from_acpi("quiet\n") == HW_QUIET &&
          hw_profile_from_acpi("low-power\n") == HW_QUIET &&
          hw_profile_from_acpi("  low-power  ") == HW_QUIET &&
          hw_profile_from_acpi("balanced\n") == HW_BALANCED &&
          hw_profile_from_acpi("performance") == HW_PERFORMANCE,
          "hw_profile_from_acpi parses quiet, low-power, balanced, performance");
    CHECK(hw_profile_from_acpi("low-power-extra") == -1 &&
          hw_profile_from_acpi("quiet2") == -1 &&
          hw_profile_from_acpi("") == -1 &&
          hw_profile_from_acpi(NULL) == -1,
          "hw_profile_from_acpi rejects partial or empty tokens");
    CHECK(!strcmp(hw_acpi_profile_token(HW_QUIET, "quiet balanced performance"), "quiet") &&
          !strcmp(hw_acpi_profile_token(HW_QUIET, "low-power balanced performance"), "low-power") &&
          !strcmp(hw_acpi_profile_token(HW_QUIET, "low-power quiet balanced"), "quiet") &&
          !strcmp(hw_acpi_profile_token(HW_QUIET, "low-power-x balanced"), "quiet") &&
          !strcmp(hw_acpi_profile_token(HW_QUIET, NULL), "quiet") &&
          !strcmp(hw_acpi_profile_token(HW_BALANCED, "low-power balanced"), "balanced") &&
          !strcmp(hw_acpi_profile_token(HW_PERFORMANCE, "low-power performance"), "performance"),
          "hw_acpi_profile_token picks quiet vs low-power from choices");

    /* B8: Fan RPM EC glitch upper-bound sanitizer */
    CHECK(hw_sanitize_fan_rpm(0) == 0 &&
          hw_sanitize_fan_rpm(2800) == 2800 &&
          hw_sanitize_fan_rpm(HW_FAN_RPM_MAX) == HW_FAN_RPM_MAX &&
          hw_sanitize_fan_rpm(HW_FAN_RPM_MAX + 1) == -1 &&
          hw_sanitize_fan_rpm(25500) == -1 &&
          hw_sanitize_fan_rpm(65535) == -1 &&
          hw_sanitize_fan_rpm(-1) == -1,
          "hw_sanitize_fan_rpm filters negative and >10400 RPM EC glitches");
}

static void check_v0170_smu_cpuid_and_pm(void)
{
    /* 1. /proc/cpuinfo family + model parser (must ignore "model name") */
    int fam = -1, mod = -1;
    static const char CI_DR[] =
        "processor\t: 0\n"
        "vendor_id\t: AuthenticAMD\n"
        "model name\t: AMD Ryzen 9 8940HX\n"
        "cpu family\t: 25\n"
        "model\t\t: 97\n";
    CHECK(hw_parse_cpu_fam_model(CI_DR, &fam, &mod) == 0 && fam == 25 && mod == 97,
          "cpuinfo fam/model parses Dragon Range ignoring earlier model name");
    static const char CI_FR[] = "cpu family : 26\nmodel : 68\n";
    CHECK(hw_parse_cpu_fam_model(CI_FR, &fam, &mod) == 0 && fam == 26 && mod == 68,
          "cpuinfo fam/model parses Fire Range (26/68)");
    CHECK(hw_parse_cpu_fam_model("model name : 99\n", &fam, &mod) != 0 &&
          fam == -1 && mod == -1 &&
          hw_parse_cpu_fam_model(NULL, &fam, &mod) != 0,
          "cpuinfo fam/model rejects missing fields and NULL");

    /* 2. CPUID SMU opcode table across Zen 2..5 + RSMU STAPM fallback */
    unsigned os = 0, op = 0, of = 0, ot = 0, rs = 0;
    CHECK(hw_ryzen_smu_cpuid_ops(0x19, 0x61, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x4fu && op == 0x5fu && of == 0x3eu && ot == 0x3fu && rs == 0u,
          "cpuid ops: Dragon Range (0x19/0x61) Group B");
    CHECK(hw_ryzen_smu_cpuid_ops(0x1a, 0x44, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x4fu && op == 0x5fu && of == 0x3eu && ot == 0x3fu && rs == 0u,
          "cpuid ops: Fire Range (0x1A/0x44) Group B");
    CHECK(hw_ryzen_smu_cpuid_ops(0x17, 0x60, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && op == 0x16u && of == 0x15u && ot == 0x19u && rs == 0x31u,
          "cpuid ops: Renoir (0x17/0x60) Group A + RSMU 0x31");
    CHECK(hw_ryzen_smu_cpuid_ops(0x19, 0x44, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && op == 0x16u && of == 0x15u && ot == 0x19u && rs == 0x31u,
          "cpuid ops: Rembrandt-R (0x19/0x44) Group A + RSMU 0x31");
    CHECK(hw_ryzen_smu_cpuid_ops(0x19, 0x75, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && rs == 0x31u,
          "cpuid ops: Hawk Point (0x19/0x75) Group A");
    CHECK(hw_ryzen_smu_cpuid_ops(0x1a, 0x24, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && rs == 0x31u,
          "cpuid ops: Strix Point (0x1A/0x24) Group A");
    CHECK(hw_ryzen_smu_cpuid_ops(0x1a, 0x60, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && rs == 0x31u,
          "cpuid ops: Krackan Point (0x1A/0x60) Group A");
    CHECK(hw_ryzen_smu_cpuid_ops(0x1a, 0x70, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && rs == 0x31u,
          "cpuid ops: Strix Halo (0x1A/0x70) Group A");
    CHECK(hw_ryzen_smu_cpuid_ops(0x17, 0x18, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x1au && op == 0x1cu && of == 0x1bu && ot == 0x1fu && rs == 0u,
          "cpuid ops: Picasso (0x17/0x18) Group C");
    CHECK(hw_ryzen_smu_cpuid_ops(6, 154, &os, &op, &of, &ot, &rs) == -1 &&
          hw_ryzen_smu_cpuid_ops(0x19, 0x21, &os, &op, &of, &ot, &rs) == -1 &&
          hw_ryzen_smu_cpuid_ops(-1, -1, &os, &op, &of, &ot, &rs) == -1,
          "cpuid ops: rejects Intel, desktop Vermeer, and unknown silicon");

    /* Combined resolver: CPUID overrides unknown codename, falls back to codename */
    hw_state_t shw;
    memset(&shw, 0, sizeof shw);
    shw.cpu_family = 26;
    shw.cpu_model = 68;
    shw.smu_codename = 99;
    shw.smu_mp1_ver = 99;
    CHECK(hw_ryzen_smu_ops(&shw, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x4fu && ot == 0x3fu && rs == 0u,
          "hw_ryzen_smu_ops: CPUID resolves Fire Range despite unknown fork codename");
    shw.cpu_family = -1;
    shw.cpu_model = -1;
    shw.smu_codename = 11;
    shw.smu_mp1_ver = 4;
    CHECK(hw_ryzen_smu_ops(&shw, &os, &op, &of, &ot, &rs) == 0 &&
          os == 0x14u && rs == 0x31u,
          "hw_ryzen_smu_ops: falls back to codename/mp1_if_ver when CPUID absent");

    /* SMU response code labels */
    CHECK(!strcmp(hw_smu_rsp_name(0x01), "OK") &&
          !strcmp(hw_smu_rsp_name(0xFC), "Busy") &&
          !strcmp(hw_smu_rsp_name(0xFD), "RejectedPrereq") &&
          !strcmp(hw_smu_rsp_name(0xFE), "UnknownCmd") &&
          !strcmp(hw_smu_rsp_name(0xFB), "Timeout") &&
          !strcmp(hw_smu_rsp_name(0xFF), "Failed"),
          "hw_smu_rsp_name maps ryzen_smu response codes");

    /* 3. Multi-family PM tables (>4 KiB safe + all-zero guard) */
    unsigned char *pm = calloc(1, 6832);
    CHECK(pm != NULL, "alloc 6832B PM_TABLE_MAX_SIZE test blob");
    if (pm) {
        hw_smu_pm_t out;
        /* All-zero post-suspend table rejected cleanly */
        CHECK(hw_parse_ryzen_smu_pm(0x00540208u, pm, 0x8d0, &out) != 0 &&
              hw_parse_ryzen_smu_pm(0x00450005u, pm, 0xab0, &out) != 0 &&
              hw_parse_ryzen_smu_pm(0x00620105u, pm, 0x900, &out) != 0,
              "pm_table all-zero post-suspend guard rejects blank tables");

        float f_spl = 65.0f, f_fppt = 95.0f, f_sppt = 80.0f, f_tctl = 88.0f;
        /* Fire Range 0x0062xxxx: limits + Tctl @ 0x028 */
        memcpy(pm + 0x000, &f_spl, 4);
        memcpy(pm + 0x008, &f_fppt, 4);
        memcpy(pm + 0x010, &f_sppt, 4);
        memcpy(pm + 0x028, &f_tctl, 4);
        CHECK(hw_ryzen_smu_ver_supported(0x00620105u) &&
              hw_parse_ryzen_smu_pm(0x00620105u, pm, 6832, &out) == 0 &&
              out.spl_w == 65 && out.sppt_w == 80 && out.fppt_w == 95 &&
              out.tctl_lim_c == 88 && out.pkg_mw == -1 && out.valid_temps == 0,
              "pm_table Fire Range (0x0062xxxx) limits + Tctl@0x028");

        /* Rembrandt 0x00450005, Phoenix 0x004C0008, Krackan 0x00650005: Tctl @ 0x040 */
        memset(pm, 0, 6832);
        memcpy(pm + 0x000, &f_spl, 4);
        memcpy(pm + 0x008, &f_fppt, 4);
        memcpy(pm + 0x010, &f_sppt, 4);
        memcpy(pm + 0x040, &f_tctl, 4);
        CHECK(hw_parse_ryzen_smu_pm(0x00450005u, pm, 0xab0, &out) == 0 &&
              out.spl_w == 65 && out.sppt_w == 80 && out.fppt_w == 95 &&
              out.tctl_lim_c == 88 && out.valid_temps == 0,
              "pm_table Rembrandt (0x00450005) limits + Tctl@0x040");
        CHECK(hw_parse_ryzen_smu_pm(0x004c0008u, pm, 0xb00, &out) == 0 &&
              out.tctl_lim_c == 88,
              "pm_table Phoenix/HawkPoint (0x004C0008) limits + Tctl@0x040");
        CHECK(hw_parse_ryzen_smu_pm(0x00650005u, pm, 0xb00, &out) == 0 &&
              out.tctl_lim_c == 88,
              "pm_table Krackan Point (0x00650005) limits + Tctl@0x040");

        /* Strix Point 0x005D000B: pkg @ 0x0D0 + 12-core @ 0x9D8/0xA08/0xA38 */
        float f_pkg = 42.5f, f_cp = 3.2f, f_cv = 1.05f, f_ct = 64.5f;
        memcpy(pm + 0x0d0, &f_pkg, 4);
        memcpy(pm + 0x9d8 + 4, &f_cp, 4);
        memcpy(pm + 0xa08 + 4, &f_cv, 4);
        memcpy(pm + 0xa38 + 4, &f_ct, 4);
        CHECK(hw_parse_ryzen_smu_pm(0x005d000bu, pm, 0xd54, &out) == 0 &&
              out.pkg_mw == 42500 && out.core_pwr_mw[1] == 3200 &&
              out.core_volt_mv[1] == 1050 && out.core_temp_mc[1] == 64500 &&
              out.valid_temps == 1,
              "pm_table Strix Point (0x005D000B) socket power + 12-core");

        /* Strix Halo 0x0064020C: Tctl @ 0x058 + 16-core @ 0xB90/0xBD0/0xC10 */
        memset(pm, 0, 6832);
        memcpy(pm + 0x000, &f_spl, 4);
        memcpy(pm + 0x008, &f_fppt, 4);
        memcpy(pm + 0x010, &f_sppt, 4);
        memcpy(pm + 0x058, &f_tctl, 4);
        memcpy(pm + 0xb90 + 15 * 4, &f_cp, 4);
        memcpy(pm + 0xbd0 + 15 * 4, &f_cv, 4);
        memcpy(pm + 0xc10 + 15 * 4, &f_ct, 4);
        CHECK(hw_parse_ryzen_smu_pm(0x0064020cu, pm, 6832, &out) == 0 &&
              out.tctl_lim_c == 88 && out.core_temp_mc[15] == 64500 &&
              out.core_volt_mv[15] == 1050 && out.core_pwr_mw[15] == 3200,
              "pm_table Strix Halo (0x0064020C) 6832B blob + 16-core");

        /* Cezanne 0x00400005 & Renoir 0x00370005 */
        memset(pm, 0, 6832);
        memcpy(pm + 0x000, &f_spl, 4);
        memcpy(pm + 0x008, &f_fppt, 4);
        memcpy(pm + 0x010, &f_sppt, 4);
        memcpy(pm + 0x040, &f_tctl, 4);
        memcpy(pm + 0x098, &f_pkg, 4);
        float f_socw = 8.2f, f_socv = 0.92f;
        memcpy(pm + 0x1a4, &f_socw, 4);
        memcpy(pm + 0x19c, &f_socv, 4);
        memcpy(pm + 0x360, &f_ct, 4);
        CHECK(hw_parse_ryzen_smu_pm(0x00400005u, pm, 0x944, &out) == 0 &&
              out.pkg_mw == 42500 && out.soc_mw == 8200 && out.soc_mv == 920 &&
              out.core_temp_mc[0] == 64500,
              "pm_table Cezanne (0x00400005) rails + 8-core");
        memcpy(pm + 0x1a0, &f_socw, 4);
        memcpy(pm + 0x198, &f_socv, 4);
        memcpy(pm + 0x35c, &f_ct, 4);
        CHECK(hw_parse_ryzen_smu_pm(0x00370005u, pm, 0x8c8, &out) == 0 &&
              out.soc_mw == 8200 && out.soc_mv == 920 &&
              out.core_temp_mc[0] == 64500,
              "pm_table Renoir v5 (0x00370005) rails + 8-core");
        free(pm);
    }
}

static void check_v0180_tier1_parse(void)
{
    /* 1. charge_mode labels + JSON tokens */
    CHECK(!strcmp(hw_charge_mode_name(0), "none") &&
          !strcmp(hw_charge_mode_name(1), "AC barrel") &&
          !strcmp(hw_charge_mode_name(2), "USB-C PD") &&
          !strcmp(hw_charge_mode_name(3), "AC + USB-C") &&
          hw_charge_mode_name(-1) == NULL && hw_charge_mode_name(9) == NULL,
          "hw_charge_mode_name maps 0..3 and rejects out-of-range");
    CHECK(!strcmp(hw_charge_mode_json(0), "none") &&
          !strcmp(hw_charge_mode_json(1), "ac_barrel") &&
          !strcmp(hw_charge_mode_json(2), "usb_c_pd") &&
          !strcmp(hw_charge_mode_json(3), "both") &&
          hw_charge_mode_json(-1) == NULL,
          "hw_charge_mode_json maps 0..3");

    /* 2. asusd.ron conflict diagnostics */
    bool lepp = true, pptg = true;
    hw_asusd_ron_conflicts(
        "(\n"
        "    platform_profile_linked_epp: false,\n"
        "    ac_profile_tunings: {\n"
        "        Performance: (\n"
        "            enabled: false,\n"
        "        ),\n"
        "    },\n"
        "    other_feature: (\n"
        "        enabled: true,\n"
        "    ),\n"
        ")\n", &lepp, &pptg);
    CHECK(!lepp && !pptg, "asusd_ron_conflicts: clean RON + unrelated enabled:true");

    hw_asusd_ron_conflicts(
        "(\n"
        "    platform_profile_linked_epp: true,\n"
        "    dc_profile_tunings: {\n"
        "        Quiet: (\n"
        "            enabled: true,\n"
        "        ),\n"
        "    },\n"
        ")\n", &lepp, &pptg);
    CHECK(lepp && pptg, "asusd_ron_conflicts: detects linked_epp and dc_profile_tunings");

    hw_asusd_ron_conflicts("(\n    enable_ppt_group: true,\n)\n", &lepp, &pptg);
    CHECK(!lepp && pptg, "asusd_ron_conflicts: detects legacy enable_ppt_group");
    hw_asusd_ron_conflicts(NULL, &lepp, &pptg);
    CHECK(!lepp && !pptg, "asusd_ron_conflicts: NULL safe");

    /* 3. aura_tuf.ron power state parser + word-boundary check */
    int pb = -1, pa = -1, ps = -1;
    static const char *TUF_PWR_RON =
        "(\n"
        "    enabled: (\n"
        "        states: [\n"
        "            (\n"
        "                zone: Keyboard,\n"
        "                reboot: true,\n"
        "                boot: false,\n"
        "                awake: true,\n"
        "                sleep: false,\n"
        "                shutdown: true,\n"
        "            ),\n"
        "        ],\n"
        "    ),\n"
        ")\n";
    CHECK(hw_aura_power_ron_parse(TUF_PWR_RON, &pb, &pa, &ps) == 0 &&
          pb == 0 && pa == 1 && ps == 0,
          "hw_aura_power_ron_parse parses Keyboard tuple and ignores reboot decoy");
    CHECK(hw_aura_power_ron_parse("( enabled: ( states: [] ) )", &pb, &pa, &ps) == -1 &&
          hw_aura_power_ron_parse(NULL, &pb, &pa, &ps) == -1,
          "hw_aura_power_ron_parse rejects missing Keyboard / NULL");

    /* 4. Coupled PL stepping anchored at edited rail */
    int p1 = 90, p2 = 75, p3 = 80;
    ctrl_pl_order_from(3, 0, &p1, &p2, &p3, 15, 120, 35, 135, 35, 150);
    CHECK(p1 == 90 && p2 == 90 && p3 == 90,
          "ctrl_pl_order_from anchor=0 pushes PL2 & PL3 up");

    p1 = 80; p2 = 60; p3 = 90;
    ctrl_pl_order_from(3, 1, &p1, &p2, &p3, 15, 120, 35, 135, 35, 150);
    CHECK(p1 == 60 && p2 == 60 && p3 == 90,
          "ctrl_pl_order_from anchor=1 pulls PL1 down when PL2 drops");

    p1 = 60; p2 = 100; p3 = 80;
    ctrl_pl_order_from(3, 1, &p1, &p2, &p3, 15, 120, 35, 135, 35, 150);
    CHECK(p1 == 60 && p2 == 100 && p3 == 100,
          "ctrl_pl_order_from anchor=1 pushes PL3 up when PL2 rises");

    p1 = 80; p2 = 90; p3 = 65;
    ctrl_pl_order_from(3, 2, &p1, &p2, &p3, 15, 120, 35, 135, 35, 150);
    CHECK(p1 == 65 && p2 == 65 && p3 == 65,
          "ctrl_pl_order_from anchor=2 pulls PL2 & PL1 down when PL3 drops");

    p1 = 60; p2 = 45; p3 = 0;
    ctrl_pl_order_from(2, 1, &p1, &p2, &p3, 15, 100, 25, 120, 0, 0);
    CHECK(p1 == 45 && p2 == 45,
          "ctrl_pl_order_from 2-limit anchor=1 pulls PL1 down");

    /* 5. ctrl_aura_power_parse + ctrl_aura_tuf_state_fmt */
    int b = -1, a = -1, s = -1;
    CHECK(ctrl_aura_power_parse("on", &b, &a, &s) == 0 && b == 1 && a == 1 && s == 1,
          "aura_power_parse on");
    CHECK(ctrl_aura_power_parse("ALL", &b, &a, &s) == 0 && b == 1 && a == 1 && s == 1,
          "aura_power_parse ALL");
    CHECK(ctrl_aura_power_parse("off", &b, &a, &s) == 0 && b == 0 && a == 0 && s == 0,
          "aura_power_parse off");
    CHECK(ctrl_aura_power_parse("awake", &b, &a, &s) == 0 && b == 0 && a == 1 && s == 0,
          "aura_power_parse awake");
    CHECK(ctrl_aura_power_parse("1,1,0", &b, &a, &s) == 0 && b == 1 && a == 1 && s == 0,
          "aura_power_parse 1,1,0");
    CHECK(ctrl_aura_power_parse(" false , on , 0 ", &b, &a, &s) == 0 &&
          b == 0 && a == 1 && s == 0,
          "aura_power_parse mixed bool tokens with spaces");
    CHECK(ctrl_aura_power_parse("", &b, &a, &s) == -1 &&
          ctrl_aura_power_parse("1,1", &b, &a, &s) == -1 &&
          ctrl_aura_power_parse("1,1,0,1", &b, &a, &s) == -1 &&
          ctrl_aura_power_parse("1,2,0", &b, &a, &s) == -1 &&
          ctrl_aura_power_parse(NULL, &b, &a, &s) == -1,
          "aura_power_parse rejects malformed inputs");

    char fmt[32] = "";
    CHECK(ctrl_aura_tuf_state_fmt(1, 1, 1, 0, fmt, sizeof fmt) == 0 &&
          !strcmp(fmt, "1 1 1 0 1"),
          "aura_tuf_state_fmt cmd=1 1,1,0 -> 1 1 1 0 1");
    CHECK(ctrl_aura_tuf_state_fmt(0, 0, 1, 0, fmt, sizeof fmt) == 0 &&
          !strcmp(fmt, "0 0 1 0 0"),
          "aura_tuf_state_fmt cmd=0 0,1,0 -> 0 0 1 0 0");
    CHECK(ctrl_aura_tuf_state_fmt(2, 1, 1, 1, fmt, sizeof fmt) == -1 &&
          ctrl_aura_tuf_state_fmt(1, 2, 1, 1, fmt, sizeof fmt) == -1 &&
          ctrl_aura_tuf_state_fmt(1, 1, 1, 1, fmt, 4) == -1,
          "aura_tuf_state_fmt rejects invalid cmd/flags/buffer");
}

void test_hw_parse_run(void)
{
    check_power_fmt();
    check_cpu_list_parse();
    check_topology_group();
    check_model_sanitize();
    check_asusd_enforced();
    check_asusd_ron_parse();
    check_telem();
    check_telem_hw();
    check_gpu_temp_gate();
    check_gpu_clock();
    check_smu_native_cputemp_and_volt();
    check_hw_cache_isolation();
    check_intel_and_hybrid_parse();
    check_intel_phase_b_parse();
    check_step1_fixes_parse();
    check_v0170_smu_cpuid_and_pm();
    check_v0180_tier1_parse();
}
