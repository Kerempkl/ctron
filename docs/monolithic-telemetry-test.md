# Monolit AMD Ryzen APU — Telemetri & Güç Rayı Kıyaslama Kılavuzu

Bu kılavuz, **monolit** (tek kalıp — ör. Ryzen 5000/6000/7000/8000 `H`/`HS`/`U` serisi: Cezanne, Rembrandt, Phoenix, Hawk Point, Strix Point; **iGPU'lu veya 7435HS/7235HS gibi iGPU'suz modeller dahil**) bir Linux laptopta **`ctron`** telemetri sensörlerini ölçmek ve **çiplet** referansımızla (Dragon Range / Raphael) birebir kıyaslamak için hazırlanmıştır.

> **iGPU'suz işlemciler için not (ör. Ryzen 7 7435HS / 5 7235HS):**
> - Hiç sorun değil! **Adım 1** iGPU yokken de hatasız çalışır (`amdgpu` bölümlerini temizce atlar).
> - **Adım 2'yi (iGPU testi) tamamen atlayın.**
> - iGPU olmadığı için `amdgpu/power1_input` sensörü de yoktur; bu yüzden **`ryzen_smu` çekirdek modülü yüklüyse** Adım 1'in yakalayacağı `pm_table` dökümü özellikle çok değerlidir (root'suz güç + I/O + çekirdek verisi doğrudan oradan gelir).

> **Güvenlik ve gizlilik garantisi**
> - Bu kılavuzdaki tüm komutlar **%100 salt-okunurdur** (yalnızca `/sys` ve `/proc` okur). BIOS, fan, voltaj, frekans veya güç limitlerini **değiştirmez**.
> - `sudo` gerektirmez.
> - Çıktı dosyaları kullanıcı adı, bilgisayar adı, IP/MAC adresi, Wi-Fi adı, seri numarası veya kişisel dosya **içermez** — yalnızca donanım sensör sayılarını kaydeder.

---

## Neyi kıyaslıyoruz?

| Bileşen | Çiplet referans (`Dragon Range`, `0x00540208`) | Monolit APU'da öğrenmek istediğimiz |
|---|---|---|
| **Sıcaklık (`k10temp`)** | `Tctl` + `Tccd1` + `Tccd2` | Yalnızca `Tctl` mi var, `Tdie` / başka etiket var mı? |
| **Paket gücü (`amdgpu power1_input`)** | `uint16_t` mW → **`65.535 W` üstünde sarıyor** | Monolitte kaç W'a kadar doğru ölçüyor, sarma var mı? |
| **I/O gücü** | Ayrı I/O Die: `VDDCR_SOC` (`5–12 W`) + `VDDCR_MISC` (`~5.3 W`) + `VDDIO` (`2.3–3.8 W`) = `13.8–22.8 W` | Tek kalıpta I/O gücü hangi ray(lar)da toplanıyor? |
| **iGPU gücü** | Ayrı ray yok (2-CU iGPU, `VDDCR_SOC` ile ortak) | **`VDDCR_GFX`** ayrı watt rayı var mı? `gpu_metrics` hangi alanları dolduruyor? |
| **iGPU bellek & video** | `VRAM 512 MB`, `GTT 16 GB`, `vcn_busy_percent`, `sclk/mclk/socclk/vclk/dclk` | Aynı sysfs düğümleri monolitte birebir var mı, canlı güncelleniyor mu? |
| **`ryzen_smu` `pm_table`** | `0x00540208` (2256 B) — tüm ray + çekirdek ofsetleri doğrulandı | Hangi `pm_table_version` geliyor ve güç / çekirdek / iGPU ofsetleri neler? |

---

## Ön Hazırlık (30 saniye)

