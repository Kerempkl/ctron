# AUDIT.md — ctron hata sınıfları denetim listesi

ctron gibi bir uygulamanın (TUI + sysfs yazma kapısı + fork/exec zinciri +
poll döngüsü + tek işçi thread) başına gelebilecek hata sınıflarının tam
listesi. Kategoriler A–L; kalemler tek tek denetlenecek.

## Nasıl kullanılır

- Her kalem tek oturumda denetlenir: kod okuması + mümkünse dinamik kanıt.
- **Durum işaretleri:** `[ ]` açık · `[x]` kanıtla kapalı (tarih + kanıt yazar)
  · `[~]` kısmen kapalı (kalan netleşmeli).
- Kanıt kuralı: iddia ölçümle, çıkışla veya birebir kod alıntısıyla durur;
  "görünüşe göre" kabul edilmez. NEXT.md/CHANGELOG'daki durum kodla
  doğrulanmadan bitmiş sayılmaz (P4 dersi).
- Denetim okuma-yazmaz: probe'lar build/ altına, müdahale yalnız kullanıcı
  onayıyla. Her turun başında git log + NEXT.md + HANDOFF üçlüsünden durum
  tazelenir (paralel oturum dersi).
- Sabit kurallara referans: AGENTS.md'deki 5 "hard-won rule" (LC_NUMERIC,
  poll-yazmaz, dürüst okuma, geri-okuma doğrulaması, q-quit).

---

## A — Bellek güvenliği (buffer/taşma/tanımsız)

