# SpatterShot Smooth MVP Overhaul Plan

<!-- plan-depth: full -->

## Amaç

SpatterShot'u "ağır, düşük kaliteli önizlemeli, araç önizlemesiz prototip" seviyesinden; **60-120fps canlı GPU araç önizlemeli**, **Retina keskinliğinde (1:1 fiziksel piksel örneklemeli)**, **non-blocking (asenkron Vision OCR + <5ms artımlı araç işleme + `--release`)**, **uygulama içi ayarlar çekmecesi ve JSON kalıcılığına sahip** akıcı bir 0-Network macOS ekran görüntüsü & otomatik sansür (Auto-Redact) MVP'sine dönüştürmek.

**Başarı metrikleri:**
- **Canlı GPU önizleme:** Tüm 6 araçta (`Redact`, `Arrow`, `Box`, `Step`, `Crop`, `AutoToggle`) sürükleme / hover sırasında anlık GPU önizleme (0 piksel-kopyası, 0 texture upload).
- **Retina görüntü kalitesi:** Ekran ölçeğiyle (`backingScaleFactor`) birebir eşleşen yüksek kaliteli (`CoreGraphics kCGInterpolationHigh` / Lanczos) önizleme dokusu + SDF anti-aliased ok/kutu/rozet rasterizasyonu. Export PNG her zaman %100 tam doğal çözünürlükte ve EXIF/metaverisiz.
- **Akıcılık / gecikme:** Pencere açılışı <50ms (OCR arka planda), artımlı anotasyon komiti <10ms, `apply_blur` O(W*H) (eski O(W*H*R) yerine), `apply_beautify` gölgesi sadece kenar bandında, binary `--release` (`-O3`) ile derlenmiş.
- **Uygulama içi Ayarlar:** Sağdan açılan Settings çekmecesi + `~/.config/spattershot/settings.json` kalıcılığı.

## Envanter

Canlı repo: `/Users/ahmet/Downloads/projects/spattershot` (Blood workspace, 3 paket: `spattershot.core`, `spattershot.macos`, `spattershot.app`).

