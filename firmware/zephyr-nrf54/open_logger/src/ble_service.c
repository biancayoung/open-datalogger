/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_services.h"
#include "ol_integrated.h"

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/ring_buffer.h>

LOG_MODULE_REGISTER(ol_ble, LOG_LEVEL_INF);

#define OL_BLE_UUID(_byte) BT_UUID_128_ENCODE(0x4f4c0000 | (_byte), 0x0001, 0x4f4c, 0x0001, 0x4f4c00000001)
#define OL_BLE_RX_UUID BT_UUID_DECLARE_128(OL_BLE_UUID(2))
#define OL_BLE_TX_UUID BT_UUID_DECLARE_128(OL_BLE_UUID(3))
#define OL_BLE_SERVICE_UUID BT_UUID_DECLARE_128(OL_BLE_UUID(1))

static struct bt_conn *connection;
static int (*command_handler)(const struct olp_frame *request, bool from_ble);
static K_MUTEX_DEFINE(rx_mutex);
RING_BUF_DECLARE(rx_packets, 2048);
static struct k_work_q work_queue;
static K_THREAD_STACK_DEFINE(work_stack, 6144);
static struct k_work rx_work;
static uint8_t notify_buffer[OLP_MAX_FRAME];
static struct k_work_delayable advertising_work;
static K_MUTEX_DEFINE(notify_mutex);
static const struct gpio_dt_spec user_button = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static bool button_ready;
static bt_addr_le_t repair_peer;

/* Keep the last link's result available over USB after the phone disconnects. */
static struct ble_status {
	uint32_t attempt;
	uint32_t writes;
	uint32_t notifications;
	bool known;
	bool button_pressed;
	bt_security_t level;
	enum bt_security_err security_error;
	const char *pairing;
	enum bt_security_err pairing_error;
	uint8_t hci_error;
} status = { .pairing = "none" };

static void count_bond(const struct bt_bond_info *info, void *data)
{
	unsigned int *count = data;

	ARG_UNUSED(info);
	(*count)++;
}

size_t ol_ble_status(char *out, size_t capacity)
{
	unsigned int bonds = 0;
	bt_addr_le_t ids[1];
	size_t count = ARRAY_SIZE(ids);
	char address[BT_ADDR_LE_STR_LEN] = "unknown";
	bt_id_get(ids, &count);
	if (count) {
		bt_addr_to_str(&ids[0].a, address, sizeof(address));
	}
	int button = button_ready ? gpio_pin_get_dt(&user_button) : -ENODEV;

	bt_foreach_bond(BT_ID_DEFAULT, count_bond, &bonds);
	k_mutex_lock(&rx_mutex, K_FOREVER);
	struct ble_status last = status;
	bool active = connection != NULL;
	k_mutex_unlock(&rx_mutex);

	int len = snprintk(out, capacity,
			   "BLE: %s bonds=%u/%u attempt=%u active=%u known=%u level=%u sec_err=%u "
			   "pair=%s pair_err=%u hci=0x%02x writes=%u tx_frames=%u button=%d\n",
			   address, bonds, CONFIG_BT_MAX_PAIRED, last.attempt, active, last.known,
			   last.level, last.security_error, last.pairing, last.pairing_error,
			   last.hci_error, last.writes, last.notifications, button);
	return len > 0 && (size_t)len < capacity ? (size_t)len : 0;
}

static void process_packets(struct k_work *work)
{
	uint8_t bytes[OLP_MAX_FRAME];
	uint8_t length_data[2];
	uint16_t length;
	struct olp_frame frame;

	ARG_UNUSED(work);
	for (;;) {
		k_mutex_lock(&rx_mutex, K_FOREVER);
		if (ring_buf_size_get(&rx_packets) < sizeof(length_data)) {
			k_mutex_unlock(&rx_mutex);
			break;
		}
		if (ring_buf_get(&rx_packets, length_data, sizeof(length_data)) != sizeof(length_data)) {
			k_mutex_unlock(&rx_mutex);
			break;
		}
		length = length_data[0] | ((uint16_t)length_data[1] << 8);
		if (length > sizeof(bytes) || ring_buf_get(&rx_packets, bytes, length) != length) {
			ring_buf_reset(&rx_packets);
			k_mutex_unlock(&rx_mutex);
			LOG_ERR("Invalid queued BLE request");
			break;
		}
		k_mutex_unlock(&rx_mutex);
		if (olp_parse(bytes, length, &frame) == (int)length && command_handler) {
			command_handler(&frame, true);
		}
	}
}

