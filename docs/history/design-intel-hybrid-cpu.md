# Intel CPU & Birleşik Hibrit Topoloji Desteği — Tasarım Belgesi

> **Durum:** UYGULANDI (`v0.16.0`, Faz A + Faz B — hermetik mock'larla doğrulandı; gerçek Intel laptop §12 saha doğrulaması açık · arşiv).
> **Tarih:** 2026-12-06 · **Taban sürüm:** `v0.15.2` (Faz 2A/2B `hw*.c` bölünmesi + `CTRON_SYSFS_ROOT` kalkanı üzerine).
> **Amaç:** `ctron`'a Intel Core / Core Ultra ASUS laptop desteğini (TUF F-serisi, ROG Strix/Zephyrus Intel) ve **hem Intel (P/E/LP-E) hem AMD (Zen 4/4c, Zen 5/5c)** hibrit çekirdek topolojisini tek bir yalın mimaride, temiz vendor-bağımsız adlandırmayla (`PL1/PL2/PL3`, `group`) eklemek. Bu belge bağımsız okunabilir olacak biçimde yazılmıştır; kaynak satır referansları izlenebilirlik içindir.

---

## 1. Kapsam, Mimari İlkeler ve Mevcut Durum

### 1.1. Zaten Çalışan Ortak ASUS Katmanı (~%70–75)

ASUS'un Intel tabanlı TUF F-serisi ve ROG modelleri Linux çekirdeğinde AMD TUF A-serisi ile aynı platform yığınını kullanır:

- `asus-nb-wmi` / `asus-armoury` (`platform_profile`, `panel_od`, `nv_dynamic_boost`, `nv_temp_target`)
- `asus_custom_fan_curve` + `asus` hwmon (`fan1_input`, `fan2_input`, `pwm1/2_auto_point1..8_*`)
- `asus::kbd_backlight`, `asusd` (`asusctl`, TUF/ROG AURA, AC/pil otomatik profil)
- `BAT*/charge_control_end_threshold`, `ucsi` USB-C PD, `spd5118` RAM, `nvme`, `nvidia-smi` (dGPU telemetri + saat kilidi), KDE / Hyprland display arka uçları
- `ctrl_epp_needs_powersave_gov()` (`src/control.c:113-123`) şimdiden `intel_pstate` sürücüsünü tanır.

### 1.2. Intel ve Hibrit AMD'de Kırılan veya Eksik 6 Nokta

1. **Sıcaklık (`src/hw_sensors.c:821-832`):** Yalnız `k10temp` okunuyor → Intel'de `cpu_temp` hep `--`.
2. **Heterojen çekirdek tavanları (`src/hw.c:329-355`, `src/control.c:519-538`, `src/ui/editor_corefreq.c:313`, `src/profile.c:410`):** Tek global `hw->cpu_mhz_max` varsayımı yüzünden P-core (`5000 MHz`) + E-core (`3700 MHz`) veya Zen 5 (`5100 MHz`) + Zen 5c (`3300 MHz`) işlemcilerde:
   - global `--freq 5000` yazımında kernel E/Zen-c çekirdeklerini kendi tavanına kırptığı için `verify_ceiling_map()` 6.3 s bekleyip **`VERIFY FAILED (driver clamp)`** hatası verir;
   - TUI tüm E-core / Zen-c çekirdeklerini sürekli `capped` (uyarı rengi) gösterir;
   - snapshot export her E/Zen-c çekirdeği için şişkin `freq = core N …` satırları üretir.
3. **Hibrit gruplama (`src/hw_parse.c:960-1058`):** Yalnız L3 `shared_cpu_list` kullanılıyor → Intel P+E ve AMD Phoenix 2 (tek ortak L3) tek kümede eriyor.
4. **Turbo Boost (`src/hw.c:364-386`, `src/control.c:883-960`):** `intel_pstate` aktif modda `cpufreq/boost` yoktur; ters mantıklı `intel_pstate/no_turbo` kullanılır.
5. **Güç limitleri & güç telemetrisi (`src/hw.c:577-594`, `src/control.c:1172-1310`):**
   - `asus-armoury` Intel'de çoğunlukla yalnız 2 öznitelik (`ppt_pl1_spl`, `ppt_pl2_sppt`) sunar; mevcut kod 3. öznitelik (`ppt_pl3_fppt`) yoksa `FAILED` döner ve `fw_max_n == 3` kontrolünü geçemez.
   - `asus-armoury` yok/kilitliyken Intel'in mainline `intel-rapl` (MSR + MMIO) yolu yoktur.
   - CPU watt telemetrisi yalnız `amdgpu` / `ryzen_smu`'dan okunuyor.
6. **Sıcaklık limiti (`--cpu-temp`), Intel iGPU ve AMD-sabit metinler:** `Tctl`/`k10temp`/`CCD`/`APU PPT`/`ryzen_smu` adları CLI, JSON, CSV ve TUI'ye gömülü; Intel `TCC Offset` ve `i915`/`xe` iGPU yok.

### 1.3. Değişmeyen Mimari Kurallar

- **Ağır plugin çerçevesi yok:** Tek C11 ikilisi, tek dış bağımlılık (`notcurses`). Kararlar **vendor + sysfs capability** ile alınır.
- **Sıfır `static` BSS (`hw*.o`):** Tüm yeni sensör/kanal/enerji önbellekleri `hw->paths` ve `hw->cache` içinde yaşar (`hw_cache_reset()` ile sıfırlanır).
- **Kural 2 (poll'da sıfır yazma / sıfır `sudo`):** `energy_uj` gibi `0400 root:root` düğümler için poll döngüsü asla `sudo` çağırmaz.
- **Kural 3 (dürüst okuma):** Bilinmeyen/yetkisiz/kilitli sensör her yerde `--` (JSON'da `null`) döner; asla değer uydurulmaz.
- **Kural 4 (geri okuma doğrulaması):** `no_turbo`, `scaling_max_freq`, `intel-rapl` MSR+MMIO, `asus-armoury` ve `TCC Offset` yazımlarının tamamı geri okunarak doğrulanır.
- **Kural 6 (doküman ve tamamlama eşzamanlılığı):** Uygulama aşamasında CLI bayrağı, `--help`, `README.md`, `man/ctron.1` ve 3 shell completion aynı commit'te güncellenir (`make check-help` + `make comptest`).

---

## 2. CPU Algılama, EPP Dürüstlüğü & `intel_pstate/no_turbo`

### 2.1. Vendor Algılama (`hw_cpu_vendor_t`)

`hw_init()` `/proc/cpuinfo` dosyasını zaten `model name` için okur (`src/hw.c:544-563`); aynı tek geçişte `vendor_id` alanı da okunur:

```c
typedef enum {
    HW_CPU_UNKNOWN = 0,
    HW_CPU_AMD,     /* vendor_id == "AuthenticAMD" */
    HW_CPU_INTEL,   /* vendor_id == "GenuineIntel" */
} hw_cpu_vendor_t;
```

- Pure yardımcı: `hw_parse_cpu_vendor(const char *cpuinfo_text)` (`src/hw_parse.c`, unit-tested).
- Yetenek kararları yine **sysfs varlığına** öncelik verir (ör. `coretemp` varsa oku); `cpu_vendor` öncelikle topoloji etiketleri (`CCD` vs `P/E`), güç limiti varsayılan sayısı (`pl_n = 2` vs `3`), arka uç önceliği ve `--doctor` raporlaması için kullanılır.

### 2.2. EPP Dürüstlüğü (`HW_EPP_DEFAULT` / `HW_EPP_UNKNOWN`)

- `intel_pstate` aktif modda `energy_performance_available_preferences` beş değer içerir: `default`, `performance`, `balance_performance`, `balance_power`, `power`.
- Şu an `hw_state_t` `memset(..., 0)` ile başlatıldığı için `energy_performance_preference` `"default"` döndüğünde veya düğüm hiç yokken (`intel_pstate=passive`, `acpi-cpufreq`) `hw->epp` `0` (`HW_EPP_POWER`) olarak görünür.
- **Düzeltme:**
  - `hw_epp_t` için `HW_EPP_UNKNOWN = -1` başlangıç değeri ve `HW_EPP_DEFAULT` (`"default"`) tanınması;
  - `hw_epp_name()` bilinmeyende `"--"`, `hw->has_epp` bayrağı sysfs düğümünün varlığını bildirir (`read_epp()` başarısızsa TUI EPP satırı salt-okunur `--` görünür).
  - `intel_pstate` EPP'yi ham tamsayı (`0..255`) olarak da kabul eder ve eşleşen bir ad yoksa okumada **sayı** döndürebilir (ör. `128`). `hw_epp_from_name()` sayı veya tanınmayan metin gördüğünde `HW_EPP_UNKNOWN` döner; asla en yakın ada yuvarlanmaz (Kural 3).
  - Not: Bu düzeltme yalnız Intel'i değil, EPP düğümü olmayan AMD `acpi-cpufreq` kurulumlarını da (bugün sahte `power` gösteriyor) düzeltir.
  - `ctrl_set_epp()`'in `scaling_governor == "performance"` → `"powersave"` kilit açması `intel_pstate` için zaten aktiftir (`src/control.c:120-122`); `energy_performance_preference` doğrulaması tüm mevcut CPU'larda aynı şekilde korunur.

### 2.3. Turbo Boost (`intel_pstate/no_turbo` — Ters Mantık)

| Sürücü | Sysfs düğümü | Boost AÇIK | Boost KAPALI |
|---|---|---|---|
| `amd-pstate` / `acpi-cpufreq` | `/sys/devices/system/cpu/cpufreq/boost` (+ `cpuN/cpufreq/boost`) | `1` | `0` |
| `intel_pstate` (active) | `/sys/devices/system/cpu/intel_pstate/no_turbo` | **`0`** | **`1`** |

- Pure değerlendirici (`src/hw_parse.c`, unit-tested):
  `hw_eval_cpu_boost_ex(int global_boost, int per_cpu_seen, int per_cpu_on, int intel_no_turbo)`
  - `cpufreq/boost` veya per-CPU `boost` varsa mevcut mantık (`hw_eval_cpu_boost`) çalışır.
  - Yalnız `intel_no_turbo >= 0` varsa `intel_no_turbo == 0` → `true` (boost açık), `intel_no_turbo != 0` → `false` (boost kapalı).
- **Yazım (`ctrl_set_cpu_boost`):**
  - `has_global || per_n > 0` varsa mevcut AMD/generic akış çalışır.
  - Yoksa `/sys/devices/system/cpu/intel_pstate/no_turbo` mevcutsa `on ? "0" : "1"` yazılır (`sysfs_write_paths`, direct-first → `sudo -n tee`), ardından `hw_cpu_boost_read_live()` ile geri okunarak doğrulanır.
  - BIOS turbo'yu kilitlemişse kernel `-EPERM` döner; `ctrl_classify_tee_err()` bunu doğru biçimde çekirdek/izin hatası olarak raporlar.
- **`any_cpu_boost_enabled()` (`src/control.c:349-369`):** `intel_pstate/no_turbo` kontrolünü de içerir.
- **`intel_pstate` `no_turbo=1` nüansı (⚠ saha doğrulaması gerekir — §12):** `no_turbo=1` sonrasında `cpuinfo_max_freq`'in turbo tavanında mı kaldığı yoksa `base_frequency`'ye mi indiği çekirdek sürümüne göre değişmiştir (yeni çekirdekler `intel_pstate_update_limits` ile `cpuinfo.max_freq`'i güncelliyor olabilir). Tasarım buna **bağımlı olmamalı**: `ctrl_apply_cpu_ceilings()`'in mevcut "boost kapalı + profil değişmedi → bekleme yapma, dürüst `CPU boost is off` logu" dalı her iki davranışta da doğru sonuç verir; tek şart `any_cpu_boost_enabled()`'ın `no_turbo`'yu bilmesidir.

---

## 3. CPU Sıcaklık Okuma (`k10temp` + `coretemp`)

### 3.1. Sensör Kaynağı & Keşif Önceliği

```c
typedef enum {
    HW_TEMP_NONE = 0,
    HW_TEMP_K10TEMP,    /* AMD k10temp: temp1_input (Tctl) + Tccd1..N */
    HW_TEMP_CORETEMP,   /* Intel coretemp: Package id 0 + Core <core_id> */
} hw_temp_src_t;
```

`hw->paths.cpu_temp` (eski `paths.k10temp`) ve `hw->cpu_temp_src`:
1. `cpu_vendor == HW_CPU_INTEL` ise önce `"coretemp"`, yoksa `"k10temp"` yoklanır.
2. Diğer durumlarda önce `"k10temp"`, yoksa `"coretemp"` yoklanır.
3. Suspend/resume sonrası hwmon yeniden numaralanırsa (`hwmon0 → hwmon9`) önbellek yolu sıfırlanır ve bir sonraki poll'da yeniden keşfedilir (mevcut `hw_cached_hwmon` deseni).

### 3.2. `coretemp` Kanal Haritası ve `core_id` Eşlemesi

Intel `coretemp` hwmon dizininde sensör numaraları ardışık olmak zorunda değildir ve fiziksel çekirdek ID'leri boşluklu olabilir (örnek biçim: P-core'lar `Core 0, 4, 8, …`, E-core'lar daha yüksek ardışık ID'ler; kesin değerler SKU'ya göre değişir ve §10.2 yakalamasıyla doğrulanır). `tempN` indeksi `core_id`'den türetildiği için büyük HX parçalarında `temp64`'ün üzerine çıkabilir:

- **Önbellekli tek-seferlik tarama (`hw->cache`):**
  `hw->cache.coretemp_base[256]` değiştiğinde (ilk poll veya hwmon renumber) sabit `temp1..temp64` aralığı yerine **`temp*_label` glob'u** taranır (indeks üst sınırı varsayılmaz):
  - Pure ayrıştırıcı `hw_parse_coretemp_label(const char *label, int *core_id_out)`:
    - `"Package id 0"` (veya `"Package id <n>"`, ilk paket) → paket kanalı (`cache.coretemp_pkg_ch`)
    - `"Core <N>"` → `core_id = N`, kanal numarası (`cache.coretemp_core_ch[k]`)
  - Paket kanalının `temp<pkg>_crit` dosyasından **donanım `TjMax`** (`hw->cpu_tjmax_c`, ör. `100` veya `105 °C`) bir kez okunur — Intel `--cpu-temp` (`TCC Offset`) için temel referanstır.
- **Hot-path (`hw_refresh_fast`):** Her 250 ms tick'te `tempN_label` dosyaları **asla yeniden açılmaz**; yalnız önbellekteki `temp<pkg>_input` ve `temp<ch>_input` dosyaları okunur.
  - Aynı kanalın `temp<pkg>_max` değeri `coretemp`'te `TjMax - TCC offset` hedefidir; bu, §6.1'deki `TCC Offset` yazımı için **ikinci, bağımsız bir geri okuma** kaynağıdır.
- **Ham `core_id` eşlemesi (`core_phys[]` değil!):**
  - ⚠ **Düzeltme:** Mevcut `hw_topology_build()` (`src/hw.c:466-490`) sysfs `core_id` değerlerini `core_phys[]`'e yalnızca **benzersizlerse** yazar; tekrar varsa `0..core_n-1` indekslerine düşer. Bu yedek değer `ryzen_smu` PM tablosu indeksi için anlamlıdır ama `coretemp`'in `Core <N>` etiketiyle eşlenirse yanlış çekirdeğe sıcaklık yazılır.
  - Bu yüzden yeni bir alan eklenir: `int core_sysfs_id[HW_CPU_MAX]` (ham `topology/core_id`, okunamıyorsa `-1`). `coretemp` eşlemesi **yalnız** `core_sysfs_id[i] == parsed_core_id` ile yapılır; eşleşme bulunamayan çekirdek dürüstçe `--` kalır. `core_phys[]` yalnız `ryzen_smu` için kullanılmaya devam eder.
  - `hw_sensors.c:487-488`'deki `cid < 16` sınırı yalnız `ryzen_smu` yoluna aittir (PM tablosu 16 girişlidir) ve orada kalır; `coretemp` yolunun böyle bir sınırı yoktur.
  - **Sonuç:** Intel makinelerde harici DKMS modülü ve `sudo` olmadan **root'suz per-core sıcaklık** kutudan çıktığı gibi çalışır (`hw->has_core_temp = true`)!

---

## 4. Birleşik Hibrit Topoloji Motoru (Intel P/E/LP-E + AMD Zen/Zen-c + Dual-CCD / X3D)

Bu tasarımın omurgası, tüm modern x86 dizüstü işlemcilerini **tek bir pure veri modeli** altında birleştirmektir.

### 4.1. Per-CPU Donanım Tavanı (`cpu_mhz_core_max[HW_CPU_MAX]`)

`hw_state_t`'ye her mevcut CPU için kendi donanım frekans tavanı ve tabanı eklenir:

```c
int cpu_mhz_core_min[HW_CPU_MAX]; /* cpuinfo_min_freq, MHz, kernel cpu id ile indeksli */
int cpu_mhz_core_max[HW_CPU_MAX]; /* max(cpuinfo_max_freq, amd_pstate_max_freq), raise-only */
```

- `hw->cpu_mhz_max` tüm çekirdekler arasındaki tepe değer olarak kalır (global üst sınır / kaydırıcı tavanı).
- **Her tüketici noktanın uyması gereken tek değişmez:**
  Bir CPU `id` için etkin hedef tavan `eff_target(id, req) = min(req, cpu_mhz_core_max[id])` (eğer `cpu_mhz_core_max[id] > 0` ise).
  1. **`verify_ceiling_map()` (`src/control.c:519`):** Global veya grup yazımında her CPU'yu kendi `min(req[i], core_max[id])` değerine göre doğrular (`±2 MHz`). Böylece 6P (`5000`) + 8E (`3700`) veya 4 Zen5 (`5100`) + 8 Zen5c (`3300`) makinede `--freq 5000` yazıldığında E/Zen-c çekirdeklerin `3700`/`3300` okuması **başarılı** sayılır!
     - *Açık istisna:* Kullanıcı tek bir çekirdeğe veya E/Zen-c grubuna kendi donanım tavanının üzerinde açık değer verirse (ör. `--freq group e 4500` iken E-core max `3700`), `ctrl_set_cpu_max_mhz_list` bunu `3700`'e kırparak açıkça loglar (`clamped to group max 3700 MHz`) — sessiz hata ya da 6.3 s bekleme olmaz.
  2. **`editor_corefreq.c`:**
     - `capped` vurgusu yalnız `val + 2 < core_max[id]` olduğunda yanar (E-core/Zen-c kendi tavanındayken "capped" görünmez!).
     - `o` ("max") tuşu seçili çekirdeğe/gruba/tüm çekirdeklere global tavanı değil **her çekirdeğin kendi `core_max[id]` değerini** stage eder.
     - `cf_clamp()` (`src/ui/editor_corefreq.c:54-60`) global `[cpu_mhz_min, cpu_mhz_max]` yerine çekirdek bazlı `[core_min[id], core_max[id]]` (grup başlığında grubun `[min, max]` aralığı) ile kıstırır; aksi hâlde E-core/Zen-c hücresine `5000` stage edilip apply'da kırpılır.
  3. **`panel_telem_full.c` (`CAP` sütunu):** Uyarı rengi `core_max[id] - cap > 50` koşuluyla yanar.
  4. **`main.c` (`--status` `below` sayacı):** Yalnız kendi `min(cpu_mhz_limit, core_max[id])` değerinin altında kalan çekirdekleri sayar.
  5. **`profile.c` (`export` / `compact` / `diff`):** `freq = 5000` altında `core_max[id] == 3700` olan ve `3700`'de duran bir E-core veya Zen-c çekirdek aggregate ile **uyumlu** sayılır → `.ctr` dosyasına 8–12 adet sahte istisna satırı yazılmaz!

### 4.2. Çekirdek Sınıfı Algılama (`hw_core_kind_t`)

```c
typedef enum {
    HW_CORE_STD = 0, /* homojen standart çekirdek */
    HW_CORE_P,       /* Intel Performance core (P-core) */
    HW_CORE_E,       /* Intel Efficiency core (E-core) */
    HW_CORE_LPE,     /* Intel Low-Power Efficiency core (SoC tile, L3 yok) */
    HW_CORE_ZEN,     /* AMD hibrit tam Zen çekirdeği (Zen 4 / Zen 5) */
    HW_CORE_ZENC,    /* AMD hibrit kompakt çekirdek (Zen 4c / Zen 5c) */
} hw_core_kind_t;
```

**Pure sınıflandırıcı (`hw_classify_cores()` — `src/hw_parse.c`, unit-tested):**

1. **Intel (`HW_CPU_INTEL`):**
   - Birincil kaynak (Linux 5.18+, root'suz):
     - `/sys/devices/cpu_core/cpus` içinde yer alan CPU'lar → `HW_CORE_P`
     - `/sys/devices/cpu_atom/cpus` içinde yer alan CPU'lar →
       - L3 `shared_cpu_list` **boşsa** (SoC tile) → `HW_CORE_LPE`
       - L3 `shared_cpu_list` **doluysa** → `HW_CORE_E`
     - *(İkincil LP-E ayrımı: gelecekte LP-E'ye ayrı küçük L3 verilirse `cpu_atom` içindeki belirgin alt saat kademesi ≤ %80 de `HW_CORE_LPE` olarak ayrılabilir.)*
   - Yedek (eski çekirdek / sanal makine — `cpu_core`/`cpu_atom` yoksa):
     - Fiziksel çekirdeklerin `cpu_mhz_core_max` değerleri arasında `min_max <= max_max * 0.85` (≥ %15 fark) varsa üst küme `HW_CORE_P`, alt küme `HW_CORE_E` (L3'süz ise `HW_CORE_LPE`); aksi hâlde tümü `HW_CORE_STD`.

2. **AMD (`HW_CPU_AMD`):**
   - AMD Linux çekirdeğinde `/sys/devices/cpu_core` / `cpu_atom` oluşturmaz ve Zen 4c/5c çekirdeklerinde de SMT aktiftir (SMT tek başına ayırt edici değildir).
   - **Güvenilir sinyal:** Fiziksel çekirdeklerin `amd_pstate_max_freq` (yoksa boost açıkken `cpuinfo_max_freq`) dağılımı:
     - En yüksek tavan `H = max(core_max)` ve en düşük tavan `L = min(core_max)` hesaplanır.
     - **`L * 100 <= H * 85`** (en az **%15** tavan farkı) koşulu sağlanıyorsa, orta eşik `M = (H + L) / 2` üzerinden `core_max >= M` → `HW_CORE_ZEN`, `core_max < M` → `HW_CORE_ZENC` atanır.
     - **Neden %15 eşiği güvenlidir?**
       - Gerçek tüm AMD hibrit SKU'ları (Phoenix 2 `4900/3500` = %29, Krackan `5000/3500` = %30, Strix Point HX 370 `5100/3300` = %35) bu eşiğin çok üzerindedir.
       - AMD X3D çift-CCD modelleri (`7945HX3D` ~%4, `7950X3D` ~%8.7) ve CPPC preferred-core bin farkları bu eşiğin çok altındadır → asla yanlışlıkla `ZEN-C` işaretlenmez (ama §4.1'deki `cpu_mhz_core_max[]` sayesinde X3D yine sorunsuz çalışır!).
       - `amd_pstate_max_freq` değeri `Quiet` (boost kapalı) profilde de sabit kaldığından açılış profiline göre topoloji değişmez.
       - `acpi-cpufreq` altında `amd_pstate_max_freq` yoksa ve `cpuinfo_max_freq` eşitse tüm çekirdekler dürüstçe `HW_CORE_STD` kalır, L3 grupları (`CCD1/CCD2`) devreye girer.
       - **⚠ Çekirdek sürümü şartı (§12):** `amd-pstate`'in per-core tavanı hibrit parçalarda ancak çekirdek CPUID `0x80000026` çekirdek tipine göre ayrı boost oranı hesapladığında farklılaşır (~Linux 6.13+). Daha eski çekirdeklerde tüm çekirdekler aynı tavanı raporlayabilir → sınıflandırıcı dürüstçe `HW_CORE_STD` döner ve gruplama L3'e düşer (Strix Point'te yine doğru 2 grup çıkar; Phoenix 2'de tek grup). `ctron` inline-asm CPUID çalıştırmaz; ileride çekirdek bu bilgiyi sysfs'e açarsa birincil sinyal o olur.

3. **Tek-seferlik sınıflandırma değişmezi:** Çekirdek sınıflandırması yalnız `hw_init()`'te bir kez yapılır (topoloji çalışma anında değişmez — `src/hw.h:286-287`). `amd_pstate_max_freq` yoksa ve `ctron` `Quiet` (boost kapalı) altında açılırsa `cpuinfo_max_freq` nominal görünebilir → `STD`; sonraki profil değişiminde yeniden sınıflandırma **yapılmaz** (`# topo:` kararlılığı korunur), ancak `cpu_mhz_core_max[]` raise-only güncellenmeye devam ettiği için frekans doğrulaması doğru çalışır.

### 4.3. Tek Gruplama Kuralı: `(core_kind, l3_domain)` → `core_grp[]`

Mevcut `core_ccd[]` / `ccd_n` alanları vendor-bağımsız **`core_grp[]`**, **`grp_n`** ve **`grp_kind[HW_GRP_MAX]`** (`HW_GRP_MAX = 16`) olarak genelleştirilir. İki fiziksel çekirdek yalnızca **hem `core_kind` hem de L3 `shared_cpu_list` alanı aynıysa** aynı gruba girer.

| CPU Örneği | `(kind, L3)` Kümeleri | Grup Başlıkları (TUI) | Grup Kısa Adları (CLI) | `# topo:` Parmak İzi |
|---|---|---|---|---|
| AMD Dual-CCD (8+8) | `(STD, L3-0)`, `(STD, L3-1)` | `CCD1`, `CCD2` | `ccd0`, `ccd1` (veya `0`, `1`) | `32t/16c/8+8` |
| AMD Single-CCD (8c) | `(STD, L3-0)` | `CORES` | `0` | `16t/8c/8` |
| AMD Strix Point (4 Zen5 + 8 Zen5c) | `(ZEN, L3-0)`, `(ZENC, L3-1)` | `ZEN`, `ZEN-C` | `zen`, `zenc` (`0`, `1`) | `24t/12c/4Z+8Zc` |
| AMD Phoenix 2 (2 Zen4 + 4 Zen4c, **tek L3!**) | `(ZEN, L3-0)`, `(ZENC, L3-0)` | `ZEN`, `ZEN-C` | `zen`, `zenc` (`0`, `1`) | `12t/6c/2Z+4Zc` |
| AMD Krackan Point (4 Zen5 + 4 Zen5c, 2 CCX — ⚠ L3 düzeni doğrulanmalı) | `(ZEN, L3-0)`, `(ZENC, L3-1)` | `ZEN`, `ZEN-C` | `zen`, `zenc` (`0`, `1`) | `16t/8c/4Z+4Zc` |
| Intel 12./13./14. Nesil (6P+8E, tek L3!) | `(P, L3-0)`, `(E, L3-0)` | `P-CORES`, `E-CORES` | `p`, `e` (`0`, `1`) | `20t/14c/6P+8E/adj` |
| Intel Meteor Lake (6P+8E+2LP-E) | `(P, L3-0)`, `(E, L3-0)`, `(LPE, ∅)` | `P-CORES`, `E-CORES`, `LP-E` | `p`, `e`, `lpe` (`0`, `1`, `2`) | `22t/16c/6P+8E+2L/adj` |
| Intel Arrow Lake (8P+16E, SMT yok) | `(P, L3-0)`, `(E, L3-0)` | `P-CORES`, `E-CORES` | `p`, `e` (`0`, `1`) | `24t/24c/8P+16E` |
| Intel Lunar Lake (4P + 4 LP-E, SMT yok) | `(P, L3-0)`, `(LPE, ∅)` | `P-CORES`, `LP-E` | `p`, `lpe` (`0`, `1`) | `8t/8c/4P+4L` |
| Intel Non-Hybrid (11th gen, 8c/16t) | `(STD, L3-0)` | `CORES` | `0` | `16t/8c/8` *(Intel istemci CPU'larında SMT kardeşleri çoğunlukla bitişik değildir: `0,8`)* |

> ⚠ **Hibrit Intel tablosundaki `/adj` ve LP-E'nin L3'süz görünmesi** gerçek sysfs ile doğrulanmalıdır (§12). Özellikle LP-E çekirdekleri için çekirdeğin `cache/index3` dizinini hiç oluşturmadığı varsayılıyor; oluşturuyorsa LP-E ayrımı `cpu_atom` içindeki saat kademesine (§4.2 ikincil kural) düşer.

> **Çoklu aynı-sınıf L3 durumu (geleceğe hazırlık):** Örneğin 2× L3'lü bir AMD makinede ikisi de `ZEN` sınıfındaysa başlıklar otomatik `ZEN-1` / `ZEN-2`, kısa adlar `zen0` / `zen1` olur; aynı sınıf tek gruptaysa doğrudan `ZEN` / `zen`, `P-CORES` / `p` kullanılır.

### 4.4. CLI & `.ctr` Snapshot Söz Dizimi (`--freq group`)

Mevcut `--freq ccd <n> <mhz>` temiz yeniden adlandırmayla **`--freq group <ad|n> <mhz>`** olur:

```ini
# topo: 20t/14c/6P+8E/adj
[power]
freq = 4800
freq = group e 3200
freq = core 0 4500
```

```bash
ctron --freq 4500                 # tüm çekirdekler (her çekirdek kendi core_max'ına kadar)
ctron --freq group p 4200         # Intel P-core grubu
ctron --freq group e 3000         # Intel E-core grubu
ctron --freq group lpe 2000       # Intel LP-E grubu
ctron --freq group zen 4600       # AMD Zen 4/5 grubu
ctron --freq group zenc 2800      # AMD Zen 4c/5c grubu
ctron --freq group ccd1 3600      # AMD Dual-CCD 2. CCD (= group 1)
ctron --freq group 0 4000         # 0-tabanlı indeks (her CPU'da geçerli)
ctron --freq core 4 3800          # tek fiziksel çekirdek (+ varsa SMT kardeşi)
```

- **Uygulama sırası (değişmez):** `aggregate → group → core` (en spesifik kazanır).
- **Pre-apply doğrulama (`profile_plan_build`) ve yabancı kural koruma (`profile_meta_t` / `prof_cf_absent_*`):**
  - Canlı makinede olmayan grup adı/indeksi (ör. AMD Dual-CCD'de `group e`, tek-CCD'de `group ccd1`) yazma başlamadan reddedilir.
  - `# topo:` uyuşmazlığında `core` satırları mevcut v2 kuralıyla reddedilir; `4 Snapshots` editörü bunları `✗` ile korur ve yalnız `x` ile düşürür.
  - **Önemli veri yapısı detayı:** Mevcut `profile_meta_t.ccd_ids[]` (`src/profile.h:55`) ve `g_ui.prof_cf_absent_id[]` (`src/ui/ui_internal.h:118`) yalnızca `int` saklar. Sembolik grup adları (`p`, `e`, `lpe`, `zen`, `zenc`, `ccd1`) `.ctr` dosyasında kullanıldığında, yabancı bir makinede aç → `Esc` → kaydet döngüsünde `group e 3200` satırının bozulmadan korunması için grup kuralları metin token'ı (`char grp_tok[PROFILE_GRP_MAX][16]` + `prof_cf_absent_tok[CF_ABSENT_MAX][16]`) ile birlikte saklanır.
- **TUI (`editor_corefreq.c` ve `panel_telem_full.c`):**
  - 2 gruplu CPU'lar (`CCD1/CCD2`, `P-CORES/E-CORES`, `ZEN/ZEN-C`) yan yana 2 sütun;
  - 3 gruplu Core Ultra (`P-CORES`, `E-CORES`, `LP-E`) geniş ekranda 3 sütun (`w >= 96`) veya 2 sütun + alt şerit (`LP-E` 2 çekirdekli küçük grup olduğu için `E-CORES` altında çok az yer kaplar).
  - Her çekirdek satırı mevcut `c<id>·<sib>` / `c<id>` biçimini korur (E-core ve Arrow Lake'te `sib == -1` olduğu için otomatik temiz `c12` görünür).

---

## 5. Birleşik Güç Limiti Modeli (`PL1 / PL2 / PL3`) & `intel-rapl`

### 5.1. 2-Limit (Intel) vs 3-Limit (AMD) Sözleşmesi

ASUS'un mainline `asus-armoury` sürücüsündeki terminolojiyle tam uyumlu, kısa ve vendor-bağımsız **`--pl`** (ve `.ctr`/`modes.ini` anahtarı **`pl`**) modeli:

| Limit | AMD Karşılığı (`pl_n = 3`) | Intel Karşılığı (`pl_n = 2`) | Anlam |
|---|---|---|---|
| **PL1** | `SPL` (`ppt_pl1_spl`) | `PL1` (`ppt_pl1_spl` / RAPL `long_term`) | Uzun süreli güç tavanı (W) |
| **PL2** | `SPPT` (`ppt_pl2_sppt`) | `PL2` (`ppt_pl2_sppt` / RAPL `short_term`) | Kısa süreli boost tavanı (W) |
| **PL3** | `FPPT` (`ppt_pl3_fppt`) | *(yok — gizli / JSON `null`)* | Anlık tepe boost tavanı (W, yalnız AMD) |

- **Sıralama değişmezi (`ctrl_pl_order`) ve 2-limitli (`pl_n == 2`) geçerlilik kuralı:**
  - `pl_n == 2` (Intel): `PL1 <= PL2` (`pl3 = 0 / -1` kullanılmaz).
  - `pl_n == 3` (AMD): `PL1 <= PL2 <= PL3`.
  - **Kritik kod tuzağı (4 noktada zorunlu güncelleme):** Mevcut kodda 3-değerli kontrol (`spl > 0 && sppt > 0 && fppt > 0`) şu 4 yerde gömülüdür; `pl_n == 2` iken hepsi `pl1 > 0 && pl2 > 0 && (pl_n < 3 || pl3 > 0)` yardımcı işlevine çekilmelidir, yoksa Intel'de sessizce devre dışı kalırlar:
    1. `src/ui/panel_workspace.c` (`pw_write_mask()`, `pw_ppt_base()`) — `1 Power` PL yazım maskesi;
    2. `src/modes.c` (`mode_snapshot()`, `mode_drift_count()`, `mode_apply()` `pl_replay` + varsayılan `turbo`/`silent` şablonları `"pl P80"`/`"pl Q45"`);
    3. `src/settings.c` (`settings_load()` / `settings_save()` aynı-boot hafızası: `last_pl1`, `last_pl2`, `last_pl3`, `last_pl_off`);
    4. `src/profile.c` & `src/ui/panel_profiles.c` (`profile_export()`, `profile_save_meta()`, `SF_PL` diff/edit).
- **CLI & `.ctr` sözdizimi:**
  - `--pl Q45 | B60 | P80 | off | on | <pl1>,<pl2> | <pl1>,<pl2>,<pl3>`
  - Hazır ayarlar donanımın `pl_n` değerine göre doğal eşlenir:
    - `Q45`: Intel `45,55` W · AMD `45,55,55` W
    - `B60`: Intel `60,75` W · AMD `60,75,75` W
    - `P80`: Intel `80,80` W · AMD `80,80,80` W
  - ⚠ **Ürün kararı açık:** Bu hazır ayarlar AMD TUF A-serisinde ayarlandı. Intel H/HX laptoplarda stok PL2 genellikle 100–160 W aralığındadır; `Q45 = 45/55 W` Intel'de çok agresif bir kısıtlama olabilir. Intel için ayrı preset değerleri ilk gerçek makine yakalamasından sonra belirlenecek.
  - **Katı arity kuralı:** Intel (`pl_n == 2`) makinede `pl1,pl2,pl3` (3 değer) veya AMD (`pl_n == 3`) makinede `pl1,pl2` (2 değer) verildiğinde sessizce kesmek/kopyalamak yerine net bir doğrulama hatası döner (`pl: this platform takes 2 values (PL1,PL2)` / `3 values (PL1,PL2,PL3)`). Böylece AMD `.ctr` dosyası yanlışlıkla Intel'e uygulanamaz (`--dry-run` da aynı kararı verir).

### 5.2. Güç Limiti Arka Uç Öncelik Zinciri (`hw_pl_mode_t`)

```c
typedef enum {
    HW_PL_LEGACY = 0,     /* asus-nb-wmi sysfs (fallback) */
    HW_PL_ARMOURY,        /* asus-armoury firmware-attributes (2- veya 3-limit) */
    HW_PL_RYZEN_SMU,      /* AMD /sys/kernel/ryzen_smu_drv MP1 + pm_table */
    HW_PL_RYZENADJ,       /* AMD sudo -n ryzenadj fallback */
    HW_PL_INTEL_RAPL,     /* Intel /sys/class/powercap/intel-rapl:0 (+ mmio) */
} hw_pl_mode_t;
```

**Keşif sırası (`hw_init`):**
1. **`HW_PL_ARMOURY`** (hem Intel hem AMD'de 1. öncelik — EC/BIOS ile doğrudan konuşur):
   - `ppt_pl1_spl/current_value` ve `ppt_pl2_sppt/current_value` okunabiliyorsa seçilir.
   - `ppt_pl3_fppt/current_value` de varsa `hw->pl_n = 3`, yoksa `hw->pl_n = 2` (Intel!).
   - ⚠ **Doğrulanmamış varsayım:** Intel ASUS modellerinde `asus-armoury`'nin tam olarak hangi öznitelikleri açtığı (yalnız `pl1/pl2` mi, yoksa `pl3`/`apu`/`platform` da mı) sürücünün model tablosuna bağlıdır ve henüz gerçek bir Intel makinede görülmedi. `pl_n` bu yüzden **vendor'dan değil, mevcut özniteliklerden** türetilir; Intel'de 3 öznitelik varsa `pl_n = 3` olur ve arity kuralı buna göre çalışır.
   - **`hw_refresh_live()` iyileştirmesi:** `HW_PL_ARMOURY` seçiliyse `current_value` dosyaları canlı geri okunur (`hw->pl_limits_live = true`), `ctrl_pl_limits()` ise `fw_max_n == hw->pl_n` şartını arar (Intel'de 2/2 yeterli — `--pl off` çalışır!).
2. **AMD'ye özel (`cpu_vendor != HW_CPU_INTEL`):**
   - `HW_PL_RYZEN_SMU` → `HW_PL_RYZENADJ` (mevcut doğrulamalı MP1/wrapper akışı korunur, `pl_n = 3`).
3. **Intel'e özel (`cpu_vendor == HW_CPU_INTEL`):**
   - **`HW_PL_INTEL_RAPL`:** `/sys/class/powercap/intel-rapl:0` altında `name == "package-0"` ve `"long_term"` + `"short_term"` kısıtları mevcutsa seçilir (`pl_n = 2`).
4. **`HW_PL_LEGACY`:** Yukarıdakilerin hiçbiri yoksa `asus-nb-wmi` (`pl_n = (vendor == INTEL) ? 2 : 3`).

### 5.3. `HW_PL_INTEL_RAPL` Detay Sözleşmesi (MSR + MMIO)

Intel laptoplarda güç sınırları iki ayrı RAPL alanından uygulanır ve donanım **ikisinin minimumunu** uygular:
- **MSR alanı:** `/sys/class/powercap/intel-rapl:0`
- **MMIO (MCHBAR) alanı (varsa):** `/sys/class/powercap/intel-rapl-mmio:0`

**Kurallar:**
1. **İsimle kısıt eşleme (`hw->cache`):** `constraint_0_name`..`constraint_3_name` okunup `"long_term"` → PL1 indeksi, `"short_term"` → PL2 indeksi olarak eşlenir (sabit `0`/`1` varsayılmaz).
2. **Birim çevrimi:** Sysfs **mikrowatt (`µW`)** kullanır (`W * 1000000LL` yazılır; okunurken `uw / 1000000`).
3. **Sınır penceresi (`ctrl_pl_limits`):** `constraint_<pl1/pl2>_max_power_uw` pozitif ve makul (`15..250 W`) ise BIOS/donanım üst sınırı olarak alınır (`--pl off` için güvenli tavan); okunamıyorsa güvenli varsayılan pencere kullanılır ve `--pl off` reddedilir. *(`PL1 15–115 W`, `PL2 25–150 W` yer tutucu değerlerdir; birçok platformda `max_power_uw` yalnız `long_term` için dolu veya `0`'dır — gerçek yakalamayla kesinleşecek.)*
3a. **MSR kilit biti:** BIOS `MSR_PKG_POWER_LIMIT` kilit bitini (bit 63) set ettiyse çekirdek MSR alanına yazımı reddeder (`-EACCES`/`-EPERM`) veya değer değişmez. Bu durumda MMIO yazımı yine denenir; geri okuma (madde 4) sonucu dürüstçe raporlar (`MSR PL locked by firmware`). ASUS Intel modellerinde gerçek gücü EC'nin `asus-armoury`/WMI yoluyla yönettiği durumlar bu yüzden ARMOURY'nin RAPL'dan önce gelmesinin sebebidir.
4. **Yazma ve doğrulama (Rule 4):**
   - Önce `enabled` (`1`) kontrol edilir; `0` ise `1` yazılır.
   - Yeni PL1 ve PL2 mikrowatt değerleri **hem MSR (`intel-rapl:0`) hem de varsa MMIO (`intel-rapl-mmio:0`)** düğümlerine yazılır (direct-first → `sudo -n tee`).
   - Yazım sonrası her iki düğümden geri okunur; ikisinin minimumu hedeflenen değerle `±1 W` içinde eşleşmiyorsa (ör. BIOS/EC kilidi veya `thermald` anında ezdiyse) `VERIFY FAILED` loglanır ve `-1` dönülür.
5. **`thermald` tespiti (`--doctor`):**
   - Yalnız `--doctor` çağrısında bir kez (asla poll döngüsünde değil) hafif salt-okunur kontrol (`/run/thermald/thermald.pid` veya `/proc/<pid>/comm == "thermald"`) ile `thermald` çalışıyorsa `--doctor` şu uyarıyı verir:
     `thermald : active (may override Intel RAPL MMIO PL1/PL2 limits)`.

### 5.4. `intel-rapl` Canlı Watt Telemetrisi (`energy_uj`)

- **Okunan alanlar (isimle keşfedilir, `hw->paths` içinde önbellekli):**
  - `intel-rapl:0/energy_uj` (`name == "package-0"`) → `hw->cpu_pkg_mw`
  - `intel-rapl:0:0/energy_uj` (`name == "core"`) → `hw->cpu_cores_mw`
  - `intel-rapl:0:1/energy_uj` (`name == "uncore"`) → `hw->cpu_soc_mw` (iGPU + uncore)
- **64-bit okuma zorunluluğu (`src/util.{h,c}`):** Mevcut `ut_read_int()` (`src/util.h:45`) 32-bit `int` döndürür (`INT_MAX ≈ 2.14×10⁹`). `energy_uj` ve `max_energy_range_uj` ~262 milyar (`2.62×10¹¹` µJ) değerine çıktığı için `ut_read_int()` anında taşar. `src/util.{h,c}` içine **`int ut_read_u64(const char *path, uint64_t *out)`** (`strtoull` tabanlı, tüm satır doğrulamalı, unit-tested) eklenir; `constraint_*_power_limit_uw` ve `energy_uj` / `max_energy_range_uj` bu kapıdan okunur.
- **Delta ve wrap-around matematiği (pure, `hw_parse.c`'de unit-tested; donanım sayacı 32-bit'tir, çekirdek bunu µJ'ye çevirip `max_energy_range_uj`'de sarar):**
  - Intel RAPL enerji sayacı `max_energy_range_uj` değerinde sıfırlanır (genelde ~262 kJ — 65 W yükte ~67 dk'da bir).
  - İki poll arasında (`dt_ms > 0 && dt_ms < 30000`):
    ```c
    uint64_t delta_uj = (now_uj >= prev_uj)
        ? (now_uj - prev_uj)
        : (max_range_uj - prev_uj + now_uj);
    int power_mw = (int)(delta_uj / (uint64_t)dt_ms); /* µJ / ms == mW */
    ```
  - `0 <= power_mw <= 500000` (500 W) dışındaki anormal sıçramalar (ör. uyku/uyanma sonrası sayaç sıfırlanması) o tick için atlanır (`-1`).
  - İlk poll yalnız `prev_uj` + `prev_ms` alanlarını (`hw->cache` içinde) doldurur, değer üretmez (priming → dürüst `--`).
- **CVE-2020-8694 (PLATYPUS) güvenlik kuralı:**
  - Linux 5.10+'dan beri `energy_uj` varsayılan olarak `0400 root:root` iznindedir.
  - `open()` `EACCES`/`EPERM` dönerse `hw->cache.rapl_energy_denied = true` işaretlenir; poll döngüsü bir daha dosya açıp durmaz, `sudo` **asla** çağrılmaz, telemetri dürüstçe `--` gösterir ve `--doctor` bunu tek satırda açıklar (`intel-rapl energy: root-only (0400, CVE-2020-8694); see SECURITY.md`).

---

## 6. Sıcaklık Limiti (`--cpu-temp` ↔ Intel `TCC Offset`) ve Intel iGPU (`i915` / `xe`)

### 6.1. Intel `--cpu-temp` (`TCC Activation Offset`)

- **Güvenlik kuralı:** Ham `/dev/cpu/0/msr` yazımı Secure Boot (`lockdown=integrity`) altında çekirdek tarafından engellenir ve tüm CPU MSR alanına erişim açtığı için `ctron`'un en-az-ayrıcalık ilkesine aykırıdır — **kesinlikle kullanılmaz**.
- **⚠ Kapsam notu:** `intel_tcc_cooling` sürücüsü yalnız desteklediği CPU modellerinde ve **yalnız TCC offset MSR'ı kilitli değilse** cooling device kaydeder; kilitliyse düğüm hiç oluşmaz. Bu yüzden "düğüm yok" durumu `--doctor`'da `TCC offset: unavailable (unsupported model or firmware-locked)` olarak raporlanır ve `--cpu-temp` Intel'de dürüstçe reddedilir. Desteklenen model listesi çekirdek sürümüne göre değişir (§12).
- **Mainline sysfs arayüzü (Linux 5.12+ `intel_tcc_cooling` / `processor_thermal_device`):**
  1. Birincil: `/sys/class/thermal/cooling_device*/` altında `type == "TCC Offset"`:
     - `max_state` = izin verilen en büyük offset (genelde `15` veya `63` °C)
     - `cur_state` = aktif offset °C (`hedef = TjMax - cur_state`)
  2. İkincil (aynı çekirdek sürücüsünün PCI özniteliği): `/sys/bus/pci/devices/*/tcc_offset_degree_celsius`.
- **Hesaplama ve doğrulama:**
  - `TjMax`: `coretemp`'teki `temp<pkg>_crit / 1000` (ör. `100` veya `105` °C; yoksa `100` değil — okunamıyorsa `TCC Offset` devre dışı bırakılır, uydurma yok!).
  - `--cpu-temp 85` → `offset = clamp(TjMax - 85, 0, max_state)`.
  - `--cpu-temp off` → `offset = 0` (`TjMax` stok tavanına geri dön).
  - Yazım sonrası `cur_state` **ve** `coretemp` `temp<pkg>_max` (= `TjMax - offset`) geri okunur (Rule 4; ikinci kaynak firmware'in değeri gerçekten aldığını kanıtlar). `thermald` de TCC offset'i yönetebilir; `--doctor`'daki `thermald` uyarısı bunu da kapsar. ASUS BIOS `MSR_TEMPERATURE_TARGET` kilidini koyduysa çekirdek `-EPERM`/`-EINVAL` döner veya eski değeri okur → dürüst hata (`BIOS locked TCC offset`).

### 6.2. Intel iGPU Telemetrisi (`i915` ve `xe`)

`hw->igpu_drv` (`HW_IGPU_NONE`, `HW_IGPU_AMDGPU`, `HW_IGPU_I915`, `HW_IGPU_XE`) ve `hw->paths.igpu_dev`:

- **PCI kimliği doğrulaması (hibrit NVIDIA + Intel laptopta karışma sıfır):**
  - `/sys/class/drm/card*/device/vendor` kontrol edilir (`0x1002` = AMD, `0x8086` = Intel; `0x10de` = NVIDIA dışlanır) ve `class` `0x03*` (display controller) doğrulanır.
- **`i915` (11.–14. nesil + Meteor Lake varsayılanı):**
  - Canlı saat: `cardN/gt_act_freq_mhz` (yoksa `cardN/gt/gt0/rps_act_freq_mhz`) → `hw->igpu_mhz`.
  - `igpu_temp`, `igpu_busy`, `igpu_vdd*`: `i915` standart sysfs'te sunmadığı için dürüstçe `-1` (`--`).
- **`xe` (Lunar Lake / Arrow Lake / yeni çekirdekler):**
  - Canlı saat: `cardN/device/tile0/gt0/freq0/act_freq` → `hw->igpu_mhz`.
  - Varsa `"xe"` hwmon üzerinden sıcaklık/güç okunabilir; yoksa `-1` (`--`).
- **TUI (`5 Telemetry` → `iGPU`):** Sürücü adını dinamik gösterir (`amdgpu` / `i915` / `xe`); `amdgpu`'ya özgü `vddgfx`/`vddnb` ve `APU PPT` not satırı yalnız `amdgpu` üzerinde basılır.

---

## 7. Temiz Yeniden Adlandırma Tablosu (Breaking)

Kullanıcı tabanı küçükken AMD'ye özgü miras isimleri taşımak yerine tek seferde temiz, vendor-bağımsız adlandırmaya geçilir (`CHANGELOG.md` altında `### Changed (Breaking)` olarak duyurulur):

| Alan | Eski Ad (AMD-özel) | Yeni Ad (Vendor-bağımsız) | Not |
|---|---|---|---|
| **CLI güç limiti** | `--ppt Q45\|…\|spl,sppt,fppt` | `--pl Q45\|…\|pl1,pl2[,pl3]` | Intel 2 değer, AMD 3 değer |
| **CLI çekirdek grubu** | `--freq ccd <n> <mhz>` | `--freq group <ad\|n> <mhz>` | `0..N`, `ccd0/1`, `zen/zenc`, `p/e/lpe` |
| **`.ctr` / `modes.ini`** | `ppt = …`, `freq = ccd <n> <mhz>` | `pl = …`, `freq = group <ad\|n> <mhz>` | `# topo:` v3 hibrit biçimli; `modes.c` varsayılanları da `pl` olur |
| **`settings.ini` (boot hafızası)** | `last_ppt_spl`/`sppt`/`fppt`/`off` | `last_pl1`/`last_pl2`/`last_pl3`/`last_pl_off` | Aynı-boot hafızası (`pl_n == 2` uyumlu) |
| **`--doctor --json`** | `k10temp_c`, `ryzen_smu_core_temp`, `ryzen_smu_core_volt`, `ryzen_smu_limits_live`, `ppt_sysfs`, `ppt_iface`, `ppt_limits_bios` | `cpu_vendor`, `cpu_topology`, `cpu_temp_c`, `cpu_temp_sensor`, `per_core_temp`, `per_core_source`, `per_core_volt`, `power_limits_live`, `pl_sysfs`, `pl_iface`, `pl_count`, `pl_limits_bios`, `cpu_temp_limit_iface`, `igpu_driver`, `thermald_active` | Tek şemada AMD + Intel tam temsil |
| **`--status --json`** | `cpu_smu`, `temps.ccd1_c`/`ccd2_c`, `power.ppt_spl_w`/`ppt_sppt_w`/`ppt_fppt_w`/`ppt_off` | `cpu_power` (`pkg_w`, `cores_w`, `soc_w`, `vdd_mv`, `soc_mv`, `source`), `temps.die_c: [...]`, `power.pl1_w`, `power.pl2_w`, `power.pl3_w`, `power.pl_count`, `power.pl_off`, `igpu.driver` | Intel'de `pl3_w: null`, `pl_count: 2` |
| **`--csv` başlığı** | `apu_ppt_mw` | `cpu_pkg_mw` | AMD SMU / amdgpu / Intel RAPL pkg |
| **TUI `1 Power`** | `POWER LIMITS (PPT)`, `SPL/SPPT/FPPT`, `(amd-pstate)` | `CPU POWER LIMITS`, Intel: `PL1 / PL2`, AMD: `PL1 (SPL) / PL2 (SPPT) / PL3 (FPPT)`, `(pstate EPP)` | Intel'de 3. satır gizli |
| **TUI `5 Telemetry`** | `Tctl`, `k10temp`, `APU PPT`, `%d CCD`, `SMU pkg` | Dinamik: `Tctl`/`Package`, `k10temp`/`coretemp`, `PKG PWR`, `2 CCD`/`6P+8E`/`4Z+8Zc`, `pkg` | Sensöre göre dürüst notlar |
| **Dahili C tipleri** | `hw_ppt_mode_t`, `paths.k10temp`, `core_ccd[]`, `ccd_n` | `hw_pl_mode_t`, `paths.cpu_temp`, `core_grp[]`, `grp_n`, `core_kind[]`, `cpu_mhz_core_max[]` | Sıfır static BSS korunur |
| **`contrib/` wrapper** | `ctron-ppt` (AMD SMU/ryzenadj wrapper'ı) | `ctron-ppt` korunur (yalnız AMD SMU/ryzenadj yolu; Intel RAPL zaten sysfs `tmpfiles.d` ile doğrudan yazılır, ayrı wrapper gerekmez) | `SECURITY.md` güncellenir |

> **Kural 6 hatırlatması:** `--pl` ve `--freq group` değişiklikleri uygulandığında aynı commit içinde `src/main.c` (`--help`), `README.md` (bayrak bloğu), `man/ctron.1` ve `completions/{ctron.bash,_ctron,ctron.fish}` + `scripts/completion_test.py` birlikte güncellenir (`make check-help` ve `make comptest` yeşil olmalı).

---

## 8. Güvenlik & Ayrıcalık Modeli (`contrib/` ve `SECURITY.md`)

Intel tarafında tüm günlük yazmalar mainline sysfs düğümlerine gittiği için harici setuid/wrapper betiğine ihtiyaç yoktur; mevcut `ctron` grubu + `tmpfiles.d` / `udev` modeli doğrudan genişler:

1. **`contrib/ctron.tmpfiles.conf` ekleri:**
   ```text
   # Intel turbo boost (intel_pstate active mode; 0 = boost on, 1 = off)
   z /sys/devices/system/cpu/intel_pstate/no_turbo                                   0664 root ctron -

   # Intel RAPL PL1/PL2 power limits (MSR + MMIO); energy_uj intentionally omitted
   z /sys/class/powercap/intel-rapl:0/enabled                                        0660 root ctron -
   z /sys/class/powercap/intel-rapl:0/constraint_*_power_limit_uw                    0660 root ctron -
   z /sys/class/powercap/intel-rapl-mmio:0/enabled                                   0660 root ctron -
   z /sys/class/powercap/intel-rapl-mmio:0/constraint_*_power_limit_uw               0660 root ctron -
   ```
2. **`contrib/99-ctron.rules` eki:**
   - `TCC Offset` cooling device için hedefe özel kural (diğer cooling device'ları açmadan!):
     ```udev
     SUBSYSTEM=="thermal", ATTR{type}=="TCC Offset", \
       RUN+="/usr/bin/chgrp $env{CTRON_GROUP} /sys$devpath/cur_state", \
       RUN+="/usr/bin/chmod 0660 /sys$devpath/cur_state"
     ```
   - `intel-rapl-mmio` cihazı `processor_thermal_device` ile geç yüklenebileceği için `SUBSYSTEM=="powercap"` add olayında `systemd-run --quiet --collect --on-active=1s /usr/bin/systemd-tmpfiles --create --prefix=/sys/class/powercap` tetiklenir (mevcut `asus-nb-wmi` gecikmeli geçiş deseniyle uyumlu; gerçek açılış zamanlaması §12'de doğrulanır).
3. **`contrib/sudoers.ctron.example` eki:**
   - `CTRON_SYSFS` cmnd alias'ına `/usr/sbin/tee /sys/class/powercap/intel-rapl*/constraint_*_power_limit_uw` ve `/usr/sbin/tee /sys/class/powercap/intel-rapl*/enabled` eklenir (`intel_pstate/no_turbo` zaten `/sys/devices/system/cpu/*` kapsamındadır; `TCC Offset` için geniş `cooling_device*` yerine `99-ctron.rules` tercih edilir).
   - *Güvenlik notu (`SECURITY.md` §2.1 / §4.6):* `sudoers` glob karakteri `*` `/` ve boşluğu da eşlediği için `sudoers` kuralları her zaman `tmpfiles.d` + `99-ctron.rules` grubundan daha geniştir; Intel kullanıcıları için de öncelikli öneri `ctron` grubu + `tmpfiles.d` / `udev` kurulumudur.
4. **Varsayılan olarak AÇILMAYANLAR (`SECURITY.md`'de gerekçesiyle belgelenir):**
   - `/sys/class/powercap/intel-rapl*/energy_uj`: CVE-2020-8694 (PLATYPUS güç yan-kanalı) sebebiyle varsayılan `tmpfiles.conf`'ta yer almaz; tek-kullanıcılı laptopta canlı watt telemetrisi isteyen kullanıcı için `SECURITY.md`'de opt-in tek satırlık `z` örneği verilir.
   - `/dev/cpu/*/msr`: Hiçbir zaman okunmaz/yazılmaz.
5. **`CTRON_SYSFS_ROOT` güvenlik değişmezi:** Tüm yeni `/sys/devices/cpu_core`, `/sys/devices/cpu_atom`, `/sys/class/powercap/intel-rapl*`, `/sys/class/thermal/cooling_device*`, `/sys/class/drm/card*` okumaları/yazmaları `ut_sys_path()` / `ut_sys_unroot()` kapısından geçer; mock kök aktifken `sudo -n` kesinlikle kapalı kalır.

---

## 9. Uygulama Fazları (Faz A ve Faz B)

### Faz A — Temel Intel + Hibrit CPU Altyapısı & Temiz Yeniden Adlandırma

*Hedef: Intel laptoplar ve hibrit AMD (Zen 4c/5c) laptoplar eksiksiz sıcaklık, topoloji, boost, EPP ve heterojen frekans tavanı kontrolüne kavuşur; temiz yeniden adlandırma tek seferde tamamlanır.*

1. **`src/hw.h`, `src/hw_internal.h`, `src/hw_parse.c`, `src/hw.c`, `src/hw_sensors.c`:**
   - `hw_cpu_vendor_t`, `hw_temp_src_t`, `hw_core_kind_t`, `cpu_mhz_core_min/max[]`, `core_sysfs_id[]`, `core_grp[]`/`grp_n`/`grp_kind[]`, `HW_EPP_DEFAULT`/`HW_EPP_UNKNOWN`.
   - `hw_parse_cpu_vendor()`, `hw_parse_coretemp_label()`, `hw_eval_cpu_boost_ex()`, `hw_classify_cores()`, güncellenmiş `hw_topology_group()` + `hw_topology_fingerprint()`.
   - `coretemp` okuyucu (`temp*_label` glob'uyla önbellekli kanal haritası + `TjMax`/`temp*_max` + `core_sysfs_id[i]` per-core sıcaklık).
   - `intel_pstate/no_turbo` okuma + `hw_cpu_limits_sweep()` per-CPU min/max.
2. **`src/control.{h,c}`, `src/cmds.c`, `src/profile.{h,c}`, `src/modes.{h,c}`, `src/settings.c`:**
   - `verify_ceiling_map()` & `ctrl_apply_cpu_ceilings()` per-CPU `core_max[id]` uyumu.
   - `ctrl_set_cpu_boost()` + `any_cpu_boost_enabled()` `no_turbo` desteği.
   - `--freq group <ad|n> <mhz>` + `--pl` (Faz A'da temiz adlandırma geçişi; `modes.c` varsayılanları `"pl P80"`/`"pl Q45"` ve `settings.c` `last_pl1/2/3/off` dahil; Intel 2-limit arka ucu Faz B'de).
   - `profile_meta_t` `ccd_* → grp_*` (sembolik grup token koruma `grp_tok[][]` dahil), `ppt_* → pl_*`, `# topo:` v3.
3. **`src/main.c`, `src/ui/{panel_workspace,panel_profiles,editor_corefreq,panel_telem_full,ui}.c`:**
   - Dinamik `k10temp`/`coretemp`, `Tctl`/`Package`, `CCD`/`P-CORES`/`E-CORES`/`LP-E`/`ZEN`/`ZEN-C` başlıkları; per-core `cf_clamp()`/`capped`/`o` max düzeltmesi; yeni `--doctor --json`, `--status --json`, `--csv` şemaları.
4. **Belgeler, tamamlamalar & testler:**
   - `man/ctron.1`, `completions/*`, `README.md`, `scripts/completion_test.py`.
   - `scripts/tui_smoke.py` içindeki tüm `--ppt`/`ccd` akış beklentilerinin `--pl`/`group` ve yeni etiketlere güncellenmesi (~36 referans).
   - `tests/test_hw_parse.c`, `tests/test_util_config.c`, `tests/test_snapshots.c`, `tests/test_sysfs_mock.c` ve `scripts/tui_smoke.py --offline` içine Intel Raptor Lake (`6P+8E`), Core Ultra (`6P+8E+2LPE`) ve AMD Strix Point (`4Z+8Zc`) + Phoenix 2 (`2Z+4Zc`) profilleri.

### Faz B — Intel 2-Limit Güç Kontrolü, Enerji Telemetrisi, `TCC Offset` & Intel iGPU

*Hedef: Intel ASUS laptoplarda tam özellik eşitliği (PL1/PL2 kontrol + geri okuma, opsiyonel watt telemetrisi, sıcaklık tavanı, iGPU saati, root'suz `contrib/` kuralları).*

1. **Altyapı & güç limitleri (`src/util.{h,c}`, `src/hw.c`, `src/control.{h,c}`, `src/cmds.c`, `src/modes.c`, `src/settings.c`, `src/profile.c`, `src/ui/{panel_workspace,panel_profiles}.c`):**
   - `ut_read_u64()` (64-bit `µW`/`µJ` okuma, taşma korumalı, unit-tested).
   - `hw->pl_n` (öznitelik/arka uç tabanlı `2` veya `3`) ve `HW_PL_ARMOURY` 2-limit + canlı `current_value` okuma.
   - `HW_PL_INTEL_RAPL` (MSR + MMIO `constraint_*_name` eşlemesi, MSR kilit biti farkındalığı, çift yazım + Rule 4 doğrulama, `thermald` tespiti).
   - `panel_workspace`, `panel_profiles`, `modes`, `settings` ve `profile` içinde `pl_n == 2` uyumu (`pl3` gereksiniminin kalkması, Intel'de 3. satırın temiz gizlenmesi + katı arity doğrulaması).
2. **Enerji telemetrisi (`src/hw_sensors.c`, `src/hw_parse.c`, `src/ui/panel_telem_full.c`):**
   - `intel-rapl` `energy_uj` (pkg / core / uncore) wrap-around korumalı delta okuyucu (`hw->cache`), `EACCES` latch + dürüst `--`.
3. **Sıcaklık limiti (`src/hw.c`, `src/control.c`, `src/cmds.c`):**
   - Mainline `TCC Offset` (`cooling_device` / `tcc_offset_degree_celsius`) + `TjMax` tabanlı `--cpu-temp` okuma/yazma/doğrulama; BIOS kilidi algılama.
4. **Intel iGPU (`src/hw_sensors.c`, `src/main.c`, `src/ui/panel_telem_full.c`):**
   - PCI `0x8086` doğrulamalı `i915` ve `xe` frekans okuma + sürücü-duyarlı UI/JSON çıktısı.
5. **Ayrıcalık & dokümanlar:**
   - `contrib/ctron.tmpfiles.conf`, `contrib/99-ctron.rules`, `contrib/sudoers.ctron.example`, `SECURITY.md`, `HARDWARE.md`, `README.md` uyumluluk matrisi.
6. **Faz B hermetik testleri:**
   - `asus-armoury` 2-limit + `intel-rapl` MSR+MMIO yazma/kırpılma/wrap-around + `0400` `energy_uj` izin reddi + `TCC Offset` (açık ve kilitli) + `i915`/`xe` sahte sysfs testleri.

---

## 10. Fiziksel Intel Laptop Olmadan Doğrulama & Gerçek Makine Yakalama

### 10.1. Hermetik `CTRON_SYSFS_ROOT` Test Matrisi

Her derleme ve CI koşusunda 5 gerçekçi sahte sysfs profili otomatik doğrulanır:

| Profil | Topoloji | Sıcaklık | Boost | Güç Limiti | iGPU |
|---|---|---|---|---|---|
| `amd-dual-ccd` | `32t/16c/8+8` | `k10temp` + `ryzen_smu` | `cpufreq/boost` | `armoury` (3) / `ryzen_smu` | `amdgpu` |
| `amd-strix-hybrid` | `24t/12c/4Z+8Zc` (2 L3) | `k10temp` | `cpufreq/boost` | `armoury` (3) | `amdgpu` |
| `amd-phoenix2-hybrid` | `12t/6c/2Z+4Zc` (1 L3) | `k10temp` | `cpufreq/boost` | `ryzenadj` / `legacy` | `amdgpu` |
| `intel-raptor-hybrid` | `20t/14c/6P+8E/adj` (1 L3) | `coretemp` (boşluklu `core_id`) | `intel_pstate/no_turbo` | `intel-rapl` (MSR+MMIO) | `i915` |
| `intel-ultra-hybrid` | `22t/16c/6P+8E+2L/adj` | `coretemp` | `intel_pstate/no_turbo` | `armoury` (2) + `TCC Offset` | `xe` |

### 10.2. Nadir Erişilen Intel Laptoplar İçin Salt-Okunur Sysfs Yakalama Listesi

Fırsat bulup gerçek bir Intel ASUS laptopa kısa süreliğine erişildiğinde **sıfır kurulum, sıfır yazma, sıfır kişisel/seri verisi** ile ~1 saniyede şu düğümler toplanıp doğrudan `CTRON_SYSFS_ROOT` fikstürüne çevrilebilir:

```bash
# Salt-okunur Intel sysfs + procfs özeti (kişisel/seri bilgisi içermez)
OUT=/tmp/ctron-intel-probe.txt
{
  echo "=== KERNEL ==="; uname -r
  echo "=== DMI ==="; cat /sys/devices/virtual/dmi/id/{sys_vendor,product_name} 2>/dev/null
  echo "=== CPUINFO (head) ==="; grep -m4 -E 'vendor_id|model name' /proc/cpuinfo
  echo "=== PRESENT ==="; cat /sys/devices/system/cpu/present
  echo "=== HYBRID PMU ==="; head -n1 /sys/devices/cpu_core/cpus /sys/devices/cpu_atom/cpus 2>/dev/null
  echo "=== PSTATE / EPP AVAIL ==="
  head -n1 /sys/devices/system/cpu/intel_pstate/* /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_available_preferences 2>/dev/null
  echo "=== CPUFREQ/TOPO ==="
  for c in /sys/devices/system/cpu/cpu[0-9]*; do
    id=${c##*/cpu}
    printf "cpu%s drv=%s gov=%s epp=%s min=%s max=%s amax=%s smax=%s base=%s cid=%s sib=%s clus=%s l3=%s\n" \
      "$id" \
      "$(cat $c/cpufreq/scaling_driver 2>/dev/null)" \
      "$(cat $c/cpufreq/scaling_governor 2>/dev/null)" \
      "$(cat $c/cpufreq/energy_performance_preference 2>/dev/null)" \
      "$(cat $c/cpufreq/cpuinfo_min_freq 2>/dev/null)" \
      "$(cat $c/cpufreq/cpuinfo_max_freq 2>/dev/null)" \
      "$(cat $c/cpufreq/amd_pstate_max_freq 2>/dev/null)" \
      "$(cat $c/cpufreq/scaling_max_freq 2>/dev/null)" \
      "$(cat $c/cpufreq/base_frequency 2>/dev/null)" \
      "$(cat $c/topology/core_id 2>/dev/null)" \
      "$(cat $c/topology/thread_siblings_list 2>/dev/null)" \
      "$(cat $c/topology/cluster_cpus_list 2>/dev/null)" \
      "$(for x in $c/cache/index*; do [ "$(cat $x/level 2>/dev/null)" = 3 ] && cat $x/shared_cpu_list 2>/dev/null && break; done)"
  done
  echo "=== CORETEMP ==="
  for h in /sys/class/hwmon/hwmon*; do
    [ "$(cat $h/name 2>/dev/null)" = coretemp ] && head -n1 $h/temp*_label $h/temp*_input $h/temp*_max $h/temp*_crit 2>/dev/null
  done
  echo "=== POWERCAP ==="; head -n1 /sys/class/powercap/intel-rapl*/name /sys/class/powercap/intel-rapl*/enabled /sys/class/powercap/intel-rapl*/constraint_* /sys/class/powercap/intel-rapl*/max_energy_range_uj 2>/dev/null
  echo "=== RAPL PERMS ==="; ls -l /sys/class/powercap/intel-rapl*/energy_uj /sys/class/powercap/intel-rapl*/constraint_*_power_limit_uw 2>/dev/null
  echo "=== ARMOURY / NB-WMI ==="
  ls -1 /sys/class/firmware-attributes/asus-armoury/attributes/ /sys/devices/platform/asus-nb-wmi/ 2>/dev/null
  head -n1 /sys/class/firmware-attributes/asus-armoury/attributes/ppt_*/{current,min,max}_value 2>/dev/null
  echo "=== TCC COOLING ==="
  grep -l "TCC Offset" /sys/class/thermal/cooling_device*/type 2>/dev/null | while read -r f; do d=${f%/type}; head -n1 $d/{type,cur_state,max_state}; done
  head -n1 /sys/bus/pci/devices/*/tcc_offset_degree_celsius 2>/dev/null
  echo "=== DRM IGPU ==="; for d in /sys/class/drm/card[0-9]*; do printf "%s vendor=%s class=%s\n" "$d" "$(cat $d/device/vendor 2>/dev/null)" "$(cat $d/device/class 2>/dev/null)"; ls $d/gt* $d/gt/gt0/rps* $d/device/tile0/gt0/freq0/* 2>/dev/null; done
  echo "=== THERMALD ==="; systemctl is-active thermald 2>/dev/null || true
} > "$OUT"
```

---

## 11. Bilinçli Olarak Yapılmayanlar (Non-Goals)

- **Ham `/dev/cpu/*/msr` okuma/yazma ve voltaj ofseti (undervolting):** Plundervolt (CVE-2019-11157) sonrası çoğu modern Intel dizüstünde BIOS kilitli, Secure Boot `lockdown` altında engelli ve güvenlik yüzeyi çok geniş.
- **Intel dGPU (Arc) saat/güç kontrolü veya `i915` `perf_event_open` PMU iGPU kullanım yüzdesi:** Kapsam dışı; sysfs'te olmayan metrikler dürüstçe `--` kalır.
- **Intel PL4 (`peak_power`) veya zaman penceresi (`tau` / `time_window_us`) ince ayarı:** Günlük termal/güç yönetiminde PL1 + PL2 yeterli ve temizdir; gerekirse ileride değerlendirilebilir.
- **Cihaz-eklenti (plugin) çerçevesi veya ASUS dışı (Lenovo/ThinkPad/Dell) platform sürücüleri:** `ctron` yalın ASUS dizüstü kontrol merkezi olarak kalır (ancak CPU/RAPL/coretemp katmanları ASUS dışındaki Linux makinelerde de salt-okunur/cpufreq tarafında doğal olarak temiz davranır).

---

## 12. Saha Doğrulama Kontrol Listesi (Gerçek Makinede Kanıtlanacak Varsayımlar)

Bu belgedeki aşağıdaki noktalar henüz gerçek Intel veya hibrit AMD donanımında canlı ölçülmedi; ilk makine erişiminde (§10.2 yakalaması + salt-okunur/kontrollü testlerle) teyit edilmelidir:

1. **`intel_pstate/no_turbo=1` sonrası `cpuinfo_max_freq` davranışı (§2.3):** Çekirdeğin `cpuinfo_max_freq`'i `base_frequency`'ye indirip indirmediği ve `ctrl_apply_cpu_ceilings()` ile etkileşimi.
2. **`coretemp` etiket numaraları & `core_sysfs_id` birebir eşleşmesi (§3.2):** Hibrit Intel SKU'larında `Core <N>` ile `topology/core_id` eşleşmesi, `temp*_max` ve `temp*_crit` varlığı.
3. **Hibrit Intel SMT bitişikliği & LP-E L3 düzeni (§4.3):** P-core `thread_siblings_list` (`0-1` vs `0,8`) ve Meteor/Lunar Lake LP-E çekirdeklerinde `cache/index*` altında `level == 3` bulunup bulunmadığı.
4. **Hibrit AMD (Zen 4c/5c) `amd_pstate_max_freq` ayrımı & Krackan L3 düzeni (§4.2–4.3):** Gerçek çekirdeklerde (`6.12` vs `6.13+`) Zen vs Zen-c tavan farkının sysfs'e nasıl yansıdığı.
5. **Intel ASUS `asus-armoury` öznitelik listesi & hazır ayar watt'ları (§5.1–5.2):** TUF F / ROG Intel'de hangi `ppt_*` özniteliklerinin çıktığı, `current_value` geri okumasının canlı olup olmadığı ve Intel H/HX için anlamlı `Q45`/`B60`/`P80` (veya ayrı) preset aralıkları.
6. **`intel-rapl` MSR kilit biti, `max_power_uw`, `thermald` etkileşimi & `powercap` udev zamanlaması (§5.3, §8):** `intel-rapl-mmio:0`'ın açılışta ne zaman oluştuğu, `max_power_uw`'nin `short_term` için dolu olup olmadığı ve `thermald` açıkken MMIO yazımının korunup korunmadığı.
7. **`intel_tcc_cooling` / `tcc_offset_degree_celsius` bulunurluğu (§6.1):** ASUS Intel BIOS'larında TCC offset MSR'ının açık mı kilitli mi geldiği ve `coretemp` `temp<pkg>_max` geri okumasının offset'le birlikte güncellenip güncellenmediği.
8. **`i915` / `xe` sysfs saat yolları (§6.2):** Hibrit NVIDIA + Intel laptopta `card0`/`card1` altında hangi frekans düğümünün (`gt_act_freq_mhz` vs `gt/gt0/rps_act_freq_mhz` vs `tile0/gt0/freq0/act_freq`) mevcut olduğu.
