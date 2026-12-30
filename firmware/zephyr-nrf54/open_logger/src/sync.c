/* SPDX-License-Identifier: Apache-2.0 */
/* Explicit, one-session SD mirroring. Only the transfer worker touches files. */
#include "ol_integrated.h"
#include "ol_services.h"
#include "ol_control.h"
#include "lr24_packet.h"
#include "sd_card.h"
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <string.h>

#define WAIT_MS 180000u
#define STATE_SIZE 152

static struct {
	uint8_t role, phase, error, spread;
	int8_t rssi, threshold;
	uint16_t tx, rx, lora_rx, flrc_rx, changes;
	uint8_t rate, cap, seen_rates, reason, down;
	int8_t signal;
	uint32_t retries, data_ms, data_bytes;
	uint32_t reused, resumed, blocks, fixed, overlaps, checkpoint;
	uint8_t stage;
	bool benchmark, raw_test, stream_crc;
	uint32_t encoded_bytes, packed_blocks;
	uint32_t total, copied, skipped, bytes, size, offset, started, elapsed;
	uint32_t first_rx, ready, files_start, finishing, lead, inventory;
	uint32_t verify_start, verify_ms;
	bool confirmed, used_uncoded, tx_irq;
	uint8_t window;
	struct ol_burst_stats burst;
	char path[57], diagnostic[56];
} state = { .rssi = 127, .signal = 127, .threshold = CONFIG_OL_SYNC_RSSI };
static K_MUTEX_DEFINE(lock);
static K_SEM_DEFINE(kick, 0, 1);
static K_THREAD_STACK_DEFINE(stack, 16384);
static struct k_thread worker;
static atomic_t active, stop, transferring, sd_active, sd_stop;
static struct ol_sd_test bench;
static bool available;

bool ol_sync_active(void)
{
	return atomic_get(&active) || atomic_get(&sd_active);
}

bool ol_sync_cancelled(void)
{
	return atomic_get(&stop) || (!atomic_get(&transferring) &&
	       k_uptime_get_32() - state.started >= WAIT_MS);
}

int ol_sync_min_rssi(void)
{
	return state.threshold;
}

/* Compare elapsed spans, never absolute clocks from the other MCU. */
uint32_t ol_sync_age(void)
{
	return k_uptime_get_32() - state.started;
}

void ol_sync_peer_age(uint32_t elapsed)
{
	k_mutex_lock(&lock, K_FOREVER);
	uint32_t now = ol_sync_age();

	/* An earlier remote start is bounded by the discovery timeout. */
	if (elapsed <= now || elapsed - now <= WAIT_MS) {
		state.lead = elapsed > now ? elapsed - now : 0;
		state.confirmed = true;
	}
	k_mutex_unlock(&lock);
}

void ol_sync_inventory(uint32_t bytes)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.inventory = bytes;
	k_mutex_unlock(&lock);
}

void ol_sync_window(uint8_t slots)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.window = MAX(state.window, slots);
	k_mutex_unlock(&lock);
}

void ol_sync_uncoded(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.used_uncoded = true;
	k_mutex_unlock(&lock);
}

void ol_sync_finishing(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.finishing = ol_sync_age();
	if (!state.files_start) state.files_start = state.finishing;
	k_mutex_unlock(&lock);
}

bool ol_sync_stream_crc(void)
{
	return state.stream_crc;
}

bool ol_sync_raw_test(void)
{
	return state.raw_test;
}

/* One report per accepted logical block, never per retransmission. */
void ol_sync_encoded(uint32_t original, uint32_t encoded)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.encoded_bytes += encoded;
	if (encoded < original) state.packed_blocks++;
	k_mutex_unlock(&lock);
}

void ol_sync_burst_stats(const struct ol_burst_stats *stats)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.burst = *stats;
	k_mutex_unlock(&lock);
}

/* A single set of counters is used for the standalone and radio tests. */
static void put_io(uint8_t *out, const struct ol_sd_stats *io)
{
	sys_put_le32(io->read_ms, out);
	sys_put_le32(io->write_ms, out + 4);
	sys_put_le32(io->sync_ms, out + 8);
	sys_put_le32(io->alloc_ms, out + 12);
	sys_put_le32(io->syncs, out + 16);
	sys_put_le32(io->reserved, out + 20);
	sys_put_le32(io->fallback, out + 24);
	sys_put_le32(io->read_bytes, out + 28);
	sys_put_le32(io->written_bytes, out + 32);
}

