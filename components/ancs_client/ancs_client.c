#include "ancs_client.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "ancs";

static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0xd0, 0x00, 0x2d, 0x12, 0x1e, 0x4b, 0x0f, 0xa4, 0x99, 0x4e, 0xce, 0xb5, 0x31, 0xf4, 0x05, 0x79);
static const ble_uuid128_t notification_uuid = BLE_UUID128_INIT(
    0xbd, 0x1d, 0xa2, 0x99, 0xe6, 0x25, 0x58, 0x8c, 0xd9, 0x42, 0x01, 0x63, 0x0d, 0x12, 0xbf, 0x9f);
static const ble_uuid128_t control_uuid = BLE_UUID128_INIT(
    0xd9, 0xd9, 0xaa, 0xfd, 0xbd, 0x9b, 0x21, 0x98, 0xa8, 0x49, 0xe1, 0x45, 0xf3, 0xd8, 0xd1, 0x69);
static const ble_uuid128_t data_uuid = BLE_UUID128_INIT(
    0xfb, 0x7b, 0x7c, 0xce, 0x6a, 0xb3, 0x44, 0xbe, 0xb5, 0x4b, 0xd6, 0x24, 0xe9, 0xc6, 0xea, 0x22);

enum {
    NOTIFICATION_ADDED = 0,
    NOTIFICATION_MODIFIED = 1,
    EVENT_FLAG_PREEXISTING = 1 << 2,
    GET_ATTRIBUTES = 0,
    GET_APP_ATTRIBUTES = 1,
    APP_ATTRIBUTE_DISPLAY_NAME = 0,
    ATTRIBUTE_APP_ID = 0,
    ATTRIBUTE_TITLE = 1,
    ATTRIBUTE_SUBTITLE = 2,
    ATTRIBUTE_MESSAGE = 3,
    ATTRIBUTE_DATE = 5,
    MAX_QUEUED_REQUESTS = 64,
    APP_NAME_CACHE_CAPACITY = 16,
    SETUP_RETRY_MS = 2500,
    RESPONSE_TIMEOUT_MS = 5000,
};

typedef struct {
    uint16_t value;
    uint16_t end;
    uint16_t cccd;
} ancs_characteristic_t;

typedef struct {
    uint32_t uid;
    uint32_t event_index;
    uint8_t category;
    uint8_t event_flags;
    bool is_new;
} ancs_request_t;

typedef struct {
    char app_id[ANCS_APP_ID_CAPACITY];
    char display_name[ANCS_APP_NAME_CAPACITY];
} app_name_entry_t;

static uint8_t address_type;
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t service_start;
static uint16_t service_end;
static uint16_t control_handle;
static ancs_characteristic_t notification_source;
static ancs_characteristic_t data_source;
static ancs_characteristic_t *previous_characteristic;
static bool encrypted;
static bool discovering;
static bool ready;
static struct ble_npl_callout setup_retry;
static struct ble_npl_callout response_timeout;
static struct ble_npl_event pairing_reset_event;
static ancs_notification_cb_t on_notification;
static ancs_state_cb_t on_state;

static ancs_request_t queue[MAX_QUEUED_REQUESTS];
static size_t queue_length;
static _Atomic uint32_t event_index;
static ancs_request_t current;
static bool awaiting_response;
static bool write_pending;
static uint8_t response[1536];
static size_t response_length;
static app_name_entry_t app_names[APP_NAME_CACHE_CAPACITY];
static size_t next_app_slot;
static app_name_entry_t *pending_app;
static app_name_entry_t *requested_app;
static ancs_app_name_cb_t on_app_name;
static bool app_name_lookup_disabled;

static int gap_event(struct ble_gap_event *event, void *arg);
static void discover_service(void);
static void subscribe_source(ancs_characteristic_t *source);
static void request_next(void);

void ble_store_config_init(void);

