# Fire & Gas Detection System (ESP32-C3 · ESP-IDF · FreeRTOS · ESP RainMaker)

Firmware giám sát và cảnh báo cháy nổ thời gian thực chạy trên **ESP32-C3** (ESP-IDF v6.1 + FreeRTOS), thiết kế theo nguyên tắc **Offline-First** (an toàn cháy nổ cục bộ hoạt động độc lập, không bị chặn bởi Wi-Fi/BLE/Cloud) kết hợp **ESP RainMaker** qua BLE Provisioning và hiển thị mã QR + PoP trực tiếp trên màn hình tròn RGB **GC9A01 (240×240, SPI)**.

---

## Tính năng chính

- **Phân cấp cảnh báo 3 mức (giao diện tiếng Anh trên GC9A01 & Cloud):**
  - `SAFE`: Không có lửa và khí dưới ngưỡng → LED WS2812 xanh lá cố định, còi tắt.
  - `WARNING`: Khí MQ-9 vượt ngưỡng động (mặc định `>= 5.0 ppm`, tắt khi `<= 4.0 ppm`) → LED nháy vàng (`500 ms`), còi kêu bíp ngắt quãng.
  - `DANGER!`: Phát hiện lửa (bao gồm cả trường hợp đồng thời có lửa và khí độc) → LED nháy đỏ nhanh (`200 ms`), còi hú liên tục.
- **Giữ trạng thái cảnh báo 3 giây (`ALARM_HOLD_TIME_MS`):** Tia lửa lóe nhanh hay nồng độ khí giảm đột ngột vẫn được giữ hiển thị (`FLAME: FIRE!` / `GAS`) và cảnh báo đủ 3 giây trước khi tự trở về `SAFE`.
- **Giao diện tròn GC9A01 tối ưu:** Căn bố cục trong vùng an toàn hình tròn (`x: 35..205`, `y: 35..205`), cập nhật từng vùng thay đổi qua SPI DMA (`240×24` px) để chống nhấp nháy; hiển thị trạng thái kết nối mạng `NET: ON` / `NET: OFF`.
- **ESP RainMaker & QR/PoP BLE Provisioning trên GC9A01:**
  - Khi chưa cấp Wi-Fi, sau 3 giây pre-heat MQ-9, GC9A01 hiển thị mã **QR BLE Provisioning** (`SCAN RAINMAKER QR`, vùng trắng `132×132`), tên thiết bị `BLE: PROV_XXXXXX` và mã `PoP: XXXXXXXX`.
  - **Tự ẩn QR sau 90 giây (`QR_DISPLAY_TIMEOUT_MS`):** Nếu quá 1 phút 30 giây chưa kết nối Wi-Fi, màn hình tự chuyển về giao diện giám sát cục bộ (`SAFE / FLAME / GAS / EVENTS / BUZZ / NET: OFF`).
  - **Ưu tiên cảnh báo cháy Offline-First:** Bất kỳ lúc nào phát hiện `WARNING` hoặc `DANGER!` trong lúc đang hiển thị QR, GC9A01 lập tức chuyển sang giao diện cảnh báo cục bộ.
  - **7 tham số trên thiết bị `"Fire & Gas Detector"` (Node `"Fire & Gas Alarm"`):**
    1. `Status` *(String, Read-only, Primary)*: `"SAFE"`, `"WARNING"`, `"DANGER!"`
    2. `Flame Detected` *(Bool, Read-only)*
    3. `Gas Level (ppm)` *(Float, Read-only)*
    4. `Incident Count` *(Int, Read-only)*
    5. `Mute Buzzer` *(Bool, Read/Write, `esp.ui.toggle`)* — đồng bộ 2 chiều với nút Mute cục bộ (`15s`)
    6. `Gas Threshold (ppm)` *(Float, Read/Write/Persist, `esp.ui.slider` `2.0..20.0`, step `0.5`)*
    7. `Disconnect WiFi` *(Bool, Read/Write, `esp.ui.trigger`)* — xóa Wi-Fi và khởi động lại vào chế độ Provisioning
  - **Push Alert (`esp_rmaker_raise_alert`):** Cooldown `20 giây` ở cùng mức độ, gửi ngay lập tức khi leo thang `WARNING` → `DANGER!`.
