/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_SERVICES_H
#define OPEN_LOGGER_SERVICES_H

#include "ol_config.h"
#include "olp.h"
#include "ol_telemetry.h"

#include <zephyr/bluetooth/conn.h>

int ol_ble_init(void);
int ol_ble_notify(uint8_t type, uint16_t sequence, const uint8_t *payload,
		  size_t length);
void ol_ble_set_command_handler(int (*handler)(const struct olp_frame *request, bool from_ble));
bool ol_ble_connected(void);
size_t ol_ble_status(char *out, size_t capacity);

int ol_serial_init(int (*handler)(const struct olp_frame *request, bool from_ble));
int ol_serial_send(uint8_t type, uint16_t sequence, const uint8_t *payload,
		   size_t length);

int ol_storage_init(void);
bool ol_storage_mounted(void);
int ol_storage_poll(void);
int ol_storage_status(uint8_t *out, size_t capacity);
/* Host-controlled SD rail. Disabling unmounts first; enabling defers mounting to poll. */
int ol_storage_set_power(bool enabled);
bool ol_storage_power_enabled(void);
/* Appends one unified CSV v2 row (see docs/); skips rows with no valid data. */
int ol_storage_append(const struct ol_log_record *record);
int ol_storage_list(uint8_t *out, size_t capacity, bool mirror);
int ol_storage_list_page(uint8_t *out, size_t capacity, bool mirror, uint16_t skip);
int ol_storage_save_manifest(const char *filename, const uint8_t *data, size_t size);
/* Consumes 32-bit offset + 16-bit requested size; returns OLP_FILE_DATA body. */
int ol_storage_read(const uint8_t *request, size_t request_length, bool mirror,
		    uint8_t *out, size_t capacity, size_t *out_length);

#endif