- [x] **A1. Heap sızıntısı** — tüm malloc/fopen/popen noktalarında her yolda
  free/fclose/pclose; realloc yok; poll döngüsünde heap tahsisi yok.
  *Kanıt 11-05: statik 24/24 nokta + yalnız-LSan derlemesi altında
  unit/--doctor/--status/tam TUI smoke sıfır rapor (ASan glibc-2.41
  artifact'ine dikkat — yalnız -fsanitize=leak kullan).*
  *2026-11-23 `REVIEW.md` 1.9 kapatıldı: `editor_fan_presets_draw` artık
  önizlemeyi açılış/seçim değişiminde önbellekliyor (açık modalda sıfır
  kare-başı disk/RON `malloc`); `panel_profiles.c` önbellekli
  `profile_meta_summary()` kullanıyor; `db_up_cached()` + `is_nixos()`
  önbelleklendi.*
  *2026-12-23 `REVIEW.md §1.2` kapatıldı: `ut_atomic_commit()` artık
  `fflush`/`fsync` hatasında da `fclose(f)` çağırıyor (`/dev/full` 30× fd
  regresyon testi + UBSan/LSan 0 sızıntı); ayrıca `argv_run()` çocuk süreçte
  `/dev/null` fd'lerini `O_CLOEXEC` + `close()` ile kapatıyor.*
- [x] **A2. Stack overflow, `off += snprintf` kalıbı** — dönüş değeri
  out[] ötesine taşır, size_t sarar. `profile_set_note`'ta kanıtlanmıştı;
  `note_append` clamp + test ile kapandı (v0.8.1). *Ağaç-geneli yoklama
  11-05: kalan iki birikim noktası korunan kalıpta — main.c net-satırı
  her yazımdan önce `len >= sizeof line` kırıyor, `pw_app`
  (panel_workspace.c:428) yazmadan önce yer ön-kontrolü yapıyor
  (truncate hiç oluşmuyor, off n'i aşamaz). Saf örnek kalmadı.*
- [x] **A3. `sscanf` genişliksiz `%s`** — TUR3 (1d53638) parse clamp'leriyle
  denetlendi. *Yeni eklenen her `sscanf` için kural: genişlik şart
  (`%47s` gibi); sondaki `.` yutan `%lf` tuzağı ve baş-boşluklu satır
  dersi (TS_WIFI_LINK) hatırla.*
- [x] **A4. Sabit tampon taşmaları** — yollara 512/520, satırlara 256–8192
  tamponlar (`editor_daeboard.c` 8192'lik satır). *Yoklama 11-05 bulgusuz:*
  `strcpy/sprintf` sıfır; `strcat` yalnız mk[8]'e sabit "▲▼" (en fazla
  7 bayt); `strncat` ×10 hepsi doğru `sizeof - strlen - 1` kalıbında;
  `memcpy/memmove` ×27'nin tamamı sınırlı — uzunluk kaynağı clamp'li
  (modes.c MODE_STEPS_MAX-1, main.c:785 key[64], hw.c:1915 name[24],
  daeboard.c replyn/line/name clamp'leri) veya ön-kontrollü (hw.c
  `len < sizeof line` ×3, hw.c:1003 glob alt-akışı `len < sizeof`'a
  takılır, util.c:458 `len >= sizeof(buf)` reddi, kde/hypr `i + 1 < n`
  döngüleri, panel_telem_full dt_sep `off + 3 < sizeof s`,
  panel_workspace rule[128] rc ≤ 40); dizi-sınır eşleşmeleri: s_busy/
  busy ikisi de HW_CPU_MAX + `id < max_cpu`, editor_daeboard adım
  sayısı her artışta DBE_STEPS kapılı (227/599/1108), fan.c strchr
  aralığı.
- [x] **A5. Dizisiz-sonlandırma / truncation sessizliği** — `fgets` truncede
  satırı yarım alır (uzun modes.ini satırı = yarı anahtar). *Denetim
  11-05: 11 fgets noktası sınıflandı, BULGU 1 (set_note kalıcı bozulma
  + sessiz kesme) + BULGU 2 (yarı değerin geçerli kabulü) — İKİSİ DE
  11-17 FIX LAND: `ut_fgets_full()` (util.c) tam-satır-veya-atla
  sözleşmesi; modes/settings/.ctr import/meta parse satırı atlar+loglar;
  set_note yuvarlak-geçemeyecek içerikte rewrite'I TAMAMEN reddeder
  (dosya byte-özdeş kalır, -1 + log; sözleşme değişimi: oversized
  artık 0-dönmüyor). Testler: fgets bataryası (7 durum), parser-atlama
  ×2, note ret/pozitif/temizle. Kalan güvenli noktalar: csv başlığı
  (kolon sayısı tutmaz → temiz ret), os-release/cpuinfo (yalnız
  gösterim), editor_daeboard (8 KB), ut_read_file/_all sınır-correct.*
- [x] **A6. Tanımsız okuma** — struct alanlarının memset'siz kalması,
  hata yolunda atanmamış `err` okunması (TUR3'te biri kapandı).
  *Denetim 11-05: dinamik = unit + --doctor/--status + tam TUI smoke
  UBSan altında SIFIR runtime error (valgrind makinede yok; MSan
  uygulanamaz — instrumentlanmamış notcurses); statik = clang
  --analyze 24 TU'da sıfır core.uninitialized (yalnız 2 ölü-depo:
  main.c:164, panel_telem_full.c:671 — kozmetik); merkez yapılar
  temiz (hw_init memset + sentinel'ler, g_ui memset, g_prefs statik
  init + clamp'li load). BULGU 3 (db_reload hata yolunda err
  yazmıyor, üç arayan `err[0]` guard'ıyla tanımsız okuyordu) —
  11-17 FIX LAND: err girişte temizleniyor (cmd_run konvansiyonu) +
  test_daeboard'a guard'lı sözleşme testi. Diğer err sözleşmeleri
  (cmd_run, profile_import, mode_apply) tüm -1 yollarında yazıyor.*
- [x] **A7. Tamsayı taşması/sarma** — size_t çıkmaları (`len - off`),
  mW↔W dönüşümleri, pwm/Hz matematiği, doğrudan `atoi`.
  *Denetim 11-17: 41 atoi noktası sınıflandı — settings.c hepsi
  ut_clamp_i/boolean bağlam; cmds.c hepsi atoi-SONRASI aralık guardı
  (hz 30-2000, freq 100-10000, battery 20-100, nv-boost 5-25,
  nv-temp 75-87, gpu-clock 200-4096); UI tinput'ları fan_set_point/
  add_point/nudge → clamp_point'e düşer (pure model, testli);
  profile/control/hw kalanları boolean/görüntüleme/sysfs. atoi'nin
  teorik UB'si (representable dışı) glibc'de tanımlı (int)strtol —
  guard'lar wrap'lenmiş değeri de yakalar. İşaretsiz çıkarma taraması:
  tek birikim noktası hw.c:641 ve korunmuş (k >= n-w kırışı);
  çarpmalar long long cast'li (statvfs, tv×1000, 1LL<<30). UBSan
  (signed-integer-overflow dahil) A6 bataryasında zaten sıfır.*
  *- **BULGU 4 (fix land 11-17):** hw_parse_gpu_csv'de double→int
  cast'lere üst sınır yoktu — 1e300 değerinde (int)cast GERÇEK UB
  (C11 6.3.1.4: representation dışı float→int). Artık saçma büyüklük
  alanı dürüstçe -1 kalıyor (test: "absurd values stay -1").*
  *- Mini-sertleştirme: settings cpu_mhz_limit'e üst guard (≤10000,
  freq guard ile aynı tavan) — alt guard vardı, üst yoktu.*
  *- **2026-12-23 (`REVIEW.md §1.3 & §1.5`) kapatıldı:** `contrib/ctron-ppt`
  artık baştaki sıfırları reddediyor (`070`/`080` → exit `2`), `15000..150000 mW`
  + `SPL <= SPPT <= FPPT` sınırını zorunlu kılıyor ve C tarafı `ut_trusted_root_exec()`
  doğrulaması yapıyor; `ut_read_int()` sayı-olmayan/çöp sysfs içeriğinde `-1`
  dönüyor (`tests/test_util_config.c`, `tests/test_hw_parse.c`,
  `scripts/check-security.sh` ile kanıtlı).*
- [x] **A8. Format-string zehirlenmesi** — log/printf ilk argümanı daima
  literal olmalı; config/profile/mode isimleri `%s` olarak geçmeli.
  *Denetim 11-17 bulgusuz: ut_log çağrıları tamamen literal (yalnız
  tanımı eşleşiyor); errf aynı; printf/fputs taramasındaki değişkenli
  görünenler ya yorum ya fputs(buffer) (format yorumlamaz);
  vsnprintf geçişleri (errf, ut_log) literal-arayan zinciriyle;
  fmt-parametreli yardımcı `val_or_dash` arayanları "%d°C" gibi
  literal; editor_daeboard "%.*s" ve profile_capture_line literal.*
- [x] **A9. Veri kaynaklı dizi indeksi** — fan eğrisi 8 noktası, per-core
  indeksleri, SECTIONS kayıt defteri indeksi, dbe_key alanları.
  *Denetim 11-17 bulgusuz, 10 indeks ailesi tek tek: fan_from_csv
  FAN_POINTS sınırı + clamp_point; fan set/add/del/nudge → clamp_point
  (testli); "freq core <id>" → hw_cpu_present guard; cpu_ids doldurma
  `id < HW_CPU_MAX` FİLTRELİ (hw.c 1584-92, yorum da var — sib_buf[id]/
  l3_buf[id] ham kernel-id indekslemesi bu yüzden güvenli); hw
  per-core okuma `t1 < n` + parse `id < max_cpu`; corefreq editör
  cf_sel wrap + `< hw->cpu_n`; telem grid sanitize + kenar-kilitli
  navigasyon (wrap YOK, bilinçli); dbe keyi/step her mutasyonda
  guardlı; modes arr `n < max` append-öncesi; hw_cpu_list_parse
  `n < max` her dalda; sibling tmp[8] parse sınırı + `m>=2 → over`
  bail.*

## B — Durum ve eşzamanlılık

- [x] **B1. Giriş dağıtıcısının busy kapısını atlaması** — fare apply_busy'yi
  atlıyordu; TUR3'te kapandı. *Kalıcı kural: yeni giriş yolu (tuş, fare,
  daeboard tetiklemesi) eklenince apply_busy kontrolü şart.*
- [x] **B2. İşçi thread ↔ poll döngüsü yarışı** — ctron'un tek thread'i
  (apply worker) yazma-yalnız disiplininde. *Denetim 11-17 (TSan:
  notcurses instrumentlanmadığından salt kod kanıtı). Doğru kurgu:
  spawn (düz alanlar + release-store + pthread_create kenarı),
  finalize (busy-drop gözlemi), busy'de tuş+fare kilidi, quit join'le
  bekler, quit_pending erteleme, ut_log/ut_progress iki taraf mutex,
  telem halkalarına worker dokunmaz, busy'de modes immutable.*
  *- **BULGU 5 (FIX LAND 11-17):** ana döngü busy iken bile panelleri
  HER karede hw'dan çiziyordu — worker aynı anda hw'ya yazıyor
  ("reads paused" yalnız maybe_refresh'i kapsıyordu); formal veri
  yarışı, pratikte tek kare yırtık okuma. Fix: donmuş-kopya kapsülü —
  spawn'da (thread doğmadan, UI thread'i) `s_hw_frozen = *hw` +
  `g_ui.hw → donmuş`, worker gerçek hw'ya `apply_hw`'dan yazar,
  finalize/quit pointer'ı geri koyar (quit yolu term-sinyali busy
  ortasında yakalarsa diye join sonrası restore). Çizim protokolu
  değişmedi: paneller aynen çizer, progress satırı yaşamaya devam
  eder, değerler busy süresince donuk (zaten refresh pause
  ediliyordu). Doğrulama: 0 uyarı + unit + tam tuitest (apply
  akışları dahil).*