- **Nút nhấn `BOOT` (`GPIO9`) hai chức năng:**
  - Nhấn ngắn (`< 3s`): Bật/tắt chế độ `MUTE (15s)` và đồng bộ lên App RainMaker.
  - Nhấn giữ (`>= 5s`): Hiện màn hình `WIFI RESET / REBOOTING...`, phát bíp xác nhận và xóa thông tin Wi-Fi qua `esp_rmaker_wifi_reset(0, 2)`.
- **Nhật ký sự cố UART:** Lưu tối đa 10 sự cố gần nhất trong RAM ring-buffer kèm timestamp (`xTaskGetTickCount()`).

---

## Kiến trúc 7 cơ chế FreeRTOS

| Cơ chế FreeRTOS | Thành phần sử dụng | Vai trò trong hệ thống |
| :--- | :--- | :--- |
| **Tasks** | 7 Tasks phân tầng ưu tiên (`1..5`, stack `3072..6144 B`) | Cục bộ: `vTaskXuLyLua` (P5), `vTaskXuLyTrungTam` (P4), `vTaskDocCamBienKhi` (P3), `vTaskXuLyNutMute` (P3), `vTaskHienThiLCD` (P2), `vTaskGhiLogSuCo` (P1). Cloud: `vTaskRainMaker` (P1, stack `6144 B`). |
| **Task Notifications** | `flame_gpio_isr_handler` → `vTaskXuLyLua` | Ngắt `GPIO_INTR_ANYEDGE` gọi `vTaskNotifyGiveFromISR()` để phản hồi tia lửa tức thì. |
| **Queue** | `xSensorQueue` (độ dài `8`) | Truyền `ThongTinCamBien_t` (`eCamBienMQ9`, `bNguyHiem`, `fGiaTri`) từ `vTaskDocCamBienKhi` sang `vTaskXuLyTrungTam`. |
| **Mutex** | `xStateMutex` (`xSemaphoreCreateMutex`) | Bảo vệ `TrangThaiHeThong_t` (trạng thái cảm biến, ngưỡng động, trạng thái Provisioning/Cloud) và `s_log_ring`. |
| **Event Groups** | `xBootSyncGroup`, `xAlarmEventGroup` | `xEventGroupSync()` đồng bộ khởi động phần cứng cục bộ (`LCD + MQ9 + Flame`); `xAlarmEventGroup` điều phối cảm biến, giữ 3s, Mute, UI, QR timeout, Reset Wi-Fi và đồng bộ Cloud. |
| **Software Timers** | 6 Timers (`xTimerGiuLua`, `xTimerGiuKhi`, `xTimerHieuUng`, `xTimerDebounceMute`, `xTimerMuteTimeout`, `xTimerQrTimeout`) | Giữ Lửa/Khí `3000 ms`, nháy LED `500/200 ms`, chống dội nút `50 ms`, tự hết Mute `15000 ms`, tự ẩn màn hình QR `90000 ms`. |
| **Semaphores (Binary & Counting)** | `xMuteBtnSem` (Binary), `xLogEventSem` (Counting, max `10`) | `xMuteBtnSem` đánh thức tác vụ xử lý nút nhấn `GPIO9`; `xLogEventSem` đếm sự kiện sự cố để `vTaskGhiLogSuCo` ghi log đầy đủ. |

---

## Sơ đồ nối dây phần cứng (ESP32-C3)

Toàn bộ cấu hình chân nằm trong [`main/app_config.h`](main/app_config.h):