| Katman | Dosya | Mevcut Durum & Tespit Edilen Kök Nedenler |
|---|---|---|
| `core` | `core/core.blood` (140 satır) | `PxRect`, `RgbaColor`, `RedactStyle`, `SecretKind`. Eksik: `SecretFilter`, renk paleti yardımcıları. |
| `core` | `core/secret_detect.blood` (395 satır) | Saf Blood gizli veri tespiti (API key, JWT, email, IPv4, Luhn kart, URL userinfo, env token). Sağlam, kategori filtresi yok. |
| `core` | `core/ocr_match.blood` (148 satır) | Vision OCR JSON -> `RedactSuggestion`. Eksik: kategori filtresi (`SecretFilter`) ve ham `Vec<OcrLine>` önbelleği. |
| `core` | `core/document.blood` (172 satır) | `Document`, `Annotation`, `BeautifyConfig`, undo/redo. Eksik: `ocr_lines` önbelleği, `clear_annotations`, `can_redo`, ayar parametreleri (`blur_radius`, `pixelate_block`), artımlı önbellek desteği. |
| `core` | `core/raster.blood` (463 satır) | **Darboğaz #1:** `apply_blur` O(W*H*R) iç içe döngü. **Darboğaz #2:** `apply_beautify` gölge döngüsü içteki opak 6M pikseli de `sqrt()` ile hesaplıyor. **Kalite #1:** `draw_arrow` çember damgalı tırtıklı, `draw_rect_outline` keskin köşeli/aliased, `draw_step_badge` 3x5 piksel-art ve sabit boyutlu (Retina'da minik). |
| `core` | `core/settings.blood` *(YENİ)* | `AppSettings` (`@derive(std.Json)`), varsayılanlar, clamp/doğrulama, JSON serialize/deserialize. |
| `macos` | `macos/macos_bridge.h/.m` (316 satır) | **Darboğaz #3:** `spatter_ocr_rgba` main thread'i 0.5-2sn blokluyor. Eksik: asenkron OCR + pipe fd, native `ImageIO` hızlı PNG/TIFF decode, `CoreGraphics` `kCGInterpolationHigh` Retina-matched resampler. |
| `macos` | `macos/bridge.blood` (85 satır) | `spattershot.macos.Sys` FFI sarmalayıcısı. 0-Network garantisi korunacak (`Vision`, `AppKit`, `CoreGraphics`, `ImageIO`, `Foundation`). |
| `app` | `app/editor_state.blood` (139 satır) | `Tool`, `Msg`, `FitBox`, `DragPreview`, `UiState`. Eksik: zoom/pan, hover koordinatı & hovered auto-box, renk/kalınlık durumu, settings drawer durumu, OCR tarama bayrağı, `can_redo`. |
| `app` | `app/editor_view.blood` (175 satır) | **Önizleme kök nedeni #2:** `paint_drag_overlay` sadece ince düz çizgi/çerçeve (ok ucu, yarı-saydam sansür dolgu, crop karartma maskesi, step hover hayaleti, auto-box hover vurgusu yok). Ayarlar UI, renk seçici, kalınlık, zoom, Redo yok. |
| `app` | `app/main.blood` (579 satır) | **Önizleme kök nedeni #1:** `handle_canvas_pointer` `ui_state.drag`'ı `App.on` dışında değiştiriyor ama `scene.invalidate()` ÇAĞIRMIYOR; `.Tick` `.Rebuild` tetiklemediği için sürüklerken `draw_editor` hiç çalışmıyor! **Kalite #2:** `upload_external` (`pkg/ui/mac/metal_mac.m:2029`) `mipmapped:NO` + tek bilinear tap (`shaders.metal.inc:969`), 3024x1964 Retina dokusu 992pt alana mipmapsız küçültülünce yazılar bulanık/titreşimli görünüyor. **Darboğaz #4:** `--dev` (-O0) derleme, her aksiyonda 24MB tam yeniden çizim + GPU upload, `Scene` kapasitesi 128 (Settings drawer için yetersiz). |
| `tests` | `core/core_tests.blood`, `app/editor_tests.blood`, `macos/bridge_tests.blood` | 6 test mevcut; yeni özellikler için kapsamlı birim + performans regresyon testleri eklenecek. |

## Kapsam