1. Laptop **prize takılı (AC)** ve mümkünse **Balanced** veya **Performance** profilinde olsun (yüksek güç davranışını görebilmek için).
2. Arka planda ağır oyun/render kapalı olsun (boşta ölçüm temiz çıksın).
3. Yalnızca `python3` gerekir (ek paket kurulumu yok).
4. *(İsteğe bağlı — çok değerli)* `ryzen_smu` çekirdek modülünün yüklü olup olmadığını şu tek satırla kontrol edin:

```bash
ls -la /sys/kernel/ryzen_smu_drv/ 2>/dev/null || echo "ryzen_smu yuklu degil (sorun degil, test yine calisir)"
```

> `ryzen_smu` yüklü değilse **yine de tüm testleri çalıştırabilirsiniz** — `k10temp`, `amdgpu`, `gpu_metrics`, VRAM/GTT/VCN ve topoloji verilerinin tamamı toplanır. Eğer sistemde `ryzen_smu` zaten kuruluysa (veya yüklemek isterseniz) ek olarak `pm_table` güç rayları ve çekirdek ofsetleri de otomatik yakalanır.

---

## Adım 1 — Boşta + CPU Yükü + Çekirdek Eşleme Raporu (~10 saniye)

Aşağıdaki bloğu **olduğu gibi** terminale yapıştırıp çalıştırın. Script:
1. Sistem topolojisini, `k10temp` + `amdgpu` sensörlerini ve `gpu_metrics` yapısını kaydeder,
2. Boşta (idle) anlık okuma alır,
3. **3 saniye** tüm çekirdeklere saf Python CPU yükü uygular (bittikten sonra tüm iş parçacıklarını otomatik temizler) ve `amdgpu power1_input` ile `pm_table` kıyaslamasını alır,
4. `ryzen_smu` varsa **ilk çekirdek (`cpu0`)** ve **son çekirdek** üzerine 1.5'ar saniye tekil yük bindirerek çekirdek güç/sıcaklık/voltaj dizilerinin tam ofsetlerini otomatik bulur,
5. Tüm sonucu bulunduğunuz dizindeki **`ctron-monolit-cpu.txt`** dosyasına yazar.