static uint32_t read_uid(const uint8_t *wire)
{
    return (uint32_t)wire[0] | ((uint32_t)wire[1] << 8) |
           ((uint32_t)wire[2] << 16) | ((uint32_t)wire[3] << 24);
}

static void reset_session(void)
{
    ble_npl_callout_stop(&setup_retry);
    ble_npl_callout_stop(&response_timeout);
    connection = BLE_HS_CONN_HANDLE_NONE;
    encrypted = false;
    discovering = false;
    ready = false;
    queue_length = 0;
    atomic_store_explicit(&event_index, 0, memory_order_relaxed);
    awaiting_response = false;
    write_pending = false;
    response_length = 0;
    memset(app_names, 0, sizeof(app_names));
    next_app_slot = 0;
    pending_app = NULL;
    requested_app = NULL;
}

static void retry_setup(const char *operation, int status)
{
    discovering = false;
    ESP_LOGW(TAG, "%s (%d); retrying ANCS discovery", operation, status);
    ble_npl_callout_reset(&setup_retry, ble_npl_time_ms_to_ticks32(SETUP_RETRY_MS));
}

static int on_subscribed(uint16_t handle, const struct ble_gatt_error *error,
                         struct ble_gatt_attr *attr, void *arg)
{
    if (handle != connection) {
        return 0;
    }
    if (error->status != 0) {
        retry_setup("Subscription needs notification sharing authorization", error->status);
    } else if (arg == &data_source) {
        subscribe_source(&notification_source);
    } else {
        discovering = false;
        ready = true;
        ESP_LOGI(TAG, "ANCS ready; waiting for iPhone notifications");
        on_state(ANCS_CONNECTED);
        request_next();
    }
    return 0;
}

static int on_descriptor(uint16_t handle, const struct ble_gatt_error *error,
                         uint16_t characteristic_handle, const struct ble_gatt_dsc *dsc, void *arg)
{
    if (handle != connection) {
        return 0;
    }
    ancs_characteristic_t *source = arg;
    if (error->status == 0) {
        if (ble_uuid_cmp(&dsc->uuid.u, BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16)) == 0) {
            source->cccd = dsc->handle;
        }
    } else if (error->status == BLE_HS_EDONE && source->cccd) {
        const uint8_t enable[] = {1, 0};
        int rc = ble_gattc_write_flat(handle, source->cccd, enable, sizeof(enable), on_subscribed, source);
        if (rc != 0) {
            retry_setup("Could not subscribe", rc);
        }
    } else {
        retry_setup("Could not find a notification descriptor", error->status);
    }
    return 0;
}

static void subscribe_source(ancs_characteristic_t *source)
{
    if (source->end <= source->value) {
        retry_setup("Missing descriptor range", BLE_HS_ENOENT);
        return;
    }
    int rc = ble_gattc_disc_all_dscs(connection, source->value, source->end, on_descriptor, source);
    if (rc != 0) {
        retry_setup("Could not discover descriptors", rc);
    }
}

static int on_characteristic(uint16_t handle, const struct ble_gatt_error *error,
                             const struct ble_gatt_chr *characteristic, void *arg)
{
    if (handle != connection) {
        return 0;
    }
    if (error->status == 0) {
        if (previous_characteristic) {
            previous_characteristic->end = characteristic->def_handle - 1;
        }
        previous_characteristic = NULL;
        if (ble_uuid_cmp(&characteristic->uuid.u, &notification_uuid.u) == 0) {
            previous_characteristic = &notification_source;
        } else if (ble_uuid_cmp(&characteristic->uuid.u, &data_uuid.u) == 0) {
            previous_characteristic = &data_source;
        } else if (ble_uuid_cmp(&characteristic->uuid.u, &control_uuid.u) == 0) {
            control_handle = characteristic->val_handle;
        }
        if (previous_characteristic) {
            previous_characteristic->value = characteristic->val_handle;
            previous_characteristic->end = service_end;
        }
    } else if (error->status == BLE_HS_EDONE && notification_source.value && data_source.value && control_handle) {
        subscribe_source(&data_source);
    } else {
        retry_setup("Could not find all ANCS characteristics", error->status);
    }
    return 0;
}