int ol_sync_timing(uint8_t *out, uint8_t version)
{
	k_mutex_lock(&lock, K_FOREVER);
	uint32_t now = atomic_get(&active) ? ol_sync_age() : state.elapsed;
	uint32_t verify = state.verify_ms;
	if (state.verify_start) verify += now - state.verify_start;
	out[0] = version;
	out[1] = state.role;
	out[2] = state.phase;
	out[3] = (state.confirmed ? BIT(0) : 0) | (atomic_get(&active) ? BIT(1) : 0) |
		 (state.used_uncoded ? BIT(2) : 0);
	sys_put_le32(now, out + 4);
	sys_put_le32(state.confirmed ? now + state.lead : 0, out + 8);
	sys_put_le32(state.first_rx, out + 12);
	sys_put_le32(state.ready, out + 16);
	sys_put_le32(state.files_start, out + 20);
	sys_put_le32(state.data_ms, out + 24);
	sys_put_le32(state.finishing, out + 28);
	sys_put_le32(state.data_bytes, out + 32);
	sys_put_le32(verify, out + 36);
	sys_put_le32(state.inventory, out + 40);
	if (version >= 2) {
		sys_put_le32(state.encoded_bytes, out + 44);
		sys_put_le32(state.packed_blocks, out + 48);
		if (state.raw_test) out[3] |= BIT(3);
	}
	if (version >= 3) {
		const struct ol_burst_stats *s = &state.burst;
		sys_put_le32(s->requests, out + 52);
		sys_put_le32(s->wide, out + 56);
		sys_put_le32(s->mixed, out + 60);
		sys_put_le32(s->missing, out + 64);
		sys_put_le32(s->head, out + 68);
		sys_put_le32(s->tail, out + 72);
		sys_put_le32(s->empty, out + 76);
		sys_put_le32(s->first_ms, out + 80);
		sys_put_le32(s->radio_ms, out + 84);
		sys_put_le32(s->sd_wait_ms, out + 88);
		if (version == 4) {
			put_io(out + 92, &s->io);
			sys_put_le32(s->io.cursor_ms, out + 128);
		}
	}
	k_mutex_unlock(&lock);
	return version == 4 ? 132 : version == 3 ? 92 : version == 2 ? 52 : 44;
}

void ol_sync_phase(uint8_t phase, int error)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (!atomic_get(&stop)) {
		state.phase = phase;
		state.error = MIN(255, error < 0 ? -error : error);
	}
	if (phase == OL_SYNC_LIST || phase == OL_SYNC_COPY) {
		if (!state.ready) state.ready = ol_sync_age();
		if (phase == OL_SYNC_COPY && !state.files_start) state.files_start = ol_sync_age();
		atomic_set(&transferring, 1);
	}
	k_mutex_unlock(&lock);
}

void ol_sync_packet(bool sent)
{
	k_mutex_lock(&lock, K_FOREVER);
	uint16_t *counter = sent ? &state.tx : &state.rx;

	if (*counter < UINT16_MAX) {
		++*counter;
	}
	if (!sent) {
		if (!state.first_rx) state.first_rx = ol_sync_age();
		uint16_t *received = state.rate ? &state.flrc_rx : &state.lora_rx;

		if (*received < UINT16_MAX) {
			++*received;
		}
	}
	k_mutex_unlock(&lock);
}

bool ol_sync_benchmark(void)
{
	return state.benchmark;
}

uint8_t ol_sync_cap(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	uint8_t cap = state.cap;

	k_mutex_unlock(&lock);
	return cap ? cap : LR24_2600;
}

void ol_sync_link(uint8_t rate, uint8_t reason)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (state.rate != rate) {
		if (rate && state.rate && state.changes < UINT16_MAX) {
			state.changes++;
		}
		if (rate && state.rate > rate && state.down < UINT8_MAX) {
			state.down++;
		}
		state.reason = reason;
		state.rate = rate;
	}
	if (rate) {
		state.seen_rates |= BIT(rate - 1);
	}
	k_mutex_unlock(&lock);
}

void ol_sync_repair(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.retries++;
	k_mutex_unlock(&lock);
}

void ol_sync_quality(int rssi)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.signal = rssi;
	k_mutex_unlock(&lock);
}

