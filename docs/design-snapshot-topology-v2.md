# Snapshot çekirdek-kimliği v2 — tasarım ve uygulama kaydı

> **Durum:** UYGULANDI (2026-11-29) — birim testleri + TUI smoke testleriyle doğrulandı.
> **Tarih:** 2026-11-29 · **Kaynak:** BIOS çekirdek-kapatma senaryosu denetimi
> (8+8 → 6+6 / 8+0 / 4+4 / 5+5 / 6+0) + izleyen tasarım ve uygulama oturumu.
> **Amaç:** Bu belge bağımsız okunabilir olmalıdır; inceleyenin depo erişimi
> varsayılmaz. Satır referansları yalnızca izlenebilirlik içindir.

---

## 1. Sorunun özü

ctron'un `.ctr` snapshot dosyaları, donanıma yazma mekanizmasının artefaktını
 saklıyor: **kernel thread numaraları**. `freq = core 12 3686` satırı
aslında "12 numaralı thread'i kıs" niyeti değil, "şu fiziksel çekirdeği/CCD'yi
kıs" niyetidir — ama format niyeti değil aracı saklar.

BIOS'tan çekirdek kapatılınca kernel yeniden yoğun numaralandırma yapar
(kapalı cpu'lar `present` listesinden çıkar, kalanlar **numarasını korur**:
örn. 6+6'da cpu0-11 kalır, cpu12-31 gider). Bu tek başına zararsız; asıl
kırılma noktası **anlam kayması**: 16 çekirdekli topolojide cpu12 = CCD2'nin
4. fiziksel çekirdeği iken 6+6 topolojide cpu12 yoktur; 12+12'lik bir
topolojide cpu12 = CCD0'ın ilk çekirdeklerinin kardeş thread'i olabilir.

Denetimde bulunan 4 somut açık:

1. **Yarı-uygulama:** `profile_import()` satır satır `cmd_run()` çağırır;
   ortada bir satır hata verirse ("no such cpu") öncekiler yazılmış kalır,
   apply `-1` döner. "20 satır yazıldı, 12'si hata verdi" yarı-durumu.
   (`src/profile.c:566`)
2. **Sessiz satır düşürme:** Snapshot editöründeki çekirdek ızgarası
   kapanırken listeyi yalnız **mevcut** cpu id'leri üzerinden katlar →
   makinede olmayan thread satırları "aç → hiç dokunma → kaydet" döngüsünde
   geri dönüşsüz düşer. (`src/ui/panel_profiles.c:1497`)
3. **`ccd` satırı kaybolur:** `profile_meta_parse()` `freq = ccd 1 …` satırını
   sessizce atlar → elle yazılmış ccd kuralı edit+save'de kaybolur.
   (`src/profile.c:1036-1043`)
4. **Şişkinlik:** Export, istisna verdiği her fiziksel çekirdeği SMT
   kardeşiyle birlikte **iki satıra** yazar. Gerçek örnek (ASUS TUF A-series, 32T/16C/2CCD):

   | Dosya | Bugünkü içerik | Niyet |
   |---|---|---|
   | `30w-silent.ctr` | `freq = 2401` + **32 adet** `freq = core N 2401` | "herkes 2401" (tek satırla aynı davranış) |
   | `45w-turbo.ctr` | `freq = 5386` + **16 adet** `core 8..15, 24..31 3686` | "CCD2 3686" (8 çekirdek × 2 thread) |

   6+6 topolojide: `30w-silent` 8 hata satırıyla kısmi uygulanır (değerler
   aggregate ile aynı olduğundan zarar yok), `45w-turbo` ise **tehlikeli**
   olurdu — cpu12-15 o topolojide CCD2'nin değil CCD0'ın çekirdekleridir;
   varlık kontrolü geçer, yanlış fiziksel çekirdeklere yazılırdı.

Çekirdek sayım/topoloji/telemetri/ryzen_smu/EPP/fan katmanlarının tamamı
veri-güdümlüdür ve bu senaryoda sağlamdır (topoloji her açılışta sysfs'ten
kurulur; SMU okuma/yazma çekirdek sayısından bağımsızdır). Sorun yalnız
snapshot katmanındadır.

## 2. Mevcut davranış (kısa)

- Topoloji: `hw_topology_build()` `present` listesini parse eder (aralık +
  virgül listeleri), fiziksel çekirdekleri `thread_siblings_list`'ten, CCD'leri
  L3 `shared_cpu_list` string'lerinden kurar. SMT kapalı → `core_sib = -1`;
  >2 present thread → `topo_odd` fallback (per-cpu ızgara modu, `freq ccd`
  reddedilir).
- `.ctr` satırları: `freq = <mhz>` (aggregate, tüm policy'lere) ·
  `freq = core <kernel-cpu-id> <mhz>` (tek thread; apply `hw_cpu_present()`
  ister, 100–10000 MHz clamp) · `freq = ccd <n> <mhz>` (apply-time: grubun
  her thread'ine; **parse/ meta/editör tarafında desteklenmez**).
- Editör ızgarası (`c`): per-çekirdek staging; snapshot modunda ayrı havuz
  (`prof_cf_staged[]`), `x` thread'i dosyadan atar; kural girişi
  `profile_core_rule()` `<mhz> | core <id> <mhz> | ccd <n> <mhz> | max | clear`
  destekler (ccd burada da çalışır — ama save per-thread satırlarına açılır).
- Doğrulama altyapısı **zaten var**: `profile_dry_run()` / `cmd_validate()`
  her satırı donanıma dokunmadan kontrol eder; yalnızca apply'da kullanılmaz.

## 3. Önerilen v2 — "niyeti sakla, apply anında genişlet"

### 3.1 Model

`profile_meta_t` üç katman taşır:

```
freq = 5000            ← katman 1: aggregate (tüm çekirdekler)
freq = ccd 1 4000      ← katman 2: bir CCD'nin tamamı (meta'da ccd_vals[])
freq = core 4 4000     ← katman 3: tek FİZİKSEL çekirdek istisnası
```

- **`core <id>` artık fiziksel çekirdeği niteler;** SMT kardeş apply anında
  açılır (yazma zaten her zaman per-thread `scaling_max_freq`'tir; katmanlar
  yalnızca dosyanın ifade şekli). Bugünkü export'un çekirdek-başına-iki-satır
  şişkinliği bununla ortadan kalkar.
- **Apply sırası sabit:** aggregate → ccd → core (en spesifik en son, o kazanır).
- **İfade gücü korunur** — per-core ince ayar birinci sınıftır. Örnek:
  "6 aktif çekirdek, 5/5/5/5/4/4 GHz" hedefi → iki 4'lükler ayrı CCD'deyse
  `freq = 5000` + `freq = ccd 1 4000` (2 satır); tek CCD'deyse
  `freq = 5000` + iki `core` satırı. 5/4/5/4/5/4 dağılımı da çalışır.

### 3.2 Dosya formatı ve normalize

- Export: aggregate + CCD-uniform değerler için `ccd` satırları + yalnız
  uniform **olmayan** çekirdekler için `core` satırları.
- Parse: üç satır türünü de okur; **eski 32 satırlık dosyalar sonsuza dek
  açılır** (geriye dönük uyumluluk, zorunlu göç yok).
- Parse-time normalize: aggregate'a (veya tümübir olan per-core kümesine)
  eşit per-core satırları modelden atılır → `30w-silent` tek satıra iner;
  elle yazılmış `ccd` satırı artık kaybolmaz.
- Topoloji parmak izi: export `# topo: 32t/16c/2ccd` yazar (yeni saf
  `hw_topology_fingerprint()`). Amaç `24t/12c/2ccd` ile `24t/24c/1ccd`
  gibi casları ayırt etmek.

### 3.3 Apply öncesi tam doğrulama

`profile_import()` ve `mode_apply()`, **yazmadan önce** mevcut dry-run/
`cmd_validate` yürüyüşünü çalıştırır: tek bir satır bile geçemezse apply hiç
başlamadan reddedilir; mesaj satırları adıyla listeler.
TUI (`APPLY_SNAPSHOT`), CLI (`ctron snapshot apply`) ve boot-snapshot tek
modelden çalışır (bugün dry-run / apply / meta üç ayrı dosya yürüyüşü).
Bu, ctron'un aura ve BIOS'suz-PPT konularında zaten uyguladığı "güven yoksa
yazma" doktrininin snapshot'a genişlemesidir.

### 3.4 Editör

- Izgara makinede **olmayan** thread satırlarını soluk `✗` ile listeler;
  yalnız bilinçli `x` düşürür (sessiz kayıp kapanır).
- Aç-kaydet döngüsü **anlam-round-trip** garanti eder (bayt-değil).

### 3.5 hw katmanı

- `read_core_now()`'da runtime-hotplug köşesi kapanır (ilklendirilmemiş
  `busy[]` stack dizisi; BIOS senaryosu reboot içerdiğinden düşük öncelikli).
- `hw_topology_fingerprint()` eklenir (3.2'deki satır + red mesajları besler).

## 4. Karar noktaları (önerimiz işaretli)

1. **Per-core satır + topoloji parmak izi uyuşmazlığı → RED.**
   Numara mevcut olsa bile başka fiziksel konuma denk gelmiş olabilir
   (varlık kontrolü bunu yakalayamaz). `core_id` ile remap **önerilmiyor**:
   core_id'nin BIOS kapatma sonrası gap-koruma davranışı bu makinede
   doğrulanamaz; tahmine dayalı remap, kaldırılan bug'ın ta kendisi.
   Mesaj çözümü söyler: "ızgaradan `x` ile at veya yeniden export et".
2. **CCD sayısı değişmişse (2→1) `ccd 1` kuralı → RED** ("kalan tek CCD'ye
   uygula" akla yakın ama kanıtlanamaz; `--dry-run` ile görülür).
3. **Re-save bayt değil anlam round-trip → KABUL**: eski dosyalar ilk
   kayıtta sadeleşir. Bedel: mevcut round-trip testleri ve tui_smoke
   `flow_snapshots` beklentisi ("16 per-core line" → `ccd` satırı) güncellenir.

## 5. Bilinçli olarak YAPILMAYANLAR

- `core_id` tabanlı kalıcı çekirdek kimliği / UUID (neden: davranışı
  doğrulanamaz; parmak izi + red daha dürüst).
- Topoloji değişiminde otomatik remap ("en yakın eşleşme" heuristiği).
- Per-core EPP, per-CCD PPT gibi yeni yetiler (bu tasarım yalnızca mevcut
  `scaling_max_freq` yetisinin ifade edilmesini düzeltir).
- Zorunlu dosya göçü / sürüm başlığı (geriye dönük parse uyumu yeterli).

## 6. İnceleyene yöneltilmiş sorular

1. `core <id>`'nin **fiziksel çekirdek** sayılması + SMT kardeşin apply'da
   açılması: doğru soyutlama mı, yoksa thread-düzeyi birebir kontrol mü
   korunmalı? (Maliyet/yarar: dosya yarıya iner; ama "yalnız bir thread'i
   kapat, kardeşi açık kalsın" gibi bir niyet ifade edilemez hale gelir —
   amd-pstate'in shared-policy yapısında bu niyetin donanımda karşılığı var mı?)
2. Uyuşmazlıkta red + tahmin yok politikası: aşırı muhafazakâr mı?
   Kullanıcı deneyimi açısından "reddet ve yol göster" ile "uyar ve uygula"
   arasında hangisi doğru denge?
3. Apply öncesi tam doğrulama: doğrulama ile yazma arasında donanım durumunun
   değişmesi (TOCTOU) ihmal edilebilir mi? Yeterli mi, yoksa her satırın
   yazma-sonrası okuma-doğrulaması (ctron kuralı 4) zaten ağırlığı taşıyor mu?
4. Parse-time normalize (aggregate'a eşit per-core satırların atılması):
   geriye dönük uyumlulukta sürpriz riski var mı? Özellikle: aggregate
   **yokken** (freq = 0) tüm per-core satırların birbirine eşit olması —
   bunu aggregate'a çökmek mi, yoksa dokunmamak mı daha güvenli?
5. `# topo:` parmak izi (t/c/ccd üçlüsü) cas ayırt etmede yeterli mi?
   Daha zengin bir imza (core_id dizisi, L3 maskeleri) eklemek anlamına
   gerçek katsayı sağlar mı, yoksa kırılganlığı artırır mı?

## 7. Etki alanı (uygulama onay alırsa)

| Alan | Değişiklik |
|---|---|
| `src/profile.{h,c}` | ccd tier meta'da; parse/export/import birleştirilmiş yürüyüş; parmak izi |
| `src/ui/panel_profiles.c`, `src/ui/editor_corefreq.c` | fold absent satırı korur; soluk `✗` gösterimi |
| `src/modes.c` | apply öncesi doğrulama (aynı model) |
| `src/hw.{h,c}` | `hw_topology_fingerprint()`; `read_core_now()` hotplug köşesi |
| Testler | v2 parse/normalize round-trip; red senaryoları (absent core/ccd, parmak izi); fold koruması; smoke beklentisi güncellemesi |
| Doküman | `man/ctron.1` snapshot bölümü, `HARDWARE.md` (EN+TR), `CHANGELOG.md` |

Yeni CLI bayrağı yok → `make comptest` / `make check-help` etkilenmez
(`--freq core` açıklama satırı README + `man/ctron.1` ile birlikte güncellendi).
Tahmini büyüklük: tek feature commit, bir oturum.

## 8. Uygulanan nihai kararlar (2026-11-29)

1. **`core <cpu-id>` kanonik fiziksel çekirdek temsili + SMT kardeş genişletme:**
   `amd-pstate` kernel tarafında thread başına ayrı cpufreq policy (`related_cpus`
   tek CPU) kullansa da Zen fiziksel çekirdeği tek donanım saat alanı paylaşır.
   `core <cpu-id>` kanonik birincil thread ID'sini (`hw->core_cpu[k]`) saklar;
   apply anında `hw_cpu_sibling()` ile SMT kardeşi otomatik genişletilir (`cmds.c`,
   `profile.c`, `control.c` tutarlı).
2. **Zengin topoloji parmak izi (`hw_topology_fingerprint()`):**
   Yalnız `t/c/Nccd` yerine CCD başına fiziksel çekirdek dağılımını, SMT düzenini
   ve boşluklu `present` aralıklarını kodlar: örn. `32t/16c/8+8`, `20t/10c/6+4` vs
   `20t/10c/5+5`, `16t/8c/8` vs `16t/16c/8+8`, bitişik SMT için `/adj`, seyrek
   hotplug için `@0-7,10-31`, `Nt/odd` fallback.
3. **Export / save-time katman sadeleştirme (`profile_meta_compact()`):**
   `profile_meta_parse()` `hw`'dan bağımsız ve toleranslı kalır; sadeleştirme
   `profile_meta_from_hw()`, `profile_core_rule()` ve TUI editör kapanışında
   (`panel_profiles_cores_close()`) çalışır:
   - `core` kuralları `eff_ccd > 0 ? eff_ccd : m->freq` ebeveynine göre
     karşılaştırılır (`freq = 5000, ccd 1 = 3600, core 8 = 5000` istisnası korunur).
   - Seçici `freq = 0` snapshot'larında eşit çekirdekler **asla** toplu `freq`'e
     yükseltilmez (yalnız tam CCD ise `ccd` katmanına katlanır).
   - Topolojisi uyumsuz (`profile_freq_incompatible()`) dosyalarda sadeleştirme
     hiçbir satırı silmez ve yabancı `# topo:` başlığını ezmez.
4. **Birleştirilmiş ön-doğrulama + toplu cpufreq yazımı:**
   `profile_plan_build()` hem `profile_dry_run()` hem `profile_import()` tarafından
   kullanılır; tek bir hatalı satır veya `# topo:` uyuşmazlığı varsa donanıma tek
   bayt yazılmadan reddedilir. Eşit MHz hedefli CPU'lar `ctrl_apply_cpu_ceilings()`
   ile tek toplu `tee` çağrısında yazılır ve geri okunur. `mode_apply()` da aynı
   ön-doğrulama kapısından geçer.
5. **TUI `✗` eşleşmeyen kural koruması:**
   Hem olmayan `ccd` hem olmayan / `# topo:`-uyumsuz `core` kuralları
   `SNAPSHOT CORE LIMITS` ızgarasında soluk `✗` ile listelenir; dokunmadan
   `Esc` + `w` yapıldığında korunur, yalnız `x` ile bilinçli olarak silinir.
