/* SPDX-License-Identifier: Apache-2.0 */
#include "lr24_packet.h"
#include "lr24_key.h"
#include "ol_integrated.h"

#include <errno.h>
#include <string.h>
#include <psa/crypto.h>
#include <zephyr/sys/byteorder.h>

#define PREFIX 15
#define META 21
#define TAG 16
static const uint8_t magic[] = {'O', 'L', 0x26};
static const uint8_t deployment_key[16] = LR24_KEY_BYTES;
static psa_key_id_t key;

int lr24_packet_open(void)
{
	psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;

	if (psa_crypto_init() != PSA_SUCCESS) {
		return -EIO;
	}
	psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
	psa_set_key_bits(&attr, 128);
	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
	psa_set_key_algorithm(&attr, PSA_ALG_CCM);
	psa_status_t status = psa_import_key(&attr, deployment_key, sizeof(deployment_key), &key);

	psa_reset_key_attributes(&attr);
	return status == PSA_SUCCESS ? 0 : -EIO;
}

void lr24_packet_close(void)
{
	if (key) {
		(void)psa_destroy_key(key);
		key = 0;
	}
}

int lr24_session_id(uint64_t *id)
{
	if (psa_generate_random((uint8_t *)id, sizeof(*id)) != PSA_SUCCESS || !*id) {
		return -EIO;
	}
	return 0;
}

int lr24_encode(const struct lr24_msg *msg, uint8_t frame[LR24_MAX_PACKET])
{
	uint8_t plain[META + LR24_BODY_MAX];
	size_t used;

	if (!key || msg->len > LR24_BODY_MAX) {
		return -EINVAL;
	}
	memcpy(frame, magic, sizeof(magic));
	if (psa_generate_random(frame + sizeof(magic), 12) != PSA_SUCCESS) {
		return -EIO;
	}
	plain[0] = msg->type;
	sys_put_le64(msg->client, plain + 1);
	sys_put_le64(msg->server, plain + 9);
	sys_put_le32(msg->seq, plain + 17);
	memcpy(plain + META, msg->data, msg->len);
	if (psa_aead_encrypt(key, PSA_ALG_CCM, frame + sizeof(magic), 12, magic, sizeof(magic),
			     plain, META + msg->len, frame + PREFIX, LR24_MAX_PACKET - PREFIX,
			     &used) != PSA_SUCCESS) {
		return -EIO;
	}
	return PREFIX + used;
}

int lr24_send_msg(const struct lr24_msg *msg)
{
	uint8_t frame[LR24_MAX_PACKET];
	int size = lr24_encode(msg, frame);

	if (size < 0) return size;
	int ret = lr24_send(frame, size);

	if (!ret) {
		ol_sync_packet(true);
	}
	return ret;
}

int lr24_recv_msg(struct lr24_msg *msg, int timeout_ms, int16_t *rssi)
{
	uint8_t frame[LR24_MAX_PACKET];
	uint8_t plain[META + LR24_BODY_MAX];
	size_t used;
	int n = lr24_recv(frame, sizeof(frame), timeout_ms, rssi);

	if (n < 0) {
		return n;
	}
	if (n < PREFIX + META + TAG || n > LR24_MAX_PACKET ||
	    memcmp(frame, magic, sizeof(magic)) ||
	    psa_aead_decrypt(key, PSA_ALG_CCM, frame + sizeof(magic), 12, magic, sizeof(magic),
			     frame + PREFIX, n - PREFIX, plain, sizeof(plain), &used) != PSA_SUCCESS ||
	    used < META || used > sizeof(plain)) {
		return -EBADMSG;
	}
	msg->type = plain[0];
	msg->client = sys_get_le64(plain + 1);
	msg->server = sys_get_le64(plain + 9);
	msg->seq = sys_get_le32(plain + 17);
	msg->len = used - META;
	memcpy(msg->data, plain + META, msg->len);
	ol_sync_packet(false);
	return 0;
}
