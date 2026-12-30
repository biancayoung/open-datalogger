/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/data/json.h>

#define SSCMA_CLASSES_MAX 8

struct sscma_class_prediction {
	uint8_t score;
	uint8_t target;
};

struct sscma_classes_result {
	struct sscma_class_prediction predictions[SSCMA_CLASSES_MAX];
	size_t count;
	uint16_t preprocess_ms;
	uint16_t inference_ms;
	uint16_t postprocess_ms;
	bool performance_valid;
};

int sscma_classes_read(const struct json_token *data, struct sscma_classes_result *result);