- [x] **B3. Çifte/yinelenen apply** — *Denetim 11-17: davranış =
  DÜŞÜR + tek-sefer uyarı (kuyruk YOK, bilinçli). Çift kapı:
  dispatch_key busy'de yalnız q/Q geçirir (yorum: "a running apply
  owns the machine's write path"), ui_spawn_apply kendi de
  early-return + tek-sefer "already running" logu. Enter basılı
  tutma batch'lenir ama busy'de dispatch'e ulaşamaz.*
- [x] **B4. Thread ömrü kapanışta** — *Denetim 11-17: kapanış sırası
  kanıtlandı — döngü !busy'de çıkar (quit_pending busy bitene dek
  ertelenir; term sinyali busy ortasında yakalanırsa döngü yine
  join'e düşer) → pthread_join (worker ASLA öldürülmez, ~9 s üst
  sınır) → pointer restore (term-mid-busy kenarı) → settings_save →
  notcurses_stop. Worker yazma-yalnız disiplini (nc/g_ui'ye
  dokunmaz; ut_log/progress mutex'li) olduğundan stop-sonrası
  kullanım imkânsız: join stop'tan ÖNCE.*
- [x] **B5. Telemetri halkaları veri yarışı** — *Denetim 11-17:
  envanter: telem_poll tek çağrı noktası maybe_refresh (ui.c:621,
  busy-gated → UI thread'i), telem_reset yalnız 'r' tuş işleyicisi
  (UI thread'i), worker zinciri (profile_import/ctrl_fan_write/
  pw_apply_writes/mode_apply) telem_*'e hiç dokunmaz; csv logger ayrı
  süreç (paylaşılan bellek yok). Tek-yazıcı = UI thread'i; okuyan
  çizim aynı thread.*
- [x] **B6. Bayat durum gösterimi** — asusd.ron async flush; okuma katmanı
  daemon-first (10-01 düzeltmeleri). *Yeni okuma eklenince kural: mtime/
  daemon-öncelik denetimi.*
- [x] **B7. pending-staging semantiği** — *"değmedi" temsili envanteri
  11-17: üç editör üç şema ve hepsi sağlam — POWER: pw_touched
  (PW_T_* bitleri, açık bayrak) + PW_W_* yazma-kapı maskesi (10-30
  birliği); FAN: hw->fan_staged bool (yazıldı+doğrulandı → false,
  10-03); CORE LIMITS: cf_staged[id] 0-sentinel — invariant: tüm
  stage'leme yolları cf_clamp'ten geçer (gerçek makinelerde tavan
  ≥ yüzlerce MHz; patolojik cpu_mhz_min=0'da bile 0 = "stage'lenmedi"
  okunur → hayalet yazma doğamaz, güvenli yön). Okuma tarafı her
  yerde `!= 0 && != live` çift koşulu.*

## C — Süreç/IO disiplini

- [x] **C1. fd sızıntısı** — pipe çiftleri fork hata yolunda dahi
  kapanıyor (A1 kanıtı). *2026-11-23 `REVIEW.md` 1.8 kapatıldı:
  `editor_daeboard_close()` + `close_capture()` eklendi; evdev `cap_fd`
  `choose_key()` çıkışlarında, `keypick` ESC'de, overlay ESC/dış-tık
  (`ui.c`) ve TUI kapanışında kesin kapatılıyor.*
- [x] **C2. SIGPIPE yarışı** — ut_write_via_argv ignore-penceresi +
  exec_run/argv_run drain (141 sahte-FAILED dersi). *Yeni exec yardımcısı
  eklenince drain kuralı tekrarlanmalı.*
- [x] **C3. pidfile yarışı** — O_EXCL + atomik kendini-temizleyen claim
  (ctron-toggle.sh, eae980d).
- [x] **C4. Zombie/saat-dolan çocuklar** — *Denetim 11-17: süreç envanteri
  tam — system() YOK; fork ×2 (ut_write_via_argv, argv_run) ikisi de
  "timeout" önekli + waitpid'li; popen ×4 (exec_run "timeout 3 %s",
  ut_have_cmd/nvidia_smi_bin `command -v` builtin'i — anında çıkar,
  timeout gerekmez, gerekçe kodda yorumlu) + pclose'lu. Tüm display
  backend'leri ve daeboard süreç işi ut_exec_argv üzerinden.
  HARDENING LAND: TERM tek basamaktı (D-durumu çocuğu 3 sn sonra da
  yaşayabilir) → dört noktaya da `-k1` KILL eskalasyonu (exec_run
  dizgisi, ut_write_via_argv av, argv_run full[], control.c cpufreq
  toplu tee — av tavanı +6→+7, argv_run kapısı argc+2→argc+3, tek-arg
  "-k1" biçimi full[26] matematiğini korur). --status canlı rc=0.
  C8 belge notu da SECURITY.md §2.4'e girdi.*
- [x] **C5. Asılı çocuk** — *Denetim 11-17: daeboard seqpacket
  SO_RCVTIMEO bütçeli (left_ms, 11aae58); kscreen-doctor/hyprctl
  yalnız ut_exec_argv* → timeout -k1 3 tavanı; asusctl/busctl
  sabit-dizgi ut_exec → aynı tavan. Tüm dış çağrılar üst sınır
  taşıyor; soket tek istisna ve o da zaman aşımlı.*
- [x] **C6. Kabuk enjeksiyonu** — *2026-11-24 (`REVIEW.md` 2.1) kapanışı:
  tüm ağaçta sıfır `system()`, sıfır `popen()`, sıfır `/bin/sh`; `ut_exec`/
  `ut_exec_raw` kaldırıldı, `ut_have_cmd`/`nvidia_smi_bin` saf C
  `ut_find_in_path()` kullanıyor, kalan 17 `asusctl`/`busctl` çağrısı
  `ut_exec_argv*`'ye taşındı. `nm`/`strings` ile kanıtlı.*
- [x] **C7. /tmp ve öngörülebilir yol** — *Denetim 11-17: ctron runtime
  HİÇ geçici dosya yazmıyor — ut_log ring-only (dosya yok), tüm
  kalıcılık config dizininde (~/.config/ctron, mkdir_p 0755), testler
  mkdtemp kullanıyor. Tek /tmp teması toggle pidfile: O_EXCL+NOFOLLOW
  0600 + lstat sahiplik kapısı (10-26'da kapandı, C3 kapsamı).*
  *2026-12-23 (`REVIEW.md §1.6`) kapatıldı: `scripts/ctron-toggle.sh`
  artık yalnızca singleton pidfile'dan (`UID` + `/proc/<pid>/comm`) TUI'yi
  hedefliyor, `/tmp` fallback yollarını UID ile ayırıyor, KWin betiğini
  `mktemp` ile atomik oluşturuyor (`$RANDOM` yok) ve logu 32 KiB'de
  sınırlıyor; ayrıca `--csv` artık `O_NOFOLLOW|O_CLOEXEC` (0600) + `pread`
  ile açılıyor ve `ut_singleton_leave()` `lstat` sahiplik kontrolü yapıyor
  (`scripts/check-security.sh` ile kanıtlı).*
- [x] **C8. Ortam değişkeni enjeksiyonu** — *Denetim 11-17:
  CTRON_CONFIG bilinçli kullanıcı özelliği; config kökenli komut
  çalıştırma zinciri = modes.ini/.ctr anahtarları → cmd_run (kendi
  komut tablosu, değer-aralık guardları) → argv exec (shell yok —
  C6). Güven modeli SECURITY.md §2.4'te ARTIK AÇIKÇA yazılı: config
  dizini güvenilen kullanıcı-mülkü alan; yazabilen zaten o kullanıcı
  olarak komut çalıştırabilir. A5 fix'i (ut_fgets_full) ve set_note
  ret sözleşmesi de §2.4'e işlendi (bayat "rewritten truncated"
  ifadesi düzeltildi).*

## D — Ayrıştırma ve birimler

- [x] **D1. Yerel-ayar duyarlı sayı ayrıştırma** — LC_NUMERIC "C" kuralı
  (tr_TR strtod dersi, AGENTS.md kural 1). *Yeni strtod/atof eklenince
  TUI init sırası tekrar doğrulanmalı.*
- [x] **D2. Bozuk/düşman config** — *Denetim 11-17, batarya land etti
  (check_hostile_config, test_core): settings.ini — negatif/aralık-üstü/
  çöp değer clamp, çift anahtar son-kazanır, '='-siz/boş-anahtar satır
  atlanır, CRLF temiz; modes.ini — section'sız ve ']'-siz steps düşer,
  çift section doldur-bulunan kuralıyla son steps kazanır, boş ad/
  boş steps zarif; .ctr meta — 100-karakter not alan-a-truncate,
  çöp satırlar atlanır, fan-curve uçleri (10 nokta / saçma) zarif;
  fan_from_csv — sayı-olmayan/boş → -1, sayı-uymazlığı min alır,
  aralık-dışı noktalar clamp; mode_apply — bilinmeyen anahtar / çöp
  hz / aralık-dışı hz guard'ları YAZMADAN önce reddeder (hw=0 ile
  koşulur, donanım dokunulmaz). Bataryanın tamamlanması = asılı/
  çökme yok kanıtı. İlk koşuda tüm beklentiler tuttu.*
