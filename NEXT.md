# ctron — Açık İşler ve Yol Haritası

> Bu dosya **yalnızca açık işleri**, sürüm politikasını ve teknik dersleri
> taşır. Okuma sırası: `AGENTS.md` → `HANDOFF.md` → `NEXT.md` / `REVIEW.md`.
> Bitmiş işlerin kaydı `CHANGELOG.md` ve `docs/history/` altındadır.

## Sürüm politikası (agent yönetiminde)

Şema: **semver**.
- **PATCH** = yalnız hata düzeltme / regresyon.
- **MINOR** = yeni özellik veya UX (geriye uyumlu).
- **MAJOR** = kırıcı değişiklik (config formatı, CLI bayrağı kalkması).
- Kök `VERSION` dosyası sürümün **tek yazıldığı yer**; Makefile onu derleyiciye
  verir (`-DCTRON_VERSION`, `CFLAGS` dışında). Okuyamayan kopyalar — `README.md`
  sürüm rozeti, `flake.nix` `version`, `contrib/PKGBUILD` `pkgver` — ve
  `CHANGELOG.md` başlığı `make check-version` ile aynı release commit'inde
  doğrulanır (`vX.Y.Z` annotated tag o commit'i gösterir; push kullanıcı
  tarafındadır).
- Güncel sürüm: **`v0.15.2`** (geçmiş kesimler: `CHANGELOG.md`).

## Planlanan sürümler (`0.x` evrimi — `v1` hedefi şimdilik yok)

Ayrıntılı teknik gerekçeler ve kod referansları için bkz. [REVIEW.md](REVIEW.md)
(`v0.10.0` P0 doğruluk/hata kapanışı, `v0.11.0` CLI/JSON/sıfır-shell,
`v0.12.0` Konsept C TUI + birleşik kısayol yenilemesi, `v0.13.0` iki panelli
Snapshot Editor, AURA okuma/doğrulama, Fan Eğrisi altyapısı + Kayıtlı Fan
Eğrileri, dürüst PPT/revert + `Boot snapshot`, `v0.14.0` paketleme ve
`v0.15.0` SMU yazma arka ucu + telemetri genişlemesi + Snapshot çekirdek-
kimliği v2 tamamlandı):

- **`v0.14.0` (Paketleme, `udev` Ayrıcalık Azaltma & CLI/Masaüstü Artefaktları) — KESİLDİ:**
  `Makefile` (`PREFIX`/`DESTDIR`, `LDFLAGS`, `STRIP=0`, `uninstall`, kök
  `VERSION`, `make check-version`), `man/ctron.1`, bash/zsh/fish tamamlamaları
  (`make comptest`), `contrib/` (`99-ctron.rules` + `ctron.tmpfiles.conf`,
  `ctron-ppt`, `sudoers.ctron.example`, `ctron.desktop`, `PKGBUILD`),
  `CONTRIBUTING.md` + donanım raporu şablonu. Kalan saha kalemleri aşağıda
  ("Açık saha" 8–10).
- **`v0.15.0` (SMU Yazma Arka Ucu, Telemetri Genişlemesi & Snapshot Çekirdek-Kimliği v2) — KESİLDİ:**
  Native `ryzen_smu` MP1 PPT/`Tctl` yazmaları + canlı `pm_table` geri okuma +
  `--cpu-temp` (`60..95`), `Tccd1`/`Tccd2` serileri + per-core T°/W/V telemetri
  + CCD tablolu `5 Telemetry` CPU detayı; snapshot tarafında 3 katmanlı
  `.ctr` `freq` modeli (aggregate → `ccd` → `core`) + `# topo:` parmak izi +
  strict apply-öncesi doğrulama (`docs/design-snapshot-topology-v2.md`;
  ayrıntılar `CHANGELOG.md` `[0.15.0]`).