| Module / Thiết bị | Tín hiệu | Chân ESP32-C3 | Ghi chú |
| :--- | :--- | :--- | :--- |
| **Cảm biến lửa (Flame)** | `DO` | `GPIO2` (`PIN_FLAME_SENSOR`) | Active-Low (`0` = có lửa), kéo lên nội |
| **Cảm biến khí MQ-9** | `AO` | `GPIO0` (`ADC1_CH0`) | `ADC_ATTEN_DB_12`, ngưỡng mặc định `>= 5.0 ppm`, tắt `<= 4.0 ppm` |
| **Còi Buzzer** | `+` / `IN` | `GPIO3` (`PIN_BUZZER`) | Active-High (`1` = kêu) |
| **Dải LED WS2812 (8 bóng)** | `DIN` | `GPIO5` (`PIN_LED_STRIP`) | RMT `10 MHz`, `SO_BONG_LED = 8` |
| **Nút BOOT / Mute / Wi-Fi Reset** | `BTN` | `GPIO9` (`PIN_MUTE_BTN`) | Nút `BOOT` trên mạch, kéo lên nội (`<3s` Mute, `>=5s` Reset Wi-Fi) |
| **Màn hình GC9A01 (SPI2)** | `SCLK` / `SCL` | `GPIO4` (`PIN_LCD_SCLK`) | Xung SPI `20 MHz` |
| | `MOSI` / `SDA` | `GPIO6` (`PIN_LCD_MOSI`) | Dữ liệu SPI |
| | `CS` | `GPIO7` (`PIN_LCD_CS`) | Chip Select |
| | `DC` | `GPIO8` (`PIN_LCD_DC`) | Data / Command |
| | `RST` | `GPIO10` (`PIN_LCD_RST`) | Hardware Reset |
| | `BLK` | `3.3V` (`PIN_LCD_BL = -1`) | Cấp nguồn nền `3.3V` ngoài |

---

## Cấu trúc thư mục

```text
.
├── CMakeLists.txt
├── partitions.csv            # Bảng phân vùng 4MB (factory 2560KB + fctry cho Self-Claiming)
├── sdkconfig.defaults        # NimBLE, Self-Claiming, Protocomm Security 1, tắt Challenge Response
├── sdkconfig
├── README.md
└── main/
    ├── CMakeLists.txt
    ├── idf_component.yml     # led_strip, esp_lcd_gc9a01, esp_rainmaker, network_provisioning, qrcode
    ├── app_config.h          # Pinout, ngưỡng hysteresis, chu kỳ timer, stack, priority & RainMaker config
    ├── app_types.h           # Kiểu dữ liệu dùng chung và định nghĩa Event Bits
    ├── sensor_adc.h/.c       # Đọc ADC1 & tính nồng độ ppm cho MQ-9
    ├── led_buzzer.h/.c       # Điều khiển dải LED WS2812 (RMT) và còi Buzzer
    ├── display_gc9a01.h/.c   # Driver SPI + giao diện RGB565 (Monitor, Boot, QR + PoP, Wi-Fi Reset)
    ├── rainmaker_app.h/.c    # ESP RainMaker Node/Device, 7 tham số, BLE Provisioning & Push Alert
    └── main.c                # Khởi tạo tài nguyên FreeRTOS, ISR, 6 Timers và các Tasks cục bộ
```

---

## Hướng dẫn biên dịch & nạp code

Yêu cầu **ESP-IDF (v6.1 trở lên)**, flash **4 MB**, và kết nối Internet ở lần cấu hình đầu tiên để IDF Component Manager tải các thành phần trong [`main/idf_component.yml`](main/idf_component.yml).

```bash
# 1. Chọn chip đích (nếu cần)
idf.py set-target esp32c3

# 2. Biên dịch firmware
idf.py build

# 3. Xóa flash cũ (bắt buộc ở lần đầu nạp bảng phân vùng 4MB mới), nạp & mở monitor
idf.py -p COM8 erase-flash flash monitor
```
