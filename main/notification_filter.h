#pragma once

#include "ancs_client.h"

void notification_filter_init(void);

// The first matching rule owns the returned category for the lifetime of the app.
const char *notification_filter_match(const ancs_notification_t *notification);