static int on_service(uint16_t handle, const struct ble_gatt_error *error,
                      const struct ble_gatt_svc *service, void *arg)
{
    if (handle != connection) {
        return 0;
    }
    if (error->status == 0) {
        service_start = service->start_handle;
        service_end = service->end_handle;
    } else if (error->status == BLE_HS_EDONE && service_start) {
        int rc = ble_gattc_disc_all_chrs(handle, service_start, service_end, on_characteristic, NULL);
        if (rc != 0) {
            retry_setup("Could not discover ANCS characteristics", rc);
        }
    } else {
        retry_setup("ANCS is not exposed by the phone yet", error->status);
    }
    return 0;
}

static void discover_service(void)
{
    if (connection == BLE_HS_CONN_HANDLE_NONE || !encrypted || discovering || ready) {
        return;
    }
    discovering = true;
    on_state(ANCS_SUBSCRIBING);
    service_start = 0;
    service_end = 0;
    control_handle = 0;
    data_source = (ancs_characteristic_t){0};
    notification_source = (ancs_characteristic_t){0};
    previous_characteristic = NULL;
    int rc = ble_gattc_disc_svc_by_uuid(connection, &service_uuid.u, on_service, NULL);
    if (rc != 0) {
        retry_setup("Could not start ANCS discovery", rc);
    }
}

static void on_setup_retry(struct ble_npl_event *event)
{
    discover_service();
}

