/*
 * Web UI access, approved on the Dial (docs/12, D01).
 *
 * A change from the web UI (any POST but the request below) needs a session
 * token. The browser asks (POST /api/auth/request), the Dial wakes and shows
 * "Permitir?" with the browser's address; a tap there gives that browser a
 * token (GET /api/auth/status), valid 30 min after its last use, kept in RAM
 * only (a reboot asks again). The Wi-Fi setup network (AP mode) is the
 * exception: whoever uses it is in front of the Dial's QR code.
 */
#pragma once
#include <stdbool.h>

#include "esp_http_server.h"

/* POST guard: true if this request may change things. */
bool webauth_allowed(httpd_req_t *req);
esp_err_t webauth_h_request(httpd_req_t *req); /* POST /api/auth/request */
esp_err_t webauth_h_status(httpd_req_t *req);  /* GET /api/auth/status?id=N, ?check=1 */