void ol_sync_payload(uint32_t bytes, uint32_t ms)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.data_ms += ms;
	state.data_bytes += bytes;
	k_mutex_unlock(&lock);
}

void ol_sync_delta(uint8_t stage, uint32_t checkpoint, uint32_t reused,
		   uint32_t resumed, uint32_t blocks, uint32_t repairs, uint32_t overlaps)
{
	k_mutex_lock(&lock, K_FOREVER);
	bool verify = stage == DELTA_VERIFY || stage == DELTA_PUBLISH;
	if (verify && !state.verify_start) state.verify_start = ol_sync_age();
	if (!verify && state.verify_start) {
		state.verify_ms += ol_sync_age() - state.verify_start;
		state.verify_start = 0;
	}
	state.stage = stage;
	state.checkpoint = checkpoint;
	state.reused += reused;
	state.resumed += resumed;
	state.blocks += blocks;
	state.fixed += repairs;
	state.overlaps += overlaps;
	k_mutex_unlock(&lock);
}

void ol_sync_rssi(int average, int spread)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.rssi = average;
	state.spread = spread;
	k_mutex_unlock(&lock);
}

void ol_sync_file(const char *path, uint32_t size, uint32_t offset)
{
	bool manifest = !strcmp(path, SD_MANIFEST_REL);

	ol_sync_phase(manifest ? OL_SYNC_LIST : OL_SYNC_COPY, 0);
	k_mutex_lock(&lock, K_FOREVER);
	state.size = size;
	state.offset = offset;
	snprintk(state.path, sizeof(state.path), "%s", path);
	k_mutex_unlock(&lock);
}

void ol_sync_counts(uint32_t total, uint32_t copied, uint32_t skipped, uint32_t bytes)
{
	k_mutex_lock(&lock, K_FOREVER);
	state.total = total;
	state.copied = copied;
	state.skipped = skipped;
	state.bytes = bytes;
	k_mutex_unlock(&lock);
}

size_t ol_sync_diagnostic(char *out, size_t capacity)
{
	k_mutex_lock(&lock, K_FOREVER);
	size_t len = strlen(state.diagnostic);

	if (len < capacity) {
		memcpy(out, state.diagnostic, len);
	} else {
		len = 0;
	}
	k_mutex_unlock(&lock);
	return len;
}

static void record_failure(const char *stage, int err, struct lr24_fault fault)
{
	k_mutex_lock(&lock, K_FOREVER);
	snprintk(state.diagnostic, sizeof(state.diagnostic),
		 "LR24: %s %d err=%04x irq=%08x\n", stage, err, fault.errors, fault.irq);
	k_mutex_unlock(&lock);
}

static int transfer(void)
{
	bool was_on;
	int ret = lr24_packet_open();

	if (ret) {
		record_failure("crypto", ret, (struct lr24_fault){0});
		return ret;
	}
	/* Retry a transient bring-up error only before discovery. The driver
	 * reports power/PA protection separately. Never retry SD operations here. */
	for (int attempt = 0; attempt < 2; ++attempt) {
		if (ol_sync_cancelled()) {
			ret = -ECANCELED;
			break;
		}
		ret = ol_control_radio_claim(&was_on);
		if (ret) {
			record_failure("power", ret, (struct lr24_fault){0});
			break;
		}
		ret = lr24_open();
		bool retry = !attempt && (ret == -EIO || ret == -EPROTO || ret == -ETIMEDOUT);

		if (ret) {
			record_failure(retry ? "retry" : "init", ret, lr24_last_fault());
		} else {
			ret = ol_transfer_run(state.role == 1);
			if (ret && ret != -ECANCELED) {
				record_failure("session", ret, lr24_last_fault());
			}
		}
		if (lr24_irq_seen()) {
			k_mutex_lock(&lock, K_FOREVER);
			state.tx_irq = true;
			k_mutex_unlock(&lock);
		}
		lr24_close();
		int power_ret = ol_control_radio_release(was_on);

		if (power_ret) {
			record_failure("restore", power_ret, lr24_last_fault());
			ret = power_ret;
			break;
		}
		if (!retry) {
			break;
		}
		k_msleep(15);
	}
	lr24_packet_close();
	return ret;
}

static bool sd_progress(const struct ol_sd_test *test)
{
	k_mutex_lock(&lock, K_FOREVER);
	bench = *test;
	k_mutex_unlock(&lock);
	return !atomic_get(&sd_stop);
}

