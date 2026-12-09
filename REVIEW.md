# ctron — Teknik Eleştiri, Açık Hata Kayıtları ve Mimari Yol Haritası (`v0.16.0`)

*Tarih: 2026-12-10 · İncelenen taban: `v0.16.0` + `5640f6b` (`~39.8K` satır C + test) · Önceki `v0.9.0` eleştirisinin (2026-11-20) tam arşivi: [docs/history/review-v0.9.0.md](docs/history/review-v0.9.0.md).*

---

## 0. Genel Değerlendirme

`ctron`, `v0.10.0`–`v0.16.0` arasında olağanüstü yol katetti:

- **Korunması gereken güçlü yönler:** Tek C11 ikilisi (`634 KB`) ve tek bağımlılık (`notcurses`), `-Wall -Wextra -Wshadow -Wstrict-prototypes -Wredundant-decls` altında **26 `.c` dosyasında sıfır uyarı**, sıfır `system()`/`popen()`/`/bin/sh`, poll döngüsünden yazma yasağı, dürüst `--` okuma ve yaz-sonrası geri-okuma kültürü, `hw*.o` içinde sıfır gizli `static` önbellek ve hermetik `CTRON_SYSFS_ROOT` test altyapısı (`1424` birim/mock kontrolü, `3×75` kabuk tamamlama kontrolü, `19` akışlı çevrimdışı TUI smoke).
- **Bugünkü ana gerilim:** Hızlı özellik genişlemesi (Intel Faz A+B + `5 Telemetry` tam yeniden tasarımı) mimari sadeleştirmenin, CI otomasyonunun ve gerçek donanım doğrulamasının önüne geçmiş durumda. Aşağıdaki bulgular doğrudan kaynak kodu ve canlı/yerel doğrulamalarla kayıt altına alınmıştır.

---

## 1. Koddan Yakalanan Açık Hatalar ve Güvenlik Pürüzleri (P0 — `v0.16.1`)

### 1.1. Türkçe yerelde (`tr_TR.UTF-8`) `strcasecmp` / `strncasecmp` kırılması (124 çağrı)
- **Kanıt:** `src/ui/ui.c:1535-1537` `setlocale(LC_ALL, "")` sonrası yalnızca `LC_NUMERIC`'i `"C"` yapar; `LC_CTYPE` `tr_TR.UTF-8` kalır.
- **Canlı doğrulama (2026-12-10, bu makine):** `tr_TR.UTF-8` altında glibc `strcasecmp("Ice", "ice") == -32`, `strcasecmp("STATIC", "static") == -32`, `strcasecmp("QUIET", "quiet") == -32` döndürür (`i`/`I` eşleşmez).
- **Etki alanı:** Kodda `ut_ascii_ieq()` (`src/util.c:867`) yalnız birkaç noktada kullanılmış; toplam **124** çağrı hâlâ locale-duyarlı `strcasecmp`/`strncasecmp` kullanıyor:
  - `src/profile.c` (`39`), `src/cmds.c` (`33`), `src/hw_parse.c` (`21`), `src/modes.c` (`18`), `src/ui/panel_profiles.c` (`5`), `src/hw_sensors.c` (`4`), `src/control.c` (`1`), `src/daeboard.c` (`1`), `src/display/display.c` (`1`).
- **Çözüm:** `src/util.{h,c}` içine `ut_ascii_ineq(a, b, n)` ekleyip tüm `src/` ağacındaki `strcasecmp`/`strncasecmp` çağrılarını ASCII-özel yardımcılara geçir; `tr_TR.UTF-8` altında `ut_ascii_ieq`/`profile_meta_parse`/`cmd_validate` regresyon testi ekle.

### 1.2. `ut_atomic_commit()` içinde `FILE *` / fd sızıntısı
- **Kanıt:** `src/util.c:181-183`:
  ```c
  bool ok = (fflush(f) == 0) && (fsync(fileno(f)) == 0) && (fclose(f) == 0);
  ```
- **Sorun:** C kısa devre (`&&`) nedeniyle `fflush(f)` veya `fsync(fileno(f))` başarısız olduğunda (ör. disk dolu `ENOSPC` / `EIO`), `fclose(f)` hiç çağrılmaz ve dosya tanımlayıcısı sızar.
- **Çözüm:** `bool ok = (fflush(f) == 0) && (fsync(fileno(f)) == 0); if (fclose(f) != 0) ok = false;` biçimine ayır.

