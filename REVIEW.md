# ctron — Teknik Eleştiri, Açık Hata Kayıtları ve Mimari Yol Haritası (`v0.16.1`)

*İlk inceleme: 2026-12-10 (`v0.16.0`) · Son güncelleme: 2026-12-23 (`v0.16.1`) · Önceki `v0.9.0` eleştirisinin (2026-11-20) tam arşivi: [docs/history/review-v0.9.0.md](docs/history/review-v0.9.0.md).*

---

## 0. Genel Değerlendirme

`ctron`, `v0.10.0`–`v0.16.1` arasında olağanüstü yol katetti:

- **Korunması gereken güçlü yönler:** Tek C11 ikilisi ve tek bağımlılık (`notcurses`), GCC & Clang `-Wall -Wextra -Werror` altında **40 `.c` dosyasında sıfır uyarı** + `clang --analyze` `0` bulgu, tam ELF `HARDEN=1` + `make check-security` (`47` kontrol) + GitHub Actions CI, sıfır `system()`/`popen()`/`/bin/sh`/`strcasecmp`, poll döngüsünden yazma yasağı, dürüst `--` okuma ve yaz-sonrası geri-okuma kültürü, `hw*.o` içinde sıfır gizli `static` önbellek ve hermetik `CTRON_SYSFS_ROOT` test altyapısı (`1504` birim/mock kontrolü, `3×75` kabuk tamamlama kontrolü, `19` akışlı / `91` kontrollü çevrimdışı TUI smoke).
- **Bugünkü ana gerilim:** `v0.16.1`'de tüm P0 bulgular, güvenlik sertleştirmesi, CI ve 7 büyük dosyanın modüler bölünmesi tamamlandı; kalan borç stack frame küçültme / kalan `static` hijyeni (`§2.2–§2.5`) ve gerçek donanım doğrulamasının (özellikle Intel Faz A+B ve NixOS/Hyprland) arkasından gelen sadeleştirme ihtiyacıdır (`§3–§4`).

---

## 1. Koddan Yakalanan Açık Hatalar ve Güvenlik Pürüzleri (P0 — **[TAMAMLANDI: `v0.16.1`, 2026-12-23]**)

### 1.1. Türkçe yerelde (`tr_TR.UTF-8`) `strcasecmp` / `strncasecmp` kırılması (124 çağrı) — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `src/util.{h,c}` içine `ut_ascii_ineq()` ve `ut_ascii_icontains()` eklendi; `src/` genelindeki tüm 125 `strcasecmp`/`strncasecmp`/`strcasestr` çağrısı ASCII yardımcılara geçirildi. `scripts/check-security.sh` (`nm -u`) sıfır `strcasecmp`/`strncasecmp`/`strcasestr` sembolünü kilitliyor; `tests/test_util_config.c` `tr_TR.UTF-8` `LC_CTYPE` altında regresyonu doğruluyor (`AUDIT.md F4` → `[x]`).

### 1.2. `ut_atomic_commit()` içinde `FILE *` / fd sızıntısı — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `src/util.c` içinde `fclose(f)` artık `fflush`/`fsync` sonucundan bağımsız olarak her zaman çağrılıyor; `tests/test_util_config.c` (`check_security_hardening`) `/dev/full` üzerinde 30× döngüyle sıfır fd sızıntısını kanıtlıyor.

### 1.3. Root `NOPASSWD` sarmalayıcısı `contrib/ctron-ppt` doğrulama zafiyetleri — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `contrib/ctron-ppt` `set -eu` + `umask 077` + sabit `PATH` + baştaki sıfırları reddeden `is_pos_dec()` (`070`/`080`/`045000` → exit `2`) + `15000..150000 mW` ve `SPL <= SPPT <= FPPT` sınırları + `SMU_DIR` symlink reddi ile sertleştirildi. C tarafında `src/control_power.c` `ut_trusted_root_exec()` ile `/usr/local/bin/ctron-ppt`'nin `uid == 0`, düzenli dosya ve grup/dünya yazılabilir olmadığını doğruluyor. `tests/test_hw_parse.c` + `scripts/check-security.sh` ile testli.

### 1.4. TUI olay döngüsü tüm metin kutularında `[` ve `]` karakterlerini yutuyor — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `src/ui/ui.c` içine tüm `tinput_t` alanlarını ve `editor_daeboard_typing()`'i kapsayan `ui_text_input_active()` eklendi; aktif metin girişinde `[` ve `]` geçiyor (`scripts/tui_smoke.py` `[n1]` snapshot notu ile uçtan uca kanıtlı; `AUDIT.md F5` → `[x]`).

