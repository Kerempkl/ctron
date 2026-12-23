*Archived verbatim from `docs/intel-problems.md` on 2026-12-10 (all 12/12 Phase A items resolved & verified in `8d54975`).*

# Intel & Hibrit CPU — Faz A Kod Denetimi Bulguları

- **Denetlenen commit:** `7851284` (`feat(cpu)!: add Intel CPU, unified hybrid topology & PL/group rename (Phase A)`)
- **Referans tasarım:** [`docs/history/design-intel-hybrid-cpu.md`](design-intel-hybrid-cpu.md)
- **Tarih:** 2026-12-08
- **Durum:** Çözüldü (tüm 12 madde regresyon testleriyle kapatıldı; Faz B'ye hazır)

---

## 1. Gerçek Hatalar (Öncelikli)

### [x] 1.1. CPU sıcaklık sensörü yokken `cmd_status()` içinde `NULL` ile `printf("%s")` UB/çökme riski
- **Konum:** `src/main.c:170-189`
- **Sorun:** `hw_temp_src_name(hw->cpu_temp_src)` fonksiyonu `HW_TEMP_NONE` durumunda `NULL` döner. `cmd_doctor()` bunu `temp_sensor ? temp_sensor : "none"` ile korurken, `cmd_status()` 179, 183 ve 187. satırlarda `tsrc` işaretçisini doğrudan `printf("(%s)", tsrc)` içine veriyor. `k10temp`/`coretemp` bulunmayan ortamlarda (VM vb.) glibc `(null)` basar, musl/UBSan altında UB/çökme oluşur.
- **Çözüm:** `const char *tsrc = hw_temp_src_name(hw->cpu_temp_src);` ardından `if (!tsrc) tsrc = "none";` (veya `tsrc ? tsrc : "none"`).
- **Regresyon testi:** Sensörsüz (`k10temp`/`coretemp` olmayan) mock sysfs ortamında `--status` çalıştırıp `(null)` çıkmadığını ve UBSan hatası oluşmadığını doğrula.

### [x] 1.2. `asus-armoury` canlı okuma bayrağı, Kural 4 geri-okuma doğrulaması ve `--status`/`--doctor` etiketleri
- **Konum:**
  - `src/hw.c:729-739`, `src/hw.c:812-821`
  - `src/control.c:1389-1415`
  - `src/main.c:445-450`, `src/main.c:944`
- **Sorun:**
  1. `hw_init()` ve `hw_refresh_live()` içinde `hw->pl_mode == HW_PL_ARMOURY` geçerli canlı watt (`> 5 W`) okuduğunda `hw->pl_limits_live` `true` yapılmıyor. Bu yüzden `--doctor --json` `"power_limits_live": false` dönüyor, `--status` da geçerli değerler olmasına rağmen `"; -- until written"` yazıyor.
     *(Dikkat: `pl_limits_live` armoury için `true` yapıldığında `hw_refresh_live()` içindeki `if (!hw->pl_limits_live)` koşulu armoury'yi yeniden okumaktan alıkoymamalı; `HW_PL_ARMOURY` her `hw_refresh_live()` çağrısında `pl_from_armoury()` ile tazelenmeli.)*
  2. `ctrl_set_pl()` içinde `HW_PL_ARMOURY` yazımı sonrasında `current_value` geri okunmuyor — firmware değeri sessizce kırparsa `hw->pl1/2/3` yazılan ham değeri gösteriyor (`AGENTS.md` Kural 4 ihlali).
  3. `cmd_status()` 3-limit canlı okuma kaynağını sabit `"; live ryzen_smu"` diye basıyor (`HW_PL_ARMOURY` olduğunda kaynak adı yanlış).
  4. `cmd_doctor()` içindeki `pl_sysfs` sadece eski `/sys/devices/platform/asus-nb-wmi/ppt_pl1_spl` düğümüne bakıyor; saf `asus-armoury` kullanan Intel/yeni cihazlarda `false` raporlanıyor.
- **Çözüm:**
  - `hw_init()`/`hw_refresh_live()` içinde armoury okumasını `hw->pl_mode == HW_PL_ARMOURY` iken her zaman çalıştır ve `hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3)` ise `hw->pl_limits_live = true` (aksi halde `false`) yap.
  - `ctrl_set_pl()` içinde `HW_PL_ARMOURY` yazımından sonra `current_value` dosyalarını geri oku (`±1 W` toleransla kontrol et veya mevcut canlı değeri `hw->pl1/2/3`'e yansıt; açıkça uyuşmuyorsa hata dön).
  - `cmd_status()` canlı etiketini `hw->pl_mode` üzerinden dinamikleştir (`armoury` / `ryzen_smu` / `intel_rapl`).
  - `cmd_doctor()` `pl_sysfs` kontrolüne `asus-armoury` `ppt_pl1_spl/current_value` yolunu da ekle.
- **Regresyon testi:** `tests/test_sysfs_mock.c` içinde `intel-ultra-hybrid` (`asus-armoury` 2-limit) profilinde `pl_limits_live == true`, `ctrl_set_pl()` read-back ve `cmd_doctor` `pl_sysfs == true` doğrulamaları.

### [x] 1.3. Hibrit CPU'da tek yavaş çekirdeğe tavan koyarken gereksiz `freq = group e ...` üretilmesi
- **Konum:** `src/profile.c:345-355` (`profile_meta_compact()`)
- **Sorun:** Hibrit CPU'da (ör. Raptor Lake `P=5000`, `E=3700`) `m->freq = 5000` iken 8 E-core'dan yalnızca 1 tanesi `3000`'e çekildiğinde, kalan 7 E-core `3700` olduğu için `best_v = 3700` bulunur. Satır 348'deki `best_v != m->freq` (`3700 != 5000`) koşulu doğru çıkar ve `.ctr` dosyasına gereksiz `freq = group e 3700` satırı eklenir — oysa `eff_mhz_for_cpu(hw, E, 5000)` zaten `3700`'dür.
- **Çözüm:** Grup içindeki tüm çekirdekler için `best_v == eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq)` ise grup kuralına katlamayı atla (`matches_parent` kontrolü ekle).
- **Regresyon testi:** `tests/test_snapshots.c` içinde hibrit `6P+8E` topolojide `m->freq = 5000` + tek E-core `3000` senaryosunda `profile_meta_compact()` sonrasında `grp_n == 0` ve `core_n == 1` olduğunu doğrula.

### [x] 1.4. Snapshot `pl = Q45|B60|P80` ve 2-vs-3 PL arity tutarsızlığı (`diff` ↔ `apply` çelişkisi)
- **Konum:**
  - `src/profile.c:1576-1588` (`profile_meta_parse()`)
  - `src/profile.c:1731-1737` (`diff_collect()`)
  - `src/ui/panel_profiles.c:563-572`
- **Sorun:**
  1. `profile_meta_parse()`, `pl = Q45|B60|P80` preset token'larını her zaman `m->pl_n = 3` olarak çözümlüyor. 2-limit bir Intel cihazda bu `.ctr` dosyası Snapshot Editor'da düzenlenip kaydedildiğinde `pl = 60,75,75` olarak serileştirilir ve cihazın kendi katı 2-limit doğrulamasında reddedilir.
  2. `diff_collect()` ve `panel_profiles.c` arity uyumsuzluğunu (`m->pl_n != hw->pl_n`) fark saymıyor: 2-limit makinede canlı değer `45/55 W` iken `pl = 45,55,55` içeren snapshot `≡ live` görünür, ama uygulandığında `this platform uses 2 limits, got 3` hatası verir.
- **Çözüm:**
  - `profile_meta_t` içine preset token bilgisini koru (veya `pl_n = 0` = preset / platform-bağımsız arity olarak işaretleyip kaydederken `Q45`/`B60`/`P80` veya aktif `hw->pl_n` arity'siyle yaz).
  - Açık sayısal `pl` girdisinde (`m->pl_n == 2` veya `3`) `m->pl_n != hw->pl_n` durumunu `diff_collect()` ve `panel_profiles.c` içinde fark + uyarı (`⚠ 3-limit vs 2-limit`) olarak işaretle.
- **Regresyon testi:** `tests/test_snapshots.c` içinde 2-limit mock host üzerinde `pl = B60` round-trip ve `pl = 45,55,55` diff/uyumsuzluk testleri.

### [x] 1.5. Intel'de `--dry-run --cpu-temp` ve TUI `1 Power` `CPU temp limit` tutarsızlığı
- **Konum:**
  - `src/cmds.c:317-331`
  - `src/ui/panel_workspace.c:612-619`, `src/ui/panel_workspace.c:899-902`, `src/ui/panel_workspace.c:944-946`, `src/ui/panel_workspace.c:1676-1689`
- **Sorun:**
  1. Intel CPU'da `ctron --dry-run --cpu-temp 85` `0` dönerken, gerçek `ctron --cpu-temp 85` hata dönüyor (`dry-run == live` değişmezi bozuluyor).
  2. TUI `1 Power` görünümünde `CPU temp limit` satırı Intel'de `-- (60–95)` görünüyor; `h/l` ve `e` ile sahnelemeye izin verip `will write: Tctl →85 °C` gösteriyor, `w` basınca başarısız oluyor.
- **Çözüm:**
  - `src/cmds.c`: `cpu-temp` dalında `dry` dönmeden önce `hw->cpu_vendor == HW_CPU_INTEL` (Faz B'de `TCC Offset` desteği eklenene kadar) kontrolüyle aynı hatayı döndür.
  - `src/ui/panel_workspace.c`: Intel'de (desteklenen thermal-limit arayüzü yokken) `PW_CPUTEMP` değerini `-- (unavailable)` göster, `pw_nudge_row()`, `e` tuşu ve `pw_commit_typed()` içinde sahnelemeyi log mesajıyla engelle (`PW_EPP` modelindeki gibi).
- **Regresyon testi:** Intel mock sysfs ile `--dry-run --cpu-temp 85` reddi + TUI offline testinde `CPU temp limit` satırının Intel'de sahnelenmediğinin doğrulaması.

### [x] 1.6. `--doctor` `cpu_temp_limit_iface` tespiti `asus-armoury` + `ryzen_smu` birlikteyken hatalı
- **Konum:** `src/main.c:959-963` (karşılaştırma: `src/control.c:1431-1434`)
- **Sorun:** `tctl_write()` `hw->pl_mode`'dan bağımsız olarak `ryzen_smu` MP1 arayüzünü kontrol edip kullanırken, `cmd_doctor()` yalnızca `hw->pl_mode == HW_PL_RYZEN_SMU` ise `"ryzen_smu"` raporluyor. `asus-armoury` ile PL1/2/3 yazıp `ryzen_smu` yüklü olan AMD cihazlarda `cpu_temp_limit_iface` yanlış (`ryzenadj` veya `null`) görünüyor.
- **Çözüm:** `cmd_doctor()` içinde `ryzen_smu` MP1 uygunluğunu (`hw->pl_mode` yerine `RYZEN_SMU_MP1` + `RYZEN_SMU_ARGS` + `hw_ryzen_smu_mp1_ops(...)` veya ortak bir `ctrl_has_ryzen_smu_tctl(hw)` yardımcısı üzerinden) doğrudan kontrol et.

---

## 2. Orta / Uç Durum Hataları

### [x] 2.1. `hw_classify_cores()` Intel fallback yolunda 3-katmanlı Core Ultra E-core'larının yanlış sınıflandırılması
- **Konum:** `src/hw_parse.c:1573-1612`
- **Sorun:** `cpu_core`/`cpu_atom` sysfs düğümleri yokken (eski çekirdek / VM) `P=4800`, `E=3800`, `LP-E=2500` saatlerinde `lo=2500` alınır → `mid=(4800+2500)/2=3650` olur ve `3800 MHz` E-core'lar `HW_CORE_P` sayılır. Ayrıca hem Intel fallback hem AMD döngüsünde `core_max[k] <= 0` koruması yok; okunamayan bir çekirdek `0 < mid` ile yanlışlıkla `E`/`ZEN-C` sınıflandırılır.
- **Çözüm:**
  - Intel fallback'ta: en az bir çekirdek L3'e sahipse önce `!core_has_l3[k]` olanları `HW_CORE_LPE` işaretle, sonra `hi`/`lo`/`mid` hesabını yalnız L3'lü (`core_kind[k] == HW_CORE_STD`) ve `core_max[k] > 0` çekirdekler üzerinde yap.
  - Her iki sınıflandırma döngüsünde `if (core_max[k] <= 0) continue;` ekle.
- **Regresyon testi:** `tests/test_hw_parse.c` içine `cpu_core`/`cpu_atom` olmadan `6P(4800)+8E(3800)+2LPE(2500, no L3)` ve `core_max=0` test vakaları ekle.

### [x] 2.2. Snapshot Editor'da `EPP` bilinmiyorken `x` ile geri açmanın etkisiz kalması
- **Konum:** `src/ui/panel_profiles.c:678-680` (`seed_field_from_live()`)
- **Sorun:** `hw->epp == HW_EPP_UNKNOWN` iken `live.epp` boş string (`""`) döner; Snapshot Editor'da `EPP` satırında `x` basıldığında alan boş kopyalanır ve atlanmış (`skip`) durumda kalır.
- **Çözüm:** `snprintf(m->epp, sizeof(m->epp), "%s", live.epp[0] ? live.epp : "balance_performance");`.

### [x] 2.3. Kısa terminalde 2-limit makinede `pw_view_clamp()` kaydırmasının gizli `PW_PL3` satırına oturması
- **Konum:** `src/ui/panel_workspace.c:268-276`
- **Sorun:** `pw_view_clamp()` döngüsünde `top++` gizli satırları (`pw_row_hidden(top)`) atlamadığı için `g_ui.pw_top` gizli `PW_PL3` satırında durabilir.
- **Çözüm:** `top++` sonrasında `while (top < PW_ROWS - 1 && pw_row_hidden(top)) top++;` ekle (başlangıç clamp'inde de `pw_row_hidden(top)` kontrolü yap).

---

## 3. Kozmetik / Eski Etiket & Dokümantasyon Kırıntıları

- [x] **`src/ui/ui.c:878` ve `src/ui/ui.c:916`:** Alt tuş çubuğunda hâlâ `"CCD·all"` yazıyor → `"grp·all"` yapılmalı.
- [x] **`src/ui/panel_telem_full.c:162` ve `src/ui/panel_telem_full.c:666`:**
  - `5 Telemetry` genel bakış CPU kartı (`sec_cpu` → `grid_rows` → `CD_CPU`) Intel'de hâlâ `"APU PPT"` etiketi basıyor (`detail_cpu` `"PKG PWR"` olarak değiştiriyor ama grid kutusu değiştirmiyor).
  - `sec_igpu()` iGPU yokken Intel makinede de `"no AMD iGPU detected"` yazıyor → vendor-duyarlı veya `"no supported iGPU detected"` olmalı.
- [x] **`README.md:56`, `README.md:72`, `README.md:142`:** `--help` bayrak bloğu güncel ama üstteki özet/tablo metinlerinde hâlâ `PPT`, `SPL,SPPT,FPPT`, `CCD` ifadeleri kalmış (`PL1/PL2[/PL3]`, `group` ile güncellenmeli).

---

## 4. Düzeltme Sonrası Doğrulama Listesi

```bash
make
HARDEN=1 LTO=1 make
CC=clang make
CFLAGS="-O1 -g -fsanitize=undefined,leak -fno-omit-frame-pointer" LDFLAGS="-fsanitize=undefined,leak" make test
make tuitest-offline
make comptest
make check-version
make check-help
```

---

## 5. Faz A Denetiminde Sağlam Doğrulanan Alanlar

Bir sonraki oturumda tekrar denetlenmesine gerek olmayan, `7851284` üzerinde doğrulanan kısımlar:
- `hw*.o` içinde sıfır mutable static BSS, `build/ctron` içinde sıfır `popen`/`pclose`/`system`.
- Tüm yeni sysfs yolları `ut_sys_path()` / `ut_sys_unroot()` (`CTRON_SYSFS_ROOT`) kalkanından geçiyor.
- `coretemp` kanal eşleştirmesi (`core_sysfs_id[]` birebir eşleşme, boşluklu `core_id`, `Package id 0` + `TjMax`) ve suspend/resume sonrası stale hwmon tek-seferlik yeniden taraması temiz.
- `ctrl_apply_cpu_ceilings()` ve `verify_ceiling_map()` hibrit per-CPU `cpu_mhz_core_max[id]` kontrolü (AMD Quiet→Performance ve boost-off korumaları bozulmadan) sağlam.
- 5 hermetic `CTRON_SYSFS_ROOT` profili (`amd-dual-ccd`, `amd-strix-hybrid`, `amd-phoenix2-hybrid`, `intel-raptor-hybrid`, `intel-ultra-hybrid`) mevcut ve geçiyor.
