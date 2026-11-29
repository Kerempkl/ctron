# ctron D-Bus API (`ctrond`) — tasarım

> **Durum:** TASLAK (2026-11-29). Faz 1 (salt okuma) bu belgeyle onaya
> sunuluyor. Faz 2 (yazma) açık soru, bkz. §12.
> **Kararı verenler:** Kerempkl (2026-11-29 cevapları), Arcioth.
> **Yazan:** Claude (yapay zekâ), Arcioth'un isteğiyle. "Claude'un kararı"
> diye işaretlenen satırlar konuşulmadı; itiraz edilebilir.
> **Amaç:** Bu belge tek başına okunabilir olmalı. Uygulayan kişi Kerempkl
> ya da Arcioth'a geri dönmeden Faz 1'i yazabilmeli.

---

## 1. Neden

Bugün ctron'u başka bir programdan kullanmanın tek yolu CLI'dir:
`ctron --status --json` her çağrıda donanımı sıfırdan tarar (FA507NVR'de
~0,34 s: donanım taraması + nvidia-smi). Kısayol için yeter; saniyede birkaç
kez okuyan bir panel, bir klavye eklentisi ya da başka bir uygulama için
yavaş ve pahalı.

İstenen: ctron'un **kendisinde** bir API olsun; isteyen herkes kendi
programını yazabilsin. İlk istemciler:

- **AGS (Aylur's GTK Shell) arayüzü** — ayrı bir proje (ayrı repo). ctron'u
  API üzerinden okuyup gösterir.
- **daeboard** — Arcioth'un klavye eklentisi; ctron'dan ayrılması
  planlanıyor. API'den okur, klavyeye kendisi yazar (örnek: pil %20'nin
  altına inince klavye kırmızı, CPU yükü %40'ın altındayken yeşil).
- Betikler, waybar modülleri, başka uygulamalar.

## 2. Alınmış kararlar

| Konu | Karar | Kim |
|---|---|---|
| Yol | D-Bus servisi (seçenek A) | Kerempkl |
| Bağımlılık | systemd'nin sd-bus'ı (libsystemd) | Kerempkl |
| TUI ve CLI | daemon çalışıyorsa ona bağlanır, yoksa bugünkü gibi doğrudan | Kerempkl |
| Daemon nerede | kullanıcı oturumu (session bus), yazımlar `ctron` grubuyla | Kerempkl |
| API'nin yeri | ctron reposunun içinde; ayrı bir "API" reposu yok | Arcioth |
| Okuma | dışarıdan her uygulama okuyabilir | Arcioth |
| Yazma | henüz karar yok | §12 |
| AGS arayüzü | ayrı proje | Arcioth |

## 3. Hedefler, hedef olmayanlar, anti-hedefler

**Hedefler**
- Herhangi bir dilden, herhangi bir programdan okunabilen kararlı bir arayüz.
- Değişen değeri **itmek** (PropertiesChanged): istemci poll etmez.
- Dinleyen yoksa **sıfır iş**: daemon boşta hiç uyanmaz.
- AGENTS.md kuralları API'de de geçerli: dürüst okuma (bilinmeyen değer
  bilinmeyen olarak gider), sahte değer yok.
- `busctl --user introspect` ile kendini belgeleyen arayüz.

**Hedef olmayanlar (Faz 1)**
- Yazma (Faz 2, §12).
- Ağ üzerinden erişim (telefon, tablet). Gerekirse ayrı bir köprü yazılır.
- Root çalışan sistem servisi.
- TUI ve CLI'nin daemon istemcisi olması (Faz 3).

**Anti-hedefler** (çalışsa bile başarısızlık sayılır)
- Uyuyan NVIDIA GPU'yu uyandırmak (bugünkü `runtime_status` kuralı korunur).
- Bugün root'a kapalı veriyi açmak (ör. RAPL `energy_uj`; §9).
- Dinleyen yokken arka planda poll etmek.
- `--status --json` ile API'nin farklı değer söylemesi.

## 4. Yaklaşımlar

