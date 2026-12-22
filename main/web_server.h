#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef esp_err_t (*web_command_dispatch_fn)(const uint8_t *request,
                                             size_t request_len,
                                             uint8_t *response,
                                             size_t response_capacity,
                                             size_t *response_len,
                                             void *ctx);

esp_err_t web_server_start(web_command_dispatch_fn dispatch, void *ctx);
esp_err_t web_server_stop(void);

#endif
