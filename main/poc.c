#include "output.h"

void app_main(void)
{
    output_init();
    ESP_ERROR_CHECK(ancs_client_start(output_device_name, output_notification, output_state));
}