| | Nasıl | Artı | Eksi |
|---|---|---|---|
| **A · D-Bus servisi** (seçildi) | Tek daemon donanım okumalarının sahibi; değerler D-Bus özellikleri | Her dilden kullanılır, kendini belgeler, asusd / power-profiles-daemon / UPower'ın yolu; AGS'nin Astal kütüphaneleri de D-Bus servislerini sarar | Yeni bağımlılık (sd-bus), yeni kod |
| B · Unix soketi + JSON | Hyprland IPC gibi istek/yanıt + `subscribe` akışı | Bağımlılık yok, `socat` ile betiklenir | Standart tarif yok; her istemci kendi çerçevelemesini yazar |
| C · Kütüphane + typelib | C çekirdeği GObject Introspection ile açılır | AGS için en doğal, süreç içi en hızlı | Her program donanımı kendisi okur, yazıcıları kimse koordine etmez |

C, A'nın üstünde bir istemci katmanı olarak ileride yapılabilir (AGS
tarafında `AstalCtron` benzeri ince bir sarmalayıcı).

## 5. Mimari

```
AGS · daeboard · betikler ──D-Bus (session)──▶ ctron daemon ──▶ hw.c / control.c / cmds.c ──▶ sysfs · asusctl · nvidia-smi · ryzen_smu
```