static void run_sd_test(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	struct ol_sd_test local = bench;
	k_mutex_unlock(&lock);

	int ret = ol_storage_sync_begin();
	if (!ret) {
		ret = ol_sd_bench_run(&local, ol_transfer_scratch(), sd_progress);
		ol_storage_sync_end();
	}
	local.elapsed = k_uptime_get_32() - local.started;
	local.phase = ret == -ECANCELED ? OL_SD_STOPPED : ret ? OL_SD_FAILED : OL_SD_DONE;
	local.error = ret == -ECANCELED ? 0 : MIN(255, ret < 0 ? -ret : ret);
	k_mutex_lock(&lock, K_FOREVER);
	bench = local;
	atomic_clear(&sd_active);
	k_mutex_unlock(&lock);
}

/* 0x16: empty polls; 0 stops; 1,0x53,MiB starts the isolated benchmark. */
int ol_sd_command(const uint8_t *data, size_t len, uint8_t *out)
{
	if (len && !((len == 1 && !data[0]) ||
		     (len == 3 && data[0] == 1 && data[1] == 0x53 &&
		      (data[2] == 1 || data[2] == 4 || data[2] == 8)))) return -EINVAL;
	int ret = 52;
	k_mutex_lock(&lock, K_FOREVER);
	if (len == 1) {
		if (atomic_get(&sd_active)) atomic_set(&sd_stop, 1);
	} else if (len) {
		if (!available || ol_sync_active() || ol_control_power_mode() != OL_POWER_ACTIVE) {
			ret = -EBUSY;
			goto done;
		}
		if (!ol_storage_mounted()) {
			ret = -ENODEV;
			goto done;
		}
		bench = (struct ol_sd_test){
			.started = k_uptime_get_32(), .phase = OL_SD_PREPARE,
			.size = (uint32_t)data[2] * 1024u * 1024u,
		};
		atomic_clear(&sd_stop);
		atomic_set(&sd_active, 1);
		k_sem_give(&kick);
	}
	out[0] = 1;
	out[1] = bench.phase;
	out[2] = bench.error;
	out[3] = atomic_get(&sd_active) ? 1 : 0;
	sys_put_le32(bench.size, out + 4);
	sys_put_le32(atomic_get(&sd_active) ? k_uptime_get_32() - bench.started : bench.elapsed, out + 8);
	sys_put_le32(bench.crc, out + 12);
	put_io(out + 16, &bench.io);
done:
	k_mutex_unlock(&lock);
	return ret;
}

static void run(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (;;) {
		k_sem_take(&kick, K_FOREVER);
		if (atomic_get(&sd_active)) {
			run_sd_test();
			continue;
		}
		int ret = ol_sync_cancelled() ? -ECANCELED : transfer();

		k_mutex_lock(&lock, K_FOREVER);
		if (atomic_get(&stop) || (ret == -ECANCELED && !ol_sync_cancelled())) {
			state.phase = OL_SYNC_STOPPED;
			state.error = 0;
		} else {
			if (ol_sync_cancelled()) {
				ret = -ETIMEDOUT;
			}
			state.phase = ret ? OL_SYNC_FAILED : OL_SYNC_COMPLETE;
			state.error = MIN(255, ret < 0 ? -ret : ret);
		}
		state.elapsed = k_uptime_get_32() - state.started;
		atomic_clear(&active);
		k_mutex_unlock(&lock);
	}
}