- [x] **D3. Kernel/sysfs biçim kayması** — *Denetim 11-17 bulgusuz:
  sabit-kodlu hwmonN YOK — her keşif hw_hwmon_path/_nth'ten geçer ve
  `/name` dosyası İÇERİĞİYLE çip adı doğrular (k10temp/amdgpu/
  spd5118/nvme ×2/asus_custom_fan_curve); k10temp sıcaklıkları ek
  olarak tempN_label İÇERİĞİ doğrular (kod yorumu: "labels so a
  different chip layout never shows a wrong name"); power_supply
  type özniteliğiyle eşleşir (BAT1/ADP yanlış eşleşemez); L3 cache
  index*level==3 başına doğrulamalı (L1d tuzağı dersi uygulanmış);
  gpu_metrics u32@28 notu kodda iki yerde. Anahtar adı değişirse
  okuma başarısız → dürüst "--" (kural 3); hex/dec: gpu_csv pstate
  P[0-9] + reason bayrakları bağlamsal ayrıştırılıyor.*
- [x] **D4. Birim ölçek hataları** — mW/W, mA/A, kHz/MHz, %/oran.
  gpu_metrics gfx "watt" faciası dersi: **yuvarlak tavan sıfır-varyans
  = sayaç/aktivite, ölçer değil** — watt iddiasından önce birim kanıtı.
  *Denetim 11-17: kanıt-kültürü yerleşik — gpu_metrics u32@28 dersi
  kodda İKİ yerde notlu (emekli ayrıştırıcı + bilinçli okumama notu),
  10-26'dan beri her TS_* seri eklemesi CHANGELOG'da birim kanıtıyla
  geldi (power1_input=APU watt kanıtlı, wifi dBm, df-exact yüzde,
  load, PSI), kural bu maddenin başında duruyor. Yeni seri kapısı =
  birim kanıtı CHANGELOG girdisinde.*
- [x] **D5. Dürüst okuma** — bayat önbellek `--` (kural 3); BAT1 temp yok,
  cycle_count 0 gizli. *2026-11-23 `REVIEW.md` 1.2/1.3/1.4/1.10a kapatıldı:
  `wifi_level_dbm` sentinel `0` + `detail_net` ters koşul düzeltmesi;
  `pp_dpm_sclk` ve `/proc/pressure/*` `ut_read_file_all()` + case-insensitive
  `MHz` (canlı `--status` kanıtı: `iGPU busy : 0 % · sclk DPM 2/3 @ 600 MHz`);
  `0 RPM` (`>= 0`); `nv_boost`/`nv_temp` `-1` sentinel; `hw_init()` eksik
  `-1` sentinel'leri; `--status`/`--watch`/`panel_telem_full.c`/
  `panel_telemetry.c` ham `-1`/`0` temizliği (0 uyarı, `make test`,
  `clang --analyze` sıfır bulgu).*
- [x] **D6. Yaz-sonrası geri-okuma** — kscreen-doctor/Hyprland exit-0
  durmadan-yapmaz; integer refresh `@60` (kural 4). *Yeni display
  backend'inde (Hyprland) kural tekrarlanır.*
- [x] **D7. `asusd.ron` ayrıştırıcısı** — fallback tam-dosya okuma
  (5bbaa46) sonrası format: alan eksik/tip değişirse? *Denetim 11-17:
  mevcut test (check_asusd_ron_parse) silahlı/kapalı/anahtarsız/
  bilinmeyen-profil/NULL durumlarını zaten kapsıyordu; düşman eki
  land etti — silahlı ama profil-anahtarı YOK → -2 bilinmeyen (asla
  sessiz "kapalı" okunmaz), boş metin ve ron-olmayan çöp → kapalı,
  bool-as-sayı tip kayması → güvenli taraf (kapalı). Kesik profil adı
  mevcut "Whatever" vakasıyla aynı yola düşer (-2). Zarif düşüş.*

## E — Yazma kapısı disiplini (ctron'a özgü can-simgesi)

- [x] **E1. Poll döngüsünden yazma yasağı** — (kural 2) 09-29/10-01 read-only
  denetimleriyle kanıtlandı; *her turda: `ut_priv_write/ut_write_via_argv/
  ut_write_file` çağrı grafiği yalnız user-action yollarından geçmeli.*
- [x] **E2. asusd ezişi** — güç olayında profil zorlaması; management
  satırları + snapshot/restore + explicit-staging-önceliği (10-01).
  "AC/battery ters" false alarm'ı da kapandı.
- [x] **E3. Yazma zinciri önceliği** — *Denetim 11-17: yapısal kanıt —
  ut_write_file/ut_priv_write/ut_write_via_argv çağrılarının TÜMÜ
  (16 nokta) control.c içinde; UI/main/cmds yalnız ctrl_* çağırır;
  zincir dışı kapı yok. Sıra temsilcide doğrulandı (ctrl_set_profile:
  asusctl → ut_priv_write sysfs [kendisi direkt→sudo -n]). Sudo'suz
  makine davranışı önceden kanıtlı (fan_sysfs_dead + üçlü verdict,
  7011b56).* *2026-11-23 `REVIEW.md` 1.11 & 2.2 (kod) kapatıldı:
  `cpufreq_write_all` artık önce doğrudan `ut_write_file()` dener, yalnızca
  izin reddedilirse ve `ut_sudo_fallback_allowed()` açıksa toplu `sudo -n tee`
  çalıştırır; `PREF_NO_SUDO` 4 ayrıcalıklı yolun tamamında (`cpufreq_write_all`,
  `ppt_write`, `ctrl_gpu_clock_lock`/`reset`, `db_start`/`db_install`)
  doğrulandı (`check_no_sudo` birim testi + dürüst log).*
- [x] **E4. Stale-PPT etkileşimi** — *Kod doğrulaması 11-17, NEXT-19
  kapanış kaydıyla birebir: tek doğrulama kümesi pw_write_mask —
  her alanın yazım koşulu tek yerde (PPT: touched BAYRAĞI veya
  okunabilir-canlı diff; asusd: -2 okunamıyor → ne ● ne yazma;
  cpufreq: titreşen tavan → yalnız touched); pw_dirty = mask != 0
  (satır 268), Apply ışığı + ● + quit-guard + Enter kapıları +
  "will write:" önizlemesi hepsi aynı maskeyi okur — asimetri
  kapanmış, önizleme örtüşüyor.*
- [x] **E5. FAN 'w' EC yazması** — *Güncelleme 2026-12-25 (`v0.18.2`): 5
  `2 Fans` EC işlemi (`w`, `o`, `b`, `m → b`, preset) paylaşımlı asenkron
  `apply_worker`'a taşındı (`APPLY_FAN_WRITE`..`APPLY_FAN_PRESET`); çakışma
  penceresi hâlâ KAPALI çünkü `apply_busy` açıkken tüm tuş+fare (q/Q hariç)
  ve `maybe_refresh()` engelli, `finalize_apply()` `pthread_join()` yapar.
  Tek eşzamanlı yazıcı her an tek.*
- [x] **E6. GPU clock kilidi doğrulaması** — *Denetim 11-17: okunabilir
  kilit bayrağı YOK (uygulama-saatleri 615+ deprecated, event-mask
  kilidi yok sayıyor) → kural-4 örneklemeyle: settle 250 ms + 3 tur,
  yük-yarışı korumalı (tek bayat örnek başarısız sayılmaz, tutarlı
  aşım sayılır). Wording dürüst: sürücü onayı yoksa FAILED; örnekleme
  aşarsa "VERIFY FAILED (samples: ...)"; başarı "(verified: örnekler)"
  ile. Boşta doğrulama zayıf-pozitiftir (aşım yakalar, kapalıyı
  kanıtlamaz) — mekanizmanın sınırı kodda belgeli, dürüstlük korunur.*

## F — TUI'ye özgü

- [x] **F1. ESC/tuş karışıklığı** — q-only quit (kural 5, Kitty CSI dersi).
- [x] **F2. ui_putln son-hücre** — genişlik-1 çağrı çizilmez dersi
  (10-30). *Yeni çizim kodunda kural hatırlanmalı.*
- [x] **F3. Boyutlandırma/resize** — *Denetim 11-17, canlı uç-boyut
  kanıtı: tui_screenshot.py ile 20×6 / 30×40 / 300×80 — üçü de rc=0,
  asılma/çökme yok (gerçek TUI pty'de boot + 2,5 s canlı + temiz
  çıkış). Kod gardları: body_h < 10 → telemetri katlanır; lw [30,
  W-20] taban/tavan → W/2; split clamp; h ≤ 0 dikdörtgenlerde çizim
  döngüsü hiç dönmez; ui_putln genişlik-1 dersi. Overlay'ler aynı
  ui_layout tek noktadan.* *Güncelleme 12-04: çalışırken resize
  (v0.15.1: SIGWINCH → `NCKEY_RESIZE`) ve terminal ölümünde temiz çıkış
  (`NCKEY_EOF`) `make tuitest`'te kalıcı: `flow_live_resize` (160×50 →
  80 kolon → geri: ray kapanır, yine açılır; `v0.15.2`'de
  `ncpile_render(stdn)` + render-sonrası geometri kontrolüyle `poll_ms=2000`
  altında 50–100 ms ve sıfır bayat kare ile kapatıldı) ve
  `flow_terminal_hangup`.*
