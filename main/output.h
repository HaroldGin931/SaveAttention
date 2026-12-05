#pragma once

#include "ancs_client.h"

extern const char output_device_name[];

void output_init(void);
void output_state(ancs_state_t state);
void output_notification(const ancs_notification_t *notification);