| Boyut | Durum | Detay |
|---|---|---|
| Canlı GPU araç önizlemeleri (6 araç) | **Kapsamda** | `scene.invalidate()` düzeltmesi + `v.canvas` ile: Redact (dolgu + kesikli çerçeve + stil göstergesi), Arrow (gövde + dolgulu üçgen ok ucu + kontrast halo), Box (köşe tutamaklı çerçeve + halo), Step (tıklamadan önce imleç altında numara rozeti hayaleti), Crop (dış karartma maskesi + 3x3 ızgara + köşe L-çizgileri), AutoToggle (hover kutusu vurgusu + maskelenmiş önizleme), hassas hedef retikülü. |
| Görüntü kalitesi (Retina + SDF) | **Kapsamda** | `sh.window_display().scale` ile 1:1 fiziksel piksel boyutuna `CoreGraphics kCGInterpolationHigh` (sRGB) ile yüksek kaliteli önizleme dokusu üretimi; SDF anti-aliased ok/yuvarlatılmış kutu/çözünürlük ölçekli adım rozeti; Fit / 100% / + / - zoom ve kaydırma (pan). |
| Performans & akıcılık | **Kapsamda** | `--release` derleme, asenkron Apple Vision OCR (job generation + wake pipe fd, pencere <50ms açılır), hızlı `ImageIO` PNG decode, O(W*H) sliding-window 3-geçişli bulanıklaştırma, kenar-bandı optimize beautify gölgesi, artımlı anotasyon tamponu (`cached_canvas`), resize debounce, olay birleştirme (event batching). |
| Uygulama içi Ayarlar + Kalıcılık | **Kapsamda** | Sağdan açılan `ui.kit.drawer` Settings paneli: Redact varsayılan stil / blur yarıçapı / pixelate blok boyutu, Auto-Redact aç/kapa, OCR Fast/Accurate, 7 gizli veri kategori filtresi (canlı yeniden filtreleme), varsayılan renk & kalınlık, Frame tema/boşluk/köşe/gölge, Retina yüksek kalite önizleme, Kopyaladıktan sonra gizle, Kaydetme klasörü presetleri (`Desktop`/`Downloads`/`Pictures`), Varsayılanlara Sıfırla. `~/.config/spattershot/settings.json` atomik kayıt. |
| Güvenlik & 0-Network garantisi | **Kapsamda** | `spattershot.app` `caps` listesinde `.Net` asla eklenmez; `macos` yalnızca yerel framework'ler (`Vision`, `AppKit`, `CoreGraphics`, `ImageIO`, `Foundation`); export PNG sıfır EXIF/tEXt/iTXt/zTXt chunk; ham gizli metin log/UI'da maskeli kalır; temp `/tmp/spattershot_cap_*.png` yakalama sonrası hemen silinir; ayar dosyası path traversal'a kapalı sabit dizin/presetler kullanır. |
| Klavye kısayolları & Ergonomi | **Kapsamda** | Escape öncelik zinciri (1. aktif sürüklemeyi iptal et -> 2. ayar çekmecesini kapat -> 3. zoom'u Fit'e sıfırla -> 4. pencereyi gizle). `Cmd+,` ayarları aç/kapa, `Cmd+=`/`Cmd+-`/`Cmd+0`/`Cmd+1` zoom, `Cmd+Z`/`Cmd+Shift+Z` undo/redo, `1-6` veya harf kısayolları. |
| Çoklu ekran / DPI değişimi | **Kapsamda** | `sh.window_display()` üzerinden aktif ekran `scale` takibi; resize/ekran değişiminde fiziksel boyut yeniden hesaplanır. |
| Kanvas metin yazma aracı / serbest çizim / bulut paylaşım / video kayıt | **Kapsam dışı** | MVP'yi şişirmemek için bilinçli dışarıda bırakıldı (bkz. Kapsam dışı). |

## Riskler

1. **`ui.canvas` primitif sınırları (`CTX_STROKES = 256`, `CTX_TRIS = 128`):**
   - *Risk:* Karmaşık önizleme veya çok sayıda auto-box çizimi sınırı aşarsa sessizce kırpılır (`dropped > 0`).
   - *Önlem:* Overlay çizimi en fazla ~25-40 stroke ve ~12 triangle kullanacak şekilde tasarlanır (Crop scrim = 8 tri, Redact dolgu = 2 tri, Arrow ucu = 1 tri, auto-boxlar en fazla ilk 40 kutu). Birim testiyle sınır altında kalındığı doğrulanır.
2. **Asenkron OCR yarış durumu & bellek yaşam döngüsü (ObjC/C <-> Blood FFI):**
   - *Risk:* Kullanıcı OCR bitmeden yeni ekran görüntüsü alırsa eski OCR sonucu yeni belgeye uygulanabilir veya arabellek erken serbest bırakılabilir.
   - *Önlem:* `spatter_ocr_start` RGBA verisini kendi `NSData` kopyasına alır, monotonik `uint64_t job_id` döndürür ve `os_unfair_lock` altında yalnızca en son `job_id`'nin sonucunu saklar. Blood tarafı gelen `job_id == active_ocr_job` eşleşmesini doğrular; eski işler sessizce atılır.
3. **`CoreGraphics` premultiplied alpha vs straight RGBA8:**
   - *Risk:* `CGContext` yalnızca `kCGImageAlphaPremultipliedLast` destekler; yarı-saydam PNG'ler yanlış renk kararması yaşayabilir.
   - *Önlem:* `spatter_decode_image_rgba` ve `spatter_resample_rgba` çıkışında `a < 255 && a > 0` pikselleri unpremultiply eder (opak ekran görüntülerinde `a == 255` fast-path ile 0 ekstra maliyet). `macos/bridge_tests.blood` içinde opak + şeffaf piksel doğruluğu test edilir.
