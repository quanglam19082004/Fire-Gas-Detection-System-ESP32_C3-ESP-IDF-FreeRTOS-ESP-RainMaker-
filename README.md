# Smart Fire & Gas alarm device (ESP32-C3 · ESP-IDF · FreeRTOS · ESP RainMaker)

Firmware giám sát và cảnh báo cháy nổ thời gian thực chạy trên **ESP32-C3** (ESP-IDF v6.1 + FreeRTOS), thiết kế theo nguyên tắc **Offline-First** (an toàn cháy nổ cục bộ hoạt động độc lập, không bị chặn bởi Wi-Fi/BLE/Cloud) kết hợp **ESP RainMaker** qua BLE Provisioning và hiển thị mã QR + PoP trực tiếp trên màn hình vuông **1.54" TFT ST7789 240×240 (SPI, bản 8 chân có `CS`)** sử dụng driver `esp_lcd_new_panel_st7789` tích hợp sẵn trong ESP-IDF.

Báo cáo dự án nằm ở tệp Smart Fire and Gas alarm device.pdf

Giản đồ usecase 
[!Architecture](assets/use_case_diagram.png)

Giao diện thiết bị 
[!Architecture](assets/first_look.jpg)

Sau khi kết nối mạng xong 
[!Architecture](assets/after_provisioning.jpg)

Phát hiện lửa
[!Architecture](assets/fire_detection.jpg)

Phát hiện gas
[!Architecture](assets/gas_detection.jpg)

---

## Tính năng chính

- **Phân cấp cảnh báo 3 mức (giao diện tiếng Anh trên ST7789 & Cloud):**
  - `SAFE`: Không có lửa và khí dưới ngưỡng → LED WS2812 xanh lá cố định, còi tắt.
  - `WARNING`: Khí MQ-9 vượt ngưỡng động (mặc định `>= 5.0 ppm`, tắt khi `<= 4.0 ppm`) → LED nháy vàng (`500 ms`), còi kêu bíp ngắt quãng (`500 ms`).
  - `DANGER!`: Phát hiện lửa (bao gồm cả trường hợp đồng thời có lửa và khí độc) → LED nháy đỏ nhanh (`200 ms`), còi hú liên tục.
- **Giữ trạng thái cảnh báo 3 giây (`ALARM_HOLD_TIME_MS`):** Tia lửa lóe nhanh hay nồng độ khí giảm đột ngột vẫn được giữ hiển thị (`FLAME: FIRE!` / `GAS`) và cảnh báo đủ 3 giây trước khi tự trở về `SAFE`.
- **Giao diện vuông 1.54" TFT ST7789 (240×240) tối ưu:**
  - Header Banner kín chiều ngang (`240×55`, chữ `scale 3x`: `SAFE` / `WARNING` / `DANGER!`).
  - Thân hiển thị `FLAME: SAFE/FIRE!`, `GAS: %.1f ppm` kèm thanh bar trực quan tỷ lệ `ppm / nguong_khi_bao`, `THR: %.1f ppm`, `EVENTS: %lu`.
  - Footer bar dưới đáy hiển thị `NET: ON` / `NET: OFF` và gợi ý nút nhấn `1x:CLR 2x:WIFI`.
  - Cập nhật từng vùng thay đổi qua SPI DMA (`240×24` px) chống nhấp nháy; hỗ trợ xoay 180° linh hoạt qua `LCD_MIRROR_X`, `LCD_MIRROR_Y`, `LCD_X_GAP`, `LCD_Y_GAP` trong `main/app_config.h`.
