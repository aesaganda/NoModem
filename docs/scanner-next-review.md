# cell_scan: eleştirel inceleme, tasarım ve uygulama raporu

Bu rapor `scanner-next` dalında yalnızca **alıcı** hücre tarayıcısını (`apps/cell_scan`) daha iyi hale getirmek için
yapılan incelemeyi, önerileri, uygulananları ve bilinçli olarak ertelenenleri özetler.

## 1. Kapsam ve güvenlik sınırı

- `AGENTS.md` gereği verici firmware'ler (phone/cell uygulamaları) ve bunların TX yolları bu çalışmada
  **değiştirilmedi, derlenmedi, flaşlanmadı**. Hiçbir yayın/telemetri ayarına dokunulmadı.
- İşler tamamen `apps/cell_scan` (alıcı tarayıcı), `docs/schema`, `scripts` ve dokümantasyon/test altyapısındadır.
  `cell_scan` derlemesi `no_tx.cmake` ile verici kod bağlanmadığını zaten denetler.
- Donanım gerektiren tarama algoritması/radyo değişiklikleri yerine **host'ta doğrulanabilen** raporlama, gizlilik,
  şema ve araç iyileştirmeleri seçildi.

## 2. Yöntem

Mevcut kod (scan.c, scan.h, nr_scan.c, nr_sib1_rx.c/h, scan_report.c/h, sib1.c, app_main.c), testler, JSON şemaları,
dokümanlar ve CI okundu; host testleri (`apps/cell_scan/tests/run.sh`) çalıştırıldı; firmware derlendi; rapor
çıktıları JSON ayrıştırıcı ve şema doğrulayıcıdan geçirildi. Bulgular "önce kır (refute), sonra tasarla, sonra
uygula" sırasıyla ele alındı.

## 3. Bulgular (refute)

### Yüksek / kritik

1. **5G raporu iki ayrı kopya halinde yaşıyordu.** `nr_scan.c` içindeki `print()` tablo/JSON'u elle basıyor, aynı anda
   `scan_report.c`'teki `nr_report_*` ailesi eski kalmış ve "SIB1/operatör henüz yayınlanmıyor" TODO'sunu taşıyordu.
   Bu durumda host testleri eski biçimi, cihaz ise yeni biçimi üretiyordu. Ayrıca `nr_scan.c` JSON içine operatör adını
   `%s` ile doğrudan koyuyordu (özel karakter kaçışı yok).
   **Durum: giderildi.** Tek doğruluk kaynağı `scan_report.c`; `nr_scan.c` artık yalnızca `nr_report_cells()` çağırıyor.
   Operatör adı `json_string()` ile, CSV alanları RFC-4180 kaçışıyla yazılıyor.
2. **`scan summary` gerçek olmayan sayaçlar üretiyordu.** `app_main.c` yalnızca `cells` ve kristal alanlarını
   dolduruyor, `points/skipped/unreachable/uncaptured/seconds` sıfır kalıyordu; üstelik hiç tarama yokken de anlamlı
   bir özet basılıyordu. `scan_run()` sayaçları yerel değişkendeydi ve dışarı verilmiyordu.
   **Durum: giderildi.** `scan_run()` sonuçları `struct scan_stats` olarak saklıyor (`scan_last_stats()`), `scan summary`
   bunları kullanıyor; tarama yoksa `scan summary: no scan yet` yazıyor.
3. **Gizlilik pratikte kullanıcının dikkatine bırakılmıştı.** `scan json`/`scan jsonl` tam PLMN, TAC, hücre kimliği
   ve operatör adını içerir; issue şablonu "elle silin" diyordu. Bu, kazara ifşaya açık bir akış.
   **Durum: giderildi.** Cihazda `scan share [json|jsonl]` ve `nr share [json|jsonl]` gizlilik çıkarımlı çıktı
   üretiyor (`"redacted":true`, hassas alanlar hiç yazılmıyor — sıfırlanmıyor). PC tarafında
   `scripts/scan_report.py redact` aynı işi kayıtlı loglar için yapıyor. Issue şablonu ve README/güvenlik notları
   güncellendi.
