#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_zigbee_core.h"
#include "wsn_protocol.h"

static const char *TAG = "GW_COORD";

// Bo nho dem luu SEQ gan nhat cua 4 nut (N1..N4) de loc trung lap
static int32_t last_seq[5] = {-1, -1, -1, -1, -1};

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
        ESP_LOGI(TAG, "Khoi tao Zigbee stack thanh cong");
        esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
        break;
    case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (err_status == ESP_OK) {
            ESP_LOGI(TAG, "Khoi dong Gateway Coordinator (Kenh %d)...", WSN_ZIGBEE_CHANNEL);
            esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_FORMATION);
        } else {
            ESP_LOGW(TAG, "Khoi dong that bai (%s), thu lai...", esp_err_to_name(err_status));
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_INITIALIZATION, 1000);
        }
        break;
    case ESP_ZB_BDB_SIGNAL_FORMATION:
        if (err_status == ESP_OK) {
            ESP_LOGI(TAG, "Da tao mang thanh cong! PAN ID: 0x%04hx, Kenh: %d",
                     esp_zb_get_pan_id(), esp_zb_get_current_channel());
            esp_zb_bdb_open_network(180);
        } else {
            esp_zb_scheduler_alarm((esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                                   ESP_ZB_BDB_MODE_NETWORK_FORMATION, 1000);
        }
        break;
    case ESP_ZB_ZDO_SIGNAL_DEVICE_ANNCE: {
        esp_zb_zdo_signal_device_annce_params_t *dev_annce =
            (esp_zb_zdo_signal_device_annce_params_t *)esp_zb_app_signal_get_params(p_sg_p);
        ESP_LOGI(TAG, "Co thiet bi moi gia nhap mang! Short Addr: 0x%04hx", dev_annce->device_short_addr);
        esp_zb_bdb_open_network(180);
        break;
    }
    default:
        break;
    }
}

static esp_err_t zb_custom_cluster_cmd_handler(const esp_zb_zcl_custom_cluster_command_message_t *message)
{
     ESP_LOGI(TAG, "RX custom cmd: cluster=0x%04X size=%d status=%d",
             message ? message->info.cluster : 0,
             message ? message->data.size : -1,
             message ? message->info.status : -1);
    if (!message || message->info.status != ESP_ZB_ZCL_STATUS_SUCCESS) {
        return ESP_FAIL;
    }

    if (message->info.cluster == WSN_CUSTOM_CLUSTER_ID && message->data.size == sizeof(wsn_pkt_t)) {
        wsn_pkt_t pkt;
        memcpy(&pkt, message->data.value, sizeof(wsn_pkt_t));

        if (pkt.node_id >= 1 && pkt.node_id <= 4) {
            bool is_dup = (last_seq[pkt.node_id] == (int32_t)pkt.seq);
            last_seq[pkt.node_id] = pkt.seq;

            float temp_c = pkt.temp_c_x100 / 100.0f;
            uint16_t src_addr = message->info.src_address.u.short_addr;

            printf("{\"node_id\":%u,\"seq\":%u,\"ts\":%lu,\"temp\":%.2f,\"vbat\":%u,\"flags\":%u,\"src_addr\":\"0x%04X\",\"dup\":%d}\n",
                   pkt.node_id,
                   pkt.seq,
                   (unsigned long)pkt.ts,
                   temp_c,
                   pkt.vbat_mv,
                   pkt.flags,
                   src_addr,
                   is_dup ? 1 : 0);
            fflush(stdout);
        }
    }
    return ESP_OK;
}

static esp_err_t zb_action_handler(esp_zb_core_action_callback_id_t callback_id, const void *message)
{
     ESP_LOGI(TAG, "ZB callback_id=0x%04x", (unsigned)callback_id);
    if (callback_id == ESP_ZB_CORE_CMD_CUSTOM_CLUSTER_REQ_CB_ID) {
        return zb_custom_cluster_cmd_handler((const esp_zb_zcl_custom_cluster_command_message_t *)message);
    }
    return ESP_OK;
}

static void esp_zb_task(void *pvParameters)
{
    esp_zb_cfg_t zb_nwk_cfg = {
        .esp_zb_role = ESP_ZB_DEVICE_TYPE_COORDINATOR,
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
    esp_zb_cluster_list_add_custom_cluster(cluster_list, custom_cluster, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_ep_list_t *ep_list = esp_zb_ep_list_create();
    esp_zb_endpoint_config_t ep_cfg = {
        .endpoint = WSN_ENDPOINT_ID,
        .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = ESP_ZB_HA_COMBINED_INTERFACE_DEVICE_ID,
        .app_device_version = 0,
    };
    esp_zb_ep_list_add_ep(ep_list, cluster_list, ep_cfg);

    esp_zb_device_register(ep_list);
    esp_zb_core_action_handler_register(zb_action_handler);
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
}