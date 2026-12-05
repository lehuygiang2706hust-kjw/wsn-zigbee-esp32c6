/*
 * N3 - Zigbee Router kiem cam bien (DHT11) - Phong thi nghiem chinh
 * Vai tro: Router (stack Zigbee tu chuyen tiep goi cua N1, N2 len GW),
 *          dong thoi do nhiet do cua chinh N3 va gui ve Coordinator (0x0000).
 *
 * Sua so voi ban cu:
 *  1) Doc DHT11 theo thoi gian that (esp_timer_get_time, don vi us), co thu lai.
 *  2) Xu ly DEVICE_REBOOT: neu da co mang thi dung lai mang, khong quet lai.
 *  3) Cua so permit-join cua N3 duoc mo lai dinh ky de N1, N2 join duoc ve sau.
 *  4) Them co canh bao nguong (WSN_FLAG_ALARM) cho N3 theo bang 3.7 (18-30 C).
 *  5) Xu ly tin hieu LEAVE, is_joined la volatile.
 *  6) Chan doan cam bien: phan biet khong phan hoi / DATA bi keo thap / sai thoi gian / sai checksum,
 *     tu dong bao "phat hien cam bien" va gui ma loi trong truong flags (bit 3-5).
 *
 * Luu y: chua bien dich/chay thu tren phan cung. Kiem tra ten ham theo ban ESP-Zigbee SDK dang dung.
 */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "esp_zigbee_core.h"
#include "wsn_protocol.h"

#ifndef WSN_FLAG_ALARM
#define WSN_FLAG_ALARM          (1 << 2)    // Bit 2: vuot nguong (them vao wsn_protocol.h va bang 3.3)
#endif

#ifndef WSN_SENSOR_ERR_SHIFT
#define WSN_SENSOR_ERR_SHIFT    3            // flags bit 3-5: ma loi cam bien (xem wsn_protocol.h)
#define WSN_SENSOR_ERR_MASK     (0x07 << WSN_SENSOR_ERR_SHIFT)
#endif

static const char *TAG = "NODE_N3_ROUTER";

/* ---------------- Cau hinh ---------------- */
#define DHT_GPIO_PIN            GPIO_NUM_4   // Kiem tra datasheet: GPIO4 la chan strapping tren ESP32-C6; doi chan neu boot loi
#define SEND_INTERVAL_MS        5000         // 5 s khi do thu; doi theo chu ky van hanh o muc 1.3
#define DHT_MIN_PERIOD_MS       1100         // DHT11: toi thieu ~1 s giua hai lan doc
#define DHT_MAX_TRIES           3

#define WSN_N3_TEMP_LOW_C       18.0f        // Nguong canh bao N3 (bang 3.7)
#define WSN_N3_TEMP_HIGH_C      30.0f

#define PERMIT_JOIN_KEEP_OPEN   1            // 1: N3 luon mo lai cua so join; dat 0 sau khi N1, N2 da vao mang
#define PERMIT_JOIN_PERIOD_S    180
#define PERMIT_JOIN_REOPEN_MS   150000

static volatile bool is_joined = false;
static uint16_t packet_seq = 0;

/* ---------------- DHT11 ---------------- */
/* Gia tri trung voi ma loi gui trong flags (bit 3-5) va voi wsn_protocol.h */
typedef enum {
    DHT_OK              = 0,
    DHT_ERR_NO_RESPONSE = 1,   // Khong thay DHT keo DATA xuong sau tin hieu start: mat nguon, sai chan, dut day DATA, cam bien hong
    DHT_ERR_BUS_LOW     = 2,   // DATA bi giu muc thap truoc khi bat dau: chap GND, module hong
    DHT_ERR_TIMING      = 3,   // Co phan hoi nhung mat dong bo giua chung: day dai, nhieu, loi thoi gian
    DHT_ERR_CHECKSUM    = 4,   // Du 40 bit nhung sai checksum: nhieu hoac nguon yeu
} dht_status_t;
static bool sensor_detected = false;       // true neu doc duoc it nhat 1 lan gan day
static uint8_t consecutive_fail = 0;
#define SENSOR_LOST_AFTER_FAILS  3