- [x] **F4. UTF-8 genişlik/yerel metin** — toupper tr_TR 'i'→'WRiTE' dersi;
  çok baytlı karakter hücre sınırlarını bölüyor mu; tablo hizası.
  *Denetim 11-17: ağaçta toupper çağrısı YOK — tek eşleşme
  panel_telem_full.c:325'teki NEDEN-kullanılmıyor yorumu (tr_TR
  i→İ); çözüm = büyük-harf etiketler ASCII-özel (aab6c4d), Türkçe
  yalnız değer/değişken tarafında; çok bayt genişlik ut_cells-
  farkındalıklı (dt_sep doldurması ut_cells < w-1 koşuluyla); dar
  terminal packed fallback (11. tur). Türkçe oturumda tam smoke geçiyor.*
  *2026-12-23 (`REVIEW.md §1.1`, `v0.16.1`) kapatıldı: `ut_ascii_ineq()` ve
  `ut_ascii_icontains()` eklendi; `src/` genelindeki tüm 125
  `strcasecmp`/`strncasecmp`/`strcasestr` çağrısı ASCII yardımcılara
  geçirildi; `scripts/check-security.sh` ikilide sıfır `strcasecmp`/
  `strncasecmp`/`strcasestr` sembolünü kilitliyor ve `tests/test_util_config.c`
  `tr_TR.UTF-8` `LC_CTYPE` altında regresyonu doğruluyor.*