4. **Artımlı anotasyon önbelleği (`cached_canvas`) senkronizasyon sapması:**
   - *Risk:* Crop veya Beautify açıkken ya da Auto-Redact/Undo değiştiğinde önbelleğin bayatlaması.
   - *Önlem:* Artımlı damgalama (`stamp_annotation`) yalnızca `doc.crop is .None && !doc.beautify.enabled` ve önbellek boyutları `(doc.base.w, doc.base.h)` eşleştiğinde çalışır; diğer tüm durumlarda (`Undo`, `Redo`, `ToggleAuto`, `CycleRedactStyle`, `Crop`, `Beautify`, `Settings` blur/pixelate/filter değişimi) önbellek temizlenip tam `render_document` çalıştırılır.
5. **Zoom + Pan koordinat eşlemesi (`screen_to_image` / `image_to_screen`):**
   - *Risk:* Zoom veya crop aktifken sürüklenen kutu/ok ile kaydedilen koordinatların kayması.
   - *Önlem:* Tek kaynaklı saf fonksiyonlar (`compute_view_transform`, `screen_to_image`, `image_to_screen`) `editor_state.blood` içinde yazılır ve Fit/Zoomed/Cropped/Beautified tüm kombinasyonlar `editor_tests.blood` içinde yuvarlama toleransı `<= 1px` olacak şekilde test edilir.
6. **Büyük `Scene` düğüm sayısı:**
   - *Risk:* Settings drawer açılınca 128 düğüm limiti aşılabilir.
   - *Önlem:* `ui.Scene.open<Msg>(512, ...)` kullanılır; `ui.kit.drawer` kapalıyken 0 düğüm üretir.
7. **macOS `screencapture` & izinler:**
   - *Risk:* Kullanıcı ESC ile `screencapture`'ı iptal ettiğinde geçici dosya oluşmaz; eski kod bunu temiz yönetiyor, korunmalı.

## Kapsam dışı