- **ESP RainMaker & QR/PoP BLE Provisioning trên ST7789:**
  - Khi chưa cấp Wi-Fi, sau 3 giây pre-heat MQ-9, ST7789 hiển thị mã **QR BLE Provisioning** (`SCAN RAINMAKER QR`, vùng trắng `176×176` Quiet Zone rộng rãi, scale tự động đến `4x`), `BLE: PROV_XXXXXX` và `PoP: XXXXXXXX`.
  - **Tự ẩn QR sau 90 giây (`QR_DISPLAY_TIMEOUT_MS`):** Nếu quá 1 phút 30 giây chưa kết nối Wi-Fi, màn hình tự chuyển về giao diện giám sát cục bộ (`NET: OFF`).
  - **Ưu tiên cảnh báo cháy Offline-First:** Nếu phát hiện `WARNING` hoặc `DANGER!` trong lúc đang hiển thị QR, ST7789 lập tức chuyển sang giao diện cảnh báo cục bộ.
  - **7 tham số trên thiết bị `"Fire & Gas Detector"` (Node `"Fire & Gas Alarm"`):**
    1. `Status` *(String, Read-only, Primary)*: `"SAFE"`, `"WARNING"`, `"DANGER!"`
    2. `Flame Detected` *(Bool, Read-only)*
    3. `Gas Level (ppm)` *(Float, Read-only)*
    4. `Incident Count` *(Int, Read-only)*
    5. `Gas Threshold (ppm)` *(Float, Read/Write/Persist, `esp.ui.slider` `2.0..20.0`, step `0.5`)*
    6. `Reset Events` *(Bool, Read/Write, `esp.ui.trigger`)* — đặt `EVENTS` / `Incident Count` về `0` đồng bộ 2 chiều với nút cứng
    7. `Disconnect WiFi` *(Bool, Read/Write, `esp.ui.trigger`)* — xóa Wi-Fi và khởi động lại vào chế độ Provisioning
  - **Push Alert gộp chống spam qua Counting Semaphore (`xAlertSem`):**
    - Nếu có `1` sự cố chờ (`pending_alerts == 1`): gửi cảnh báo chi tiết `"DANGER: Flame detected! Gas: %.1f ppm"` hoặc `"WARNING: High gas level (%.1f ppm)"` (cooldown `20s` ở cùng mức, bỏ qua cooldown khi leo thang `WARNING -> DANGER`).
    - Nếu có nhiều sự cố tồn đọng (`pending_alerts > 1`): gộp thành 1 Push Alert `"ALERT (%lu events): Status=%s, Gas=%.1f ppm"`.
- **Nút nhấn `BOOT` (`GPIO9`, `PIN_USER_BTN`) hai chức năng:**
  - **Nhấn 1 lần:** Reset bộ đếm sự cố (`EVENTS` / `Incident Count`) về `0` (kêu 1 tiếng bíp ngắn ~80 ms nếu đang ở mức `SAFE`).
  - **Nhấn đúp 2 lần liên tiếp (trong `600 ms`):** Hiện màn hình `WIFI RESET / REBOOTING...`, kêu 2 tiếng bíp ngắn xác nhận và gọi `esp_rmaker_wifi_reset(0, 2)` để xóa Wi-Fi và khởi động lại.

---

## Kiến trúc 6 Task & 7 cơ chế FreeRTOS

| Cơ chế FreeRTOS | Thành phần sử dụng | Vai trò trong hệ thống |
| :--- | :--- | :--- |
| **Tasks** | **6 Tasks** phân tầng ưu tiên (`1..5`, stack `3072..6144 B`) | Cục bộ: `vTaskXuLyLua` (P5), `vTaskXuLyTrungTam` (P4), `vTaskDocCamBienKhi` (P3), `vTaskXuLyNutNhan` (P3), `vTaskHienThiLCD` (P2). Cloud: `vTaskRainMaker` (P1, stack `6144 B`). |
| **Task Notifications** | `flame_gpio_isr_handler` → `vTaskXuLyLua` | Ngắt `GPIO_INTR_ANYEDGE` gọi `vTaskNotifyGiveFromISR()` để phản hồi tia lửa tức thì. |
| **Queue** | `xSensorQueue` (độ dài `8`) | Truyền `ThongTinCamBien_t` (`eCamBienMQ9`, `bNguyHiem`, `fGiaTri`) từ `vTaskDocCamBienKhi` sang `vTaskXuLyTrungTam`. |
| **Mutex** | `xStateMutex` (`xSemaphoreCreateMutex`) | Bảo vệ struct dùng chung `TrangThaiHeThong_t` (cảm biến, ngưỡng động, `so_lan_su_co`, trạng thái Provisioning/Cloud). |
| **Event Groups** | `xBootSyncGroup`, `xAlarmEventGroup` | `xEventGroupSync()` đồng bộ khởi động phần cứng cục bộ (`LCD + MQ9 + Flame`); `xAlarmEventGroup` điều phối cảm biến, giữ 3s, UI, QR timeout, Reset Wi-Fi và đồng bộ Cloud. |
| **Software Timers** | **5 Timers** (`xTimerGiuLua`, `xTimerGiuKhi`, `xTimerHieuUng`, `xTimerDebounceBtn`, `xTimerQrTimeout`) | Giữ Lửa/Khí `3000 ms`, nháy LED `500/200 ms`, chống dội nút `50 ms`, tự ẩn màn hình QR `90000 ms`. |
| **Semaphores (Binary & Counting)** | `xBtnSem` (Binary), `xAlertSem` (Counting, max `10`) | `xBtnSem` phát hiện nhấn đơn / nhấn đúp `GPIO9` qua `vTaskXuLyNutNhan`; `xAlertSem` tích lũy sự cố từ `vTaskXuLyTrungTam` để `vTaskRainMaker` rút và gửi Push Alert. |