- [x] **F5. Girdi uçları** — *Denetim 11-17: tuş tekrarı →
  KEY_REFRESH_MIN_MS 120 ms hız-limiti (601-623, perf-audit ölçümlü:
  tuş-başına tam refresh yalnız limit dışında; apply/resize/timeout
  her zaman force); girdi batch'lendi (kuyruktaki tuşlar tek
  hız-limitli refresh); bracketed paste → notcurses tuş olarak
  teslim eder, dispatch ucuz + refresh hız-limitli; mouse busy-gate
  + piksel→hücre clamp; kısayol çakışması: dispatch bağlama-göre
  yönlendirir (odak + overlay + yazma-modu önceliği) — aynı tuş
  farklı bağlam = tasarım, HELP satırları bağlam başına; smoke
  görünümler/odak/overlay akışlarını kapsıyor. Yeni panel kuralı
  (kısayol tablosu + HELP aynı commit) listede kalır.*
  *2026-12-23 (`REVIEW.md §1.4`, `v0.16.1`) kapatıldı: `src/ui/ui.c`
  `ui_text_input_active()` (tüm `tinput_t` alanları + `editor_daeboard_typing()`)
  aktifken `[` ve `]` karakterlerini geçiriyor; `scripts/tui_smoke.py`
  `flow_snapshots` içinde `[n1]` notuyla uçtan uca kanıtlı.*
- [x] **F6. Terminal yetenek varsayımları** — *Denetim 11-17:
  notcurses_init NULL → "ctron: failed to initialize notcurses" +
  rc -1 (ui.c:1047-1051, asılma değil temiz çıkış); renk düşüşünü
  (truecolor → 256/16) notcurses kendisi yapar (palet bozulması
  bizim kontrolümüzde değil, bilinçli); unicode glif yoksa packed
  fallback (11. tur); sorgusuz pty asılması AGENTS.md'de harness
  hatası olarak belgeli (tui_screenshot.py bu yüzden var — kendi
  DA/cursor/sync yanıtlayıcısı).*

## G — Uzun koşu kaynak büyümesi

- [x] **G1. Poll başına tahsis** — yok (A1 kanıtı).
- [x] **G2. Halka dışı sınırsız geçmiş** — *Denetim 11-17: telem.c
  envanteri — halkalar `double v[TELEM_N=240]` sabit + sarmal (dolu
  → head kayar); since-reset ömür-boyu istatistikleri SKALER
  akümülatörler (s_lt_min/max/sum/n — bellek biriktirmez, değer
  biriktirir); per-core NOW tablosu HW_CPU_MAX sabit diziler, her
  poll üzerine yazar; csv dosyaya artımlı akar, bellekte birikim
  yok. Büyüme mekanizması mevcut değil.*
