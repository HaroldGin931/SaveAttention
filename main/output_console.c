#include "output.h"

#include <inttypes.h>
#include <stdio.h>

const char output_device_name[] = "ANCS-PoC";

void output_init(void)
{
    printf("Pair with %s from the iPhone Bluetooth settings.\n", output_device_name);
}

void output_state(ancs_state_t state)
{
    const char *const states[] = {"Waiting for iPhone", "Pairing", "Subscribing to ANCS", "ANCS connected"};
    puts(states[state]);
}

void output_notification(const ancs_notification_t *notification)
{
    printf("\nANCS #%" PRIu32 " [%s] %s\n%s\n%s\n%s\n",
           notification->uid, notification->app_id, notification->date, notification->title,
           notification->subtitle, notification->message);
}