- **`v0.16.0` (Offline Test Kalkanı, CI/CD & Modüler Temizlik) — DEVAM EDİYOR:**
  - **Tamamlandı (Faz 2A + 2B):** `src/hw.c` 4-birimli bölünme (`hw.c`,
    `hw_parse.c`, `hw_sensors.c`, `hw_asusd.c`) + sıfır gizli `static`
    önbellek (`hw_state_t`, `ac21c81`); `CTRON_SYSFS_ROOT` hermetik sahte
    `/sys`+`/proc`+`/etc/asusd` kalkanı + `scripts/tui_smoke.py --offline`
    (`make tuitest-offline`) + 6 suite'e bölünmüş `tests/` (`56f8bdb`,
    `b2234b8`).
  - **Sırada (Faz 2C + 2D):** `.github/workflows/ci.yml` (`gcc`+`clang`,
    `HARDEN=1 LTO=1`, UBSan/LSan, `clang --analyze`, `shellcheck`,
    `make check-version`, `make check-help`, `make comptest`,
    `make tuitest-offline`), ardından büyük UI/control/profile modül
    bölünmeleri + küçük hijyen & `.clang-format`/`.editorconfig`.
- **`v0.17.0` (Intel CPU, Birleşik Hibrit Topoloji & `PL1/PL2/PL3` Yeniden Adlandırması) — FAZ A + FAZ B TAMAMLANDI (SAHA DOĞRULAMASI AÇIK):**
  Tam teknik şartname: [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md).
  - **Faz A (Temel Intel + Hibrit CPU & Temiz Yeniden Adlandırma) — TAMAMLANDI:**
    `hw_cpu_vendor_t` (`vendor_id`), `coretemp` (`Package id 0` + `temp*_label`
    glob ile `Core <id>` → ham `core_sysfs_id[i]` root'suz per-core sıcaklık
    + `TjMax`/`temp*_max`), `intel_pstate/no_turbo` (ters mantık +
    `contrib/ctron.tmpfiles.conf`) ve `HW_EPP_DEFAULT`/`HW_EPP_UNKNOWN`;
    birleşik hibrit topoloji motoru (`cpu_mhz_core_max[]`, Intel `P`/`E`/`LP-E`
    + AMD `Zen`/`Zen-c` ≥ %15 tavan ayrımı, `(core_kind, l3_domain)` grupları,
    sembolik `grp_tok[][]` korumalı `# topo:` v3, hybrid-aware tavan
    doğrulama ve UI etiketleri); 2-limit `asus-armoury` (`PL1/PL2` + canlı
    `current_value` geri okuma) ve `panel_workspace`/`modes`/`settings`/`profile`
    `pl_n == 2` uyumu; kırıcı temiz yeniden adlandırma (`--pl`,
    `--freq group <ad|n> <mhz>`, `--doctor`/`--status --json` + `--csv`
    vendor-bağımsız şema, `man/ctron.1` ve 3 tamamlama) + 5 hermetik
    `CTRON_SYSFS_ROOT` profili ve offline hibrit TUI smoke testleri.
  - **Faz B (Intel Güç Kontrolü, Enerji Telemetrisi, `TCC Offset` & iGPU) — TAMAMLANDI:**
    `HW_PL_INTEL_RAPL` (`intel-rapl:0` MSR + `intel-rapl-mmio:0` MMIO
    `constraint_*_name` eşlemeli yazma/doğrulama, MSR kilit biti tespiti &
    sıfır-fork `thermald` algılaması), `intel-rapl` `energy_uj` wrap-around
    korumalı watt telemetrisi (`0400` CVE-2020-8694 `EACCES` mandalı,
    poll'da sıfır `sudo`, `asus-armoury` ile eşzamanlı keşif), mainline
    `TCC Offset` `--cpu-temp` (dinamik `[max(50, TjMax - max_state)..TjMax]`
    aralığı, çift `cur_state` + `coretemp` `temp*_max` geri okuma, ham
    `/dev/cpu/*/msr` yok), PCI `0x8086` `i915`/`xe` iGPU GT saati ve
    `contrib/` (`tmpfiles.d`/`udev`/`sudoers`) + `SECURITY.md`/`HARDWARE.md`
    güncellemeleri + Faz B hermetik mock ve TUI smoke testleri.
    *(Fiziksel Intel ASUS laptop §12 saha doğrulaması aşağıda açık.)*

## Açık saha ve aday maddeler

1. **`flake.nix` doğrulaması (ASUS TUF A-series (NixOS/Hyprland)):** Bu makinede nix yok →
   `nix build`, `nix develop` içinde `make`, ilk koşuda `flake.lock` üretilip
   commit edilmeli (`AUDIT.md` I2).
2. **ASUS TUF A-series (Hyprland) canlı testleri (NixOS/Hyprland):**
   - `pwmN_enable=1` yazımı (custom mod canlı), asılı daeboard soketi
     (`SO_RCVTIMEO` canlı), `--gpu-clock` canlı, çok monitör canlı kanıtı
     (HDMI-A-1 + panel).
   - `security.sudo.extraRules` + `ryzenadj` `secure_path` doğrulaması.
   - **Rembrandt-R (Rembrandt) sensör-fark kontrolü:** (a) `ryzenadj -i` canlı PPT
     okuma denemesi (Dragon Range'de NO-GO, Rembrandt'ta çalışabilir);
     (b) k10temp tek-CCD (`Tccd1` var, `Tccd2` yok — label-doğrulamalı okuma
     sorunsuz küçülmeli); (c) `/sys/class/hwmon` içinde `amd_energy` varlığı.
3. **ASUS TUF A-series (Hyprland) / Hyprland'de TUI mouse:** Bilinen açık (v1 edge-tab geçmişi;
   `README.md` Display backends → Hyprland handoff state).