### 1.5. CLI `cmds.c` `atoi()` artık-karakter toleransı ve `ut_read_int()` sessiz `0` dönüşü — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `ut_parse_int_exact()` eklendi ve `cmds.c` içindeki `hz`, `battery`, `nv-boost`, `nv-temp`, `gpu-clock`, `cpu-temp` dalları bu sıkı ayrıştırıcıya geçirildi (`aura`, `fan-curve`, `fan` ekstra token'ları da reddediliyor); `ut_read_int()` sayı içermeyen / boş / artık karakterli sysfs içeriğinde artık `-1` (`errno = EINVAL`) dönüyor (`tests/test_util_config.c` testli).

### 1.6. `scripts/ctron-toggle.sh` süreç çakışması ve POSIX/güvenlik pürüzleri — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `scripts/ctron-toggle.sh` artık yalnızca bu kullanıcının singleton pidfile'ından (`ctron-tui.pid` / `ctron-tui-<uid>.pid`, UID + `/proc/<pid>/comm == ctron` doğrulamalı) TUI'yi hedefliyor, `/tmp` fallback yollarını UID ile ayırıyor, KWin betiğini `mktemp` ile atomik açıyor (`$RANDOM` kaldırıldı), log boyutunu 32 KiB ile sınırlıyor ve birden çok terminal öykünücüsünü destekliyor (`scripts/check-security.sh` doğrulamalı).

### 1.7. Küçük doğruluk ve hijyen pürüzleri — **[KOD TAMAMLANDI — 2026-12-23]**
- `profile_gen_name()` / `fcurve_gen_name()` artık tek-seferlik `prof_seed_rng()` kullanıyor (`tests/test_util_config.c` kanıtlı).
- `contrib/ctron.desktop`: yerel çalışma ağacındaki shebang/`0755` değişikliği kullanıcı kararıyla şimdilik commit dışı bırakıldı.

---

## 2. Mimari, Performans ve Bakım Borcu (P1 — `v0.17.0`)

### 2.1. God-file'ların bölünmesi (Faz 2D) — **[TAMAMLANDI — 2026-12-23]**
7 en büyük kaynak dosyası (`1.794–3.899` satır) odaklı, AI-okunaklı `~190–1.300` satırlık birimlere bölündü (`src/` toplam 26 → 40 `.c` dosyası; sıfır davranış değişikliği, `utf_cells()` kopyası `ut_cells()` ile tekleştirildi):
- `src/ui/panel_telem_full.c` (`3.899 L`) → `panel_telem_full.c` (`1.091 L`) + `panel_telem_cpu.c` (`938 L`) + `panel_telem_gpu.c` (`658 L`) + `panel_telem_sys.c` (`1.205 L`) + `panel_telem_internal.h`
- `src/ui/panel_profiles.c` (`3.096 L`) → `panel_profiles.c` (`810 L`) + `panel_profiles_edit.c` (`1.099 L`) + `panel_profiles_draw.c` (`960 L`) + `panel_profiles_fcurve.c` (`229 L`) + `panel_profiles_internal.h`
- `src/control.c` (`2.688 L`) → `control.c` (`989 L`) + `control_power.c` (`975 L`) + `control_periph.c` (`750 L`) + `control_internal.h`
- `src/profile.c` (`2.222 L`) → `profile.c` (`1.150 L`) + `profile_meta.c` (`685 L`) + `profile_fcurve.c` (`422 L`) + `profile_internal.h`
- `src/hw_parse.c` (`1.973 L`) → `hw_parse.c` (`1.308 L`) + `hw_topo.c` (`677 L`)
- `src/ui/panel_workspace.c` (`1.881 L`) → `panel_workspace.c` (`187 L`) + `panel_power.c` (`1.153 L`) + `panel_system.c` (`567 L`) + `panel_workspace_internal.h`
- `src/main.c` (`1.794 L`) → `main.c` (`710 L`) + `cli_status.c` (`1.108 L`) + `cli_status.h`

### 2.2. Ağır stack frame'ler ve büyük struct kopyaları
- `sizeof(hw_state_t) = 29.8 KiB`, `sizeof(ui_ctx_t) = 36.0 KiB`.
- `-Wframe-larger-than=8192` bulguları: `main()` **39.3 KiB**, `display_hypr.c` fonksiyonları **32.8 KiB**, `control.c` (`cpufreq_write_ids_ex` / `refresh_thermal_qos_if_latched`) **29.0 KiB**, `hw_sensors.c` (`read_telem_extras`) **24.3 KiB**. `control.c` ve `display_hypr.c` apply worker thread'inde çalıştığından musl (`128 KiB` varsayılan thread stack) gibi ortamlarda taşma riski taşır; büyük geçici tamponlar küçültülmeli veya heap/context üzerinden yönetilmeli.