static ssize_t receive_command(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			       const void *buffer, uint16_t length, uint16_t offset,
			       uint8_t flags)
{
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);
	if (offset != 0 || length < OLP_HEADER_SIZE + OLP_CRC_SIZE || length > OLP_MAX_FRAME) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	}
	if (k_mutex_lock(&rx_mutex, K_MSEC(10))) {
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	if (connection != conn || ring_buf_space_get(&rx_packets) < length + sizeof(length)) {
		k_mutex_unlock(&rx_mutex);
		return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
	}
	/* Do not perform storage operations in the BT RX thread. */
	uint8_t length_data[] = { length, length >> 8 };
	ring_buf_put(&rx_packets, length_data, sizeof(length_data));
	ring_buf_put(&rx_packets, buffer, length);
	status.writes++;
	k_mutex_unlock(&rx_mutex);
	k_work_submit_to_queue(&work_queue, &rx_work);
	return length;
}

BT_GATT_SERVICE_DEFINE(ol_service,
	BT_GATT_PRIMARY_SERVICE(OL_BLE_SERVICE_UUID),
	BT_GATT_CHARACTERISTIC(OL_BLE_RX_UUID, BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE, NULL, receive_command, NULL),
	BT_GATT_CHARACTERISTIC(OL_BLE_TX_UUID, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(NULL, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

static int notify_frame(struct bt_conn *conn, uint8_t type, uint16_t sequence,
			const uint8_t *payload, size_t length)
{
	const struct bt_gatt_attr *tx = &ol_service.attrs[4];
	uint16_t mtu = bt_gatt_get_mtu(conn);

	if (mtu <= 3 || !bt_gatt_is_subscribed(conn, tx, BT_GATT_CCC_NOTIFY)) {
		return -ENOTCONN;
	}
	size_t total = olp_encode(type, sequence, payload, length, notify_buffer,
				  sizeof(notify_buffer));
	if (!total) {
		return -EINVAL;
	}
	/* Each ATT notification has a 3-byte header. Zephyr copies the bytes
	 * into its TX queue, and the client reassembles one OLP frame by length.
	 */
	for (size_t offset = 0; offset < total;) {
		size_t chunk = MIN(total - offset, (size_t)mtu - 3);
		int ret = bt_gatt_notify(conn, tx, notify_buffer + offset, chunk);

		if (ret) {
			return ret;
		}
		offset += chunk;
	}
	return 0;
}

int ol_ble_notify(uint8_t type, uint16_t sequence, const uint8_t *payload,
		  size_t length)
{
	struct bt_conn *conn;
	int ret;

	k_mutex_lock(&rx_mutex, K_FOREVER);
	conn = connection ? bt_conn_ref(connection) : NULL;
	k_mutex_unlock(&rx_mutex);
	if (!conn) {
		return -ENOTCONN;
	}
	/* Keep live samples out of the middle of a multi-notification reply. */
	k_mutex_lock(&notify_mutex, K_FOREVER);
	ret = notify_frame(conn, type, sequence, payload, length);
	k_mutex_unlock(&notify_mutex);
	if (!ret) {
		k_mutex_lock(&rx_mutex, K_FOREVER);
		if (connection == conn) {
			status.notifications++;
		}
		k_mutex_unlock(&rx_mutex);
	}
	bt_conn_unref(conn);
	return ret;
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	bool known = !err && bt_le_bond_exists(BT_ID_DEFAULT, bt_conn_get_dst(conn));
	bool pressed = known && button_ready && gpio_pin_get_dt(&user_button) > 0;

	k_mutex_lock(&rx_mutex, K_FOREVER);
	status = (struct ble_status) {
		.attempt = status.attempt + 1,
		.known = known,
		.button_pressed = pressed,
		.level = err ? 0 : bt_conn_get_security(conn),
		.pairing = "none",
		.hci_error = err,
	};
	if (err) {
		k_mutex_unlock(&rx_mutex);
		LOG_WRN("BLE connection failed: 0x%02x", err);
		k_work_schedule_for_queue(&work_queue, &advertising_work, K_MSEC(200));
		return;
	}
	if (connection) {
		k_mutex_unlock(&rx_mutex);
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return;
	}
	connection = bt_conn_ref(conn);
	k_mutex_unlock(&rx_mutex);
	LOG_INF("BLE connected; enable notifications to start data");
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	if (conn == connection) {
		status.level = level;
		status.security_error = err;
	}
	k_mutex_unlock(&rx_mutex);
}

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	if (conn == connection) {
		status.pairing = bonded ? "bonded" : "temporary";
		status.pairing_error = BT_SECURITY_ERR_SUCCESS;
	}
	k_mutex_unlock(&rx_mutex);
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	if (conn == connection) {
		status.pairing = "failed";
		status.pairing_error = reason;
	}
	k_mutex_unlock(&rx_mutex);
}

static struct bt_conn_auth_info_cb auth_info = {
	.pairing_complete = pairing_complete,
	.pairing_failed = pairing_failed,
};

/* Include the full name even when a scanner hasn't requested scan data. */
BUILD_ASSERT(sizeof(CONFIG_BT_DEVICE_NAME) - 1 <= 26, "Name must fit alongside BLE flags");
static const struct bt_data advertising[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};
static const struct bt_data scan_response[] = {
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, OL_BLE_UUID(1)),
};

static int start_advertising(void)
{
	return bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, advertising, ARRAY_SIZE(advertising),
			       scan_response, ARRAY_SIZE(scan_response));
}