4. **Şema gerçek çıktıyı tanımlamıyordu ve hiçbir yerde doğrulanmıyordu.** `docs/schema/nr-scan-v2.json` SIB1
   alanlarını "yok" sayıyordu; `scan-v2.json` redaksiyon kurallarını bilmiyordu; testler şemayı çalıştırmıyordu.
   **Durum: giderildi.** İki şema gerçek sözleşmeye göre yenilendi; bağımlılıksız doğrulayıcı
   `scripts/validate_scan_schema.py` eklendi; `apps/cell_scan/tests/run.sh` ve CI artık üretilen fixture'ları
   (normal + redakte) şemaya karşı doğruluyor.

### Orta

5. **Başlatma başarısız olunca rapor komutları da kapanıyordu.** `needs_radio()` denetimi rapor komutlarından önce
   çalışıyordu; oysa `scan json/csv/summary/share` radyoya ihtiyaç duymaz. Rapor yolu başlatma denetiminin önüne
   alındı (`app_main.c`).
6. **5G için makine-okunur komut yoktu.** Yalnızca ekrana karışık tablo + `JSON` satırı basılıyordu; `scan` için olan
   `jsonl`/`csv`/`summary` karşılıkları NR'de yoktu. `nr json`, `nr jsonl`, `nr csv` eklendi (mevcut `nr` çıktısı
   geriye uyumlu kaldı).