### 2.3. Kalan `static` durumlar, ölü kod ve stil birliği
- `src/control_power.c:93` (`s_smu_tee_dead`) ve `src/control_periph.c:514` (`sysfs_dead_logged`) hâlâ süreç-geneli `static` (instance state değil).
- `src/ui/panel_telem_full.c:980`: `prev_ms`/`prev_rx`/`prev_tx`/`prev_rd`/`prev_wr` statikleri (`utf_cells()` kopyası ve bayat "wash chart" yorumu 2026-12-23 modüler bölünmede temizlendi).
- `src/util.c:1096`: `ut_log_get()` hâlâ fonksiyon içi `static char out[]` döndürüyor (çağıranın tamponuna kopyalayan re-entrant imzaya geçilmeli).
- `src/telem.c:165`: `telem_spark()` yalnızca birim testte çağrılan ölü kod.
- `src/daeboard.{c,h}` ve `src/ui/editor_daeboard.c` tab, kalan tüm `src/` 4 boşluk girintili → `.clang-format` + `.editorconfig` eklenmeli.

### 2.4. Salt-config CLI komutlarında erken `hw_init()`
- `src/main.c:502-575`: `mode list`, `snapshot list`, `fancurve list`, `--setup`, `--daeboard-stop/reload` için bile önce tam `hw_init(&hw)` çalıştırıyor (sysfs taraması + `nvidia-smi` probu). Bu komutlar `hw_init()` öncesine alınırsa CLI gecikmesi sıfıra iner ve dGPU uyanma riski kökten kalkar.

### 2.5. Build ve paketleme eksikleri
- `Makefile:80-84`: `build/%.o: src/%.c $(HEADERS)` tek bir UI header değişince tüm 40 dosyayı yeniden derliyor (`-MMD -MP` otomatik bağımlılığa geçilmeli).
- `flake.nix`: hâlâ `make install`'ı atlayıp yalnız `build/ctron` kopyalıyor (man sayfası, tamamlamalar ve `ctron-toggle` eksik), `flake.lock` yok ve desteklenmeyen `aarch64-linux` listelenmiş.

---

## 3. Süreç, Kapsam ve Saha Gerçekleri

1. **CI/CD — [EKLENDİ — 2026-12-23]:** `.github/workflows/ci.yml` ve `make check-security` (`scripts/check-security.sh`) eklendi (`gcc`+`clang` `-Werror`, `HARDEN=1 LTO=1` PIE/Full RELRO/NX/Canary, UBSan+LSan, `clang --analyze -analyzer-werror`, `shellcheck`, `udevadm verify`, `groff`, `check-version`, `check-help`, `comptest`, `tuitest-offline`, staged `install`/`uninstall`). İlk GitHub Actions koşusu push sonrası doğrulanacak.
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
| **1 (`v0.16.1`)** | **Hata & Güvenlik Kapanışı + CI + Modüler Bölünme** — **[KESİLDİ — 2026-12-23]** | §1.1–§1.7 kod bulgularının tamamı (`tr_TR` ASCII folding, `ut_atomic_commit`, `ctron-ppt` octal+watt+root-exec kapısı, `[`/`]` `tinput`, `cmds.c` + `ut_read_int`, `ctron-toggle.sh`, tek-seferlik `srand`), `ut_find_in_path` CWD-hijack + `ut_sysfs_path_safe` + `--csv` `O_NOFOLLOW` + tam ELF `HARDEN=1` + `make check-security` + `.github/workflows/ci.yml` + §2.1 7 büyük dosyanın 40 birime bölünmesi. |
| **2 (Temel AMD Dalı)** | **Sade AMD-Only / Telemetrisiz Çekirdek Branch** | §4'teki strateji doğrultusunda `main`'in temizlenmiş tabanından telemetrisiz + AMD-only çekirdek dalını açıp gerçek donanımda (Arch/KDE + NixOS/Hyprland) tam saha doğrulaması (`99-ctron.rules` boot, `flake.nix`, Hyprland) ile ilerlemek. |
| **3 (`v0.17.0`)** | **Kalan Mimari Hijyen** | §2.2–§2.5 (stack frame küçültme, kalan `static`/ölü kod temizliği, erken `hw_init()` kaldırma, `Makefile` `-MMD -MP`, `flake.nix` `make install` uyumu, `.clang-format` / `.editorconfig`). |