- **Tek ikili, alt komut:** `ctron daemon`. Ayrı bir `ctrond` ikilisi yok.
  *(Claude'un kararı.)* Sebep: aynı kod, aynı paket, sürüm uyumsuzluğu
  olamaz. Bu belgede "ctrond" bu sürecin adıdır.
- **hw.c grup başına okuyuculara bölünür.** *(Claude'un kararı; Kerempkl'ın
  onayı gerekli, çünkü TUI ve CLI'nin paylaştığı modülü değiştirir.)*
  Bugün iki giriş var, `hw_refresh_fast` (hw.c:2648) ve `hw_refresh_live`
  (hw.c:2926), ikisi de her şeyi birlikte okur: yalnız `Battery` dinleyen
  bir istemci için bile nvidia-smi her 2 s'de çalışırdı. Plan:
  `hw_read_cpu()`, `hw_read_gpu()`, … gibi grup okuyucuları (§6.2'deki
  gruplar); `hw_refresh_fast` / `hw_refresh_live` bunları sırayla çağıran
  ince sarmalayıcılar olarak kalır, böylece TUI ve CLI davranışı değişmez.
  Gruplar arası bağ (profil değişince fan eğrisi yeniden okunur, hw.c:2742)
  `Power` okuyucusunun içinde kalır. Bu bölme ilk ve en riskli iştir;
  `make test` + `make tuitest` + `--status --json` çıktı karşılaştırmasıyla
  doğrulanır.
- **Çıktı fonksiyonları tampona yazar.** `cmd_status_json` ve `cmd_doctor`
  bugün doğrudan `printf` ile stdout'a yazıyor (main.c:382-550,
  main.c:765-798); `FILE *` alacak şekilde değişir (`open_memstream` ile
  daemon bir tampona yazdırır). CLI çıktısı bayt bayt aynı kalır.
- **Olay döngüsü:** `sd_event` + `sd_bus` tek iş parçacığında. Her grup
  (§6) için bir zamanlayıcı; yalnız dinleyen varken kurulu.
- **Başlatma:** D-Bus activation. İlk çağrıda kendiliğinden başlar.
  Kurulacak dosyalar:
  - `share/dbus-1/services/io.github.kerempkl.Ctron1.service`
    (`SystemdService=ctron-daemon.service`)
  - `lib/systemd/user/ctron-daemon.service` (`Type=dbus`,
    `BusName=io.github.kerempkl.Ctron1`, `ExecStart=… daemon`)
- **Tekillik:** bus adını alan tek süreç olur; ikinci `ctron daemon` adı
  alamaz ve 0 dışı bir kodla çıkar.
- **Sonlanma:** 60 s boyunca ne abone ne de herhangi bir çağrı (`Get`,
  `Status()`, …) olmazsa daemon kendiliğinden çıkar; activation gerektiğinde
  yeniden başlatır. Her çağrı bu sayacı sıfırlar. *(Claude'un kararı.)*
- **GPU'yu başlangıçta uyandırmamak:** `hw_init` bugün
  `nvidia-smi --query-gpu=clocks.max.graphics` çağrısını `runtime_status`
  kontrolü olmadan yapıyor (hw.c:2201-2212); her activation uyuyan dGPU'yu
  uyandırırdı. Düzeltme **herkes için**: en yüksek GPU saati ilk kez GPU
  uyanıkken okunur, o zamana kadar bilinmiyor (`null` / bilinmeyen). CLI'da
  bu, GPU uyurken `clocks.gpu_max_mhz` ve doctor'daki `gpu_mhz_max`'ın `null`
  olması demek; dürüst okuma kuralıyla uyumlu. *(Claude'un kararı.)*
- **Compositor ortamı:** D-Bus activation ile başlayan süreç
  `HYPRLAND_INSTANCE_SIGNATURE` / `WAYLAND_DISPLAY`'i görmeyebilir
  (display_hypr.c:163; `display_get()` sonucu NULL dahil önbelleğe alır,
  display.c:22-27). Plan: `Display` okuyucusu arka uç bulunamadıysa her
  okumada yeniden dener ve ortamı `$XDG_RUNTIME_DIR`'den bulur
  (`hypr/<imza>/.socket.sock`, `wayland-*`); bulamazsa `Display` bilinmeyen
  kalır. Kullanıcıdan ek adım istenmez; README'de yedek olarak
  `dbus-update-activation-environment --systemd …` anlatılır. *(Claude'un
  kararı.)*
- **PATH:** user unit `PATH`'i açıkça verir (NixOS modülünde
  `/run/wrappers/bin` ve `/run/current-system/sw/bin`, diğer dağıtımlarda
  `/usr/local/bin:/usr/bin`); nvidia-smi, asusctl, busctl, hyprctl ve sudo
  bulunur. `sudo -n true` denemesi (doctor) daemon başlarken bir kez yapılır
  ve önbelleğe alınır.
- **settings.ini değişince:** CLI ve TUI dosyayı daemon çalışırken
  yeniden yazar (`FromMem` değerleri, `gpu_temp` ayarı, boot snapshot).
  Daemon config dizinini inotify ile izler ve değişince `settings_load`'u
  yeniden çalıştırır. *(Claude'un kararı.)*

## 6. Arayüz (Faz 1)

**Bus adı:** `io.github.kerempkl.Ctron1` · **kök nesne:**
`/io/github/kerempkl/Ctron1` · **sürüm:** adın sonundaki `1` bir sözdür.
Yalnız ekleme yapan değişiklikler `1` içinde kalır; kırıcı değişiklik
`Ctron2` olur.

### 6.1 Kök arayüz `io.github.kerempkl.Ctron1`

| Ad | Tür | Anlam |
|---|---|---|
| `ApiVersion` | `u` özellik | 1. Ekleme yapılınca artar (1, 2, …), kırıcı değişiklikte artmaz, ad değişir. |
| `CtronVersion` | `s` özellik | `VERSION` dosyası |
| `Model` | `s` özellik | `ASUS TUF Gaming A15 FA507NVR` |
| `Cpu` | `s` özellik | `AMD Ryzen 7 7435HS` |
| `Status()` | → `s` | `ctron --status --json` ile aynı biçim ve anahtarlar; değerler daemon'un durumundan, her grup en çok kendi alt sınırı kadar eski (§7) |
| `Doctor()` | → `s` | `ctron --doctor --json` ile aynı JSON |
| `Subscribe(a{su} groups)` | → `a{su}` | Grup → istenen aralık (ms; `0` = varsayılan). Dönen: grup → uygulanan aralık (§7). Aynı istemci aynı grubu yeniden isterse aralık güncellenir. Bilinmeyen grup adı hata verir. |
| `Unsubscribe(as groups)` | → — | Dinlemeyi bırak; boş dizi = hepsi |

`Status()` ve `Doctor()` JSON döner, çünkü bugünkü JSON zaten kararlı bir
sözleşme ve testlerle korunuyor; tek tek özelliklere ihtiyacı olmayan betik
bir çağrıyla her şeyi alır. `Status()` tam bir `hw_refresh_live` yapmaz
(~0,34 s, tek iş parçacıklı döngüyü kilitlerdi); yalnız alt sınırından eski
grupları okur. *(Claude'un kararı.)*

### 6.2 Grup nesneleri

Her grup bir nesne: `/io/github/kerempkl/Ctron1/<Grup>`, arayüzü
`io.github.kerempkl.Ctron1.<Grup>`. Değişen özellikler standart
`org.freedesktop.DBus.Properties.PropertiesChanged` sinyaliyle gider.

**Bilinmeyen değer, tek kural:** `i` → `-2147483648` (INT32_MIN), `t` →
`18446744073709551615` (UINT64_MAX), `d` → `NaN`, `s` → `""`, dizi → boş.
JSON'daki `null`'ın karşılığıdır. `-1` kullanılmaz, çünkü bazı değerler
gerçekten negatif olur (`Battery.PowerMw` şarjda negatif, hw.h:293;
`WifiDbm` hep negatif, hw.h:336). *"Bu boot'ta ctron yazdı"* anlamındaki
değerlerin yanında `…FromMem` bayrağı vardır.

**Hassasiyet:** API, JSON'dan daha hassas olabilir ama farklı olamaz.
Sıcaklıklar millidere alanlarından (`cpu_temp_mc` vb.) ondalık gelir; JSON
tamsayı yazmaya devam eder. Kural: API değerinin yuvarlanmışı = JSON
değeri.

| Grup | Özellikler (tür) | Kaynak (bugünkü JSON alanı) |
|---|---|---|
| `Cpu` | `TempC d`, `LimitC i`, `Ccd1C d`, `Ccd2C d`, `ClockMhz i`, `LimitMhz i`, `MaxMhz i`, `Boost b`, `Epp s`, `UtilPct d`, `BusiestPct d`, `Load (ddd)`, `PsiCpu d`, `SmuPkgW d`, `SmuCoresW d`, `SmuSocW d`, `VddMv i`, `SocMv i` | `temps.cpu_c`, `temps.cpu_limit_c`, `temps.ccd*_c`, `clocks.cpu_*`, `power.cpu_boost`, `power.epp`, `load.*`, `psi.cpu`, `cpu_smu.*`; `UtilPct` / `BusiestPct` yeni (aşağıda) |
| `Gpu` | `Asleep b`, `TempC d`, `ClockMhz i`, `LockMhz i`, `LockFromMem b`, `MaxMhz i`, `PowerW d`, `UtilPct i`, `VramUsedMb i`, `VramTotalMb i`, `Pstate s`, `Throttle s` | `temps.gpu_c`, `clocks.gpu_*`, `gpu.*`; `Asleep` yeni: `runtime_status` = suspended |
| `Igpu` | `TempC d`, `ClockMhz i`, `BusyPct i`, `PowerW d`, `VddgfxMv i`, `VddnbMv i` | `temps.igpu_c`, `clocks.igpu_*`, `igpu.*` |
| `Fans` | `CpuRpm i`, `GpuRpm i`, `CpuCustom b`, `GpuCustom b` | `fans.*` |
| `Power` | `Profile s`, `AsusdAc s`, `AsusdBattery s`, `Ppt (iii)`, `PptOff b`, `PptRange (iiiiii)`, `PptRangeSource s`, `NvBoostW i`, `NvBoostFromMem b`, `NvTempC i`, `NvTempFromMem b` | `power.*`; `PptRange` = izin verilen min/max (SPL, SPPT, FPPT), `PptRangeSource` = bu aralığın kaynağı (`firmware` / `board` / `generic`, doctor'daki `ppt_limits_source`). `Ppt` değerlerinin kaynağı değildir. |
| `Battery` | `Percent i`, `State s`, `AcOnline b`, `PowerMw i`, `LimitPct i`, `HealthPct i`, `PdInMw i` | `battery.*` |
| `Memory` | `UsedMb i`, `TotalMb i`, `SwapUsedMb i`, `SwapTotalMb i`, `RamTempsC ad`, `RamAlarm b`, `PsiMem d` | `memory.*`, `temps.ram_c`, `psi.mem` |
| `Storage` | `RootUsedMb i`, `RootTotalMb i`, `NvmeTempsC ad`, `PsiIo d` | `storage.*`, `temps.nvme_c`, `psi.io` |
| `Network` | `Interfaces a(sbtt)` (ad, up, rx, tx), `RxTotal t`, `TxTotal t`, `WifiIf s`, `WifiLinkPct i`, `WifiDbm i` | `network.*` |
| `Display` | `Hz i`, `Backend s`, `Modes ai`, `PanelOd b` | `display.*` |
| `Keyboard` | `Brightness s`, `AuraSupported b`, `AuraMode s`, `AuraRgb s`, `DaeboardActive b` | `keyboard.*`; daeboard açıkken klavyenin sahibi odur: `DaeboardActive = true`, `AuraMode` / `AuraRgb` = `""`. (Bugünkü JSON bu durumda `"mode": "--"` yazıyor, hw.c:1953-1963; daeboard başlangıçta açıksa `null`.) |

**Yeni CPU yük yüzdesi:** daeboard örneğindeki "CPU yükü %40'ın altında"
bir yüzde ister; `Load` ise `/proc/loadavg`'dir. ctron yüzdeyi zaten
hesaplıyor (`core_util[]`, `busiest_util`, hw.h:268, hw.h:286; `/proc/stat`
farkından). `UtilPct` (ortalama) ve `BusiestPct` API'ye **ve** JSON'a
(`load.util_pct`, `load.busiest_pct`) eklenir; JSON'a ekleme geriye uyumlu.
Fark tabanlı olduğu için ilk okumada bilinmeyen döner; `Cpu` grubuna abone
olunduğunda daemon hemen bir taban örneği alır. *(Claude'un kararı.)*

Arayüzün tek kaynağı repoda tutulan introspection XML dosyasıdır:
`data/io.github.kerempkl.Ctron1.xml`. Çalışan daemon'un introspection
çıktısı test ile bu dosyaya karşılaştırılır (§11).

## 7. Okuma modeli: dinleyen varsa oku, yoksa dur

- **Dinleyen yok:** zamanlayıcı yok, daemon uyumaz bile, hiç uyanmaz.
  `Get` ya da `GetAll` gelirse o grup, en kısa aralığından daha eskiyse
  bir kez okunur, değilse önbellekteki değer döner.
- **Subscribe:** her istemci (`sd_bus_track` ile, bağlantısı kopunca
  kendiliğinden silinir) grup başına bir aralık ister. Uygulanan aralık:
  dinleyenlerin istediği en kısa aralık, grubun alt sınırına kırpılmış.
- **Değişim eşiği:** bir özellik yalnız gösterilen hassasiyetin ötesinde
  değişince sinyal gider (sıcaklık 0,1 °C, güç 0,01 W, saat 1 MHz). Aynı
  grubun değişenleri tek sinyalde toplanır.

| Grup | Kaynak | Varsayılan | Alt sınır | Not |
|---|---|---|---|---|
| `Cpu` | k10temp, cpufreq, `/proc/stat`, ryzen_smu | 1000 ms | 250 ms | TUI'nin varsayılanı 250 ms (`poll_ms`, 100 ms'ye kadar inebilir) |
| `Gpu` | nvidia-smi | 2000 ms | 2000 ms | GPU uyuyorsa sorgu yok, `Asleep = true` |
| `Igpu` | amdgpu hwmon | 1000 ms | 250 ms | |
| `Fans` | asus hwmon | 1000 ms | 500 ms | |
| `Power` | platform_profile, nb-wmi / armoury, asusd | 2000 ms | 1000 ms | profil `Fn+F5` ile dışarıdan da değişir |
| `Battery` | power_supply | 5000 ms | 1000 ms | |
| `Memory` | `/proc/meminfo`, spd5118 | 2000 ms | 1000 ms | |
| `Storage` | statvfs, nvme hwmon | 10000 ms | 2000 ms | |
| `Network` | `/sys/class/net`, `/proc/net/wireless` | 1000 ms | 500 ms | |
| `Display` | compositor arka ucu | 5000 ms | 2000 ms | hyprctl / kscreen-doctor çağrısı |
| `Keyboard` | leds, asusd aura, daeboard ping | 2000 ms | 1000 ms | daeboard açıkken aura okunmaz |

Alt sınırlar Claude'un önerisidir; ölçümle değişebilir.

**Akıcı animasyon nereden gelir?** API'den değil, istemciden: istemci iki
itilmiş değer arasında ara kare çizer. Saniyede 60 kez okumak yerine
saniyede 1 değer + istemci tarafında yumuşatma, hem düşük yük hem akıcı
görüntü verir.

## 8. TUI ve CLI ile birlikte çalışma

Faz 1'de TUI ve CLI değişmez; daemon yalnız ek bir okuyucudur. Aynı anda
TUI ve daemon donanımı okuyabilir, okuma yazma olmadığı için çakışma yok.

Faz 3'te (Kerempkl'ın kararı): TUI ve CLI bus adının sahibi var mı diye
bakar; varsa okumaları daemon'dan alır, yoksa bugünkü gibi doğrudan okur.
Yazmaların nasıl yürüyeceği Faz 2 kararına bağlı.

## 9. Güvenlik ve gizlilik

Kerempkl'ın sorusu: "başka uygulamaların okumaması gereken şeyler var mı?"
Cevap: **Faz 1'de yeni bir şey açılmıyor.**

- Session bus yalnız **aynı kullanıcının** süreçlerine açıktır. Bu süreçler
  API'nin verdiği her değeri bugün de sysfs / procfs'ten okuyabiliyor:
  sıcaklıklar, frekanslar, fanlar, pil, ağ sayaçları herkese açık dosyalar.
- **Kural:** API, kullanıcının bugün okuyamadığı veriyi açmaz. Örnek: RAPL
  `energy_uj` root'a kapalıdır, çünkü ince taneli güç ölçümü bir yan
  kanal saldırısında (Platypus) şifre anahtarı sızdırmak için
  kullanılabilir. ctron onu okumuyor; API de okumayacak.
- **Kural:** güç değerleri en sık 250 ms'de bir güncellenir. ryzen_smu'nun
  çekirdek başına güç tablosu zaten herkese açık (0444), ama daemon onu
  yüksek hızda yayınlayarak bu yan kanalı kolaylaştırmamalı.
- Faz 1'de **yazma metodu yok**: hatalı ya da kötü niyetli bir istemci
  donanımda hiçbir şey değiştiremez.
- Ağ dinleyicisi yok.
- Asıl güvenlik sorusu yazmadadır: fan eğrisini kapatıp PPT'yi yükselten bir
  istemci laptopu ısıtabilir. Bu yüzden Faz 2 ayrı karar (§12).

## 10. Derleme ve paketleme

- `pkg-config libsystemd` (CachyOS: `systemd-libs`, NixOS: `systemd`).
  Yoksa daemon olmadan derlenir ve `ctron daemon` "bu derlemede API yok"
  der, kodu 2 ile çıkar. *(Claude'un kararı: sd-bus'ın olmadığı bir
  sistemde ctron kırılmasın.)*
- Makefile: `install` hedefi D-Bus servis dosyasını ve user unit'i kurar.
  Yollar: `PREFIX=/usr` için `/usr/share/dbus-1/services/` ve
  `/usr/lib/systemd/user/`; kullanıcıya özel varsayılan kurulumda
  (`PREFIX=~/.local`) `~/.local/share/dbus-1/services/` ve
  `~/.local/share/systemd/user/` (systemd `--user` `$PREFIX/lib/…`'yi aramaz).
  Değişkenler `DBUS_SERVICES_DIR`, `SYSTEMD_USER_DIR`. `contrib/PKGBUILD`
  ve `nix/package.nix` aynı değişkenleri kullanır.
- NixOS modülü: `programs.ctron.api.enable` (varsayılan açık) →
  `services.dbus.packages` ve `systemd.packages` içine paket.
- Belgeler: `man/ctron.1` içine `daemon` alt komutu, README'ye kısa API
  bölümü, arayüz referansı `docs/api.md` (XML'den üretilmiş tablo).

## 11. Testler

- **Saf birim testleri** (`tests/test_core.c`): değişim eşiği, sinyal
  toplama, abone aralığı hesabı (en kısa aralık, alt sınır, istemci
  düşünce yeniden hesap).
- **Entegrasyon testi** (`scripts/api_test.sh`, `make apitest`):
  `dbus-run-session -- …` içinde `ctron daemon` başlatır ve şunlara bakar:
  - `busctl --user introspect` çıktısı = `data/…Ctron1.xml`
  - `Status()` = `ctron --status --json` (anahtar kümesi aynı; değerler
    zamanla değiştiği için anahtar ve tür karşılaştırması)
  - abone yokken 10 s içinde daemon'un gönüllü bağlam değişimi
    (`/proc/<pid>/status`) ≈ 0 → "boşta sıfır iş" ölçülür
  - abone olunca ilk `PropertiesChanged` ≤ aralık + 100 ms
  - GPU uyurken `Gpu.Asleep = true` ve nvidia-smi çağrılmadı
- Mevcut `make test`, `make tuitest`, `make comptest` geçmeye devam eder.

## 12. Açık sorular (karar Arcioth ve Kerempkl'da)

1. **AGS arayüzü yalnız gösterecek mi, düğme de olacak mı?** Profil değiştirme,
   fan modu gibi düğmeler yazma ister. daeboard örneği (pil düşük → kırmızı
   klavye) yazma istemez: daeboard klavyeye kendisi yazar, ctron'dan yalnız
   okur. Bu cevap Faz 2'nin kapsamını belirler.
2. **Yazma olacaksa kapsamı ne?**
   - (a) hiç yazma yok;
   - (b) güvenli anahtarlar: `profile`, `epp`, `kbd`, `aura`, `hz`,
     `battery`;
   - (c) her şey: (b) + `ppt`, `cpu-temp`, `fan`, `fan-curve`, `freq`,
     `gpu-clock` (ısı riski olanlar).
   Claude'un önerisi: Faz 1'i yazmasız bitirmek, Faz 2'de (b) ile başlamak.
3. **Arayüz adı:** `io.github.kerempkl.Ctron1` uygun mu?
4. **hw.c'nin grup okuyucularına bölünmesi (§5) — Kerempkl:** TUI ve CLI'nin
   paylaştığı okuma kodunu değiştirir. Bölünmezse daemon iki büyük okuma
   çağrısını sarar ve "yalnız dinlenen grup okunur" hedefi tutmaz (tek bir
   pil abonesi bile nvidia-smi'yi her 2 s çalıştırır). Claude'un önerisi:
   bölmek, eski iki fonksiyonu sarmalayıcı olarak bırakmak.

## 13. İnceleme notu

Belge yazıldıktan sonra yalnız bu belgeyi ve kodu okuyan bağımsız bir
inceleyici (yapay zekâ) "bunu yazacak olsam nerede tahmin etmem gerekir"
diye okudu. Altı soru ve kodla çelişen dokuz yer buldu. Hepsi yukarıya
işlendi; Claude'un verdiği kararlar "Claude'un kararı" diye işaretli. Tek
büyük olanı hw.c'nin bölünmesi (§5); o Kerempkl'ın onayını bekliyor.

## 14. Uygulayana bırakılanlar

- Hangi C dosyasına ne gideceği (`src/daemon.c` önerilir), sd-bus vtable
  yapısı, hata mesajlarının metni.
- §7 tablosundaki eşik değerlerinin ince ayarı (ölçümle).
- `Interfaces` dizisinde arayüz sıralaması (bugünkü `--status` sırası
  önerilir).

## Fazlar

1. **Salt okuma** — bu belge.
2. **Yazma** — §12 kararından sonra ayrı belge.
3. **TUI ve CLI istemci olur** — daemon yoksa doğrudan çalışmaya devam ederek.
4. **AGS arayüzü** — ayrı repo; ctron'a dokunmaz. daeboard da ayrılınca API istemcisi olur.
