#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum { ANCS_APP_ID_CAPACITY = 128, ANCS_APP_NAME_CAPACITY = 96 };

typedef struct {
    uint32_t uid;
    uint32_t event_index;
    uint8_t category;
    uint8_t event_flags;
    bool is_new;  // Added during this ANCS session, excluding subscription replay.
    char app_id[ANCS_APP_ID_CAPACITY];
    char title[161];
    char subtitle[161];
    char message[513];
    char date[16];  // ANCS timestamp in yyyyMMdd'T'HHmmss format, empty when unavailable.
} ancs_notification_t;

// Called on the NimBLE host task. Copy the notification before returning.
typedef void (*ancs_notification_cb_t)(const ancs_notification_t *notification);

// Both strings are valid for the duration of the callback on the NimBLE host task.
typedef void (*ancs_app_name_cb_t)(const char *app_id, const char *display_name);

// From the notification callback, get the cached name or schedule a lookup and return an empty string.
const char *ancs_client_app_name(const char *app_id, ancs_app_name_cb_t callback);

typedef enum {
    ANCS_WAITING,
    ANCS_PAIRING,
    ANCS_SUBSCRIBING,
    ANCS_CONNECTED,
} ancs_state_t;

// Called on the NimBLE host task when the connection state changes.
typedef void (*ancs_state_cb_t)(ancs_state_t state);

// Starts a bonded BLE peripheral and acts as a client of the phone's ANCS service.
esp_err_t ancs_client_start(const char *device_name, ancs_notification_cb_t notification_callback,
                            ancs_state_cb_t state_callback);

// After startup, clear the persisted BLE bonds on the host task and restart.
void ancs_client_reset_pairing(void);

// The most recent Notification Source event number in the current connection.
uint32_t ancs_client_event_index(void);