static bool bond_error(enum bt_security_err error)
{
	return error == BT_SECURITY_ERR_AUTH_FAIL || error == BT_SECURITY_ERR_PIN_OR_KEY_MISSING ||
	       error == BT_SECURITY_ERR_AUTH_REQUIREMENT || error == BT_SECURITY_ERR_KEY_REJECTED;
}

/* A phone may forget a bond while the logger still has it. Require a
 * physical button press across that specific failed attempt. Never pass
 * BT_ADDR_LE_ANY to bt_unpair(), as that would erase every bond.
 */
static void recover_failed_bond(void)
{
	if (bt_addr_le_eq(&repair_peer, BT_ADDR_LE_ANY)) {
		return;
	}
	bt_addr_le_t peer = repair_peer;

	repair_peer = *BT_ADDR_LE_ANY;
	if (!bt_le_bond_exists(BT_ID_DEFAULT, &peer)) {
		return;
	}
	int ret = bt_unpair(BT_ID_DEFAULT, &peer);

	k_mutex_lock(&rx_mutex, K_FOREVER);
	status.pairing = ret ? "clear_failed" : "cleared";
	k_mutex_unlock(&rx_mutex);
}

static void advertising_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	if (ol_ble_connected()) {
		return;
	}
	/* The only connection slot has been recycled. Finish flash updates
	 * before accepting another connection, outside the Bluetooth callbacks.
	 */
	recover_failed_bond();
	int ret = start_advertising();
	if (ret == -ENOMEM || ret == -EAGAIN) {
		k_work_reschedule_for_queue(&work_queue, &advertising_work, K_MSEC(250));
	} else if (ret && ret != -EALREADY) {
		LOG_WRN("BLE advertising restart: %d", ret);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	if (connection != conn) {
		k_mutex_unlock(&rx_mutex);
		return;
	}
	connection = NULL;
	status.hci_error = reason;
	bool failed = bond_error(status.security_error) || bond_error(status.pairing_error) ||
		      reason == BT_HCI_ERR_AUTH_FAIL || reason == BT_HCI_ERR_PIN_OR_KEY_MISSING ||
		      reason == BT_HCI_ERR_TERM_DUE_TO_MIC_FAIL;

	if (status.known && status.button_pressed && status.level == BT_SECURITY_L1 &&
	    failed && gpio_pin_get_dt(&user_button) > 0) {
		repair_peer = *bt_conn_get_dst(conn);
	}
	ring_buf_reset(&rx_packets);
	k_mutex_unlock(&rx_mutex);
	ol_vision_ble_disconnected();
	bt_conn_unref(conn);
	LOG_INF("BLE disconnected: 0x%02x", reason);
}

static void recycled(void)
{
	/* The single connection slot is only available again at this point. */
	k_work_schedule_for_queue(&work_queue, &advertising_work, K_NO_WAIT);
}

BT_CONN_CB_DEFINE(connection_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
	.recycled = recycled,
};

int ol_ble_init(void)
{
	int ret = bt_enable(NULL);

	if (ret) {
		LOG_ERR("Bluetooth initialization failed: %d", ret);
		return ret;
	}
	ret = bt_conn_auth_info_cb_register(&auth_info);
	if (ret) {
		LOG_ERR("Cannot register pairing callbacks: %d", ret);
		return ret;
	}
	if (IS_ENABLED(CONFIG_BT_SETTINGS)) {
		ret = settings_load_subtree("bt");
		if (ret) {
			LOG_ERR("Cannot restore Bluetooth settings: %d", ret);
			return ret;
		}
	}
	/* A small negotiated MTU can require more fragments than the ATT pool
	 * holds. A dedicated worker can wait for TX space off the system queue.
	 */
	k_work_queue_init(&work_queue);
	k_work_queue_start(&work_queue, work_stack, K_THREAD_STACK_SIZEOF(work_stack),
			   5, NULL);
	k_work_init(&rx_work, process_packets);
	k_work_init_delayable(&advertising_work, advertising_work_handler);
	button_ready = gpio_is_ready_dt(&user_button) &&
		       gpio_pin_configure_dt(&user_button, GPIO_INPUT) == 0;
	return start_advertising();
}

void ol_ble_set_command_handler(int (*handler)(const struct olp_frame *request, bool from_ble))
{
	command_handler = handler;
}

bool ol_ble_connected(void)
{
	k_mutex_lock(&rx_mutex, K_FOREVER);
	bool active = connection != NULL;
	k_mutex_unlock(&rx_mutex);
	return active;
}