- Metin (Text) ve Serbest Çizim (Freehand) araçları (sonraki faz).
- Seçili mevcut anotasyonu sonradan sürükleyerek taşıma/yeniden boyutlandırma (MVP'de Undo/Redo + Clear yeterli).
- Video/GIF ekran kaydı, kayan ekran görüntüsü (scrolling capture).
- Ağ/bulut yükleme, otomatik güncelleme, telemetri (0-Network ilkesine aykırı).
- `pkg/ui` (Blood std/engine) çekirdek kaynak kodunu değiştirmek (tüm iyileştirmeler `spattershot` repo'su içinde kalır).

## Görevler

### Faz 1: macOS Köprüsü Hızlandırma & Retina Kalitesi (`spattershot.macos`)
1. `macos/package.blood`, `macos/macos_bridge.h`, `macos/macos_bridge.m`, `macos/bridge.blood`:
   - Tüm yeni C FFI sembollerini `macos/package.blood` `ffi.symbols` listesine kaydet.
   - `spatter_decode_begin(bytes, len)` / `spatter_decode_w()` / `spatter_decode_h()` / `spatter_decode_copy(mut out)` / `spatter_decode_free()`: `clipboard_read_png` aşamalı kopya kalıbıyla `CGImageSourceCreateWithData` -> `kCGColorSpaceSRGB` + `kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big`, çıkışta `0 < a < 255` için straight-alpha unpremultiply (opak ekran görüntülerinde fast-path).
   - `spatter_resample_rgba(src, src_len, src_w, src_h, crop_x, crop_y, crop_w, crop_h, mut dst, dst_len, dst_w, dst_h)`: Kaynak `CGImage` (`kCGImageAlphaLast | kCGBitmapByteOrder32Big`) -> görünür alt-dikdörtgen (`crop_*`) kırpma -> `kCGColorSpaceSRGB` hedef `CGContext` (`kCGInterpolationHigh`) -> straight-alpha unpremultiply. Hem Fit Retina küçültmesini hem de 100%/150%/200% zoom + 2D pan'ı tek hızlı çağrıda birleştirir (hedef doku her zaman `<= 16384` ve `<= viewport_px`).
   - Asenkron Apple Vision OCR: `spatter_ocr_init_fd()`, `spatter_ocr_start(rgba, len, w, h, accurate) -> u64`, `spatter_ocr_poll_result_job() -> u64`, `spatter_ocr_take_result() -> Option<CStr>`, `spatter_ocr_destroy()`. `os_unfair_lock` altında `g_ocr_pipe[1]`, `g_ocr_destroyed`, `g_latest_job_id`, `g_pending_json` korunur; `poll_result_job` pipe'ı `EAGAIN`'e kadar boşaltır; `take_result` pointer sahipliğini atomik devreder (`g_pending_json = NULL`); kapatmada önce `ocr_wake.close()` (ve `tray_wake.close()`), sonra `destroy()` çalışır. `EV_TRAY_WAKE` için de pipe `EAGAIN`'e kadar boşaltılıp sonra `rearm()` yapılır.
   - `macos/bridge_tests.blood`: decode (opak + yarı-saydam PNG), subrect resample (boyut + renk + alfa), ve async OCR yaşam döngüsü/iptal testleri.

### Faz 2: Core Ayarlar, O(W*H) Rasterizer & SDF Anti-Aliased Araçlar (`spattershot.core`)
2. `core/core.blood` & `core/settings.blood` *(YENİ)*:
   - `RedactStyle`, `BeautifyPreset`, `SaveDirPreset`, `SecretFilter` üzerinde `@derive(std.Json, ...)` eklenir.
   - `AppSettings` (`@derive(std.Json, Eq, Show)`) ve ileriye uyumlu `AppSettingsWire` (`@std.Json(default: true)` `Option<T>` alanları; eksik anahtarlar `AppSettings.defaults()` ile birleştirilir, ardından `.sanitized()` ile sınırlandırılır).
   - 6 yüksek kontrastlı anotasyon rengi paleti ve `SecretFilter` yardımcıları.
3. `core/ocr_match.blood` & `core/document.blood`:
   - `detect_redactions_from_lines_filtered(lines, img_w, img_h, filter)`.
   - `Document`: `ocr_lines: Vec<OcrLine>`, `blur_radius: u32`, `pixelate_block: u32`, `render_gen: u64` (tüm append-dışı mutasyonlarda — `OpenImage`, `set_suggestions`, `apply_filter`, `Undo`, `Redo`, `ClearAnnotations`, `ToggleAuto`, `CycleRedactStyle`, `Crop`, `Beautify`, `apply_settings` — artar), `can_redo()`, `clear_annotations()`.
4. `core/raster.blood`:
   - `apply_blur`: O(W*H) kayan pencereli (running-sum) 3-geçişli separable Gaussian yaklaşımı.
   - `apply_beautify`: Yalnızca dış kenar bandında gölge hesabı (opak iç dikdörtgen atlanır) + SDF anti-aliased yuvarlatılmış köşeler + hızlı gradyan.
   - `draw_arrow`: SDF anti-aliased gövde + pürüzsüz dolgulu üçgen ok ucu + ince koyu kontrast kenarlığı.
   - `draw_rect_outline`: SDF anti-aliased yuvarlatılmış köşeli kutu çerçevesi.
   - `draw_step_badge`: Çözünürlüğe ölçeklenen yarıçap, yumuşak gölge, SDF anti-aliased beyaz halka + dolgulu daire + net 5x7 kalın rakam glifleri (1..99).
   - `render_base_redacted` + `stamp_annotation` + `render_document`: artımlı anotasyon damgalaması (sadece `crop is .None && !beautify.enabled` ve `render_gen` eşleşirken).
   - `core/core_tests.blood`: O(W*H) blur doğruluğu, kısmi/eski JSON dahil `AppSettings` round-trip & sanitize, kategori filtresi, SDF arrow/badge, `stamp_annotation` == tam `render_document` denkliği, 1920x1080 performans/doğruluk testi.

### Faz 3: Canlı GPU Önizlemeler, Zoom/Pan, Akıcı Döngü & Ayarlar UI (`spattershot.app`)
5. `app/editor_state.blood`:
   - `Msg` (`@derive(Copy, Eq, Show)` — `Copy` Blood'da `std.Clone` sınırını sağlar; non-`Copy` alan eklenmez).
   - `ZoomMode` (`Fit`, `Pct(u32)` -> 50/100/150/200) + `pan_x`, `pan_y` + tek kaynaklı `ViewTransform`:
     - Görünür kaynak alt-dikdörtgeni `(src_x, src_y, src_w, src_h)` ve ekranda yerleşen boyut `disp_w <= stage_w, disp_h <= stage_h`.
     - Açık `base <-> rendered` dönüşümü (`pad = beautify.padding`, `crop_ox/oy = crop.x/y ?? 0`; beautify padding dışındaki tıklamalar reddedilir; `auto_boxes_screen` `base -> rendered -> screen` olarak crop ile kesiştirilip izdüşürülür).
   - `HoverState`, `UiState` (`settings`, `settings_open`, `ocr_scanning`, `can_redo`, `active_color_idx`, `stroke_width`, `next_step`, `auto_boxes_screen`).
6. `app/editor_view.blood`:
   - Kök düzen: `v.stack("root", ui.Box.fill())` -> çocuk 1: `v.col("main", ui.Box { w: .Fill, h: .Fill, style: root_bg })`, çocuk 2: `ui.kit.drawer("settings_drawer", ...)` (içeriği `v.scroll("settings_scroll", ...)` ile kaydırılabilir).
   - İki kompakt üst çubuk (`min_w_pt: 760.0` içinde taşma sıfır):
     - **Birincil çubuk (`<= 720pt`):** `Cap`, `Clip`, 6 araç (`Auto`, `Redact`, `Arrow`, `Box`, `Step`, `Crop`), `Undo`, `Redo`, `Settings`, `Copy`, `Save`.
     - **Bağlamsal alt çubuk (`~34pt`):** 6 renk noktası, kalınlık (`S`/`M`/`L`), Redact stili (`Solid`/`Pix`/`Blur`), `Auto (a/b)`, `Frame` (+ `Theme`), Zoom (`-`, `Fit`/`100%`, `+`), `Clear`.
   - `stage_bg` üzerinde `clip_children: true`, `canvas_img` + `drag_overlay` her zaman `<= stage` boyutunda.
   - `paint_canvas_overlay`: 6 aracın tamamında canlı GPU önizleme + auto-box GPU çerçeveleri + hassas retikül (`CTX_STROKES=256`, `CTX_TRIS=128` bütçesi altında).
   - Kısayollar: kök Escape -> `.HandleEscape`, `drawer` `dismiss_on_escape: true` -> `.CloseSettings`; `c` kısayolu crop varken `.ResetCrop` yoksa `.SelectTool(.Crop)`.
7. `app/main.blood`:
   - `img_key`: `ui.key("root").child("main").child("stage").child("frame").child("canvas_img")`.
   - `scene.invalidate()` her harici durum mutasyonunda; `Scene` kapasitesi `512`.
   - `ui_state.settings_open` true iken `handle_canvas_pointer` ve kanvas `EV_SCROLL` anında kısa devre yapar (drawer açılırken `ui_state.drag = DragPreview {}`).
   - `EV_DOWN`/`EV_UP` düğme filtresi: `let btn = (ev.mods & ui.engine.BUTTON_MASK) >> ui.engine.BUTTON_SHIFT` (`0`=sol araç, `2`=orta tuş pan, `1`=sağ yoksay). Hover `EV_MOVE` (sürükleme/pan yokken) hover'ı günceller + `scene.invalidate()`, ancak `false` döner ki `scene.input_with` toolbar hover'larını güncelleyebilsin.
   - `sh.set_cursor`: hoverable auto-box üstünde `.Pointer`, diğer yerlerde `.Default`.
   - `run_screencapture`: tüm çıkış yollarında `tmp_path` koşulsuz silinir.
   - Atomik ayar kaydı: `std.sys.Fs.create_dir_mode(dir, 448u32)` + `settings.json.tmp` yaz + `std.sys.Fs.rename`.
   - `RenderCache` (`doc.render_gen` eşleşmesi + viewport-cropped Retina `spatter_resample_rgba` upload).
   - `app/editor_tests.blood`: Fit/Zoom/Pan/Crop/Beautify koordinat dönüşüm testleri, `760x520` toolbar taşma/yerleşim testi, overlay primitif bütçe testi, Escape öncelik testi.

### Faz 4: `--release` Derleme, Test & Performans Doğrulama
8. `blood test` (`core`, `macos`, `app`) + `blood build --release`.
9. 2880x1800 / 3024x1964 sentetik Retina benchmark (decode, blur+beautify full render, artımlı stamp, subrect resample, clean PNG export).
10. CLI/headless smoke + `otool -L` 0-Network kontrolü.

## Yayına alma

- Derleme komutu: `cd /Users/ahmet/Downloads/projects/spattershot/app && /Users/ahmet/.local/blood/blood build --release -o spattershot` (ayrıca geriye dönük alışkanlık için `./app/app` çıktısını da güncel tut).
- Geri alma: Tüm değişiklikler `spattershot` git çalışma alanında izlenir (gerekirse faz bazlı temiz yapı).
- Mevcut kullanıcı verisi yok (yeni `~/.config/spattershot/settings.json` ilk çalıştırmada otomatik oluşturulur, bozuksa varsayılana düşer).

## Eleştiri

`plan-critic` Tur 1 (7 BLOCKER, 3 WARNING) bulgularının tamamı plana işlendi:
1. **[BLOCKER çözüldü] Drawer pointer/scroll sızıntısı & buton maskesi:** `settings_open` true iken `handle_canvas_pointer` ve kanvas `EV_SCROLL` kısa devre yapar; düğmeler `ui.engine.BUTTON_MASK`/`BUTTON_SHIFT` ile ayrılır; hover `EV_MOVE` `false` döndürerek toolbar hover'ını korur.
2. **[BLOCKER çözüldü] `v.col("root")` drawer kırılması & dikey taşma:** Kök `v.stack("root")` + `v.col("main")` + kardeş `ui.kit.drawer` olarak düzenlendi; drawer gövdesi `v.scroll` ile sarıldı; `img_key` güncellendi.
3. **[BLOCKER çözüldü] Zoom > Fit & 2D pan taşma/16384px doku sınırı:** `stage_bg` `clip_children: true`; `spatter_resample_rgba` görünür alt-dikdörtgeni (`src_x/y/w/h`) doğrudan fiziksel viewport boyutuna (`<= 16384`) örnekler.
4. **[BLOCKER çözüldü] Crop + Beautify koordinat kayması:** `ViewTransform` içine açık `base <-> rendered` ofset dönüşümü (beautify padding reddi + crop kesişimi) ve `c` kısayol tutarlılığı eklendi.
5. **[BLOCKER çözüldü] `760pt` toolbar taşması:** İki kompakt satıra (birincil `<= 720pt` + bağlamsal alt çubuk `~34pt`) bölündü ve `760x520` yerleşim testi eklendi.
6. **[BLOCKER çözüldü] FFI allowlist, pipe-drain/shutdown yarışı, alpha ABI:** Tüm semboller `macos/package.blood`'a eklendi; `os_unfair_lock`, `EAGAIN` boşaltma (tray + OCR), `wake.close()`-önce kapatma, aşamalı decode ve straight-alpha unpremultiply tanımlandı.
7. **[BLOCKER çözüldü] `@derive(std.Json)` eksikleri & varsayılan düşüşü:** Enumlara `std.Json` eklendi; ileriye uyumlu `AppSettingsWire` (`Option<T>` + `@std.Json(default: true)`) + atomik `create_dir_mode`/`rename` kaydı eklendi.
8. **[WARNING çözüldü]:** Escape önceliği `.HandleEscape` + drawer `dismiss_on_escape`, `PointerCursor` yalnız `.Pointer`/`.Default`, `run_screencapture` koşulsuz temp silme, `Document.render_gen` ile tam önbellek geçersizleştirme.

## Açık sorular

Yok — kullanıcı otonom çalışma ve MVP tamamlama talimatı verdi; tüm tasarım kararları güvenli varsayılanlarla netleştirildi.