---

## Sơ đồ nối dây phần cứng (ESP32-C3)

Toàn bộ cấu hình chân nằm trong [`main/app_config.h`](main/app_config.h):

Sơ đồ chân 
[!Architecture](assets/pinout_diagram.png)

| Module / Thiết bị | Tín hiệu | Chân ESP32-C3 | Ghi chú |
| :--- | :--- | :--- | :--- |
| **Cảm biến lửa (Flame)** | `DO` | `GPIO2` (`PIN_FLAME_SENSOR`) | Active-Low (`0` = có lửa), kéo lên nội |
| **Cảm biến khí MQ-9** | `AO` | `GPIO0` (`ADC1_CH0`) | `ADC_ATTEN_DB_12`, ngưỡng mặc định `>= 5.0 ppm`, tắt `<= 4.0 ppm` |
| **Còi Buzzer** | `+` / `IN` | `GPIO3` (`PIN_BUZZER`) | Active-High (`1` = kêu) |
| **Dải LED WS2812 (8 bóng)** | `DIN` | `GPIO5` (`PIN_LED_STRIP`) | RMT `10 MHz`, `SO_BONG_LED = 8` |
| **Nút BOOT (Reset Events / Wi-Fi)** | `BTN` | `GPIO9` (`PIN_USER_BTN`) | Kéo lên nội, nhấn 1 lần Reset Events, nhấn 2 lần Reset Wi-Fi |
| **1.54" TFT ST7789 (8 chân, SPI2)** | `GND` | `GND` | Mass chung |
| | `VCC` | `3.3V` | Nguồn 3.3V |
| | `SCL` | `GPIO4` (`PIN_LCD_SCLK`) | Xung SPI `20 MHz` |
| | `SDA` | `GPIO6` (`PIN_LCD_MOSI`) | Dữ liệu SPI (`spi_mode = 0`) |
| | `RST` | `GPIO10` (`PIN_LCD_RST`) | Hardware Reset |
| | `DC` | `GPIO8` (`PIN_LCD_DC`) | Data / Command |
| | `CS` | `GPIO7` (`PIN_LCD_CS`) | Chip Select |
| | `BL` | `3.3V` (`PIN_LCD_BL = -1`) | Đèn nền nối trực tiếp `3.3V` |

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
    ├── idf_component.yml     # led_strip, esp_rainmaker, network_provisioning, qrcode
    ├── app_config.h          # Pinout, xoay chieu ST7789, nguong hysteresis, timer, stack & priority
    ├── app_types.h           # Kiểu dữ liệu dùng chung và định nghĩa Event Bits
    ├── sensor_adc.h/.c       # Đọc ADC1 & tính nồng độ ppm cho MQ-9
    ├── led_buzzer.h/.c       # Điều khiển dải LED WS2812 (RMT) và còi Buzzer
    ├── display_st7789.h/.c   # Driver SPI + giao diện 240x240 vuông cho 1.54" TFT ST7789
    ├── rainmaker_app.h/.c    # ESP RainMaker Node/Device, 7 tham số, BLE Provisioning & xAlertSem Push Alert
    └── main.c                # Khởi tạo tài nguyên FreeRTOS, ISR, 5 Timers và 5 Tasks cục bộ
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
