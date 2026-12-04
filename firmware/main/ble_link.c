#include "ble_link.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);

static const char *TAG = "paper_ble";
static uint16_t downlink;
static uint8_t own_type;
static char name[18];
static QueueHandle_t commands;
static wire_stream_t incoming;
static atomic_uint current;
static atomic_bool subscribed;
static atomic_uint pair_until;
static uint16_t generation;
static paper_request_t queued;

#define FRAME_UUID(short_id) BLE_UUID128_INIT(0xf4,0x87,0x21,0xf0,0x25,0x4c,0xec,0xa0,0x34,0x43,0x9c,0xb1,short_id,0x9e,0x88,0x7d)
static const ble_uuid128_t service_uuid = FRAME_UUID(0x92);
static const ble_uuid128_t write_uuid = FRAME_UUID(0x93);
static const ble_uuid128_t notify_uuid = FRAME_UUID(0x94);

static uint32_t seconds(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

void ble_open_pairing(void)
{
    atomic_store(&pair_until, seconds() + 120);
    printf("Pairing window open for 120 seconds. Connect from WeChat and enter the code printed here.\n");
    uint32_t connection = atomic_load(&current);
    if (connection && !ble_link_secure(connection)) ble_gap_security_initiate((uint16_t)connection);
}

bool ble_link_secure(uint32_t connection)
{
    if (connection == 0 || connection != atomic_load(&current)) return false;
    struct ble_gap_conn_desc info;
    return ble_gap_conn_find((uint16_t)connection, &info) == 0 &&
           info.sec_state.encrypted && info.sec_state.authenticated && info.sec_state.bonded;
}

static bool receive_record(uint8_t kind, uint16_t id, const uint8_t *body, size_t size)
{
    queued.connection = atomic_load(&current);
    queued.id = id;
    queued.kind = kind;
    queued.size = size;
    memcpy(queued.body, body, size);
    queued.body[size] = 0;
    bool accepted = xQueueSend(commands, &queued, 0) == pdPASS;
    explicit_bzero(queued.body, size);
    return accepted;
}

static int handle_write(uint16_t connection, uint16_t attr,
                        struct ble_gatt_access_ctxt *access, void *arg)
{
    (void)attr;
    (void)arg;
    uint32_t session = atomic_load(&current);
    if (access->op != BLE_GATT_ACCESS_OP_WRITE_CHR || (uint16_t)session != connection ||
        !ble_link_secure(session)) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    uint16_t size = OS_MBUF_PKTLEN(access->om);
    uint8_t bytes[247];
    if (size > sizeof(bytes) || os_mbuf_copydata(access->om, 0, size, bytes) != 0)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    bool accepted = wire_feed(&incoming, bytes, size, receive_record);
    explicit_bzero(bytes, size);
    if (!incoming.used) explicit_bzero(incoming.bytes, sizeof(incoming.bytes));
    return accepted ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static int handle_notify(uint16_t connection, uint16_t attr,
                         struct ble_gatt_access_ctxt *access, void *arg)
{
    (void)connection; (void)attr; (void)access; (void)arg;
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &service_uuid.u,
        .characteristics = (const struct ble_gatt_chr_def[]) {
            {
                .uuid = &write_uuid.u, .access_cb = handle_write,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN,
                .min_key_size = 16,
            },
            {
                .uuid = &notify_uuid.u, .access_cb = handle_notify,
                .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &downlink,
            },
            {0},
        },
    },
    {0},
};

static int gap_event(struct ble_gap_event *event, void *arg);

static void advertise(void)
{
    struct ble_hs_adv_fields packet = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service_uuid,
        .num_uuids128 = 1,
        .uuids128_is_complete = 1,
    };
    int error = ble_gap_adv_set_fields(&packet);
    struct ble_hs_adv_fields scan = {
        .name = (const uint8_t *)name,
        .name_len = strlen(name),
        .name_is_complete = 1,
    };
    if (!error) error = ble_gap_adv_rsp_set_fields(&scan);
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = 320,
        .itvl_max = 480,
    };
    if (!error) error = ble_gap_adv_start(own_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (error) ESP_LOGW(TAG, "advertise rc=%d", error);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status) {
            advertise();
            break;
        }
        if (++generation == 0) ++generation;
        atomic_store(&current, ((uint32_t)generation << 16) | event->connect.conn_handle);
        atomic_store(&subscribed, false);
        (void)ble_gap_security_initiate(event->connect.conn_handle);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        atomic_store(&current, 0);
        atomic_store(&subscribed, false);
        explicit_bzero(&incoming, sizeof(incoming));
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == downlink)
            atomic_store(&subscribed, event->subscribe.cur_notify);
        break;
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        int stored = 0;
        int error = ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &stored);
        if (error || stored || seconds() >= atomic_load(&pair_until) ||
            event->passkey.params.action != BLE_SM_IOACT_DISP) {
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        struct ble_sm_io passkey = {
            .action = BLE_SM_IOACT_DISP,
            .passkey = esp_random() % 1000000,
        };
        printf("Bluetooth pairing code: %06" PRIu32 "\n", passkey.passkey);
        (void)ble_sm_inject_io(event->passkey.conn_handle, &passkey);
        break;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (!atomic_load(&current)) advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void ready(void)
{
    uint8_t address[6];
    if (ble_hs_id_infer_auto(0, &own_type) ||
        ble_hs_id_copy_addr(own_type, address, NULL)) {
        ESP_LOGE(TAG, "could not read BLE address");
        return;
    }
    snprintf(name, sizeof(name), "PaperFrame-%02X%02X", address[1], address[0]);
    ble_svc_gap_device_name_set(name);
    advertise();
    ESP_LOGI(TAG, "advertising %s", name);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t ble_link_init(void)
{
    commands = xQueueCreate(2, sizeof(paper_request_t));
    if (!commands) return ESP_ERR_NO_MEM;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return ESP_FAIL;
    ble_hs_cfg.sync_cb = ready;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    if (ble_att_set_preferred_mtu(247)) return ESP_FAIL;
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

bool ble_link_receive(paper_request_t *request)
{
    return xQueueReceive(commands, request, portMAX_DELAY) == pdPASS;
}

void ble_link_reply(const paper_request_t *request, const char *json)
{
    uint8_t packet[WIRE_HEADER + 512];
    size_t size = strlen(json);
    if (size > sizeof(packet) - WIRE_HEADER) return;
    wire_header(packet, WIRE_REPLY, request->id, size);
    memcpy(packet + WIRE_HEADER, json, size);
    size += WIRE_HEADER;
    uint16_t handle = (uint16_t)request->connection;
    uint16_t mtu = ble_att_mtu(handle);
    const size_t max = mtu > 3 ? mtu - 3 : 20;
    for (size_t offset = 0; offset < size;) {
        if (!ble_link_secure(request->connection) || !atomic_load(&subscribed)) return;
        size_t count = size - offset;
        if (count > max) count = max;
        bool sent = false;
        for (unsigned tries = 0; tries < 12 && ble_link_secure(request->connection); ++tries) {
            struct os_mbuf *buffer = ble_hs_mbuf_from_flat(packet + offset, count);
            if (buffer && ble_gatts_notify_custom(handle, downlink, buffer) == 0) {
                sent = true;
                break;
            }
            vTaskDelay(1);
        }
        if (!sent) return;
        offset += count;
    }
}