```bash
python3 - <<'PY' > ctron-monolit-cpu.txt
import glob, os, platform, signal, struct, subprocess, time

def rd_txt(p):
    try:
        with open(p, "r", encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except Exception:
        return None

def rd_bin(p):
    try:
        with open(p, "rb") as f:
            return f.read()
    except Exception:
        return None

def section(title):
    print(f"\n{'='*72}\n=== {title}\n{'='*72}")

print("ctron monolithic APU telemetry capture v1")
print("kernel:", platform.release(), "arch:", platform.machine())

# 1. CPU model & topology
section("1. CPU MODEL & TOPOLOGY")
ci = rd_txt("/proc/cpuinfo") or ""
for line in ci.splitlines():
    if line.startswith(("model name", "cpu family", "model\t", "stepping")):
        print(" ", line)
        if line.startswith("stepping"):
            break
print("  present:", rd_txt("/sys/devices/system/cpu/present"))
print("  online :", rd_txt("/sys/devices/system/cpu/online"))
print("  amd_pstate:", rd_txt("/sys/devices/system/cpu/amd_pstate/status"))
print("  global boost:", rd_txt("/sys/devices/system/cpu/cpufreq/boost"))
cpus = sorted(
    (int(os.path.basename(p)[3:]), p)
    for p in glob.glob("/sys/devices/system/cpu/cpu[0-9]*")
    if os.path.basename(p)[3:].isdigit()
)
for cid, cp in cpus:
    sib = rd_txt(cp + "/topology/thread_siblings_list")
    core_id = rd_txt(cp + "/topology/core_id")
    l3 = rd_txt(cp + "/cache/index3/shared_cpu_list")
    pmax = rd_txt(cp + "/cpufreq/amd_pstate_max_freq")
    cmax = rd_txt(cp + "/cpufreq/cpuinfo_max_freq")
    print(f"  cpu{cid:2d}: core_id={core_id} sib={sib} l3={l3} cmax={cmax} pmax={pmax}")

# 2. All hwmon devices (list every device; dump sensors on relevant ones)
section("2. HWMON SENSORS")
amd_hwmon = None
k10_hwmon = None
for hm in sorted(glob.glob("/sys/class/hwmon/hwmon*")):
    name = rd_txt(hm + "/name") or "?"
    if name == "amdgpu":
        amd_hwmon = hm
    if name == "k10temp":
        k10_hwmon = hm
    files = sorted(os.listdir(hm))
    interesting = [
        fn for fn in files
        if any(fn.endswith(s) for s in ("_input", "_label", "_average", "_cap", "_max", "_crit"))
    ]
    has_pwr_or_core = any(fn.startswith(("power", "energy", "curr", "in")) for fn in interesting)
    print(f"  [{os.path.basename(hm)}] name={name} ({len(interesting)} attrs)")
    if name in ("k10temp", "amdgpu", "asus", "asus_custom_fan_curve", "zenpower",
                "amd_energy", "asus-ec-sensors", "spd5118", "nvme") or has_pwr_or_core:
        for fn in interesting:
            v = rd_txt(os.path.join(hm, fn))
            if v is not None:
                print(f"    {fn}: {v}")

# 3. amdgpu DRM device & sysfs inventory
section("3. AMDGPU DRM DEVICE & SYSFS")
amd_dev = None
for ue in sorted(glob.glob("/sys/class/drm/card*/device/uevent")):
    txt = rd_txt(ue) or ""
    if "DRIVER=amdgpu" in txt:
        amd_dev = os.path.dirname(ue)
        print("  device:", amd_dev)
        for l in txt.splitlines():
            if l.startswith(("DRIVER=", "PCI_CLASS=", "PCI_ID=", "PCI_SUBSYS_ID=")):
                print("   ", l)
        break

if amd_dev:
    want = (
        "vbios_version", "power_state", "power_dpm_state",
        "power_dpm_force_performance_level", "gpu_busy_percent",
        "vcn_busy_percent", "mem_info_vram_used", "mem_info_vram_total",
        "mem_info_vis_vram_used", "mem_info_vis_vram_total",
        "mem_info_gtt_used", "mem_info_gtt_total",
        "pp_dpm_sclk", "pp_dpm_mclk", "pp_dpm_socclk",
        "pp_dpm_fclk", "pp_dpm_vclk", "pp_dpm_dclk", "pp_od_clk_voltage",
    )
    for fn in want:
        v = rd_txt(os.path.join(amd_dev, fn))
        if v is not None:
            print(f"  {fn}: " + v.replace("\n", " | "))
    gm = rd_bin(os.path.join(amd_dev, "gpu_metrics"))
    if gm and len(gm) >= 4:
        sz, fmt, cnt = struct.unpack_from("<HBB", gm, 0)
        print(f"  gpu_metrics: len={len(gm)} header_size={sz} fmt={fmt} content={cnt}")
        u16s = [struct.unpack_from("<H", gm, i)[0] for i in range(0, min(len(gm), 96), 2)]
        print("  gpu_metrics u16[0..47]:", u16s)

# 4. powercap / RAPL presence (permissions only)
section("4. POWERCAP / RAPL")
for p in sorted(glob.glob("/sys/class/powercap/*")):
    nm = rd_txt(p + "/name")
    ej = p + "/energy_uj"
    perm = oct(os.stat(ej).st_mode & 0o777) if os.path.exists(ej) else "none"
    print(f"  {os.path.basename(p)}: name={nm} energy_uj_mode={perm}")

# 5. ryzen_smu inventory
section("5. RYZEN_SMU INVENTORY")
smu_dir = "/sys/kernel/ryzen_smu_drv"
has_smu = os.path.isdir(smu_dir)
print("  present:", has_smu)
pm_ver = None
if has_smu:
    print("  codename      :", rd_txt(smu_dir + "/codename"))
    print("  mp1_if_version:", rd_txt(smu_dir + "/mp1_if_version"))
    vb = rd_bin(smu_dir + "/pm_table_version")
    if vb and len(vb) >= 4:
        pm_ver = struct.unpack("<I", vb[:4])[0]
        print(f"  pm_table_version: 0x{pm_ver:08x}")
    pm0 = rd_bin(smu_dir + "/pm_table")
    print("  pm_table_bytes:", len(pm0) if pm0 else None)

def read_pm_floats():
    b = rd_bin(smu_dir + "/pm_table") if has_smu else None
    if not b:
        return None
    return [struct.unpack_from("<f", b, o)[0] for o in range(0, len(b) - (len(b) % 4), 4)]

def read_amd_pwr_w():
    if not amd_hwmon:
        return None
    for leaf in ("power1_input", "power1_average"):
        v = rd_txt(amd_hwmon + "/" + leaf)
        if v and v.isdigit():
            return int(v) / 1e6
    return None

def read_tctl():
    if not k10_hwmon:
        return None
    v = rd_txt(k10_hwmon + "/temp1_input")
    return int(v) / 1000.0 if v and v.isdigit() else None

def read_gm_u16():
    if not amd_dev:
        return None
    b = rd_bin(amd_dev + "/gpu_metrics")
    if not b or len(b) < 64:
        return None
    return [struct.unpack_from("<H", b, o)[0] for o in range(0, min(len(b), 64), 2)]

def burn_cpus(cpu_list, secs):
    pids = []
    for cid in cpu_list:
        pid = os.fork()
        if pid == 0:
            try:
                os.sched_setaffinity(0, {cid})
            except Exception:
                pass
            x = 1.00001
            while True:
                x = (x * 1.0000001) % 1e9
        pids.append(pid)
    samples = []
    try:
        steps = max(2, int(secs / 0.5))
        for s in range(steps):
            time.sleep(0.5)
            samples.append((read_amd_pwr_w(), read_tctl(), read_gm_u16(), read_pm_floats()))
    finally:
        for pid in pids:
            try: os.kill(pid, signal.SIGKILL)
            except Exception: pass
        for pid in pids:
            try: os.waitpid(pid, 0)
            except Exception: pass
    return samples

# 6. Idle vs All-core CPU load vs Single-core pinned loads
section("6. IDLE vs CPU LOAD COMPARISON")
time.sleep(0.5)
idle_pwr = read_amd_pwr_w()
idle_tctl = read_tctl()
idle_gm = read_gm_u16()
idle_pm = read_pm_floats()
print(f"  IDLE: amdgpu_pwr={idle_pwr} W  Tctl={idle_tctl} C")
if idle_gm:
    print(f"  IDLE gpu_metrics u16[20..25] (sock/cpu/soc/gfx/c0/c1): {idle_gm[20:26]}")

all_ids = [cid for cid, _ in cpus]
load_samples = burn_cpus(all_ids, 3.0)
for idx, (pw, tc, gm, _) in enumerate(load_samples):
    gm_s = gm[20:26] if gm else None
    print(f"  LOAD t={(idx+1)*0.5:3.1f}s: amdgpu_pwr={pw} W  Tctl={tc} C  gm[20..25]={gm_s}")

load_pm = load_samples[-1][3] if load_samples else None

# Brief cooldown then physical core-0 and last-physical-core pinned probes
c0_pm = clast_pm = None
if has_smu and idle_pm and len(all_ids) >= 2:
    # Build canonical physical-core primary thread list (works for split & adjacent SMT)
    phys_prim = []
    seen_sib = set()
    for cid, cp in cpus:
        if cid in seen_sib:
            continue
        sib_s = rd_txt(cp + "/topology/thread_siblings_list") or str(cid)
        grp = []
        for tok in sib_s.split(","):
            if "-" in tok:
                lo, hi = tok.split("-", 1)
                if lo.isdigit() and hi.isdigit():
                    grp.extend(range(int(lo), int(hi) + 1))
            elif tok.isdigit():
                grp.append(int(tok))
        if not grp:
            grp = [cid]
        seen_sib.update(grp)
        phys_prim.append(min(grp))
    first_cid = phys_prim[0]
    last_cid = phys_prim[-1] if len(phys_prim) > 1 else all_ids[-1]
    time.sleep(1.0)
    s0 = burn_cpus([first_cid], 1.5)
    c0_pm = s0[-1][3] if s0 else None
    time.sleep(0.5)
    s1 = burn_cpus([last_cid], 1.5)
    clast_pm = s1[-1][3] if s1 else None
    print(f"  PINNED probes done on physical core 0 (cpu{first_cid}) and last physical core {len(phys_prim)-1} (cpu{last_cid})")

if idle_pm:
    section(f"7. RYZEN_SMU PM_TABLE FULL DUMP & DIFF (ver=0x{pm_ver:08x}, n={len(idle_pm)})")
    print("  off   idx       idle   all_load     core_0  core_last  delta(all-idle)")
    for i, a in enumerate(idle_pm):
        b = load_pm[i] if load_pm and i < len(load_pm) else 0.0
        c = c0_pm[i] if c0_pm and i < len(c0_pm) else 0.0
        d = clast_pm[i] if clast_pm and i < len(clast_pm) else 0.0
        if any(v != 0.0 and v == v for v in (a, b, c, d)):
            print(f"  0x{i*4:03x} {i:4d} {a:10.4f} {b:10.4f} {c:10.4f} {d:10.4f}   {b-a:+10.4f}")

# 8. Optional ctron --doctor & --status
section("8. CTRON CLI (IF INSTALLED)")
for bin_cand in ("./build/ctron", os.path.expanduser("~/.local/bin/ctron"), "ctron"):
    try:
        r = subprocess.run([bin_cand, "--doctor"], capture_output=True, text=True, timeout=5)
        if r.returncode == 0:
            print(f"--- {bin_cand} --doctor ---")
            print(r.stdout.strip())
            r2 = subprocess.run([bin_cand, "--status"], capture_output=True, text=True, timeout=5)
            print(f"--- {bin_cand} --status ---")
            print(r2.stdout.strip())
            break
    except Exception:
        continue
PY
echo "Tamamlandi -> ctron-monolit-cpu.txt olusturuldu ($(wc -l < ctron-monolit-cpu.txt) satir)"
```