- [x] **G3. Log büyümesi** — *Denetim 11-17: ut_log çalışma-zamanında
  HİÇ dosya yazmaz (yalnız UT_LOG_ENTRIES sınırlı ring — C7 kanıtı);
  büyüme meselesi yok. Tek büyüyen çıktı --csv logger — bilinçli,
  kullanıcı-seçmeli veri yakalama (O_APPEND satır-atomik, başlık
  koruması J3); "sınırsız ama opt-in" sözleşmesi burada belgelenir.*
- [x] **G4. Uzun oturum ölçümü** — *Ölçüm 11-17: tui_smoke Session'ı
  (sorgu-cevaplar pty) altında gerçek TUI 8 dk / 120 örnek / 4 sn
  aralık: RSS ilk = son = max 45588 KB, drift 0 KB — MÜKEMMEL DÜZ
  eğri. Yapısal kanıtla birleşiyor (A1 LSan sıfır, G1 poll'da tahsis
  yok, G2 sabit-boyut): büyütecek tahsis mekanizması kalmadığından
  1 saatlik koşu aynı düz çizgiyi verir; ölçümün kendisi respondersız
  pty tuzağına ilk denemede takıldı (zombie statm=0 sahte-kanıtı) —
  AGENTS.md dersi yeniden doğrulandı, ölçüm Session'la tekrarlandı.*

## H — CLI/argüman/çoklu-örnek