/* Tra ve thoi gian (us) duong day o lai muc 'level'; -1 neu qua timeout_us. */
static int wait_while_level(gpio_num_t pin, int level, int timeout_us)
{
    int64_t t0 = esp_timer_get_time();
    while (gpio_get_level(pin) == level) {
        if ((esp_timer_get_time() - t0) > timeout_us) {
            return -1;
        }
    }
    return (int)(esp_timer_get_time() - t0);
}

static void dht_gpio_init(gpio_num_t pin)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,   // open-drain: ghi 1 la nha duong day, doc duoc muc thuc
        .pull_up_en = GPIO_PULLUP_ENABLE,    // nen co them dien tro keo len 4,7-10 kOhm ngoai
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
    gpio_set_level(pin, 1);
}

static dht_status_t dht11_read_once(gpio_num_t pin, float *temperature, float *humidity)
{
    uint8_t data[5] = {0};

    /* Kiem tra muc nghi: co keo len thi DATA phai o muc 1 */
    gpio_set_level(pin, 1);
    esp_rom_delay_us(200);
    if (gpio_get_level(pin) == 0) {
        return DHT_ERR_BUS_LOW;
    }

    /* Tin hieu bat dau: keo thap >= 18 ms roi nha */
    gpio_set_level(pin, 0);
    esp_rom_delay_us(20000);
    gpio_set_level(pin, 1);

    /* DHT keo thap khoang 20-40 us sau khi nha, sau do 80 us thap, 80 us cao */
    if (wait_while_level(pin, 1, 100) < 0) return DHT_ERR_NO_RESPONSE;   // khong co phan hoi nao
    if (wait_while_level(pin, 0, 120) < 0) return DHT_ERR_TIMING;
    if (wait_while_level(pin, 1, 120) < 0) return DHT_ERR_TIMING;

    for (int i = 0; i < 40; i++) {
        if (wait_while_level(pin, 0, 100) < 0) return DHT_ERR_TIMING;    // ~50 us thap
        int high_us = wait_while_level(pin, 1, 120);                      // 26-28 us = bit 0, ~70 us = bit 1
        if (high_us < 0) return DHT_ERR_TIMING;
        data[i / 8] <<= 1;
        if (high_us > 48) {
            data[i / 8] |= 1;
        }
    }

    if ((uint8_t)(data[0] + data[1] + data[2] + data[3]) != data[4]) {
        return DHT_ERR_CHECKSUM;
    }
    *humidity = data[0] + data[1] * 0.1f;
    *temperature = data[2] + data[3] * 0.1f;   // DHT11: do phan giai 1 C, sai so +-2 C
    return DHT_OK;
}

static dht_status_t dht11_read(gpio_num_t pin, float *temperature, float *humidity)
{
    dht_status_t res = DHT_ERR_NO_RESPONSE;
    for (int k = 0; k < DHT_MAX_TRIES; k++) {
        res = dht11_read_once(pin, temperature, humidity);
        if (res == DHT_OK) {
            return DHT_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(DHT_MIN_PERIOD_MS));
    }
    return res;
}

static void log_sensor_error(dht_status_t st)
{
    switch (st) {
    case DHT_ERR_NO_RESPONSE:
ESP_LOGE(TAG, "DHT11 KHONG PHAN HOI: kiem tra nguon 3.3V/GND, day DATA dung chan GPIO %d, dut day, hoac cam bien hong", DHT_GPIO_PIN);
        break;
    case DHT_ERR_BUS_LOW:
        ESP_LOGE(TAG, "DATA bi keo xuong 0 truoc khi doc: nghi chap DATA-GND hoac module hong");
        break;
    case DHT_ERR_TIMING:
        ESP_LOGE(TAG, "DHT11 co phan hoi nhung doc loi giua chung: day dai/nhieu hoac loi thoi gian");
        break;
    case DHT_ERR_CHECKSUM:
        ESP_LOGE(TAG, "Sai checksum: nhieu tren DATA hoac nguon yeu");
        break;
    default:
        break;
    }
}

/* Cap nhat trang thai phat hien cam bien va ghi log khi trang thai doi */
static void update_sensor_state(dht_status_t st)
{
    bool was = sensor_detected;
    if (st == DHT_OK) {
        consecutive_fail = 0;
        sensor_detected = true;
    } else if (consecutive_fail < 255) {
        consecutive_fail++;
        if (consecutive_fail >= SENSOR_LOST_AFTER_FAILS) {
            sensor_detected = false;
        }
    }
    if (sensor_detected != was) {
        ESP_LOGW(TAG, "[SENSOR] Trang thai DHT11: %s", sensor_detected ? "DA PHAT HIEN" : "MAT / KHONG PHAT HIEN");
    }
}

