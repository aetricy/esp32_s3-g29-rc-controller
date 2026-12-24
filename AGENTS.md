# CLAUDE.md

Bu dosya, bu depoda çalışırken uyulacak proje bilgilerini ve kuralları içerir.

## Proje

Logitech G29 → ESP32-S3 (USB host, verici) → ESP-NOW → ESP32-C3 (araç, alıcı). Bilgisayarsız RC drift kontrol sistemi. ESP-IDF 6.0.1 + PlatformIO, C dili.

## Komutlar

```bash
cd ESP32_S3 && pio run -e esp32-s3-devkitc-1              # verici derle
cd ESP32_C3 && pio run -e esp32-c3-devkitm-1              # alıcı derle
pio run -e <env> --target upload                          # yükle (S3: COM3, C3: COM4)
pio device monitor                                        # seri log, 115200
```

Otomatik test yok. Değişiklikten sonra ilgili projeyi derle.

## Yapı

- `ESP32_S3/src/main.c`: durum makinesi ve 20 ms'lik `Logic_Task`
- `ESP32_S3/lib/g29/`: USB host sürücüsü, ham veriyi işleme
- `ESP32_S3/lib/features/`: editör modu (`config_control.c`), FFB, LED'ler
- `ESP32_S3/lib/esp_now/`: gönderim ve bağlantı takibi
- `ESP32_S3/lib/config/CONFIG.h`: araç MAC tablosu, FFB sabitleri
- `ESP32_C3/src/main.c`: paket işleme, failsafe
- `ESP32_C3/lib/pwm/`: eğri, EPA, trim, PWM çıkışı, NVS

## Mimari kurallar

- `g29_config.h` iki projede ayrı kopya ve aynı olmalı. Birini değiştirirsen diğerini de değiştir.
- Paket yapıları `packed`; alıcı paketi tip baytı ve uzunluğa göre kabul eder. Yapı değişirse iki karta da yükleme gerekir ve kayıtlı NVS ayarları geçersiz olabilir.
- Ayar sınırları üç yerde: iki `is_config_valid` (`config_control.c`, `pwm_control.c`) ve editör modundaki artırma/azaltma kodu. Birlikte güncelle.
- ESP-NOW kanal 1'de, şifresiz. İki tarafta kanal aynı kalmalı.
- ESP-NOW gönderimi `espnow_tx_queue` üzerinden yapılır; doğrudan `esp_now_send` çağırma.
- USB işleri core 0'da, diğer işler core 1'de.
- ESP-NOW ve Wi-Fi, G29 ilk kez hazır olduğunda başlatılıyor.

## Güvenlik (bozulmamalı)

- Alıcı 500 ms paket gelmezse direksiyon ve gazı 1500 µs'ye çeker.
- USB koparsa `CMD_FAILSAFE_STOP` gönderilir.
- PWM değerleri 1000–2000 µs aralığında sınırlanır.

## Pinler

- S3: GPIO 19/20 USB, GPIO 48 durum LED'i
- C3: GPIO 3 direksiyon, GPIO 1 ESC, GPIO 0 gyro kazancı

## Dikkat

- README yer yer koddan farklı; çelişki varsa kodu esas al (reverse tuşu Üçgen, direksiyon EPA en fazla %100).
- PWM frekansı 330 Hz.
- `managed_components/` klasörünü elle düzenleme.

## Çalışma şekli

- Kullanıcıyla Türkçe konuş; kod ve kod yorumları İngilizce.
- Küçük, odaklı değişiklikler yap. İstenmeyen yeniden yapılandırma yapma.
- Failsafe veya paket yapısını etkileyen değişiklikten önce sor.

## Planlanan iş: telefondan ayar (henüz uygulanmadı)

- AP, mevcut G29 Dev Mode giriş kısayoluyla açılacak: PS tek başına veya OPTIONS + SHARE birlikte 1,5 saniye basılı tutuluyor. Bu kısayol kodda `config_control_process` içinde tanımlı; GPIO 4 tetikleyicisi planlanmıyor.
- Ayarlar yalnızca telefondaki web arayüzünden değiştirilecek; G29 menü/tuş/rotary ile ayar değiştirme Dev Mode'da kullanılmayacak.
- Dev Mode/AP açıkken G29 direksiyonu ve pedalları sürüşte kısıtlanmayacak: kullanıcı aracı tam kontrol edecek. Direksiyon tam sağ-sol ve gaz/fren aralıkları kullanılabilir kalmalı; EPA, trim ve benzeri ayarlar değiştirilirken araç davranışı anında denenebilmelidir.
- Telefonda S3 erişim noktasına bağlanıp `http://192.168.4.1` üzerinden yerel ayar sayfası kullanılacak.
- ESP-NOW kanal 1'de çalıştığı için S3'te APSTA kullanımı ve AP'nin kanal 1'de kalması hedefleniyor. Wi-Fi/ESP-NOW birlikte çalışmasını donanımda doğrula; C3'ü veya ESP-NOW kanalını değiştirme.
- HTTP sunucusu için ESP-IDF `esp_http_server` değerlendirilecek. HTTP handler, `g_active_config`'i doğrudan değiştirmeyecek; doğrulanmış isteği kuyrukla `Logic_Task`'a iletecek. Config güncelleme, ESP-NOW ile C3'e gönderme ve NVS yazma mevcut sahiplik/akışla uyumlu yapılacak.
- Telefonda yapılan config değişiklikleri RAM'de ve araçta anında uygulanacak; böylece kullanıcı sürüş sırasında sonucu deneyebilecek. Her değişiklikte NVS'ye yazılmayacak: son değişiklikten sonra 60 saniye boyunca yeni değişiklik olmazsa S3 ve C3 mevcut config'i NVS'ye toplu kaydedecek. Dev Mode'dan çıkarken mevcut anında kaydetme akışı da korunacak.
- AP, Dev Mode'dan çıkınca kapatılacak. Telefon bağlantısı kesilince AP'nin açık kalma davranışı ayrıca netleştirilebilir.
- AP WPA2 parola korumalı olacak. Gerçek parola kaynak koda veya sohbete yazılmamalı; parola saklama yöntemi uygulama tasarımında belirlenmeli.
- C3 firmware'ini değiştirmemek mevcut plandır; canlı config mevcut ESP-NOW akışıyla iletilmeli. Paket/işlev gereksinimi C3 değişikliği gerektirirse önce sor.