4. **ASUS TUF A-series kalan saha testleri:** Post-OCCT `2401 MHz` kernel clamp'i
   artık reboot'sız açılıyor (12-03 düzeltmesi canlı kanıtlı:
   `./build/ctron --freq 5386` stale `cur_state=0` QoS kilidini temizledi);
   kalan: fırsat çıkarsa harici monitör takılıyken KDE çok-ekran listesi.
5. **ASUS TUF A-series (Hyprland) aura doğrulaması (NixOS/Hyprland):** TUF aura arayüzü asusctl 6.x
   şemasıyla okunuyor (`/xyz/ljones/aura/tuf`, D-Bus; yedek
   `/etc/asusd/aura_tuf.ron` — NixOS'ta yol aynı mı?). `aura_support.ron` ASUS TUF A-series (Hyprland)
   için 5 efekt listeliyor: `ctron --doctor` → `aura effects`, çok-efektli
   klavyede `--aura breathe red` geri okuması ve daeboard açıkken aura'nın
   `--` kalması canlı görülmedi.
6. **Aday mikro sensör ekleri (karar kullanıcıda, kod değişikliği yok):**
   - PD port-başına sözleşme detayı (V/A + `USB_TYPES` + online; şimdi yalnız
     toplam mW var).
   - `TIME_TO_EMPTY_NOW` / `TIME_TO_FULL_NOW` — pil bölümüne kalan süre satırı.
   - NVIDIA `power.max_limit` / `min_limit` — POWER GPU satırına tavan bağlamı.
7. **Aday snapshot alanları (karar kullanıcıda, kod değişikliği yok):**
   - `nv-boost` / `nv-temp` komut tablosunda var, POWER'dan bilinçli
     çıkarıldılar (tek "GPU clock limit" satırı) — snapshot'a girsin mi?
   - `fan = stock|silent|cool|full` hazır ayarları (eğri satırları zaten
     aynı bilgiyi taşıyor).
   - `battery-oneshot` bir eylem, durum değil — snapshot'a girmez.
8. **Ayrıcalık azaltma dosyalarının gerçek açılış doğrulaması (root gerekir):**
   `contrib/99-ctron.rules` + `ctron.tmpfiles.conf` köksüz doğrulandı
   (`udevadm verify`, canlı ağaca karşı `--dry-run`, sahte kökte gerçek
   `systemd-tmpfiles` ve kuralın yaptığı `--prefix=` çağrıları, `find`
   ifadesinin 34 fan dosyasına tam isabeti) — ama udev'in `RUN`'ı
   çalıştırması ile bir saniyelik zamanlayıcının tetiklenmesi gerçek bir
   açılışta görülmedi. Kurulumdan sonra reboot ve `SECURITY.md` 4.6'daki
   `ls -l` satırları.
9. **`contrib/PKGBUILD` tag kaynağı — DOĞRULANDI 2026-12-04 (`v0.15.1`):**
   `git+https://…#tag=v0.15.1` kaynağıyla `makepkg -f` (yalnız derleme,
   kurulum yok; `build/pkg-tagtest/`) uçtan uca geçti: klon `b202410`
   (`git describe` = `v0.15.1`), 0 uyarı, `check()` birim testleri paket
   içinde yeşil, paketlenmiş ikili `0.15.1`, 11 düz metin dosyası + açılmış
   man sayfası tag'li ağaçla bayt bayt aynı, birimler `/usr/bin/ctron`.
   Kalan: `namcap` kurulu değil — paket lint edilmedi.
10. **Nix tarafı (NixOS/Hyprland):** `flake.nix` bu turda yalnız yorumla değişti;
     `version` satırı artık `make check-version`'da doğrulanıyor (VERSION
     dosyasını doğrudan okuyan biçim, `nix build` doğrulanmadan denenmedi).
     Aday: tamamlamaların flake'e bağlanması (`installShellFiles`) ve 4.6'nın
     Nix karşılığı (`systemd.tmpfiles.rules` + `services.udev.extraRules`).
