# ctron — Teknik Eleştiri, Açık Hata Kayıtları ve Mimari Yol Haritası (`v0.16.2`)

*İlk inceleme: 2026-12-10 (`v0.16.0`) · Son güncelleme: 2026-12-23 (`v0.16.2`) · Önceki `v0.9.0` eleştirisinin (2026-11-20) tam arşivi: [docs/history/review-v0.9.0.md](docs/history/review-v0.9.0.md).*

---

## 0. Genel Değerlendirme

`ctron`, `v0.10.0`–`v0.16.2` arasında olağanüstü yol katetti:

- **Korunması gereken güçlü yönler:** Tek C11 ikilisi ve tek bağımlılık (`notcurses`), GCC & Clang `-Wall -Wextra -Werror -Wframe-larger-than=8192` altında **40 `.c` dosyasında sıfır uyarı** ve `<8 KiB` stack frame garantisi, `clang --analyze` `0` bulgu, tam ELF `HARDEN=1` + `make check-security` (`47` yerel / `48` CI kontrolü) + GitHub Actions CI, sıfır `system()`/`popen()`/`/bin/sh`/`strcasecmp`, poll döngüsünden yazma/malloc yasağı, dürüst `--` okuma ve yaz-sonrası geri-okuma kültürü, `hw*.o` içinde sıfır gizli `static` önbellek, `-MMD -MP` artımlı derleme ve hermetik `CTRON_SYSFS_ROOT` test altyapısı (`1502` birim/mock kontrolü, `3×75` kabuk tamamlama kontrolü, `19` akışlı / `91` kontrollü çevrimdışı TUI smoke).
- **Bugünkü ana gerilim:** `v0.16.1` ve `v0.16.2` ile tüm P0 güvenlik/hata bulguları (`§1`) ve tüm P1 mimari hijyen kalemleri (`§2`) kapandı; kalan işler gerçek donanım saha doğrulamaları (`§3`, özellikle Intel Faz A+B ve NixOS/Hyprland) ve planlanan yalın AMD-only çekirdek dalıdır (`§4`).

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

## 2. Mimari, Performans ve Bakım Borcu (P1 — **[TAMAMLANDI: `v0.16.2`, 2026-12-23]**)

### 2.1. God-file'ların bölünmesi (Faz 2D) — **[TAMAMLANDI — 2026-12-23]**
7 en büyük kaynak dosyası (`1.794–3.899` satır) odaklı, AI-okunaklı `~190–1.300` satırlık birimlere bölündü (`src/` toplam 26 → 40 `.c` dosyası; sıfır davranış değişikliği, `utf_cells()` kopyası `ut_cells()` ile tekleştirildi):
- `src/ui/panel_telem_full.c` (`3.899 L`) → `panel_telem_full.c` (`1.091 L`) + `panel_telem_cpu.c` (`938 L`) + `panel_telem_gpu.c` (`658 L`) + `panel_telem_sys.c` (`1.205 L`) + `panel_telem_internal.h`
- `src/ui/panel_profiles.c` (`3.096 L`) → `panel_profiles.c` (`810 L`) + `panel_profiles_edit.c` (`1.099 L`) + `panel_profiles_draw.c` (`960 L`) + `panel_profiles_fcurve.c` (`229 L`) + `panel_profiles_internal.h`
- `src/control.c` (`2.688 L`) → `control.c` (`989 L`) + `control_power.c` (`975 L`) + `control_periph.c` (`750 L`) + `control_internal.h`
- `src/profile.c` (`2.222 L`) → `profile.c` (`1.150 L`) + `profile_meta.c` (`685 L`) + `profile_fcurve.c` (`422 L`) + `profile_internal.h`
- `src/hw_parse.c` (`1.973 L`) → `hw_parse.c` (`1.308 L`) + `hw_topo.c` (`677 L`)
- `src/ui/panel_workspace.c` (`1.881 L`) → `panel_workspace.c` (`187 L`) + `panel_power.c` (`1.153 L`) + `panel_system.c` (`567 L`) + `panel_workspace_internal.h`
- `src/main.c` (`1.794 L`) → `main.c` (`710 L`) + `cli_status.c` (`1.108 L`) + `cli_status.h`

### 2.2. Ağır stack frame'ler ve büyük struct kopyaları — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** Tüm 40 `.c` dosyasında GCC ve Clang `-Werror -Wframe-larger-than=8192` altında **0 uyarı** (CI'da kilitli). `hw_cache_t.proc_buf[16384]` ile poll döngüsünde sıfır `malloc` + sıfır `static` BSS korunurken `read_telem_extras`/`read_core_now` out-of-line tutuldu; `main.c`, `control.c`, `fan.c`, `editor_daeboard.c`, `display_kde.c`, `display_hypr.c` büyük tamponları heap'e alındı (`hypr_obj_from` 16 KiB kopyası işaretçiye indirildi, `static kw[]` kaldırıldı); UBSan+LSan 0 sızıntı.

### 2.3. Kalan `static` durumlar, ölü kod ve stil birliği — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `s_smu_tee_dead` ve `sysfs_dead_logged` `hw_cache_t` içine, `telem_poll()` `prev_*` sayaçları `ui_ctx_t` içine taşındı; `ut_log_get()` re-entrant `int ut_log_get(int idx, char *buf, size_t n)` imzasına geçirildi; ölü `telem_spark()` kaldırıldı; `.editorconfig` + `.clang-format` eklendi ve `src/daeboard.{h,c}` + `src/ui/editor_daeboard.c` 4-boşluk girintiye çevrildi.

### 2.4. Salt-config CLI komutlarında erken `hw_init()` — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `settings_load(NULL)` eklendi ve `--setup`, `mode list|show|add|delete`, `snapshot list|delete`, `fancurve list|delete|apply --dry-run`, kapalı `--apply-startup` ve `--daeboard-start|stop|reload` komutları `hw_init()` öncesine alındı (sahte `nvidia-smi` ile sıfır GPU/donanım uyandırması kanıtlandı).

### 2.5. Build ve paketleme eksikleri — **[TAMAMLANDI — 2026-12-23]**
- **Çözüm & Kanıt:** `Makefile` `-MMD -MP` + `-include $(DEP)` otomatik header bağımlılıklarına geçti (`VERSION` yalnız `build/main.o` ve `build/cli_status.o`'ya bağlı; ilgisiz UI header değişiminde yalnız 4 dosya yeniden derleniyor); `flake.nix` `make install PREFIX="$out" STRIP=0` + `doCheck = true` (`make test`) + `systems = [ "x86_64-linux" ]` olarak güncellendi (gerçek NixOS `nix build` + `flake.lock` saha doğrulaması `NEXT.md` §1'de açık).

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
| **2 (`v0.16.2`)** | **Kalan Mimari Hijyen** — **[KESİLDİ — 2026-12-23]** | §2.2–§2.5 tamamı (tüm stack frame'ler `<8 KiB` + CI kilidi, kalan `static`/ölü kod + re-entrant `ut_log_get` + `.editorconfig`/`.clang-format`, erken `hw_init()` kaldırma, `Makefile` `-MMD -MP`, `flake.nix` `make install` uyumu, README Intel onaylanmadı notu). |
| **3 (Temel AMD Dalı)** | **Sade AMD-Only / Telemetrisiz Çekirdek Branch** | §4'teki strateji doğrultusunda `v0.16.2` temiz tabanından telemetrisiz + AMD-only çekirdek dalını açıp gerçek donanımda (Arch/KDE + NixOS/Hyprland) tam saha doğrulaması (`99-ctron.rules` boot, `flake.nix`, Hyprland) ile ilerlemek. |