## Yapılacak: geri giderken gyro kazancı 0 (henüz yok)

Kullanılan ESC'de fren yok; gaz 1500 µs altına inince araç doğrudan geri gidiyor. Geri giderken gyro aracı saptırıyor.

- Sürücü geri gaz verdiğinde (C3'e gelen `throttle` < 1500, `th_reverse` uygulanmadan önceki değer) gyro çıkışı %0 olacak (koddaki eşlemeyle 1000 µs).
- İleri gaz verilince ayarlı `st_gyro_gain` geri yüklenecek.
- Kayıtlı ayar ve NVS değişmeyecek, yalnızca GPIO 0 çıkışı değişecek.
- Geri gaz sırasında yeni ayar paketi gelirse (`update_pwm_config`) kazanç geri açılmamalı.
- Öneri (onay bekliyor): pedal bırakılınca kazanç 0 kalsın, çünkü araç hâlâ geriye kayıyor olabilir.
- Test: gyroda 1000 µs gerçekten sıfır kazanç mı? İleri giderken geri gaza (yavaşlamak için) basınca da gyro kapanır; araç savruluyor mu?

## Tespit edilen sorunlar

Statik kod incelemesinden (commit `444d13c`). Donanımda denenmedi; düzeltmeden önce doğrula. `simulated_ffb.c` ve LED dosyaları incelenmedi.

### Yüksek: güvenlik ve uyku

- [ ] **Araç uykuda kalabilir.** C3 `STATE_SLEEP` durumundayken sürüş paketlerini yok sayar, yalnızca `CMD_WAKE_UP` ile çıkar. Bu komut bir kez gönderiliyor. *Öneri: uyanana kadar tekrarla veya sürüş paketi de uyandırsın.*
- [ ] **Uykuda USB çıkarılırsa** `on_g29_state_changed` bunu işlemiyor. Tekrar takınca `car_needs_wakeup` false kaldığı için araç uyanmayabilir.
- [ ] **Gaz ve fren birlikteyken gaz kazanıyor** (`g29_create_drive_packet`). Fren öncelikli olmalı.
- [ ] **Failsafe sonrası nötr şartı yok.** Bağlantı gelince pedal basılıysa araç hemen hareket eder.
- [ ] **(Ertelendi)** **Alıcı gönderen MAC'i kontrol etmiyor** ve bağlantı şifresiz. Aynı paketi yollayan başka bir cihaz aracı sürebilir.

### Orta: NVS ve ayarlar

- [ ] **1. aracın ayarı silinebilir.** Açılışta aktif aracın kaydı okunamazsa `config_control_init` araç 0'a dönüp varsayılanları üzerine yazıyor.
- [ ] **5'in katı olmayan değerler sınırı aşabilir** (ör. 98 + 5 = 103). Sonraki açılışta ayar geçersiz sayılır. Web arayüzünde adım 1 kullanmadan önce artırma/azaltmayı clamp'le.
- [ ] **Ayar paketi teyit edilmiyor.** Kaybolursa S3 ile C3 farklı ayarda kalır.
- [ ] NVS yazma dönüş değerlerinin bir kısmı kontrol edilmiyor.

### Orta: zamanlama ve durum

- [ ] **`xLastWakeTime` uyku ve USB kopmasından sonra güncellenmiyor.** `vTaskDelayUntil` bir süre beklemeden döner: paket yığılır, tuş basılı tutma süreleri kısalır.
- [ ] **Uyku editör modunu bozuyor.** Uyanınca durum `STATE_SYS_ACTIVE` olur ama `s_dev_mode_active` true kalır.
- [ ] `current_system_state` üç ayrı bağlamdan kilitsiz yazılıyor.

### Düşük

- [ ] `on_g29_input_received` ISR olmadığı halde `xQueueSendFromISR` kullanıyor. Kuyruk dolunca en yeni veri düşüyor.
- [ ] 9 bayttan kısa raporda başlatılmamış telemetri kuyruğa giriyor.
- [ ] `g29_init` başarıda da hatada da `false` döndürüyor; `app_main` bunu `ESP_OK` sayıyor.
- [ ] Araç değiştirirken eski peer yerine yeni MAC'in peer'i siliniyor.

## Proje sahibinin kararları (sorun olarak ele alma)

- **Hareketsizlik mantığı böyle kalacak.** G29 yalnızca değer değişince veri yolluyor ve sürüşte değerleri birebir sabit tutmak pratikte beklenmiyor; en küçük hareket aracı uyandırıyor. Uç durum: pedal sona dayalı ve direksiyon hiç oynamazken rapor gelmeyebilir; 30 sn testiyle bakılabilir.
- **Editör modunda gaz canlı kalacak.** Throttle EPA ayarı için gerekli. Ayar yaparken tekerlekler havada olmalı.
- **ESP-NOW şifreleme ve gönderen kontrolü** sonra ele alınacak.