7. **NR CSV'si SIB1/operatör bilgisini taşımıyordu**, JSON ile tutarsızdı. `sib1_state, sib1_bytes, plmn, tac, nci,
   operator, operator_reserved, reserved_other` sütunları eklendi. (CSV sütun sırası değişti; bu bir araç
   sözleşmesi kırılmasıdır, dosya `v2` şeması kapsamında değildir; `docs/scan-report.md` not düşer.)
8. **Rapor API'si seçenek taşıyamıyordu.** Her yeni davranış için ayrı parametre eklemek yerine
   `struct scan_report_opts { bool redact; }` eklendi (NULL = varsayılan). Redaksiyon tablo ve JSON'da tutarlı
   uygulanıyor; CSV bilinçli olarak redakte edilmiyor (kayıt amaçlı tam veri).
9. **Host tarafında log analizi yoktu.** Kayıtlı çıktıları özetlemek, filtrelemek, iki taramayı kıyaslamak veya
   paylaşmadan önce temizlemek için `scripts/scan_report.py` eklendi (stdlib, Python 3.8+, board gerektirmez).
10. **Test/CI boşlukları.** Host testleri yalnızca eski NR biçimini sınıyordu; yeni Python araçlarının testi ve CI
    adımı yoktu. `report_test.c` SIB1 durumları (ok/unsupported/not_read/not-tried), redaksiyon, NaN/Inf ve CSV
    sütunları için genişletildi; `scripts/tests/` altında 31 + 132 test eklendi ve CI'ya bağlandı.

### Düşük / kayda değer

11. **`tdd_special` alanı `tdd_ssp` ile aynı değeri taşıyor.** Geriye uyumluluk için kaldırılmadı; şemada ve
    dokümanda açıkça belgelendi. Gelecekteki bir v3'te tek alana indirilebilir.
12. **`scan summary` şemasındaki `stages` alanları hiç doldurulmuyor** (`has_stages=false`). Şema ileriye dönük
    uyumluluk için duruyor; "ölçülmedi" olarak belgelendi. Aşama süresi ölçümü gözlemlenebilirlik için iyi bir
    sonraki adım.
13. **`plmn_names.c` tablosu bir "ipucu"dur**, resmi/otomatik güncellenen bir kayıt değildir; yeni operatörlerde boş
    dönebilir. Çıktıda PLMN her zaman operatör adının yanında yazılır; bu tasarım korundu.
14. **Gizlilik redaksiyonu anonimleştirme değildir.** Frekans, PCI, zamanlama ve sinyal seviyeleri konumu hâlâ
    betimler. Doküman ve CLI bunu açıkça söyler; kullanıcıyı yanlış güvenceye sokmamak için abartılı "anonim" ifadesi
    kullanılmadı.
15. **Tablo biçimleri geriye uyumlu tutuldu** (`scan` tablosu + `JSON ` önekli satırlar). Yeni komutlar opt-in; mevcut
    ayrıştırıcıları kırmamak için `scan` ve `nr` çıktılarının biçimi değiştirilmedi.

## 4. Tasarım kararları

- **Tek rapor katmanı:** LTE ve NR için tablo, JSONL, CSV ve özet aynı dosyada (`scan_report.c`), saf C, ESP-IDF
  bağımsız, host testlerine uygun. `nr_scan.c` sadece arama/çözme yapar ve sonucu bu katmana devreder.
- **`sib1` paralel dizisi:** `nr_report_*` fonksiyonları `nr_found` dizisiyle eşleşen `nr_sib1_result` dizisini
  ayrı parametre olarak alır; `NULL` "denenmedi" anlamına gelir. `struct nr_cell` doğrudan değiştirilmedi (paylaşılan
  radyo kodu ve `nr_phone` etkilenmesin diye).
- **Redaksiyon "alandır" değil "alan yoktur":** hassas alanlar JSON'dan tamamen çıkarılır; okuyucu "0" ile "bilinmiyor"
  arasında yanılmaz. `redacted:true` açık işaret olarak eklenir.
- **Sayaçlar taranın kaynağında tutulur:** `scan_run()` içindeki gerçek sayaçlar `g_last_stats`'e yazılır; `app_main`
  bunları özet raporuna taşır. Ek kopya durum makinesi yoktur.
- **Şema doğrulaması bağımlılıksız:** üçüncü taraf `jsonschema` yerine kullanılan alt kümeyi destekleyen ve
  **desteklenmeyen anahtar kelimede yüksek sesle hata veren** bir doğrulayıcı tercih edildi; böylece şema-araç
  kayması sessiz kalamaz.
- **Host aracı tek dosyada, stdlib:** saha/CI makinelerinde kurulum gerektirmez; `summary`, `cells`, `compare`,
  `redact` alt komutları ve `--redact` bayrağı aynı gizlilik kurallarını paylaşır.
- **Geriye uyumluluk:** mevcut `scan`/`nr` konsol çıktısı ve `JSON ` öneki korunur; yeni yetenekler ayrı komut ve
  bayraklarla gelir.

## 5. Uygulanan değişiklikler

| Alan | Dosyalar | Özet |
|---|---|---|
| Çekirdek raporlama | `apps/cell_scan/main/scan_report.c`, `scan_report.h` | NR tablo/JSON/CSV'nin `scan_report.c`'e taşınması; SIB1 durumları ve operatör; JSON/CSV kaçışı; `struct scan_report_opts` ve redaksiyon |
| 5G taraması | `apps/cell_scan/main/nr_scan.c`, `nr_sib1_rx.h`, `scan.h` | Tekrarlanan yazıcının kaldırılması; `nr_scan_sib1_all()`; `nr_report_cells()` çağrısı |
| LTE sayaçları | `apps/cell_scan/main/scan.c`, `scan.h`, `app_main.c` | `struct scan_stats` + `scan_last_stats()`; gerçek `scan summary`; `scan share`, `nr share`, `nr json/jsonl/csv`; rapor komutlarının radyo başlatma hatasından bağımsız çalışması |
| Testler | `apps/cell_scan/tests/report_test.c`, `run.sh`, `scripts/tests/*` | SIB1 durumları, redaksiyon, CSV; şema doğrulama; 31 Python aracı + 132 doğrulayıcı testi |
| Şemalar | `docs/schema/scan-v2.json`, `nr-scan-v2.json` | Gerçek çıktı sözleşmesi, SIB1/operatör alanları, redaksiyon koşulları, stale TODO'ların kaldırılması |
| Host araçları | `scripts/validate_scan_schema.py`, `scripts/scan_report.py` | Bağımlılıksız şema doğrulayıcı; özet/filtre/kıyaslama/redaksiyon CLI'si |
| Doküman ve süreç | `docs/scan-report.md`, `docs/getting-started.md`, `docs/roadmap.md`, `README.md`, `.github/ISSUE_TEMPLATE/scan-report.yml`, `.github/workflows/ci.yml` | Yeni komutlar, gizlilik akışı, araç kılavuzu, issue şablonu ve CI adımları |

## 6. Doğrulama

- `apps/cell_scan/tests/run.sh`: tüm host testleri geçti; üretilen LTE/NR/summary fixture'ları (14 kayıt) ve
  redakte fixture'ları (13 kayıt) şema doğrulayıcıdan geçti.
- `SAN=1 apps/cell_scan/tests/run.sh`: ASan/UBSan ile geçti (bilinen yapılandırma).
- `python3 scripts/tests/test_validate_scan_schema.py`: 132 test geçti (1 atlandı).
- `python3 scripts/tests/test_scan_report.py`: 31 test geçti.
- `apps/cell_scan` ESP-IDF 6.1.1 ile yeniden derlendi (`idf.py build`): `cell_scan.bin` üretildi; `no_tx.cmake`
  denetimi geçti. Flaşlama/yayın yapılmadı.

## 7. Reddedilen / ertelenen işler

| Öneri | Karar | Gerekçe |
|---|---|---|
| Telefon/hücre uygulamalarında değişiklik, TX yolu iyileştirmesi | **Reddedildi** | `AGENTS.md`: yayın yapan kısımlar için lab onayı gerekli; bu oturumda verilmedi. Ayrıca istek alıcı tarayıcı kapsamında anlamlı |
| 30 kHz SSB / farklı CORESET0 için SIB1 çözme | Ertelendi | Radyo/anten ile saha doğrulaması gerekir; host'ta yalnızca sentetik kapsam yazmak yanıltıcı olur |
| Tarama hızı optimizasyonları (sessiz noktaları erken atlama) | Ertelendi | Zamanlama ve yanlış negatif riski ölçüm gerektirir; mevcut kapsamda güvenli değil |
| Oturum açılmışken kristal yeniden ölçümü | Ertelendi | Verici firmware kapsamı; lab gerektirir |
| PSRAM'siz kartlarda 15/20 MHz SIB1 | Ertelendi | Bellek kısıtı; mimari değişiklik gerektirir |
| `jsonschema` paketine bağımlılık | **Reddedildi** | Kurulum/CI bağımlılığı; bağımlılıksız alt küme + yüksek sesle hata yeterli |
| Rapor tamponlarını dinamik ayırma | **Reddedildi** | ESP32-S3'te parçalanma riski; sabit 1 KB parçalı akış yeterli |
| `tdd_special` alanını kaldırma | Ertelendi | Mevcut tüketicileri kırar; v3'te ele alınmalı |
| Otomatik operatör tablosu güncelleme | Ertelendi | Veri kaynağı/lisans süreci gerektirir; tablo ipucu olarak yeterli |

## 8. Sonraki adımlar (öneri)

1. Aşama sürelerini (`stages`) gerçekten ölçüp `scan summary`'ye bağlamak; CPU darboğazını aşama bazında görmek.
2. NR SIB1 desteğini diğer CORESET0/30 kHz yapılandırmalarına genişletmek (lab kayıtlarıyla).
3. `compare` çıktısını CI'da periyodik saha loglarıyla kullanmak; regresyon sinyallerini otomatik raporlamak.
4. `tdd_special` tekrarını v3 şemasında temizlemek ve CSV başlık sürümlemesi eklemek.
5. `apps/cell_scan/tests/run.sh`'te `nr_test` derlemesini de `-Werror`'a çevirmek (upstream uyarıları temizlendikten sonra).