- [x] **H1. Argüman ayrıştırma uçları** — *Canlı batarya 11-17 (gerçek
  ikili, mesaj + rc tablosu): --hz 0/abc → "hz: bad value" rc1; değer
  eksik her bayrak → "needs a value" rc2 (--hz, --config-dir dahil);
  --battery 5 → aralık hatası rc1; --mode nosuch → "no such mode +
  list ipucu" rc1; --profile apply nosuch → kullanım + beklenmeyen-
  argüman rc2; --freq 50 / --gpu-clock 99999 / --nv-boost 99 /
  --ppt abc → kullanım/aralık rc1; bilinmeyen bayrak değerle →
  "unknown key" rc1, değersiz → "needs a value" rc2 (tedbirli
  wording, ikisi de nonzero); --hz 60 sessiz başarı rc0 (geri okuma
  doğrulaması + test sonrası 165'e geri). Sessiz headless'e düşen
  yok.*
  *2026-12-23 (`REVIEW.md §1.5`) kapatıldı: `src/cmds.c` içindeki tüm sayısal
  dallar (`hz`, `battery`, `nv-boost`, `nv-temp`, `gpu-clock`, `cpu-temp`)
  `ut_parse_int_exact()`'e geçirildi; `aura`, `fan-curve` ve `fan cpu|gpu`
  ekstra token'ları reddediyor (`tests/test_util_config.c` kanıtlı).*
- [x] **H2. rc sözleşmesi** — FAILED CLI'da nonzero (fan 7011b56).
  *Yeni komut eklenince kural.*
- [x] **H3. Borulanmış çıktıda TUI açılmama** — (no-args=kural) piped
  tespiti. *Yeni giriş yollarında tekrar doğrulanır.*
- [x] **H4. Çoklu örnek çatışması** — *Denetim 11-17: iki TUI → singleton
  pidfile (ut_singleton: O_EXCL|O_NOFOLLOW 0600, bayat-pid ezme,
  comm doğrulaması; ikinci örnek "TUI already running (pid %d)" ile
  reddedilir — smoke CTRON_TEST=1 ile bilinçli muaf). TUI+CLI → CLI
  slot almaz, headless; yazılar kernel sysfs'ünde son-yazan-kazanır
  (atomik), dürüst okumalar dış değişimi izler (asusd drift kanıtı).
  İki csv logger aynı dosyaya → O_APPEND satır-atomik girişleşme,
  kabul edilen sözleşme.* *2026-11-23 `REVIEW.md` 1.6 kapatıldı: `--tui`/`-t`
  artık ortak `run_tui()` singleton kapısından geçiyor; `XDG_RUNTIME_DIR`
  yokken `/tmp/ctron-tui-<uid>.pid` yolu kullanılıyor (`check_singleton`
  birim testli + `SECURITY.md §2.3` eşlendi).*

## I — Taşınabilirlik/ortam

- [x] **I1. PATH/secure_path** — nvidia-smi mutlak yol çözümü (sudo reset),
  ryzenadj bare-name fallback, merged-usr /usr/sbin→bin tek-dosya dersi;
  NixOS read-only denetimi kırıcı yok (10-31).
- [ ] **I2. Kalan NixOS/Hyprland saha** — flake `nix build` ilk doğrulama,
  sudoers extraRules, ryzenadj secure_path testi, TUF A-series (Hyprland) canlı dörtlüsü,
  Hyprland mouse. (Saha maddeleri; NEXT.md ile senkron.)
- [x] **I3. Kernel sürüm kayması** — *Denetim 11-17: ctron perf PMU
  kullanmıyor (per-core proxy = /proc/stat util%+MHz — kernel-sürüm
  bağımsız); gpu_metrics ayrıştırıcısı emekli (u32@28 dersi, kod notu).
  Kaymaya duyarlı yüzeyler --doctor'da görünür ve dürüst: "ppt iface :
  ryzenadj (sudo -n; no read-back)", display backend adı, gpu clock
  max + kilit durumu, k10temp D3 name-doğrulamalı. Kayan/eksik sysfs →
  okuma başarısız → kural-3 dürüst "--".*
- [x] **I4. İzin düşüşü** — sudo'suz makinede temiz FAILED, sabit-durum
  mandalları (fan_sysfs_dead); RAPL 0400 root sessiz gizlenme.
- [x] **I5. Opsiyonel bağımlılık yokluğu** — *Denetim 11-17 + CANLI
  kanıt: doctor her opsiyonel bağımlılık için yes/no satırı basar
  (asusctl, asus-armoury, nvidia-smi+sıcaklık, fan curve/rpm hwmon,
  kbd led, ppt sysfs, display, sudo -n); "sudo -n : unavailable" o
  anda sandbox'ta CANLI görüldü — yokluk asılı kalmadan dürüst
  raporlanıyor. Özellik gizleme: has_* bayrakları satırı tamamen
  çizmez (kbd/ppt/display), yoksa araç yine çalışır; notcurses yokluğu
  derleme-zamanı bağımlılık.*

## J — Kalıcılık/veri bütünlüğü

- [x] **J1. Yarım yazım bozulması** — *FIX LAND 11-17: ut_atomic_begin/
  commit (util.c) — path+".ctron-tmp" (unlink-first + O_EXCL|O_NOFOLLOW
  0600: crash artığı temp asla eklenmez, ezilir), fflush+fsync+fclose,
  rename ile hedefin üzerine atomik geçiş; her başarısızlık temp'i
  siler, hedefe dokunmaz. Altı yazım noktası çevrildi: settings_save,
  modes_write_defaults + modes_save, profile_export, profile_set_note
  rewrite, daeboard binds save. Test (check_atomic_write): commit
  içerik değiştirir; yarım bırakılan yazım ESKİ içeriği korur + temp
  crash gibi kalır; sonraki begin bayat temp'i ezer; commit temp'i
  rename ile götürür. csv logger bilinçli olarak append kalır (kayıt
  akışı, config değil).*
- [x] **J2. Eşzamanlı yazım** — *Denetim 11-17: iki TUI singleton pidfile
  ile engelli (H4); kalan teorik çift = TUI quit + CLI bayrak-çıkışı
  (main.c:865 settings_save). J1'den sonra bozulma imkânsız: iki
  yazıcı da BÜTÜN geçerli dosya üretir, rename atomik → sözleşme =
  bütün-dosya son-yazan-kazanır (burada belgelendi). Paralel oturum
  dersi için süreç-level kilit gerekmez, kullanıcı tek makinede tek
  TUI çalıştırıyor (singleton).*
- [x] **J3. Format ileri-uyumluluk** — csv başlık kolon koruması
  (22 kolon uyarısı + yeni dosya zorlaması).

## K — Alan mantığı

- [x] **K1. Fan eğrisi değişmezleri** — 8 nokta, artan temp, pwm 0-255;
  pure model unit-testli. *Editor→apply yolunda yeniden doğrulama:
  editor'den gelen tablo da aynı değişmezden mi geçiyor?*
- [x] **K2. df-yüzde tavani** — df Use% tavan yuvarlar; df-exact yüzde
  (03a085f dersi).
- [x] **K3. Sıfıra-bölme/boş-mengeç** — *Denetim 11-17: util hesabı
  `dt > 0` gardlı (hw.c:1330-1331, iki dal da); telem min/max/last
  `count == 0 → -1`; since `s_lt_n == 0 → -1`; ilk poll core_util -1
  tohumlu; -1 sentinel'leri val_or_dash/dash_if ile "--" olarak
  çizilir. Boş-mengeç semantiği her tabloya aynı kuraldan akıyor.*
- [x] **K4. Zaman hesapları** — *Denetim 11-17: ana geçen-süre
  matematiği CLOCK_MONOTONIC (mono_ms, tmono_ms, apply_start_ms,
  telem_ack_ms, s_last_refresh_ms); ut_log'un localtime_r dönüşü
  korunuyor; since-reset akümülatörleri DEĞER biriktirir (saat
  kaymasından bağımsız).* *2026-11-23 `REVIEW.md` 1.7 kapatıldı: ortak
  `ut_mono_ms()` (`src/util.c`) eklendi; 3 `time(NULL)` önbellek zamanlayıcısı
  (`hw.c`, `panel_workspace.c`, `editor_daeboard.c`) ve tüm kopya
  `CLOCK_MONOTONIC` ms hesapları tek yardımcıya geçirildi.*

## L — Hata raporlama dürüstlüğü (ctron'un imzası)

- [x] **L1. Yazma hükmü wording'i** — fan_write_verdict üç durum
  (asusctl-ok / hata / yok) dürüst metin; Dragon Range geri-okuma
  yokluğu dürüst log.
- [x] **L2. Yutulan dönüş değeri** — *Süpürme 11-17 (ifadesel-çağrı
  grepi): kalan yutulan dönüşler tek tek gerekçelendi — main.c:469
  doctor sudo-probu (dönüşün kendisi testin konusu), display sorgusu
  (boş → dürüst boş liste), profile_delete (liste disk'ten yeniden
  okunur → sonuç görünür), ctrl_fan_write 'w' yolu (kendi verdict
  logunu basar, fan_write_verdict). İSTİSNA BULUNDU VE KAPANDI:
  kalıcılık kaydetmeleri sessizdi — settings_save + modes_save
  başarısızlığı ARTIK ut_log basıyor (fix bu turda).*
- [x] **L3. "Başarılı" sanılan kısmi başarı** — *Denetim 11-17: üç
  apply türü de kısmi durumu TEK tamamlama satırının İÇİNDE taşır —
  POWER: "power apply: ok" vs "some fields FAILED (privilege?)" +
  toast "⚠ özet · N failed" (apply_fails sayaçlı, pw_apply_writes her
  alanda artırır); MODE: "N step(s) failed (see log)" + err metni;
  SNAPSHOT: import err + adım-başı failed sayacı. Footer-dersiyle
  uyumlu (satır bölünmez, durum satırın içinde parçalı).*

---

## Denetim oturumu disiplini

1. Oturum = tek kalem; başta git log + NEXT.md + HANDOFF tazele.
2. Önce mevcut kanıt ara (bu dosya + hafıza + CHANGELOG) — kapanmış
   şeyi yeniden icat etme.
3. Dinamik kanıt > statik okuma > varsayım. Ölçüm yöntemini çıktıya yaz.
4. Bulgu varsa: önce bildir, düzeltmeyi kullanıcı onayıyla yap
   (okuma-yazmaz varsayılan); fix + test + gerekirse HELP satırı aynı
   commit'te.
5. Kalem kapanınca bu dosyada [x]'e çek + kanıt satırını yaz; HANDOFF +
   CHANGELOG'a kayıt düş.