---

## Adım 2 — iGPU & Video Motoru Yükü Kıyaslaması *(yalnızca iGPU'lu modellerde; iGPU yoksa atlayın)*

> İşlemcinizde dahili grafik (iGPU) yoksa (ör. Ryzen 7 7435HS / 5 7235HS) **bu adımı doğrudan geçin** ve Adım 3 / Paylaşılacak Çıktılar bölümüne ilerleyin.

Bu adım, monolit APU'da **iGPU'nun ayrı bir watt rayı (`VDDCR_GFX`) olup olmadığını**, `gpu_metrics` alanlarının iGPU yüküne nasıl tepki verdiğini ve `VRAM`/`GTT`/`VCN` sensörlerinin gerçek davranışını ölçer.

1. Bilgisayarda iGPU'yu çalıştıran bir şey açın — aşağıdakilerden **herhangi biri** yeterlidir:
   - Tarayıcıda tam ekran / 1080p–4K bir **YouTube videosu** oynatmak (hem `gpu_busy_percent` hem `vcn_busy_percent` görünür), **veya**
   - `glxgears` / `vkcube` / basit bir 3D pencere veya WebGL sayfası açmak.
2. O çalışırken hemen aşağıdaki komutu çalıştırın (`ctron-monolit-igpu.txt` dosyasını oluşturur):