static void on_response_timeout(struct ble_npl_event *event)
{
    if (connection != BLE_HS_CONN_HANDLE_NONE && (awaiting_response || write_pending)) {
        if (requested_app) {
            // Avoid retrying the optional lookup after reconnecting to recover the stream.
            app_name_lookup_disabled = true;
        }
        ESP_LOGW(TAG, "Incomplete ANCS response; reconnect to start a fresh stream");
        ready = false;
        ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static int on_request_written(uint16_t handle, const struct ble_gatt_error *error,
                              struct ble_gatt_attr *attr, void *arg)
{
    if (handle != connection) {
        return 0;
    }
    write_pending = false;
    if (error->status != 0) {
        if (requested_app) {
            ESP_LOGW(TAG, "iPhone refused app display name for %s (%d)", requested_app->app_id, error->status);
        } else {
            ESP_LOGW(TAG, "iPhone refused notification %" PRIu32 " attributes (%d)", current.uid, error->status);
        }
        awaiting_response = false;
    }
    if (!awaiting_response) {
        ble_npl_callout_stop(&response_timeout);
        request_next();
    }
    return 0;
}

static void write_request(const uint8_t *command, size_t length)
{
    response_length = 0;
    const int rc = ble_gattc_write_flat(connection, control_handle, command, length, on_request_written, NULL);
    if (rc == 0) {
        awaiting_response = true;
        write_pending = true;
        ble_npl_callout_reset(&response_timeout, ble_npl_time_ms_to_ticks32(RESPONSE_TIMEOUT_MS));
    } else {
        ESP_LOGW(TAG, "Could not send ANCS command %u (%d)", command[0], rc);
    }
}

static void request_next(void)
{
    while (ready && !awaiting_response && !write_pending) {
        requested_app = pending_app;
        pending_app = NULL;
        if (requested_app) {
            uint8_t command[ANCS_APP_ID_CAPACITY + 2] = {GET_APP_ATTRIBUTES};
            const size_t id_length = strlen(requested_app->app_id) + 1;
            memcpy(command + 1, requested_app->app_id, id_length);
            command[id_length + 1] = APP_ATTRIBUTE_DISPLAY_NAME;
            write_request(command, id_length + 2);
            continue;
        }
        if (!queue_length) {
            return;
        }

        current = queue[0];
        --queue_length;
        memmove(queue, queue + 1, queue_length * sizeof(queue[0]));
        const uint8_t command[] = {
            GET_ATTRIBUTES, current.uid, current.uid >> 8, current.uid >> 16, current.uid >> 24,
            ATTRIBUTE_APP_ID, ATTRIBUTE_TITLE, 160, 0, ATTRIBUTE_SUBTITLE, 160, 0,
            ATTRIBUTE_MESSAGE, 0, 2, ATTRIBUTE_DATE,
        };
        write_request(command, sizeof(command));
    }
}

const char *ancs_client_app_name(const char *app_id, ancs_app_name_cb_t callback)
{
    if (!app_id[0]) {
        return "";
    }
    for (size_t i = 0; i < APP_NAME_CACHE_CAPACITY; ++i) {
        if (strcmp(app_names[i].app_id, app_id) == 0) {
            return app_names[i].display_name;
        }
    }
    if (!callback || pending_app || app_name_lookup_disabled || strlen(app_id) >= ANCS_APP_ID_CAPACITY) {
        return "";
    }

    pending_app = &app_names[next_app_slot];
    next_app_slot = (next_app_slot + 1) % APP_NAME_CACHE_CAPACITY;
    strcpy(pending_app->app_id, app_id);
    pending_app->display_name[0] = '\0';
    on_app_name = callback;
    return "";
}

static void queue_notification(const struct os_mbuf *packet)
{
    uint8_t event[8];
    if (OS_MBUF_PKTLEN(packet) != sizeof(event) || os_mbuf_copydata(packet, 0, sizeof(event), event) != 0) {
        return;
    }
    const ancs_request_t request = {
        .uid = read_uid(event + 4),
        .event_index = atomic_fetch_add_explicit(&event_index, 1, memory_order_relaxed) + 1,
        .category = event[2],
        .event_flags = event[1],
        .is_new = event[0] == NOTIFICATION_ADDED && (event[1] & EVENT_FLAG_PREEXISTING) == 0,
    };
    ESP_LOGI(TAG, "Notification event #%" PRIu32 " uid=%" PRIu32 " type=%u flags=0x%02x preexisting=%u",
             request.event_index, request.uid, event[0], request.event_flags,
             (unsigned)((request.event_flags & EVENT_FLAG_PREEXISTING) != 0));
    if (event[0] != NOTIFICATION_ADDED && event[0] != NOTIFICATION_MODIFIED) {
        return;
    }
    if (queue_length == MAX_QUEUED_REQUESTS) {
        ESP_LOGW(TAG, "Skipped attributes for event #%" PRIu32 ": request queue full", queue[0].event_index);
        --queue_length;
        memmove(queue, queue + 1, queue_length * sizeof(queue[0]));
    }
    queue[queue_length++] = request;
    request_next();
}

static void copy_text(char *destination, size_t capacity, const uint8_t *text, size_t length)
{
    size_t count = length < capacity ? length : capacity - 1;
    while (count != 0 && count < length && (text[count] & 0xc0) == 0x80) {
        --count;
    }
    memcpy(destination, text, count);
    destination[count] = '\0';
}

static void response_complete(void)
{
    awaiting_response = false;
    if (!write_pending) {
        ble_npl_callout_stop(&response_timeout);
        request_next();
    }
}

static void receive_app_name(void)
{
    const size_t id_length = strlen(requested_app->app_id) + 1;
    const size_t offset = 1 + id_length;
    if (response_length < offset + 3 || response[0] != GET_APP_ATTRIBUTES ||
        memcmp(response + 1, requested_app->app_id, id_length) != 0 ||
        response[offset] != APP_ATTRIBUTE_DISPLAY_NAME) {
        return;
    }

    const size_t length = response[offset + 1] | ((size_t)response[offset + 2] << 8);
    if (length > response_length - offset - 3) {
        return;
    }
    copy_text(requested_app->display_name, sizeof(requested_app->display_name), response + offset + 3, length);
    if (requested_app->display_name[0]) {
        ESP_LOGI(TAG, "App display name for %s: %s", requested_app->app_id, requested_app->display_name);
        on_app_name(requested_app->app_id, requested_app->display_name);
    }
    response_complete();
}

static void receive_attributes(const struct os_mbuf *packet)
{
    if (!awaiting_response) {
        return;
    }
    const size_t length = OS_MBUF_PKTLEN(packet);
    if (length > sizeof(response) - response_length ||
        os_mbuf_copydata(packet, 0, length, response + response_length) != 0) {
        ESP_LOGW(TAG, "ANCS response exceeded the receive buffer");
        return;
    }
    response_length += length;
    if (requested_app) {
        receive_app_name();
        return;
    }
    if (response_length < 5 || response[0] != GET_ATTRIBUTES || read_uid(response + 1) != current.uid) {
        return;
    }

    size_t offset = 5;
    static ancs_notification_t notification;
    notification.uid = current.uid;
    notification.event_index = current.event_index;
    notification.category = current.category;
    notification.event_flags = current.event_flags;
    notification.is_new = current.is_new;
    const uint8_t attributes[] = {ATTRIBUTE_APP_ID, ATTRIBUTE_TITLE, ATTRIBUTE_SUBTITLE,
                                  ATTRIBUTE_MESSAGE, ATTRIBUTE_DATE};
    char *const fields[] = {notification.app_id, notification.title, notification.subtitle,
                            notification.message, notification.date};
    const size_t capacities[] = {sizeof(notification.app_id), sizeof(notification.title),
                                 sizeof(notification.subtitle), sizeof(notification.message), sizeof(notification.date)};

    for (size_t attribute = 0; attribute < sizeof(fields) / sizeof(fields[0]); ++attribute) {
        if (response_length - offset < 3 || response[offset] != attributes[attribute]) {
            return;
        }
        size_t field_length = response[offset + 1] | ((size_t)response[offset + 2] << 8);
        offset += 3;
        if (field_length > response_length - offset) {
            return;
        }
        copy_text(fields[attribute], capacities[attribute], response + offset, field_length);
        offset += field_length;
    }

    ESP_LOGI(TAG, "Received notification %" PRIu32 " event=#%" PRIu32 " app=%s date=%s (title %u bytes, message %u bytes)",
             notification.uid, notification.event_index, notification.app_id,
             notification.date[0] ? notification.date : "unavailable",
             (unsigned)strlen(notification.title), (unsigned)strlen(notification.message));
    on_notification(&notification);
    response_complete();
}

static void start_advertising(void)
{
    on_state(ANCS_WAITING);
    // Service solicitation tells the iPhone this peripheral consumes ANCS.
    uint8_t advertisement[BLE_HS_ADV_MAX_SZ] = {
        2, BLE_HS_ADV_TYPE_FLAGS, BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        17, BLE_HS_ADV_TYPE_SOL_UUIDS128,
    };
    memcpy(advertisement + 5, service_uuid.value, sizeof(service_uuid.value));
    size_t advertisement_length = 5 + sizeof(service_uuid.value);
    const char *name = ble_svc_gap_device_name();
    const size_t name_length = strlen(name);
    struct ble_hs_adv_fields scan_response = {0};
    if (name_length + 2 <= sizeof(advertisement) - advertisement_length) {
        advertisement[advertisement_length++] = name_length + 1;
        advertisement[advertisement_length++] = BLE_HS_ADV_TYPE_COMP_NAME;
        memcpy(advertisement + advertisement_length, name, name_length);
        advertisement_length += name_length;
    } else {
        scan_response.name = (const uint8_t *)name;
        scan_response.name_len = name_length;
        scan_response.name_is_complete = 1;
    }
    const struct ble_gap_adv_params parameters = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    int rc = ble_gap_adv_set_data(advertisement, advertisement_length);
    if (rc == 0 && scan_response.name) {
        rc = ble_gap_adv_rsp_set_fields(&scan_response);
    }
    if (rc == 0) {
        rc = ble_gap_adv_start(address_type, NULL, BLE_HS_FOREVER, &parameters, gap_event, NULL);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "Could not advertise (%d)", rc);
    } else {
        ESP_LOGI(TAG, "Advertising %s", name);
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        if (event->connect.status != 0) {
            start_advertising();
            break;
        }
        connection = event->connect.conn_handle;
        struct ble_gap_conn_desc description;
        if (encrypted || (ble_gap_conn_find(connection, &description) == 0 && description.sec_state.encrypted)) {
            encrypted = true;
            discover_service();
            break;
        }
        on_state(ANCS_PAIRING);
        ESP_LOGI(TAG, "BLE connected; requesting pairing or link encryption");
        int rc = ble_gap_security_initiate(connection);
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            ESP_LOGW(TAG, "Could not initiate pairing (%d)", rc);
            ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    }
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (connection != BLE_HS_CONN_HANDLE_NONE && event->enc_change.conn_handle != connection) {
            break;
        }
        if (event->enc_change.status == 0) {
            // A bonded peer can finish encryption before the connect callback.
            connection = event->enc_change.conn_handle;
            encrypted = true;
            ESP_LOGI(TAG, "Link encrypted; discovering ANCS");
            discover_service();
        } else {
            ESP_LOGW(TAG, "Pairing or encryption failed (%d)", event->enc_change.status);
            ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    case BLE_GAP_EVENT_NOTIFY_RX:
        if (event->notify_rx.attr_handle == notification_source.value) {
            queue_notification(event->notify_rx.om);
        } else if (event->notify_rx.attr_handle == data_source.value) {
            receive_attributes(event->notify_rx.om);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "BLE disconnected (%d)", event->disconnect.reason);
        reset_session();
        start_advertising();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertising();
        break;
    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    if (ble_hs_util_ensure_addr(0) == 0 && ble_hs_id_infer_auto(0, &address_type) == 0) {
        start_advertising();
    } else {
        ESP_LOGE(TAG, "Could not initialize the BLE address");
    }
}

static void on_reset(int reason)
{
    reset_session();
    ESP_LOGW(TAG, "BLE host reset (%d)", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void clear_pairing_and_restart(struct ble_npl_event *event)
{
    int rc = ble_store_clear();
    if (rc != 0) {
        ESP_LOGE(TAG, "Could not clear BLE pairing records (%d)", rc);
        return;
    }
    ESP_LOGI(TAG, "Cleared BLE pairing records; restarting for a new pairing");
    esp_restart();
}

void ancs_client_reset_pairing(void)
{
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &pairing_reset_event);
}

uint32_t ancs_client_event_index(void)
{
    return atomic_load_explicit(&event_index, memory_order_relaxed);
}

esp_err_t ancs_client_start(const char *device_name, ancs_notification_cb_t notification_callback,
                            ancs_state_cb_t state_callback)
{
    if (!device_name || !device_name[0] || strlen(device_name) > BLE_HS_ADV_MAX_FIELD_SZ ||
        !notification_callback || !state_callback) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t rc = nvs_flash_init();
    if (rc != ESP_OK) {
        return rc;
    }
    rc = nimble_port_init();
    if (rc != ESP_OK) {
        return rc;
    }
    on_notification = notification_callback;
    on_state = state_callback;
    ble_npl_callout_init(&setup_retry, nimble_port_get_dflt_eventq(), on_setup_retry, NULL);
    ble_npl_callout_init(&response_timeout, nimble_port_get_dflt_eventq(), on_response_timeout, NULL);
    ble_npl_event_init(&pairing_reset_event, clear_pairing_and_restart, NULL);
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_svc_gap_device_name_set(device_name) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}