11. **GitHub:** `hardware` etiketi (donanım raporu şablonu onu uyguluyor)
    oluşturulmalı; Release sayfaları açılmadı (tag'ler origin'de, `gh` kurulu
    değil).
12. **Intel laptop salt-okunur sysfs yakalama (fırsat çıktıkça):**
    [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md) §10.2'deki
    salt-okunur yakalama komutuyla gerçek bir Intel (mümkünse ASUS TUF F / ROG)
    laptoptan `coretemp`, `intel_pstate`, `cpu_core`/`cpu_atom`, `powercap`,
    `asus-armoury`, `TCC Offset` ve `drm/card*` çıktıları alınıp
    `CTRON_SYSFS_ROOT` fikstürleriyle karşılaştırılacak.

## Bilinçli park (tek liste — `README.md` Roadmap ile eş güncellenir)

- Waybar renk senkronu (v1 özelliği, v2'de bilinçli yok; `--json` çözecek)
- MUX / dGPU anahtarı (`gpu_mux_mode`, `dgpu_disable` — reboot akışı gerekir)
- `throttle_thermal_policy` (platform profilleriyle çakışır)
- `wlr-randr` / `xrandr` display backend'leri
- UI dil tablosu (EN/TR)
- Polkit helper (`SECURITY.md` Phase 3 — koşul: çok-kullanıcılı kurulum ihtiyacı)
- Per-key klavye rengi (bu klavye tek bölgeli)
- Snapshot'ta static DIŞI AURA efektlerini yeniden oynatma (asusd mod
  numaralarını belgelemiyor; yalnız `static = 0` kanıtlı — bugün yalnız renk
  ve static yazılıyor; ASUS TUF A-series'te zaten tek efekt var)
- AURA güç durumları (açılış/uyku/kapanış LED animasyonları —
  `asusctl aura power-tuf`)
- `daeboard` daemon-taraflı işler (soket efekt komutları, NixOS unit, AUR) —
  daemon repo'sunda yaşar, ctron'da değil

## Teknik dersler (tekrar etme)

- TUI'de `setlocale(LC_ALL, "")` sonrası **`setlocale(LC_NUMERIC, "C")`**
  (tr_TR'de `strtod("59.87")` → `59`). `toupper()` yerine ASCII dönüşümü.
- `kscreen-doctor`: refresh **tam sayı** (`@60`), exit 0'a güvenme — geri-oku.
  Hyprland 0.55+: `keyword monitor` no-op, `hl.monitor` eval kullan.
- `amd-pstate`'te her CPU'nun politikası ayrı → cpufreq yazımı `cpu0..cpuN`.
- `NCKEY_ESC == 0x1b`; onu stray-CSI filtresine sokma. Quit yalnız `q`/`Q`.
- Notcurses'te terminal ölünce (kapalı pty, ssh düşüşü) `notcurses_get`
  her çağrıda **anında** `NCKEY_EOF` döndürür; drain döngüsü EOF'u dışlamazsa
  %100 CPU ile sonsuz döner (12-04'te pty'de kanıtlandı). `NCKEY_RESIZE`
  için `NCOPTION_NO_WINCH_SIGHANDLER` konmamalı; `NCKEY_RESIZE` geldiğinde
  `stdn` hâlâ eski boyuttadır — çizimden önce `ncpile_render(stdn)` çağırmak
  terminale tek bayt bayat kare basmadan `stdn` geometrisini günceller ve
  ardından gelen `notcurses_render(nc)` yine yeni boyutta tam yeniden basım
  yapar (kare ortası resize yarışı da `notcurses_render` sonrası `posty/postx`
  karşılaştırmasıyla yakalanır; `v0.15.2`, `flow_live_resize` `poll_ms=2000`
  altında 50–100 ms ve sıfır bayat kare ile sabitlendi).
- Ana döngünün bekleme süresi `ut_ts_add_ms()` ile hesaplanır: `tv_nsec`'e
  milisaniye ekleyip **bir kez** taşımak `poll_ms=2000`'de geçersiz timespec
  bırakır → `pthread_cond_timedwait` EINVAL → `notcurses_get` anında `-1`.
  v0.15.0'a kadar bu %100 CPU boş dönüşüydü, v0.15.1'de (seri koruması) 1
  saniyede kendi kendine çıkışa döndü. Ayar aralığının uç değerlerini testte
  koş (`flow_poll_ceiling`: `poll_ms=2000`).
- Smoke harness: `read(master)`'da bloklu okuyucu pty'nin son referansını
  tutar — `os.close(master)` terminali öldürmez, TUI EOF'u ancak bir sonraki
  çıktıyla görür; okuyucu her okumadan önce `poll` yapar. Harness çocuğu
  `setsid` ile açılır (denetimli terminal yok) → SIGWINCH'i kernel değil
  `Session.resize()` gönderir.
- Smoke iğneleri canlı duruma bağlı olmasın: değişmeyen hücre akışa girmez
  (canlı profil `Quiet` iken `— (skip)`'in `i`'si yerinde kalır, iğne hiç
  görünmez); tam kare gerekirse `Session.repaint()`. Adım atılan (`l`) değil
  kesin yazılan (`e`) değerleri kullan.
- `Makefile`'da `.o` hedefleri header'lara bağımlı olmalı (struct kayması).
- PPT sysfs okuma bu makinede stale (`0`/`5`) → `--` bas, asla uydurma.
- `gpu_metrics` u32@28 watt değil gfx **aktivitesi** (yüzde-yüzde-bir) —
  Dragon Range'de root'suz CPU/iGPU watt ayrımı yok.
- `sudo -n` parolasız değilse temiz hata verir, asla parola sormaz/asılmaz.
- PTY smoke testlerinde terminal yanıtlayıcısını ~1 s sonra sustur (geç yanıt
  ESC olarak ayrışır).
- `asusctl aura effect <desteklenmeyen efekt>` `NotSupported` basıp **0 ile
  çıkar** (6.5.0, ASUS TUF A-series): aura yazması yalnız geri okumayla "ok" olur.
- AURA mod indeksi→ad eşlemesi yalnız `0 = static` için kanıtlı (dosya adı +
  D-Bus aynı anda); diğer indeksleri `AURA_EFFECTS` sırasıyla eşleme.
- Snapshot ve POWER çekirdek ızgaraları ayrı havuz kullanır
  (`prof_cf_staged` / `cf_staged`); ortak havuz ray'de sahte `Power ●` /
  `N pending` üretti.
- Smoke: terminal yalnız değişen hücreleri yeniler — `wait_for` yeni DEĞERİ
  aramalı, yerinde duran metni değil; `.ctr` kontrolünde `"profile ="`
  alt dizgisi `ac-profile =`'e takılır → `"\nprofile = "` (satır bazlı).
- udev `GROUP=`/`MODE=` yalnız `/dev` düğümüne uygulanır, sysfs öznitelikleri
  `root:root` kalır (systemd 262'de ölçüldü: `/dev/rtc0` root:clock 0660 ↔
  `/sys/class/rtc/rtc0/*` root:root). Sysfs izni = `RUN` ile `chgrp`/`chmod`
  ya da tmpfiles `z`. ASUS TUF A-series'te `systemd-tmpfiles-setup` 2.2 sn'de biter,
  `asus_wmi` 5.1 sn'de başlar → ASUS düğümleri udev olayını ister; sürücü
  bazı dosyaları "add" olayından *sonra* oluşturur (asus-armoury
  öznitelikleri, ASUS pil eklentisinin `charge_control_end_threshold`'u) →
  gecikmeli ikinci geçiş (`systemd-run --on-active`, `RUN`'ı bloklamaz).
- Tamamlamalar `ctron` çalıştırmaz: alt komutlar `hw_init` yapar (nvidia-smi
  sorgusu, dGPU'yu uyandırabilir) ve ilk çalıştırmada dosya oluşturur
  (`modes_load` → `modes_write_defaults`, `profile_list` → `ut_mkdir_p`).
  İsimler doğrudan yapılandırma dizininden okunur.
- Tamamlama sözdizimi tuzakları: fish'te açıklama ilk boşluğa kadar sürer
  (`-a ad -d 'açıklama'` her adaya ayrı satır); zsh `_arguments`'te numaralı
  konum spec'i baştaki `:` olmadan yazılır, tekrar edebilen seçenek `*`,
  `--seçenek=değer` biçimi için `=`, "tanınıp önerilmeyen" seçenek için `!`
  öneki; zsh tamamlaması yalnız pty + ZLE widget'ıyla sınanabilir
  (`scripts/completion_test.py`).
- `make CFLAGS=` komut satırı `+=`'ı siler → bayrakları ORTAM olarak ver;
  temizleyici derleme: `CFLAGS="-O1 -g -fsanitize=undefined,leak …"
  LDFLAGS="-fsanitize=undefined,leak" make test`.
- `--doctor` çıktısı yapılandırma yolunu basar (kullanıcı adı dahil) —
  donanım raporu şablonu bunu hatırlatıyor.
- Sandbox'ta zsh: `$a` kelime bölmez (`${=a}`), `===` ayracı "no matches
  found" verir; sınama düzeneklerini bash betiği olarak yaz.
- `amd-pstate-epp` (`active`) altında `scaling_governor == "performance"`
  iken çekirdek `performance` dışındaki her EPP yazımını `-EBUSY` ile
  reddeder (`power-profiles-daemon` `performance` profilinde bunu tetikler);
  `sysfs_write_paths()` `tee:` çekirdek reddini `sudo:` yetki reddinden
  ayırır (32× `sudo` fırtınası yok). `power-profiles-daemon` ayrıca `Quiet`'ta
  global `cpufreq/boost` yerine per-CPU `policyN/boost = 0` yazar; kernel
  `7.3.6` `processor_thermal` `cpufreq_set_cur_state(0)` bu sırada (veya
  `Quiet`'ta uyku/uyanmada) çalışırsa `pr->thermal_req` `2401000` kHz'e
  kilitlenir (`cpu*/firmware_node/thermal_cooling/cur_state`'e `0` yazmak
  `cur_state == 0` iken restart'sız açar).

## Hızlı komutlar

```bash
make && make test && ./build/ctron --doctor && ./build/ctron --status
make tuitest                     # scripts/tui_smoke.py (canlı makine); 18 akış
make tuitest-offline             # hermetik sahte sysfs ile 18 akış (donanımsız)
python3 scripts/tui_smoke.py build/ctron resize hangup   # yalnız adı eşen akışlar
make comptest                    # bash/zsh/fish tamamlamaları
make check-version               # sürüm kopyaları eşleşiyor mu
make check-help                  # README bayrak bloğu == ctron --help
make install                     # ~/.local/bin/ctron (+ctron-toggle), man, tamamlamalar
./build/ctron                    # TUI (argsız); `,` = tercihler, Esc = geri/iptal
sudo ~/.local/bin/ctron --freq 5386   # frekans tavanını geri aç (gerekirse)
```