/* Thu cam bien luc khoi dong va bao ket qua */
static void sensor_boot_probe(void)
{
    float t, h;
    ESP_LOGI(TAG, "DATA idle level = %d (mong doi 1 khi co keo len)", gpio_get_level(DHT_GPIO_PIN));
    dht_status_t st = dht11_read(DHT_GPIO_PIN, &t, &h);
    update_sensor_state(st);
    if (st == DHT_OK) {
        ESP_LOGI(TAG, "[SENSOR] Phat hien DHT11 tai GPIO %d: T=%.1f C, RH=%.1f%%", DHT_GPIO_PIN, t, h);
    } else {
        ESP_LOGE(TAG, "[SENSOR] KHONG phat hien DHT11 tai GPIO %d (ma loi %d)", DHT_GPIO_PIN, (int)st);
        log_sensor_error(st);
    }
}

/* ---------------- Zigbee ---------------- */
static void bdb_start_top_level_commissioning_cb(uint8_t mode_mask)
{
    ESP_ERROR_CHECK(esp_zb_bdb_start_top_level_commissioning(mode_mask));
}

/* Mo cua so permit-join tren N3 (chi N3 va GW co the nhan nut con) */
static void open_join_window_cb(uint8_t unused)
{
    (void)unused;
    esp_zb_bdb_open_network(PERMIT_JOIN_PERIOD_S);
#if PERMIT_JOIN_KEEP_OPEN
    esp_zb_scheduler_alarm((esp_zb_callback_t)open_join_window_cb, 0, PERMIT_JOIN_REOPEN_MS);
#endif
}

void esp_zb_app_signal_handler(esp_zb_app_signal_t *signal_struct)
{
    uint32_t *p_sg_p = signal_struct->p_app_signal;
    esp_err_t err_status = signal_struct->esp_err_status;
    esp_zb_app_signal_type_t sig_type = *p_sg_p;

    switch (sig_type) {
    case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "Khoi tao Zigbee Router stack thanh cong");
        esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
        break;

    case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (err_status == ESP_OK) {
            if (esp_zb_bdb_is_factory_new()) {
                ESP_LOGI(TAG, "Thiet bi moi, tim mang Zigbee tren kenh %d...", WSN_ZIGBEE_CHANNEL);
esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
            } else {
                is_joined = true;
                ESP_LOGI(TAG, "Khoi dong lai, da co mang. PAN ID: 0x%04hx, Short Addr: 0x%04hx",
                         esp_zb_get_pan_id(), esp_zb_get_short_address());
                open_join_window_cb(0);
            }
        } else {
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_INITIALIZATION, 1000);
        }
        break;

    case ESP_ZB_BDB_SIGNAL_STEERING:
        if (err_status == ESP_OK) {
            is_joined = true;
            ESP_LOGI(TAG, "N3 da gia nhap mang. PAN ID: 0x%04hx, Short Addr: 0x%04hx",
                     esp_zb_get_pan_id(), esp_zb_get_short_address());
            open_join_window_cb(0);
        } else {
            is_joined = false;
            ESP_LOGW(TAG, "Chua thay mang, quet lai sau 2 s...");
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_NETWORK_STEERING, 2000);
        }
        break;

    case ESP_ZB_ZDO_SIGNAL_LEAVE:
        is_joined = false;
        ESP_LOGW(TAG, "N3 roi mang, quet lai...");
        esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                               ESP_ZB_BDB_MODE_NETWORK_STEERING, 1000);
        break;

    default:
        break;
    }
}