### 1.3. Root `NOPASSWD` sarmalayıcısı `contrib/ctron-ppt` doğrulama zafiyetleri
- **Kanıt:** `contrib/ctron-ppt:31-36` (`le32_oct`), `:70-82` (girdi doğrulama).
- **Sorunlar:**
  1. **Sekizlik (octal) tuzağı (canlı kanıtlı 2026-12-10):** `resolve_smu_ops` `cn`/`mv` için baştaki sıfırları temizlerken `$1`/`$2`/`$3` argümanlarında temizlemiyor. POSIX `$(( v & 255 ))` baştaki `0`'ı sekizlik tabanda okur: `ctron-ppt tctl 080` aritmetik hatasıyla çöker; `ctron-ppt tctl 070` ise `[ "$2" -ge 60 ]` onluk kontrolünü geçip SMU'ya sessizce **56 °C** yazar!
  2. **Watt tavan/taban koruması yok:** `is_uint` + `${#mw} -le 6` + `-gt 0` kontrolü `1 mW` (`0.001 W`) ile `999999 mW` (`999.999 W`) arası her değeri root ayrıcalığıyla SMU mailbox'ına / `ryzenadj`'ye iletir.
- **Çözüm:** Argümanlarda baştaki sıfırları reddet (`0*` reddi veya temizleme) ve PPT mW değerlerini gerçekçi bir güvenlik penceresiyle (ör. `15000..150000 mW`) sınırla; `SECURITY.md §4.3` ile eşleştir.

### 1.4. TUI olay döngüsü tüm metin kutularında `[` ve `]` karakterlerini yutuyor
- **Kanıt:** `src/ui/ui.c:1701`: `else if (key != '[' && key != ']')`.
- **Sorun:** Eski stray-CSI filtresi giriş dağıtıcısının en üstünde koşulsuz çalıştığı için snapshot notlarında, `modes.ini` adım editöründe ve `daeboard` editöründe `[` ve `]` yazılamıyor.
- **Çözüm:** Aktif `tinput_t` metin girişi varken `[` ve `]` tuşlarını geçir (veya notcurses zaten CSI ayrıştırdığı için filtrenin kapsamını yalnız metin-dışı bağlama indir).

### 1.5. CLI `cmds.c` `atoi()` artık-karakter toleransı ve `ut_read_int()` sessiz `0` dönüşü
- **Kanıt:**
  - `src/cmds.c:183` (`hz`), `:307` (`battery`), `:340` (`nv-boost`), `:348` (`nv-temp`), `:365` (`gpu-clock`) ham `atoi()` kullanıyor → `--battery 80abc`, `--hz 60xyz`, `--gpu-clock 1400foo` sessizce kabul ediliyor (oysa `cpu-temp` ve `freq` sıkı kontrol yapıyor). `cmd_aura` (`:144`) 3. çöp token'ı görmezden geliyor.
  - `src/util.c:199-200`: `ut_read_int()` sayı içermeyen dosya okuduğunda `-1` yerine `0` dönüyor. `intel_pstate/no_turbo` (`src/hw.c:653`) gibi `0 = AÇIK` anlamlı sysfs düğümlerinde çöp içerik sessizce `turbo ON` olarak okunur.
- **Çözüm:** `cmds.c` sayısal dallarını ortak sıkı `ut_parse_int_exact()` yardımcısına geçir; `ut_read_int()` için sayı bulunamadığında `-1` dönen (veya açık `ut_read_int_strict(path, &out)`) güvenli API'ye geç.