void ol_sync_init(void)
{
	k_thread_create(&worker, stack, K_THREAD_STACK_SIZEOF(stack), run, NULL, NULL, NULL,
			K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	k_thread_name_set(&worker, "lr24_mirror");
	available = true;
}

int ol_sync_command(const uint8_t *data, size_t len, uint8_t *out)
{
	int ret = STATE_SIZE;

	if (len && !available) {
		return -ENOTSUP;
	}
	/* Starts are versioned so older clients cannot unintentionally expose
	 * the card using the longer discovery range. Only B controls its cap. */
	/* Preserve readback on all legacy commands. A six-byte start explicitly
	 * opts B into streaming CRC for mirror (0), speed (1) or raw speed (2). */
	bool stream_crc = len == 6 && data[0] == 2 && data[4] <= 2 && data[5] == 1;
	bool speed = len == 5 && data[0] == 2 && (data[4] == 1 || data[4] == 2);
	if (len && !((len == 1 && data[0] == 0) ||
		     ((len == 4 || speed || stream_crc) &&
		      (data[0] == 1 || data[0] == 2) && data[2] == 0x26 &&
		      (int8_t)data[1] >= -120 && (int8_t)data[1] <= -10 &&
		      data[3] <= LR24_2600 && (data[0] == 2 || !data[3])) ||
		     (len == 3 && data[0] == 3 && data[1] <= LR24_2600 && data[2] == 0x26))) {
		return -EINVAL;
	}
	k_mutex_lock(&lock, K_FOREVER);
	if (len && data[0] == 3) {
		if (!atomic_get(&active) || state.role != 2 || atomic_get(&stop)) {
			ret = -EBUSY;
			goto done;
		}
		state.cap = data[1];
	} else if (len && !data[0]) {
		if (atomic_get(&active)) {
			atomic_set(&stop, 1);
			state.phase = OL_SYNC_STOPPING;
		}
	} else if (len) {
		if (ol_sync_active() || ol_control_power_mode() != OL_POWER_ACTIVE) {
			ret = -EBUSY;
			goto done;
		}
		if (!ol_storage_mounted()) {
			ret = -ENODEV;
			goto done;
		}
		memset(&state, 0, sizeof(state));
		state.role = data[0];
		state.phase = OL_SYNC_WAIT;
		state.rssi = state.signal = 127;
		state.cap = data[3];
		state.stream_crc = stream_crc;
		state.benchmark = len >= 5 && data[4] != 0;
		state.raw_test = len >= 5 && data[4] == 2;
		state.threshold = (int8_t)data[1];
		state.started = k_uptime_get_32();
		atomic_clear(&stop);
		atomic_clear(&transferring);
		atomic_set(&active, 1);
		k_sem_give(&kick);
	}
	memset(out, 0, STATE_SIZE);
	out[0] = 1;
	out[1] = BIT(7) | BIT(6) | BIT(5) | BIT(4) | BIT(3) | available | atomic_get(&active) << 1 | ol_storage_mounted() << 2;
	out[2] = state.role;
	out[3] = state.phase;
	out[4] = state.error;
	out[5] = state.rssi;
	out[6] = state.threshold;
	out[7] = state.spread;
	sys_put_le32(state.total, out + 8);
	sys_put_le32(state.copied, out + 12);
	sys_put_le32(state.skipped, out + 16);
	sys_put_le32(state.bytes, out + 20);
	sys_put_le32(state.size, out + 24);
	sys_put_le32(state.offset, out + 28);
	if (atomic_get(&active) && !atomic_get(&transferring)) {
		uint32_t elapsed = k_uptime_get_32() - state.started;
		sys_put_le32(elapsed < WAIT_MS ? (WAIT_MS - elapsed + 999) / 1000 : 0, out + 32);
	}
	memcpy(out + 36, state.path, strlen(state.path));
	sys_put_le16(state.tx, out + 92);
	sys_put_le16(state.rx, out + 94);
	out[96] = state.rate;
	out[97] = state.cap;
	out[98] = state.signal;
	out[99] = state.seen_rates;
	sys_put_le32(state.retries, out + 100);
	sys_put_le16(state.changes, out + 104);
	sys_put_le16(state.lora_rx, out + 106);
	sys_put_le16(state.flrc_rx, out + 108);
	out[110] = state.reason;
	out[111] = state.down;
	sys_put_le32(state.data_ms, out + 112);
	sys_put_le32(state.data_bytes, out + 116);
	sys_put_le32(state.reused, out + 120);
	sys_put_le32(state.resumed, out + 124);
	sys_put_le32(state.blocks, out + 128);
	sys_put_le32(state.fixed, out + 132);
	sys_put_le32(state.overlaps, out + 136);
	sys_put_le32(state.checkpoint, out + 140);
	out[144] = state.stage;
	out[145] = state.benchmark;
	out[146] = BIT(0) | BIT(2) | BIT(3) | (state.stream_crc ? BIT(1) : 0) |
		   (atomic_get(&sd_active) ? BIT(4) : 0);
	out[147] = state.window | (state.tx_irq ? BIT(7) : 0);
	sys_put_le32(atomic_get(&active) ? k_uptime_get_32() - state.started : state.elapsed, out + 148);
done:
	k_mutex_unlock(&lock);
	return ret;
}