/* ---------------- Gui du lieu ---------------- */
static void send_telemetry_task(void *pvParameters)
{
    dht_gpio_init(DHT_GPIO_PIN);
    vTaskDelay(pdMS_TO_TICKS(2000));    // DHT11 on dinh sau khi cap nguon
    sensor_boot_probe();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(SEND_INTERVAL_MS));

        if (!is_joined) {
            continue;
        }

        float temp_c = 0.0f;
        float hum = 0.0f;
        dht_status_t st = dht11_read(DHT_GPIO_PIN, &temp_c, &hum);
        update_sensor_state(st);

        wsn_pkt_t pkt;
        pkt.node_id = NODE_ID_N3_RELAY_LAB;
        pkt.seq = packet_seq++;
        pkt.ts = (uint32_t)(esp_timer_get_time() / 1000ULL);
        pkt.vbat_mv = 3300;             // N3 cap nguon 5 V qua adapter, khong do pin

        if (st != DHT_OK) {
            log_sensor_error(st);
            pkt.temp_c_x100 = 0;   // GW/dashboard KHONG duoc coi 0 la nhiet do that khi co WSN_FLAG_SENSOR_ERR
            pkt.flags = WSN_FLAG_SENSOR_ERR | ((uint8_t)st << WSN_SENSOR_ERR_SHIFT);
        } else {
            pkt.temp_c_x100 = (int16_t)(temp_c * 100.0f);
            pkt.flags = 0x00;
            if (temp_c < WSN_N3_TEMP_LOW_C || temp_c > WSN_N3_TEMP_HIGH_C) {
                pkt.flags |= WSN_FLAG_ALARM;
            }
        }

        esp_zb_zcl_custom_cluster_cmd_req_t req = {
            .zcl_basic_cmd = {
                .dst_addr_u.addr_short = WSN_COORDINATOR_SHORT_ADDR,
                .dst_endpoint = WSN_ENDPOINT_ID,
.src_endpoint = WSN_ENDPOINT_ID,
            },
            .address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT,
            .profile_id = ESP_ZB_AF_HA_PROFILE_ID,
            .cluster_id = WSN_CUSTOM_CLUSTER_ID,
            .direction = ESP_ZB_ZCL_CMD_DIRECTION_TO_SRV,
            .custom_cmd_id = 0x00,
            .data = {
                .type = ESP_ZB_ZCL_ATTR_TYPE_SET,
                .size = sizeof(wsn_pkt_t),
                .value = &pkt,
            },
        };

        esp_zb_lock_acquire(portMAX_DELAY);
        esp_zb_zcl_custom_cluster_cmd_req(&req);
        esp_zb_lock_release();

        ESP_LOGI(TAG, "Da gui N3 -> GW | seq=%u, temp=%.1f C, hum=%.1f%%, flags=0x%02X",
                 pkt.seq, temp_c, hum, pkt.flags);
    }
}

static void esp_zb_task(void *pvParameters)
{
    esp_zb_cfg_t zb_nwk_cfg = {
        .esp_zb_role = ESP_ZB_DEVICE_TYPE_ROUTER,
        .install_code_policy = false,
        .nwk_cfg.zczr_cfg = {
            .max_children = 10,
        },
    };
    esp_zb_init(&zb_nwk_cfg);

    esp_zb_cluster_list_t *cluster_list = esp_zb_zcl_cluster_list_create();
    esp_zb_attribute_list_t *basic_cluster = esp_zb_basic_cluster_create(NULL);
    esp_zb_cluster_list_add_basic_cluster(cluster_list, basic_cluster, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_attribute_list_t *custom_cluster = esp_zb_zcl_attr_list_create(WSN_CUSTOM_CLUSTER_ID);
    esp_zb_cluster_list_add_custom_cluster(cluster_list, custom_cluster, ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE);

    esp_zb_ep_list_t *ep_list = esp_zb_ep_list_create();
    esp_zb_endpoint_config_t ep_cfg = {
        .endpoint = WSN_ENDPOINT_ID,
        .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = ESP_ZB_HA_RANGE_EXTENDER_DEVICE_ID,
        .app_device_version = 0,
    };
    esp_zb_ep_list_add_ep(ep_list, cluster_list, ep_cfg);

    esp_zb_device_register(ep_list);
    esp_zb_set_primary_network_channel_set(1 << WSN_ZIGBEE_CHANNEL);

    ESP_ERROR_CHECK(esp_zb_start(false));
    esp_zb_stack_main_loop();
}

void app_main(void)
{
    esp_zb_platform_config_t config = {
        .radio_config = {
            .radio_mode = ZB_RADIO_MODE_NATIVE,
        },
        .host_config = {
            .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE,
        },
    };
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_zb_platform_config(&config));

    xTaskCreate(esp_zb_task, "Zigbee_main", 4096, NULL, 5, NULL);
    xTaskCreate(send_telemetry_task, "Telemetry_N3", 4096, NULL, 4, NULL);
}