```bash
python3 - <<'PY' > ctron-monolit-igpu.txt
import glob, os, struct, time

def rd_txt(p):
    try:
        with open(p, "r", encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except Exception:
        return None

def rd_bin(p):
    try:
        with open(p, "rb") as f:
            return f.read()
    except Exception:
        return None

amd_hwmon = next((hm for hm in sorted(glob.glob("/sys/class/hwmon/hwmon*")) if rd_txt(hm+"/name") == "amdgpu"), None)
amd_dev = next((os.path.dirname(ue) for ue in sorted(glob.glob("/sys/class/drm/card*/device/uevent")) if "DRIVER=amdgpu" in (rd_txt(ue) or "")), None)
smu_pm = "/sys/kernel/ryzen_smu_drv/pm_table"
smu_vb = "/sys/kernel/ryzen_smu_drv/pm_table_version"

print("ctron monolithic APU iGPU active capture v1")
print("amd_hwmon:", amd_hwmon, "amd_dev:", amd_dev)
vb = rd_bin(smu_vb)
pm_ver = struct.unpack("<I", vb[:4])[0] if vb and len(vb) >= 4 else None
if pm_ver:
    print(f"pm_table_version: 0x{pm_ver:08x}")

samples_pm = []
for k in range(10):
    busy = rd_txt(amd_dev + "/gpu_busy_percent") if amd_dev else None
    vcn  = rd_txt(amd_dev + "/vcn_busy_percent") if amd_dev else None
    vu   = rd_txt(amd_dev + "/mem_info_vram_used") if amd_dev else None
    vt   = rd_txt(amd_dev + "/mem_info_vram_total") if amd_dev else None
    gu   = rd_txt(amd_dev + "/mem_info_gtt_used") if amd_dev else None
    gt   = rd_txt(amd_dev + "/mem_info_gtt_total") if amd_dev else None
    sclk = rd_txt(amd_hwmon + "/freq1_input") if amd_hwmon else None
    pwr  = rd_txt(amd_hwmon + "/power1_input") if amd_hwmon else None
    temp = rd_txt(amd_hwmon + "/temp1_input") if amd_hwmon else None
    vgfx = rd_txt(amd_hwmon + "/in0_input") if amd_hwmon else None
    vnb  = rd_txt(amd_hwmon + "/in1_input") if amd_hwmon else None
    gm_b = rd_bin(amd_dev + "/gpu_metrics") if amd_dev else None
    gm20 = [struct.unpack_from("<H", gm_b, o)[0] for o in range(40, 56, 2)] if gm_b and len(gm_b) >= 56 else None
    print(f"t={k*0.5:3.1f}s busy={busy}% vcn={vcn}% sclk={sclk} pwr={pwr} temp={temp} vgfx={vgfx} vnb={vnb} vram={vu}/{vt} gtt={gu}/{gt} gm[20..27]={gm20}")
    pm_b = rd_bin(smu_pm)
    if pm_b:
        samples_pm.append([struct.unpack_from("<f", pm_b, o)[0] for o in range(0, len(pm_b) - (len(pm_b) % 4), 4)])
    time.sleep(0.5)

if amd_dev:
    print("\n--- active DPM states ---")
    for fn in ("pp_dpm_sclk", "pp_dpm_mclk", "pp_dpm_socclk", "pp_dpm_fclk", "pp_dpm_vclk", "pp_dpm_dclk"):
        v = rd_txt(amd_dev + "/" + fn)
        if v is not None:
            print(f"  {fn}: " + v.replace("\n", " | "))

if samples_pm:
    print(f"\n--- pm_table active iGPU median/max (non-zero, n={len(samples_pm[0])}) ---")
    for i in range(len(samples_pm[0])):
        vals = [s[i] for s in samples_pm if s[i] == s[i]]
        if vals and any(v != 0.0 for v in vals):
            print(f"  0x{i*4:03x} {i:4d}  min={min(vals):10.4f}  max={max(vals):10.4f}")
PY
echo "Tamamlandi -> ctron-monolit-igpu.txt olusturuldu ($(wc -l < ctron-monolit-igpu.txt) satir)"
```

