# Hệ thống phát hiện cháy nổ (ESP32-C3 · ESP-IDF · FreeRTOS)

Firmware giám sát và cảnh báo cháy nổ thời gian thực chạy trên vi điều khiển **ESP32-C3** (ESP-IDF + FreeRTOS), tích hợp cảm biến lửa hồng ngoại, cảm biến khí dễ cháy/CO **MQ-9**, dải LED cảnh báo **WS2812**, còi Buzzer, nút nhấn **Mute** tạm thời và màn hình tròn RGB **GC9A01 (240x240, SPI)** tự thiết kế giao diện RGB565 (không dùng LVGL).

---

## Tính năng chính

- **Phân cấp cảnh báo 3 mức:**
  - `AN TOAN`: Không có lửa và khí độc dưới ngưỡng → LED xanh lá cố định, còi tắt.
  - `CANH BAO` (**WARNING**): Khí MQ-9 vượt ngưỡng (`>= 5.0 ppm`, tắt khi `<= 4.0 ppm`) → LED nháy vàng (`500 ms`), còi kêu bíp ngắt quãng.
  - `NGUY HIEM!` (**DANGER**): Phát hiện lửa (bao gồm cả trường hợp đồng thời có lửa và khí độc) → LED nháy đỏ nhanh (`200 ms`), còi hú liên tục.
- **Giữ trạng thái cảnh báo 3 giây (`ALARM_HOLD_TIME_MS`):** Tia lửa lóe nhanh hay nồng độ khí giảm đột ngột vẫn được giữ hiển thị (`LUA: CO LUA!` / `KHI`) và cảnh báo đủ 3 giây trước khi tự trở về `AN TOAN`.
- **Giao diện tròn GC9A01 tối ưu:** Căn bố cục trong vùng an toàn hình tròn (`x: 35..205`, `y: 35..205`), cập nhật từng vùng thay đổi qua SPI DMA để chống nhấp nháy.
- **Tắt còi tạm thời (Mute):** Nhấn nút `BOOT` (`GPIO9`) để tắt còi trong `15 giây` (tự bật lại nếu còn sự cố, hoặc nhấn lần nữa để hủy Mute sớm).
- **Nhật ký sự cố UART:** Lưu 10 sự cố gần nhất trong RAM ring-buffer kèm timestamp (`xTaskGetTickCount()`).

---

## Kiến trúc 7 cơ chế FreeRTOS

| Cơ chế FreeRTOS | Thành phần sử dụng | Vai trò trong hệ thống |
| :--- | :--- | :--- |
| **Tasks** | 6 Tasks phân tầng ưu tiên (`1..5`, stack `3072..4096 B`) | `vTaskXuLyLua` (P5), `vTaskXuLyTrungTam` (P4), `vTaskDocCamBienKhi` (P3), `vTaskXuLyNutMute` (P3), `vTaskHienThiLCD` (P2), `vTaskGhiLogSuCo` (P1). |
| **Task Notifications** | `flame_gpio_isr_handler` → `vTaskXuLyLua` | Ngắt `GPIO_INTR_ANYEDGE` gọi `vTaskNotifyGiveFromISR()` để phản hồi tia lửa tức thì thay cho polling. |
| **Queue** | `xSensorQueue` (độ dài `8`) | Truyền struct `ThongTinCamBien_t` (`eCamBienMQ9`, `bNguyHiem`, `fGiaTri`) từ `vTaskDocCamBienKhi` sang `vTaskXuLyTrungTam`. |
| **Mutex** | `xStateMutex` (`xSemaphoreCreateMutex`) | Bảo vệ struct dùng chung `TrangThaiHeThong_t` và ring-buffer `s_log_ring` giữa các task với cơ chế Priority Inheritance. |
| **Event Groups** | `xBootSyncGroup`, `xAlarmEventGroup` | `xEventGroupSync()` đồng bộ khởi động LCD + pre-heat MQ-9 (`3s`) + Flame; `xAlarmEventGroup` quản lý bit cảm biến, giữ 3s, Mute, UI và LED tick. |
| **Software Timers** | 5 Timers (`xTimerGiuLua`, `xTimerGiuKhi`, `xTimerHieuUng`, `xTimerDebounceMute`, `xTimerMuteTimeout`) | Giữ trạng thái Lửa/Khí `3000 ms`, nháy hiệu ứng `500/200 ms` qua `xTimerChangePeriod()`, chống dội nút `50 ms` và tự hết Mute sau `15000 ms`. |
| **Semaphores (Binary & Counting)** | `xMuteBtnSem` (Binary), `xLogEventSem` (Counting, max `10`) | `xMuteBtnSem` kích hoạt xử lý nút Mute; `xLogEventSem` đếm đủ mọi sự kiện cảnh báo liên tiếp để `vTaskGhiLogSuCo` không bỏ sót log. |

---

## Sơ đồ nối dây phần cứng (ESP32-C3)

Toàn bộ cấu hình chân nằm trong [`main/app_config.h`](main/app_config.h):

| Module / Thiết bị | Tín hiệu | Chân ESP32-C3 | Ghi chú |
| :--- | :--- | :--- | :--- |
| **Cảm biến lửa (Flame)** | `DO` | `GPIO2` (`PIN_FLAME_SENSOR`) | Active-Low (`0` = có lửa), kéo lên nội |
| **Cảm biến khí MQ-9** | `AO` | `GPIO0` (`ADC1_CH0`) | `ADC_ATTEN_DB_12`, ngưỡng báo `>= 5.0 ppm`, tắt `<= 4.0 ppm` |
| **Còi Buzzer** | `+` / `IN` | `GPIO3` (`PIN_BUZZER`) | Active-High (`1` = kêu) |
| **Dải LED WS2812 (8 bóng)** | `DIN` | `GPIO5` (`PIN_LED_STRIP`) | RMT `10 MHz`, `SO_BONG_LED = 8` |
| **Nút Mute** | `BTN` | `GPIO9` (`PIN_MUTE_BTN`) | Nút `BOOT` trên mạch, kéo lên nội, Active-Low |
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
├── sdkconfig
├── README.md
└── main/
    ├── CMakeLists.txt
    ├── idf_component.yml   # Khai báo espressif/led_strip & espressif/esp_lcd_gc9a01
    ├── app_config.h        # Pinout, ngưỡng hysteresis, chu kỳ timer, stack & priority
    ├── app_types.h         # Kiểu dữ liệu dùng chung và định nghĩa Event Bits
    ├── sensor_adc.h/.c     # Đọc ADC1 & tính nồng độ ppm cho MQ-9
    ├── led_buzzer.h/.c     # Điều khiển dải LED WS2812 (RMT) và còi Buzzer
    ├── display_gc9a01.h/.c # Driver SPI + giao diện RGB565 cho màn hình tròn GC9A01
    └── main.c              # Khởi tạo tài nguyên FreeRTOS, ISR, Timers và 6 Tasks
```

---

## Hướng dẫn biên dịch & nạp code

Yêu cầu cài đặt **ESP-IDF (>= v5.x / v6.x)** và môi trường kết nối mạng lần đầu để IDF Component Manager tải `espressif/led_strip` và `espressif/esp_lcd_gc9a01`.

```bash
# 1. Chọn chip đích (nếu chưa đặt)
idf.py set-target esp32c3

# 2. Biên dịch firmware
idf.py build

# 3. Nạp firmware và mở Serial Monitor (thay COMx/ttyUSBx bằng cổng thực tế)
idf.py -p COM8 flash monitor
```
