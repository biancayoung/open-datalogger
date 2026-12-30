#pragma once

#include <zephyr/data/json.h>
#include <zephyr/drivers/i2c.h>

/* Single caller. Pass the command body without AT+ or line endings.
 * Returns 0, a positive SSCMA code, or a negative host errno.
 * On success, data points into the last reply until the next request.
 */
int sscma_at(const struct i2c_dt_spec *bus, const char *command, bool event,
	     struct json_token *data);

/* Check base64 and JPEG SOI/EOI. Same buffer lifetime as sscma_at(). */
int sscma_snapshot(const struct i2c_dt_spec *bus, const uint8_t **jpeg, size_t *length);

/* Suppress bulky routine INVOKE frames, keeping errors and diagnostics. */
void sscma_log_invoke(bool enable);
