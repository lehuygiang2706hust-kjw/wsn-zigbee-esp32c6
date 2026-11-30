#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "esp_zigbee_core.h"
#include "wsn_protocol.h"

static const char *TAG = "NODE_N3_DHT11";

#define DHT_GPIO_PIN        GPIO_NUM_4
#define SEND_INTERVAL_MS    5000

static bool is_joined = false;
static uint16_t packet_seq = 0;

/* Ham doc cam bien DHT11 truc tiep qua GPIO 4 */
static esp_err_t read_dht11(gpio_num_t pin, float *temperature, float *humidity)
{
    uint8_t data[5] = {0, 0, 0, 0, 0};

    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    gpio_set_level(pin, 0);
    esp_rom_delay_us(20000); // Keo thap >= 18ms de khoi dong DHT11
    gpio_set_level(pin, 1);
    esp_rom_delay_us(30);
    gpio_set_direction(pin, GPIO_MODE_INPUT);

    int timeout = 0;
    while (gpio_get_level(pin) == 1) {
        if (++timeout > 100) return ESP_ERR_TIMEOUT;
        esp_rom_delay_us(1);
    }
    timeout = 0;
    while (gpio_get_level(pin) == 0) {
        if (++timeout > 100) return ESP_ERR_TIMEOUT;
        esp_rom_delay_us(1);
    }
    timeout = 0;
    while (gpio_get_level(pin) == 1) {
        if (++timeout > 100) return ESP_ERR_TIMEOUT;
        esp_rom_delay_us(1);
    }

    for (int i = 0; i < 40; i++) {
        timeout = 0;
        while (gpio_get_level(pin) == 0) {
            if (++timeout > 100) return ESP_ERR_TIMEOUT;
            esp_rom_delay_us(1);
        }
        int high_us = 0;
        while (gpio_get_level(pin) == 1) {
            if (++high_us > 100) return ESP_ERR_TIMEOUT;
            esp_rom_delay_us(1);
        }
        data[i / 8] <<= 1;
        if (high_us > 40) {
            data[i / 8] |= 1;
        }
    }

    if ((uint8_t)(data[0] + data[1] + data[2] + data[3]) != data[4]) {
        return ESP_ERR_INVALID_CRC;
    }

    *humidity = data[0] + data[1] * 0.1f;
    *temperature = data[2] + data[3] * 0.1f;
    return ESP_OK;
}

static void bdb_start_top_level_commissioning_cb(uint8_t mode_mask)
{
    ESP_ERROR_CHECK(esp_zb_bdb_start_top_level_commissioning(mode_mask));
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
            ESP_LOGI(TAG, "Tim mang Zigbee tren Kenh %d...", WSN_ZIGBEE_CHANNEL);
            esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
        } else {
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_INITIALIZATION, 1000);
        }
        break;
    case ESP_ZB_BDB_SIGNAL_STEERING:
        if (err_status == ESP_OK) {
            is_joined = true;
            ESP_LOGI(TAG, "Node N3 da gia nhap mang! PAN ID: 0x%04hx, Short Addr: 0x%04hx",
                     esp_zb_get_pan_id(), esp_zb_get_short_address());
            esp_zb_bdb_open_network(180);
        } else {
            is_joined = false;
            ESP_LOGW(TAG, "Chua thay mang, thu quet lai sau 2s...");
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_NETWORK_STEERING, 2000);
        }
        break;
    default:
        break;
    }
}

static void send_telemetry_task(void *pvParameters)
{
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(SEND_INTERVAL_MS));

        if (!is_joined) {
            continue;
        }

        float temp_c = 0.0f;
        float hum = 0.0f;
        esp_err_t res = read_dht11(DHT_GPIO_PIN, &temp_c, &hum);

        wsn_pkt_t pkt;
        pkt.node_id = NODE_ID_N3_RELAY_LAB;
        pkt.seq = packet_seq++;
        pkt.ts = (uint32_t)(esp_timer_get_time() / 1000ULL);
        pkt.vbat_mv = 3300;

        if (res != ESP_OK) {
            ESP_LOGW(TAG, "Loi doc DHT11 tai GPIO %d (%s), gui goi bao loi...",
                     DHT_GPIO_PIN, esp_err_to_name(res));
            pkt.temp_c_x100 = 0;
            pkt.flags = WSN_FLAG_SENSOR_ERR;
        } else {
            pkt.temp_c_x100 = (int16_t)(temp_c * 100.0f);
            pkt.flags = 0x00;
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

        ESP_LOGI(TAG, "Da gui N3 (DHT11) -> GW | seq=%u, temp=%.1f C, hum=%.1f%%, flags=0x%02X",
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