### 1.6. `scripts/ctron-toggle.sh` süreç çakışması ve POSIX/güvenlik pürüzleri
- **Kanıt:** `scripts/ctron-toggle.sh:21-26,35-53,108,185-193`.
- **Sorunlar:**
  1. `pgrep -x ctron` / `pkill -x ctron` TUI ile başsız CLI'yi (`ctron --csv`, `ctron --watch`, `ctron --follow`) ve diğer kullanıcıları ayırmıyor — arka planda çalışan `--csv` kaydı M4 tuşuyla öldürülebilir. (TUI zaten `$XDG_RUNTIME_DIR/ctron-tui.pid` tutuyor; toggle o pidfile'ı okumalı.)
  2. `#!/bin/sh` içinde `:108` `$RANDOM` (bashism — `dash`'te boş döner).
  3. `/tmp` fallback dosyalarında (`STAMP`, `LOG`) UID yok ve `ctron-toggle.log` sınırsız büyüyor.
  4. `$TERMINAL` boşsa yalnızca `konsole` deneniyor.

### 1.7. Küçük doğruluk ve hijyen pürüzleri
- `src/profile.c:72,1850`: `profile_gen_name()` ve `fcurve_gen_name()` her çağrıda `srand(time(NULL) ^ getpid())` sıfırlıyor (aynı saniyede iki üretimde aynı ad çıkar).
- `contrib/ctron.desktop`: çalışma ağacında eklenen `#!/usr/bin/env xdg-open` shebang ve `0755` izinleri freedesktop `.desktop` standardı dışıdır (`0644` ve shebang'siz olmalı).

---

## 2. Mimari, Performans ve Bakım Borcu (P1 — `v0.17.0`)

### 2.1. God-file'ların bölünmesi (Faz 2D)
`src/hw.c` 4 birime başarıyla bölündü, ancak `v0.12`–`v0.16` büyümesiyle diğer dosyalar 2–3 kat şişti:
- `src/ui/panel_telem_full.c` (**3.899 L**; `detail_cpu` 374 L)
- `src/ui/panel_profiles.c` (**3.096 L**)
- `src/control.c` (**2.668 L**)
- `src/profile.c` (**2.222 L**)
- `src/hw_parse.c` (`1.973 L`), `src/ui/panel_workspace.c` (`1.881 L`), `src/main.c` (`1.774 L`), `src/ui/ui.c` (`1.740 L`).

### 2.2. Ağır stack frame'ler ve büyük struct kopyaları
- `sizeof(hw_state_t) = 29.8 KiB`, `sizeof(ui_ctx_t) = 36.0 KiB`.
- `-Wframe-larger-than=8192` bulguları: `main()` **39.3 KiB**, `display_hypr.c` fonksiyonları **32.8 KiB**, `control.c` (`cpufreq_write_ids_ex` / `refresh_thermal_qos_if_latched`) **29.0 KiB**, `hw_sensors.c` (`read_telem_extras`) **24.3 KiB**. `control.c` ve `display_hypr.c` apply worker thread'inde çalıştığından musl (`128 KiB` varsayılan thread stack) gibi ortamlarda taşma riski taşır; büyük geçici tamponlar küçültülmeli veya heap/context üzerinden yönetilmeli.

### 2.3. Kalan `static` durumlar, ölü kod ve stil birliği
- `src/control.c:1092,2432`: `s_smu_tee_dead` ve `sysfs_dead_logged` hâlâ süreç-geneli `static` (instance state değil).
- `src/ui/panel_telem_full.c`: `prev_ms`/`prev_rx`/`prev_tx`/`prev_rd`/`prev_wr` statikleri; `utf_cells()` kopyası (`ut_cells()` varken) ve `:402-408` bayat "wash chart" yorumu.
- `src/util.c:942`: `ut_log_get()` hâlâ fonksiyon içi `static char out[]` döndürüyor (çağıranın tamponuna kopyalayan re-entrant imzaya geçilmeli).
- `src/telem.c:165`: `telem_spark()` yalnızca birim testte çağrılan ölü kod.
- `src/daeboard.{c,h}` ve `src/ui/editor_daeboard.c` tab, kalan tüm `src/` 4 boşluk girintili → `.clang-format` + `.editorconfig` eklenmeli.

### 2.4. Salt-config CLI komutlarında erken `hw_init()`
- `src/main.c:1565-1643` `mode list`, `snapshot list`, `fancurve list`, `--setup`, `--daeboard-stop/reload` için bile önce tam `hw_init(&hw)` çalıştırıyor (sysfs taraması + `nvidia-smi` probu). Bu komutlar `hw_init()` öncesine alınırsa CLI gecikmesi sıfıra iner ve dGPU uyanma riski kökten kalkar.

### 2.5. Build ve paketleme eksikleri
- `Makefile:64-68`: `build/%.o: src/%.c $(HEADERS)` tek bir UI header değişince tüm 26 dosyayı yeniden derliyor (`-MMD -MP` otomatik bağımlılığa geçilmeli).
- `flake.nix`: hâlâ `make install`'ı atlayıp yalnız `build/ctron` kopyalıyor (man sayfası, tamamlamalar ve `ctron-toggle` eksik), `flake.lock` yok ve desteklenmeyen `aarch64-linux` listelenmiş.

---

## 3. Süreç, Kapsam ve Saha Gerçekleri

1. **Sıfır CI/CD:** Mevcut güçlü test yığını (`make test`, UBSan/LSan, `clang --analyze`, `shellcheck`, `check-version`, `check-help`, `comptest`, `tuitest-offline`) hâlâ `.github/workflows/ci.yml` içine bağlanmadı.
2. **Gerçek donanımda doğrulanmamış Intel desteği + kırıcı SemVer:** Intel Faz A+B yalnızca sentetik `CTRON_SYSFS_ROOT` mock'larıyla doğrulandı; gerçek BIOS/EC/kernel tuhaflıkları henüz sahada görülmedi (`NEXT.md` §12). `v0.16.0` ise `NEXT.md` SemVer politikasında "MINOR geriye uyumlu" yazmasına rağmen sıfır geçiş katmanıyla `--ppt`, `--freq ccd`, JSON ve config formatlarını kırdı.
3. **Kapsam kayması:** `5 Telemetry` + `hw_sensors.c` (`~5.400` satır) genel sistem monitörü (`btop`/`nvtop` benzeri) bakım yükü üretiyor; kişisel harici `daeboard` entegrasyonu (`1.778` satır) iki display backend'inin toplamının neredeyse 3 katı.
4. **Açık saha kanıtları:** `contrib/99-ctron.rules` gerçek bir açılışta test edilmedi; NixOS/Hyprland (mouse, çoklu monitör, `flake.nix`) açık; Intel laptop saha dökümü yok.

---

## 4. Stratejik Not — Telemetrisiz, Yalnız AMD CPU'lu Çekirdek `ctron` Dalı (Branch Planı)

> [!IMPORTANT]
> **Kullanıcı kararı (2026-12-10):** `main` üzerindeki geniş özellik setine (Intel Faz A+B + 8 bölümlü `5 Telemetry` panosu) ek olarak, **telemetri ekranı (`5 Telemetry`) olmayan ve yalnızca AMD CPU'lu ASUS donanımına odaklanan sade bir temel `ctron` dalı (branch)** oluşturulacak.

**Gerekçe ve hedeflenen kazanımlar:**
- **Gerçek donanımla %100 örtüşen doğrulama:** Geliştiricinin elindeki fiziksel donanım AMD Ryzen + NVIDIA (ASUS TUF A-series, KDE Wayland & NixOS/Hyprland). Yalnız canlı kanıtlanabilen katmanları taşıyan temel dalda her yazma/okuma yolu mock varsayımları yerine **gerçek donanımda uçtan uca** doğrulanabilir.
- **Küçük, temiz ve hızlı ilerleyen çekirdek:** `panel_telem_full.c` (`3.899 L`) + genel sistem monitörü sensörleri (`zram`, ağ MTU/drop, mount dedupe, NVMe scheduler, Intel `coretemp`/`RAPL`/`TCC`/`i915`/`xe`) dışarıda bırakıldığında kod tabanı kökten hafifler; kontrol merkezi (Güç/Saat/PPT/Tctl, Fan Eğrileri, Ekran/Pil/Aydınlatma, Snapshot/Mod otomasyonu) odaklı en iyi mimari sadeleştirme ve kararlılık burada kat edilebilir.
- **Dallar arası temiz iş bölümü:**
  - Çekirdek hata düzeltmeleri (§1.1–§1.7) ve CI/CD kurulumu iki dalın da ortak kazanımıdır; önce bu temel hataların kapatılması önerilir.
  - Temel AMD dalı kesilirken:
    - TUI üst özet çubuğundaki anlık `CPU/GPU °C · RPM · W · Hz · Bat` okumaları korunur; ayrı `5 Telemetry` görünümü (`panel_telem_full.c`, `telem.c` halkaları, genel `RAM`/`STORAGE`/`NET`/`PSI` ekstraları) çıkarılır.
    - CPU katmanı yalnızca AMD (`k10temp`, `amd-pstate-epp`, `ryzen_smu` / `asus-armoury` / `ryzenadj`, CCD & Zen/Zen-c topolojisi) olarak sadeleştirilir.
    - `make check-help`, `make comptest`, `make test` ve `make tuitest` / `make tuitest-offline` o dalın kendi bayrak ve görünüm kümesine (4 görünüm: `1 Power`, `2 Fans`, `3 Display & Light`, `4 Snapshots`) göre yeşil tutulur.

---

## 5. Önerilen Uygulama Sırası

| Aşama | Odak | Kapsam |
|---|---|---|
| **1 (`v0.16.1`)** | **Hata & Güvenlik Kapanışı + CI** | §1.1–§1.7'nin tamamı (`tr_TR` `ut_ascii_ieq`/`ut_ascii_ineq`, `ut_atomic_commit`, `ctron-ppt` octal+watt sınırı, `[`/`]` `tinput`, `cmds.c` sıkı sayı ayrıştırma, `ctron-toggle.sh`) + `.github/workflows/ci.yml`. |
| **2 (Temel AMD Dalı)** | **Sade AMD-Only / Telemetrisiz Çekirdek Branch** | §4'teki strateji doğrultusunda `main`'in temizlenmiş tabanından telemetrisiz + AMD-only çekirdek dalını açıp gerçek donanımda (Arch/KDE + NixOS/Hyprland) tam saha doğrulaması (`99-ctron.rules` boot, `flake.nix`, Hyprland) ile ilerlemek. |
| **3 (`v0.17.0`)** | **Modüler Bölünme & Hijyen** | §2.1–§2.5 (büyük dosyaların bölünmesi, stack frame küçültme, erken `hw_init()` kaldırma, `Makefile` `-MMD -MP`, `.clang-format` / `.editorconfig`). |