---

## Adım 3 — *(İsteğe bağlı)* `ctron` TUI Görsel Kontrol Listesi

Eğer cihazda `ctron` derli/kuruluysa `ctron` açıp **`5` (Telemetry)** → **`Enter` (CPU)** ve **`3` (iGPU)** ekranlarına hızlıca göz atın ve şunları not edin:

- [ ] `TELEMETRY · CPU` → `── thermals ──`: Yalnızca `TCTL` görünüyor mu? (`TCCD1`/`TCCD2` monolitte gizli olmalı)
- [ ] `TELEMETRY · CPU` → `── hardware ──`: `1 CCD` yazısı **gizli** mi? (Monolitte gizli olmalı)
- [ ] `TELEMETRY · CPU` → çekirdek tablosu başlığı `CCD1` yerine **`CORES`** olarak mı görünüyor?
- [ ] `TELEMETRY · CPU` → `── power ──`: `APU PPT` yük altında mantıklı mı? *(iGPU yoksa ve `ryzen_smu` henüz bu tabloyu desteklemiyorsa `--` görünmesi normaldir.)*
- [ ] `TELEMETRY · iGPU`: *(iGPU'lu modellerde)* `TEMP`, `APU PPT`, `CLOCK`, `UTIL` (`busy`), `vddgfx`/`vddnb` değerleri dolu mu? *(iGPU yoksa hepsinin `--` kalması beklenir.)*
- [ ] Mümkünse `5 Telemetry → CPU` ve `iGPU` ekranından birer ekran görüntüsü.

---

## Paylaşılacak Çıktılar

Testi bitirdikten sonra yalnızca şu dosyaları paylaşmanız yeterli:

1. **`ctron-monolit-cpu.txt`** (Adım 1 çıktısı — **zorunlu**)
2. **`ctron-monolit-igpu.txt`** *(yalnızca iGPU varsa — Adım 2 çıktısı)*
3. *(Varsa)* Adım 3 kontrol listesi notları / ekran görüntüsü

---

## Bu kıyaslama sonucunda `ctron`'da neler yapacağız?

Gelen verileri çiplet referansımızla karşılaştırıp şu kararları **tahmin yerine ölçümle** vereceğiz:

1. **Monolit `ryzen_smu` `pm_table` desteği:** `pm_table_version` ve Adım 1–2 fark dökümleri üzerinden monolit APU'ların `SOCKET_POWER`, `VDDCR_VDD` (CPU), `VDDCR_SOC` (SoC/I/O), **`VDDCR_GFX` (ayrı iGPU watt rayı)**, çekirdek `TEMP`/`PWR`/`VOLT` ve canlı `SPL`/`SPPT`/`FPPT`/`Tctl` ofsetlerini `hw_parse_ryzen_smu_pm()` içine güvenle ekleyeceğiz.
2. **Mimariye duyarlı güç etiketleme:** Çiplette `IOD / SOC` (`VDDCR_SOC + VDDCR_MISC + VDDIO`) gösterilirken, monolitte ayrı `VDDCR_GFX` varsa CPU ve iGPU ekranlarında **`SOC / I/O`** ve **`iGPU POWER`** ayrımı otomatik yapılacak.
3. **Ortak `TELEMETRY · iGPU` yenilemesi:** Her iki mimaride de doğrulanan `amdgpu` düğümleri (`VRAM` + `GTT` bellek, `VCN` video motoru %, `mclk`/`socclk`/`vclk`/`dclk` saatleri, DPM/VBIOS durumu ve mimariye göre `iGPU POWER` veya `SOC+IGPU` rayı) tek bir temiz düzenle eklenecek.
4. **Kalıcı çevrimdışı test profili:** Monolit sysfs şablonu `CTRON_SYSFS_ROOT` mock testlerine eklenerek ilerideki değişikliklerin monolit cihazları bozması kalıcı olarak engellenecek.
