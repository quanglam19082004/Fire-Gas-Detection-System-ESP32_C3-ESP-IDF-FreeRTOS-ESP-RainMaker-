#ifndef APP_TYPES_H
#define APP_TYPES_H

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

/* Nguon du lieu gui vao xSensorQueue */
typedef enum {
    eCamBienMQ9 = 0
} NguonCamBien_t;

/* Goi tin cam bien gui qua Queue */
typedef struct {
    NguonCamBien_t eNguon;
    bool bNguyHiem;
    float fGiaTri;
} ThongTinCamBien_t;

/* Phan cap canh bao 3 muc */
typedef enum {
    MUC_AN_TOAN = 0,
    MUC_CANH_BAO = 1,   /* WARNING: Chi co khi doc MQ-9 */
    MUC_NGUY_HIEM = 2   /* DANGER: Co lua (bao gom ca lua && khi doc) */
} MucCanhBao_t;

/* Trang thai tong hop cua he thong (duoc bao ve boi xStateMutex) */
typedef struct {
    float ppm;
    bool co_lua;            /* Trang thai lua hien thi/log (bao gom giu 3 giay) */
    bool co_khi;            /* Trang thai khi hien thi/log (bao gom giu 3 giay) */
    MucCanhBao_t muc_canh_bao;
    bool is_muted;
    uint32_t so_lan_su_co;
    float nguong_khi_bao;   /* Nguong bao dong MQ-9 dong (ppm) */
    float nguong_khi_tat;   /* Nguong tat hysteresis MQ-9 dong (ppm) */
    bool cloud_online;      /* Trang thai ket noi ESP RainMaker MQTT */
    bool prov_active;       /* Dang mo BLE Provisioning */
    bool qr_display_active; /* Cho phep hien man hinh QR (tat sau 90s timeout) */
    bool wifi_resetting;    /* Dang reset Wi-Fi khi giu nut BOOT / Disconnect app */
    char prov_name[20];     /* Ten thiet bi BLE PROV_XXXXXX */
    char prov_pop[16];      /* Ma PoP 8 ky tu */
} TrangThaiHeThong_t;

/* Ban ghi su co luu trong ring-buffer RAM */
typedef struct {
    uint32_t incident_id;
    TickType_t timestamp_ticks;
    MucCanhBao_t muc_canh_bao;
    bool co_lua;
    bool co_khi;
    float ppm;
} SuCoLogEntry_t;

/* Event Bits cho xBootSyncGroup (dong bo khoi dong bang xEventGroupSync) */
#define BOOT_BIT_LCD        (1U << 0)
#define BOOT_BIT_MQ9        (1U << 1)
#define BOOT_BIT_FLAME      (1U << 2)
#define BOOT_BITS_ALL       (BOOT_BIT_LCD | BOOT_BIT_MQ9 | BOOT_BIT_FLAME)

/* Event Bits cho xAlarmEventGroup */
#define BIT_LUA             (1U << 0)   /* Trang thai lua tuc thoi (GPIO == 0) */
#define BIT_KHI             (1U << 1)   /* Trang thai khi tuc thoi (hysteresis) */
#define BIT_GIU_LUA         (1U << 2)   /* Co nho/giu hien thi lua trong 3 giay */
#define BIT_GIU_KHI         (1U << 3)   /* Co nho/giu hien thi khi trong 3 giay */
#define BIT_MUTE            (1U << 4)
#define BIT_UI_UPDATE       (1U << 5)
#define BIT_LED_TICK        (1U << 6)
#define BIT_CENTER_EVAL     (1U << 7)   /* Danh thuc vTaskXuLyTrungTam xu ly ngay */
#define BIT_BOOT_DONE       (1U << 8)   /* Bao hieu da hoan tat dong bo khoi dong */
#define BIT_PROV_ACTIVE     (1U << 9)   /* Dang mo BLE Provisioning + ma QR */
#define BIT_CLOUD_ONLINE    (1U << 10)  /* Da ket noi ESP RainMaker MQTT */
#define BIT_CLOUD_SYNC      (1U << 11)  /* Danh thuc vTaskRainMaker dong bo/canh bao */
#define BIT_WIFI_RESETTING  (1U << 12)  /* Dang reset Wi-Fi (hien thi GC9A01) */
#define BIT_QR_TIMEOUT      (1U << 13)  /* Het 90s cho QR -> chuyen ve man hinh Local */
#define BIT_WIFI_RESET_REQ  (1U << 14)  /* Yeu cau thuc hien chuoi reset Wi-Fi */

#define BITS_LUA_MASK       (BIT_LUA | BIT_GIU_LUA)
#define BITS_KHI_MASK       (BIT_KHI | BIT_GIU_KHI)

#endif /* APP_TYPES_H */
