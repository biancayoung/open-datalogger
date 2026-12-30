/* SPDX-License-Identifier: Apache-2.0 */
/* LR2021 LoRa discovery and adaptive FLRC SD mirror. B initiates every exchange; A only
 * replies. A packet is acknowledged by the matching sequence, and the last
 * response can be replayed without repeating a read, write or commit.
 */
#include "ol_integrated.h"
#include "lr24_packet.h"
#include "sd_card.h"
#include "../vendor/lz4/lz4.h"

#include <zephyr/kernel.h>
#include <zephyr/fs/fs.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>
#include <errno.h>
#include <string.h>
#include <strings.h>

enum {
	PROBE = 1, OPEN, READ_BLOCK, COMMIT, FINISH, ABORT, LINK_READY, MAP_CRC, SEAL, KEEP, RELEASE, ERROR_REPLY = 0xff,
	RESPONSE = 0x80,
	PROBES = 5, RETRY_MS = 140, ATTEMPTS = 8,
	TURN_MS = 3,
};

#define MANIFEST_PATH "/SD:/" SD_MANIFEST_REL
#define MAX_MANIFEST (8u * 1024u * 1024u)

BUILD_ASSERT(sizeof(SD_SITE_ID) > 1 && sizeof(SD_SITE_ID) <= 64);
BUILD_ASSERT(LR24_BODY_MAX > 16 && LR24_BODY_MAX <= 459);

/* Slot 0 is the manifest itself. Never accept a path from a radio read
 * request. The sender only serves entries from its own locked snapshot. */
static struct sd_sync_entry files[2];
static uint32_t total, count, copied, skipped, bytes_done;
static uint64_t client, server;
static uint32_t sequence;
static bool started, peer_slide;
static struct ol_burst_stats perf;
#define READ_WINDOW 0x20

/* Faster turnaround only after two-way capability negotiation. */
static void window_turn(void)
{
	if (peer_slide) k_usleep(850);
	else k_msleep(TURN_MS);
}

struct quality {
	int sum, low, high, valid;
};

static void sample(struct quality *q, int rssi)
{
	if (rssi >= -127 && rssi <= 0) {
		if (!q->valid || rssi < q->low) {
			q->low = rssi;
		}
		if (!q->valid || rssi > q->high) {
			q->high = rssi;
		}
		q->valid++;
		q->sum += rssi;
	}
}

static int check_quality(const struct quality *q)
{
	if (q->valid < 3) {
		return -ENODATA;
	}
	int avg = q->sum / q->valid;
	int spread = q->high - q->low;

	ol_sync_rssi(avg, spread);
	return q->sum < ol_sync_min_rssi() * q->valid ||
	       spread > CONFIG_OL_SYNC_SPREAD ? -ERANGE : 0;
}

static void progress(void)
{
	ol_sync_counts(count, copied, skipped, bytes_done);
}

static void reset_session(void)
{
	client = server = 0;
	total = count = copied = skipped = bytes_done = sequence = 0;
	started = false;
}

static int receive(struct lr24_msg *msg, int64_t until, int16_t *rssi)
{
	while (!ol_sync_cancelled()) {
		int64_t left = until - k_uptime_get();

		if (left <= 0) {
			return -ETIMEDOUT;
		}
		int ret = lr24_recv_msg(msg, MIN(left, 480), rssi);

		if (ret != -ETIMEDOUT && ret != -EBADMSG && ret != -EMSGSIZE) {
			return ret;
		}
		if (ret == -EBADMSG || ret == -EMSGSIZE) {
			/* Never let an unread tail in the continuous FIFO shift the
			 * next authenticated frame. The bitmap retries missing slots. */
			ret = lr24_rx_recover();
			if (ret) return ret;
		}
	}
	return -ECANCELED;
}

static int send(const struct lr24_msg *msg)
{
	/* Both radios are half duplex. Allow the transmitting peer to arm RX. */
	if (msg->type == READ_WINDOW) window_turn();
	else k_msleep((msg->type & ~RESPONSE) == PROBE ? 5 : TURN_MS);
	return lr24_send_msg(msg);
}

static int send_error(uint8_t type, uint32_t seq, int err)
{
	struct lr24_msg msg = {
		.type = type, .client = client, .server = server, .seq = seq, .len = 1,
		.data = { MIN(255, err < 0 ? -err : err) },
	};

	return send(&msg);
}

static bool number(const char *p, unsigned int base, uint32_t *value)
{
	uint32_t n = 0;

	if (!*p) {
		return false;
	}
	for (; *p; ++p) {
		unsigned int digit;

		if (*p >= '0' && *p <= '9') {
			digit = *p - '0';
		} else if (*p >= 'a' && *p <= 'f') {
			digit = *p - 'a' + 10;
		} else if (*p >= 'A' && *p <= 'F') {
			digit = *p - 'A' + 10;
		} else {
			return false;
		}
		if (digit >= base || n > (UINT32_MAX - digit) / base) {
			return false;
		}
		n = n * base + digit;
	}
	*value = n;
	return true;
}

static bool under(const char *path, const char *dir)
{
	size_t n = strlen(dir);

	return !strncasecmp(path, dir, n) && (!path[n] || path[n] == '/');
}

static bool valid_path(const char *path)
{
	size_t n = strlen(path);
	const char *component = path;

	if (!n || n >= SD_PATH_MAX || strpbrk(path, "\\:*?\"<>|") ||
	    under(path, SD_META_DIR) || under(path, "SYNC_META") || under(path, SD_MIRROR_DIR)) {
		return false;
	}
	for (const char *p = path; ; ++p) {
		if (*p == '/' || !*p) {
			if (p == component || p - component > 64 || p[-1] == '.' || p[-1] == ' ') {
				return false;
			}
			if (!*p) {
				return true;
			}
			component = p + 1;
		} else if ((uint8_t)*p < 32) {
			return false;
		}
	}
}

enum parse_step { VERSION_LINE, SITE_LINE, ENTRIES, COUNT_LINE, END_LIST };

/* Only the current entry needs to live in RAM. The inventory file itself
 * is authenticated before use. Entries are consumed in wire order. */
static struct {
	struct fs_file_t file;
	bool opened, receiver;
	uint8_t buffer[1024];
	size_t pos, valid;
	uint32_t bytes, entries;
	enum parse_step step;
} cursor;

static int parse_line(char *line, enum parse_step *step, bool receiver)
{
	uint32_t n;
	if (*step == VERSION_LINE) {
		*step = SITE_LINE;
		return strcmp(line, "V2") ? -EBADMSG : 0;
	}
	if (*step == SITE_LINE) {
		*step = ENTRIES;
		return strcmp(line, "SITE=" SD_SITE_ID) ? -EACCES : 0;
	}
	if (*step == COUNT_LINE) {
		*step = END_LIST;
		return !strncmp(line, "COUNT=", 6) && number(line + 6, 10, &n) && n == cursor.entries ?
		       0 : -EBADMSG;
	}
	if (*step != ENTRIES) {
		return -EBADMSG;
	}
	if (!strncmp(line, "TOTAL=", 6)) {
		*step = COUNT_LINE;
		return number(line + 6, 10, &n) && n == cursor.bytes ? 0 : -EBADMSG;
	}
	if (!strncmp(line, "D\t", 2)) {
		if (!valid_path(line + 2)) {
			return -EINVAL;
		}
		return receiver ? sd_mirror_mkdir(line + 2) : 0;
	}
	if (strncmp(line, "F\t", 2)) {
		return -EBADMSG;
	}
	if (cursor.entries >= count) {
		return -E2BIG;
	}
	char *path = line + 2;
	char *size = strchr(path, '\t');
	char *crc = size ? strchr(size + 1, '\t') : NULL;
	struct sd_sync_entry *entry = &files[1];

	if (!crc) {
		return -EBADMSG;
	}
	*size++ = '\0';
	*crc++ = '\0';
	if (!valid_path(path) || !number(size, 10, &entry->size) || strlen(crc) != 8 ||
	    !number(crc, 16, &entry->crc) || entry->size > UINT32_MAX - cursor.bytes) {
		return -EBADMSG;
	}
	if (entry->crc != 0) return -EBADMSG;
	strcpy(entry->path, path);
	cursor.bytes += entry->size;
	cursor.entries++;
	return 0;
}

static void close_inventory(void)
{
	if (cursor.opened) {
		(void)fs_close(&cursor.file);
		cursor.opened = false;
	}
}

static int inventory_next(void)
{
	char line[SD_PATH_MAX + 48];
	size_t used = 0;
	uint32_t before = cursor.entries;

	for (;;) {
		if (ol_sync_cancelled()) {
			return -ECANCELED;
		}
		if (cursor.pos == cursor.valid) {
			ssize_t got = fs_read(&cursor.file, cursor.buffer, sizeof(cursor.buffer));

			if (got < 0) return got;
			if (!got) {
				return !used && cursor.step == END_LIST &&
				       cursor.bytes == total && cursor.entries == count ? 0 : -EBADMSG;
			}
			cursor.valid = got;
			cursor.pos = 0;
		}
		char c = cursor.buffer[cursor.pos++];

		if (c != '\n') {
			if (!c || used == sizeof(line) - 1) return -EBADMSG;
			line[used++] = c;
			continue;
		}
		line[used] = '\0';
		used = 0;
		int ret = parse_line(line, &cursor.step, cursor.receiver);
		if (ret || cursor.entries != before) return ret;
	}
}

static int start_inventory(bool receiver)
{
	memset(&cursor, 0, sizeof(cursor));
	cursor.receiver = receiver;
	cursor.step = VERSION_LINE;
	fs_file_t_init(&cursor.file);
	int ret = fs_open(&cursor.file, receiver ? SD_MANIFEST_LOCAL : MANIFEST_PATH, FS_O_READ);

	if (ret) return ret;
	cursor.opened = true;
	return inventory_next();
}

static int inventory_crc(void)
{
	struct fs_file_t file;
	uint8_t buf[1024];

	fs_file_t_init(&file);
	int ret = fs_open(&file, MANIFEST_PATH, FS_O_READ);
	if (ret) return ret;
	files[0].size = files[0].crc = 0;
	strcpy(files[0].path, SD_MANIFEST_REL);
	while (!ret) {
		ssize_t n = fs_read(&file, buf, sizeof(buf));

		if (n <= 0) {
			ret = n;
			break;
		}
		if (ol_sync_cancelled()) {
			ret = -ECANCELED;
			break;
		}
		files[0].size += n;
		if (files[0].size > MAX_MANIFEST) {
			ret = -EFBIG;
			break;
		}
		files[0].crc = crc32_ieee_update(files[0].crc, buf, n);
	}
	int close_ret = fs_close(&file);
	return ret ? ret : close_ret;
}

/* A: only a successfully gated OPEN may take the SD lease. */
struct source {
	struct quality quality;
	struct lr24_msg last;
	bool leased, linked, sealed;
	uint32_t pos, net, ahead, retained;
	uint16_t file;
	uint32_t offset;
	bool opened;
};

static int source_open(struct source *s, struct lr24_msg *reply)
{
	uint32_t bytes, entries;
	int ret = check_quality(&s->quality);

	if (ret) {
		return ret;
	}
	ret = ol_storage_sync_begin();
	if (ret) {
		return ret;
	}
	s->leased = true;
	started = true;
	ol_sync_phase(OL_SYNC_LIST, 0);
	ret = sd_inventory_create(&bytes, &entries);
	if (ret) return ret;
	if (entries >= UINT16_MAX) return -E2BIG;
	count = entries;
	total = bytes;
	ol_sync_inventory(total);
	progress();
	ret = inventory_crc();
	if (ret) return ret;
	sys_put_le32(files[0].size, reply->data);
	sys_put_le32(files[0].crc, reply->data + 4);
	sys_put_le32(entries, reply->data + 8);
	sys_put_le32(bytes, reply->data + 12);
	reply->len = 16;
	return 0;
}

static int source_read(struct source *s, const struct lr24_msg *request, struct lr24_msg *reply)
{
	if (request->len != 6 || sys_get_le16(request->data) != s->file || s->file > count) {
		return -EPROTO;
	}
	uint32_t offset = sys_get_le32(request->data + 2);
	const struct sd_sync_entry *entry = &files[s->file ? 1 : 0];

	if (offset >= entry->size || (offset != 0 && offset != s->offset)) {
		return -EINVAL;
	}
	if (!s->opened || offset == 0) {
		uint32_t size;
		int ret = sd_source_open_path(entry->path, &size);

		if (ret || size != entry->size) {
			return ret ? ret : -ESTALE;
		}
		s->opened = true;
	}
	reply->len = MIN(LR24_BODY_MAX, entry->size - offset);
	int ret = sd_source_read(reply->data, reply->len);

	if (!ret) {
		s->offset = offset + reply->len;
		ol_sync_file(entry->path, entry->size, s->offset);
	}
	return ret;
}

/* A preallocated file has its final length even before a single byte
 * is received. Its restart cursor must live outside that allocation. */
struct stage_writer {
	struct fs_file_t *file;
	char checkpoint[SD_PATH_MAX + 56];
	uint32_t dirty, written, synced, recorded;
	bool has_record;
};

static int make_parent(char *path);

/* FatFs already traverses the path in f_open. Only walk and create
 * ancestors explicitly when opening the target reports a missing path. */
static int open_private(struct fs_file_t *file, char *path, fs_mode_t flags)
{
	fs_file_t_init(file);
	int ret = fs_open(file, path, flags);
	if (ret != -ENOENT) return ret;
	ret = make_parent(path);
	if (ret) return ret;
	fs_file_t_init(file);
	return fs_open(file, path, flags);
}

static int save_cursor(struct stage_writer *w)
{
	if (!w->checkpoint[0] || w->synced <= w->recorded) return 0;
	struct fs_file_t f;
	uint8_t raw[12] = {'O','L','C','1'};

	sys_put_le32(w->synced, raw + 4);
	sys_put_le32(crc32_ieee(raw, 8), raw + 8);
	int ret = open_private(&f, w->checkpoint, FS_O_CREATE | FS_O_WRITE);
	if (ret) return ret;
	w->has_record = true;
	uint32_t start = k_uptime_get_32();
	ssize_t n = fs_write(&f, raw, sizeof(raw));
	int closed = fs_close(&f);
	perf.io.cursor_ms += k_uptime_get_32() - start;
	if (n != sizeof(raw)) return n < 0 ? n : -EIO;
	if (!closed) w->recorded = w->synced;
	return closed;
}

static int load_cursor(struct stage_writer *w, uint32_t *extent)
{
	struct fs_file_t f;
	uint8_t raw[12];

	fs_file_t_init(&f);
	int ret = fs_open(&f, w->checkpoint, FS_O_READ);
	if (ret == -ENOENT) {
		*extent = 0;
		return 0;
	}
	if (ret) return ret;
	w->has_record = true;
	ssize_t n = fs_read(&f, raw, sizeof(raw));
	ret = fs_close(&f);
	if (n < 0 || ret) return n < 0 ? n : ret;
	if (n != sizeof(raw) || memcmp(raw, "OLC1", 4) ||
	    crc32_ieee(raw, 8) != sys_get_le32(raw + 8)) {
		*extent = 0;
	} else {
		*extent = MIN(*extent, sys_get_le32(raw + 4));
	}
	w->recorded = *extent;
	return 0;
}

static int stage_sync(struct stage_writer *w, bool checkpoint)
{
	int ret = 0;
	if (w->dirty) {
		ret = ol_sd_sync(w->file, &perf.io);
		if (ret) return ret;
		w->dirty = 0;
		w->synced = w->written;
	}
	return checkpoint ? save_cursor(w) : 0;
}

/* Split at exactly 256 KiB even when the radio passes 28 KiB jobs.
 * No extra 256 KiB RAM allocation and no change in radio frame size. */
static int stage_write(struct stage_writer *w, const uint8_t *src, uint32_t size)
{
	while (size) {
		uint32_t n = MIN(size, OL_SD_BATCH - w->dirty);
		int ret = ol_sd_write(w->file, src, n, &perf.io);
		if (ret) return ret;
		off_t pos = fs_tell(w->file);
		if (pos < 0) return (int)pos;
		/* A repaired block may overwrite a formerly valid prefix. */
		if ((uint32_t)pos < n) return -EIO;
		w->synced = MIN(w->synced, (uint32_t)pos - n);
		w->written = pos;
		w->dirty += n;
		if (w->dirty == OL_SD_BATCH) {
			ret = stage_sync(w, true);
			if (ret) return ret;
		}
		size -= n;
		src += n;
	}
	return 0;
}

static int source_read_timed(uint8_t *buf, uint32_t n)
{
	uint32_t start = k_uptime_get_32();
	int ret = sd_source_read(buf, n);
	perf.io.read_ms += k_uptime_get_32() - start;
	if (!ret) perf.io.read_bytes += n;
	return ret;
}

/* The transfer thread owns the SD lease. At most one SD job can run.
 * Drain it before any competing file operation, close, or lease release.
 * On A it prefetches into the idle bank while B consumes a burst. On B it
 * writes and syncs the preceding validated block during reception. */
#define DATA_BYTES 448U
#define BLOCK_BYTES (32U * DATA_BYTES)
#define PAGE_BLOCKS 8U
static uint8_t bank[2][2 * BLOCK_BYTES];
#ifndef CONFIG_ZTEST
/* No sync or SD job can run while the same worker benchmarks the card. */
uint8_t *ol_transfer_scratch(void)
{
	BUILD_ASSERT(OL_SD_BUF <= sizeof(bank[0]));
	return bank[0];
}
#endif
static uint8_t *batch;
static K_SEM_DEFINE(io_start, 0, 1);
static K_SEM_DEFINE(io_done, 0, 1);
static K_THREAD_STACK_DEFINE(io_stack, 6144);
static struct k_thread io_thread;
static struct {
	struct stage_writer *dst;
	struct fs_file_t *compare;
	uint32_t hashes[PAGE_BLOCKS], rolling;
	uint8_t *buf;
	uint32_t len;
	int error;
	bool active, initialized;
} job;

/* B hashes a page on the SD worker while A computes that same page.
 * A mismatch falls back to the exact block repair path. */
static int hash_page(void)
{
	uint32_t left = job.len;

	for (unsigned int i = 0; left; ++i) {
		if (ol_sync_cancelled()) return -ECANCELED;
		uint32_t n = MIN(left, BLOCK_BYTES);
		int ret = ol_sd_read(job.compare, job.buf, n, &perf.io);
		if (ret) return ret;
		job.hashes[i] = crc32_ieee(job.buf, n);
		job.rolling = crc32_ieee_update(job.rolling, job.buf, n);
		left -= n;
	}
	return 0;
}

static void io_run(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	for (;;) {
		k_sem_take(&io_start, K_FOREVER);
		if (job.compare) {
			job.error = hash_page();
		} else if (job.dst) {
			job.error = stage_write(job.dst, job.buf, job.len);
		} else {
			job.error = source_read_timed(job.buf, job.len);
		}
		k_sem_give(&io_done);
	}
}

static int drain_io(void)
{
	if (!job.active) return 0;
	k_sem_take(&io_done, K_FOREVER);
	job.active = false;
	return job.error;
}

static void submit_io(struct stage_writer *dst, uint8_t *buf, uint32_t len,
		      struct fs_file_t *compare, uint32_t seed)
{
	__ASSERT_NO_MSG(!job.active);
	if (!job.initialized) {
		k_thread_create(&io_thread, io_stack, K_THREAD_STACK_SIZEOF(io_stack),
				io_run, NULL, NULL, NULL, K_PRIO_PREEMPT(3), 0, K_NO_WAIT);
		k_thread_name_set(&io_thread, "sd_pipeline");
		job.initialized = true;
	}
	job.compare = compare;
	job.rolling = seed;
	job.buf = buf;
	job.dst = dst;
	job.len = len;
	job.active = true;
	k_sem_give(&io_start);
}

static void queue_io(struct stage_writer *dst, uint8_t *buf, uint32_t len)
{
	submit_io(dst, buf, len, NULL, 0);
}

static uint8_t *other_bank(void)
{
	return batch == bank[0] ? bank[1] : bank[0];
}

/* A full-file CRC runs in logical order, even when earlier blocks must
 * be fetched again. Only a local file index is accepted from the peer. */
static int source_position(struct source *s, uint32_t offset)
{
	int ret = drain_io();
	if (ret) return ret;
	if (!s->opened) {
		uint32_t size;

		ret = sd_source_open_path(files[1].path, &size);
		if (ret) return ret;
		if (size != files[1].size) return -ESTALE;
		s->opened = true;
		s->pos = 0;
	}
	if (offset != s->pos) {
		ret = sd_source_seek(offset);
		if (!ret) s->pos = offset;
	}
	return ret;
}

static int signatures(struct source *s, const struct lr24_msg *req, struct lr24_msg *reply)
{
	if (req->len != 10 || s->file == 0 || s->file > count ||
	    sys_get_le16(req->data) != s->file || sys_get_le32(req->data + 2) != s->offset) {
		return -EPROTO;
	}
	uint32_t bytes = sys_get_le32(req->data + 6);
	struct sd_sync_entry *file = &files[1];

	if (!bytes || bytes > PAGE_BLOCKS * BLOCK_BYTES || bytes > file->size - s->offset) {
		return -EINVAL;
	}
	s->ahead = 0;
	int ret = source_position(s, s->offset);
	if (ret) return ret;
	while (bytes) {
		if (ol_sync_cancelled()) return -ECANCELED;
		uint32_t n = MIN(bytes, BLOCK_BYTES);

		ret = source_read_timed(batch, n);
		if (ret) return ret;
		sys_put_le32(crc32_ieee(batch, n), reply->data + reply->len);
		reply->len += 4;
		file->crc = crc32_ieee_update(file->crc, batch, n);
		s->offset += n;
		s->pos += n;
		bytes -= n;
	}
	ol_sync_file(file->path, file->size, s->offset);
	return 0;
}

static int source_commit(struct source *s, const struct lr24_msg *request)
{
	if (s->file > count || request->len != 19 || sys_get_le16(request->data) != s->file) {
		return -EPROTO;
	}
	const struct sd_sync_entry *entry = &files[s->file ? 1 : 0];
	uint8_t skip = request->data[10];

	if (sys_get_le32(request->data + 2) != entry->size ||
	    sys_get_le32(request->data + 6) != entry->crc || skip > 1 ||
	    (skip && (!s->file || s->net)) || (s->file && !s->sealed) ||
	    s->offset != entry->size) {
		return -EBADMSG;
	}
	int ret = drain_io();
	if (ret) return ret;
	if (s->opened) {
		sd_source_close();
		s->opened = false;
	}
	if (s->file) {
		uint32_t reused = sys_get_le32(request->data + 11);
		uint32_t resumed = sys_get_le32(request->data + 15);

		if ((uint64_t)reused + resumed + s->net != entry->size) return -EBADMSG;
		ol_sync_delta(DELTA_IDLE, entry->size, reused, resumed, 0, 0, 0);
		if (skip) {
			skipped++;
		} else {
			copied++;
			bytes_done += s->net;
		}
		progress();
	}
	s->file++;
	s->offset = s->net = s->pos = s->ahead = 0;
	s->sealed = false;
	return s->file == 1 ? start_inventory(false) : inventory_next();
}

/* One negotiated window per endpoint, up to two independent CRC/LZ4
 * blocks. Legacy peers keep the original 32-slot request and framing. */
#define SLOT_0 (READ_WINDOW | RESPONSE)
#define MAX_WINDOW 32
#define GAP_US 0U
#define REPAIR_GAP_US 850U

enum rate_reason { CONTROL = 1, START, RAISE, WEAK, LOSS, LIMIT };

static enum lr24_mode chosen;
static uint8_t reason, good_windows;
#define FAST_FLAG 0x80
#define FAST_CAP  0xa8
#define PACK_CAP  0xa9
#define PACK_FLAG 0x40
#define PACK_SLOT_0 0xc0
/* Independent compression per block. Never share the retransmission
 * cache with either asynchronous SD bank. */
static LZ4_stream_t encoder;
static uint8_t encoded[2 * BLOCK_BYTES];
static bool peer_fast, peer_pack;
BUILD_ASSERT(DATA_BYTES + 6 <= LR24_BODY_MAX);
BUILD_ASSERT(PACK_SLOT_0 >= SLOT_0 + MAX_WINDOW && PACK_SLOT_0 + MAX_WINDOW <= ERROR_REPLY);
static uint8_t fast_credit;

static uint32_t slot_mask(uint32_t size)
{
	return UINT32_MAX >> (32 - DIV_ROUND_UP(size, DATA_BYTES));
}

static void choose_rate(enum lr24_mode rate, uint8_t why)
{
	if (chosen != rate) {
		chosen = rate;
		reason = why;
		good_windows = 0;
	}
}

static unsigned int window_slots(void)
{
	static const uint8_t slots[] = {0, 8, 16, 24, 32};
	uint8_t cap = ol_sync_cap();

	if (chosen > cap) {
		choose_rate(cap, LIMIT);
	}
	return slots[chosen];
}

/* Fast start from robust control mode. Require sustained headroom before
 * each promotion and use the first pass loss ratio, not the repaired result. */
static void adapt(int rssi, unsigned int lost, unsigned int sent)
{
	static const int8_t promote[] = {0, -98, -93, -87};
	static const int8_t hold[] = {0, -127, -102, -97, -92};

	if (chosen > LR24_260 && (!sent || lost * 4 >= sent)) {
		choose_rate(chosen - 1, LOSS);
	} else if (chosen > LR24_260 && rssi < hold[chosen]) {
		choose_rate(chosen - 1, WEAK);
	} else if (chosen < ol_sync_cap() && chosen < LR24_2600 &&
		   rssi >= promote[chosen] && lost * 5 <= sent) {
		if (++good_windows >= 2) {
			choose_rate(chosen + 1, RAISE);
		}
	} else {
		good_windows = 0;
	}
}

/* A window holds one legacy block or two sliding blocks. A request
 * confirms the contiguous prefix by moving its base. A partially received
 * second block can become the first block of the next request. Keep its
 * exact encoded representation until it has been acknowledged. */
struct block {
	uint32_t size, wire, crc, missing;
};
static struct block cached[2];

#define SINGLE_REQ 15U
#define SLIDE_REQ 21U
#define SLIDE_FRAME 0x90U
#define SLIDE_OFFER 0x31444c53U /* "SLD1" in unused manifest COMMIT counts */
#define SLIDE_CAP 0xaa
BUILD_ASSERT(DATA_BYTES + 7 <= LR24_BODY_MAX);

static uint32_t encode_block(uint8_t *dst, const uint8_t *src, uint32_t n, bool pack)
{
	if (pack && n > DATA_BYTES) {
		/* Use compression only when it saves a complete radio frame. */
		int budget = ((n - 1) / DATA_BYTES) * DATA_BYTES;
		int len = LZ4_compress_fast_extState(&encoder, (const char *)src,
						     (char *)dst, n, budget, 1);
		if (len > 0) return len;
	}
	memcpy(dst, src, n);
	return n;
}

static int prepare_window(struct source *s, const struct lr24_msg *req)
{
	bool wide = peer_slide && req->len == SLIDE_REQ;
	if ((!wide && req->len != SINGLE_REQ) || !s->file || s->file > count ||
	    sys_get_le16(req->data) != s->file || req->data[7] < LR24_260 ||
	    req->data[7] > LR24_2600) return -EPROTO;

	struct sd_sync_entry *file = &files[1];
	uint32_t base = sys_get_le32(req->data + 2);
	uint32_t first = sys_get_le16(req->data + 13);
	uint32_t second = wide ? sys_get_le16(req->data + 19) : 0;
	uint32_t size = first + second;
	bool retain = wide && base < s->offset;
	uint32_t n = retain ? second : size;
	uint32_t at = retain ? s->offset : base;
	bool fresh = at == s->offset;

	if (!first || first > BLOCK_BYTES || second > BLOCK_BYTES ||
	    base > s->offset || base > file->size || size > file->size - base ||
	    req->data[6] != DIV_ROUND_UP(first, DATA_BYTES) ||
	    (!fresh && size > s->offset - base)) return -EINVAL;
	if (retain) {
		if (s->retained != first || s->offset - base != first ||
		    cached[1].size != first || !sys_get_le32(req->data + 8) ||
		    ((s->last.data[12] ^ req->data[12]) & PACK_FLAG)) return -EPROTO;
		cached[0] = cached[1];
		memcpy(encoded, encoded + BLOCK_BYTES, cached[0].wire);
		ol_sync_repair();
	} else if (sys_get_le32(req->data + 8) != slot_mask(first) ||
		   (wide && (first != BLOCK_BYTES || !second))) {
		return -EINVAL;
	}
	if (wide && sys_get_le32(req->data + 15) != (second ? slot_mask(second) : 0)) {
		return -EINVAL;
	}
	s->retained = second;
	s->last.len = req->len;
	memcpy(s->last.data, req->data, req->len);
	if (!second) cached[1] = (struct block){0};
	if (!n) return 0;

	uint32_t read_start = k_uptime_get_32();
	bool hit = fresh && s->ahead >= n && s->pos == at + s->ahead;
	uint32_t carry = hit ? s->ahead - n : 0;
	s->ahead = 0;
	int ret = drain_io();
	if (ret) return ret;
	if (hit) {
		batch = other_bank();
	} else {
		ret = source_position(s, at);
		if (ret) return ret;
		ret = source_read_timed(batch, n);
		if (ret) return ret;
		s->pos += n;
	}

	perf.sd_wait_ms += k_uptime_get_32() - read_start;
	if (fresh && (at + n) < file->size) {
		/* Preserve unused bytes even after a mid-file rate change. */
		uint32_t preload = peer_slide && req->data[7] == LR24_2600 ?
				   2 * BLOCK_BYTES : BLOCK_BYTES;
		s->ahead = MIN(MAX(preload, carry), file->size - (at + n));
		if (carry) memcpy(other_bank(), batch + n, carry);
		if (s->ahead > carry) {
			queue_io(NULL, other_bank() + carry, s->ahead - carry);
			s->pos += s->ahead - carry;
		}
	}
	for (unsigned int i = retain ? 1 : 0; i < (second ? 2 : 1); i++) {
		struct block *part = &cached[i];
		uint8_t *src = batch + (i && !retain ? first : 0);

		part->size = i ? second : first;
		part->crc = crc32_ieee(src, part->size);
		part->wire = encode_block(encoded + i * BLOCK_BYTES, src, part->size,
					  req->data[12] & PACK_FLAG);
		ol_sync_encoded(part->size, part->wire);
	}
	if (fresh) {
		file->crc = crc32_ieee_update(file->crc, batch, n);
		s->offset += n;
	}
	s->net += n;
	ol_sync_window(DIV_ROUND_UP(size, DATA_BYTES));
	ol_sync_file(file->path, file->size, at + n);
	ol_sync_delta(DELTA_RECEIVE, at + n, 0, 0, second && !retain ? 2 : 1, 0, hit);
	return 0;
}

static int send_response_batch(const struct source *s, const struct lr24_msg *req)
{
	if (req->type != READ_WINDOW) return send(&s->last);
	bool wide = peer_slide && req->len == SLIDE_REQ;
	if (!s->leased || !s->opened || s->last.len != req->len ||
	    (!wide && req->len != SINGLE_REQ) || !cached[0].size ||
	    sys_get_le16(req->data + 13) != cached[0].size ||
	    (wide && sys_get_le16(req->data + 19) != cached[1].size) ||
	    memcmp(s->last.data, req->data, 7)) return -EPROTO;
	uint8_t rate = req->data[7];
	if (rate < LR24_260 || rate > LR24_2600 ||
	    (req->data[12] & ~(FAST_FLAG | PACK_FLAG)) > LIMIT ||
	    ((req->data[12] ^ s->last.data[12]) & PACK_FLAG)) return -EPROTO;

	uint64_t mask = 0;
	uint32_t pause[2];
	for (unsigned int i = 0; i < (wide ? 2 : 1); i++) {
		uint32_t bits = sys_get_le32(req->data + (i ? 15 : 8));
		const struct block *part = &cached[i];
		if (!part->size) {
			if (bits) return -EINVAL;
			continue;
		}
		if (bits & ~slot_mask(part->size)) return -EINVAL;
		uint32_t all = slot_mask(part->wire);
		mask |= (uint64_t)(bits & all) << (32 * i);
		pause[i] = (bits & all) == all ? GAP_US : REPAIR_GAP_US;
	}
	if (!mask) return -EPROTO;
	bool fast = req->data[12] & FAST_FLAG;
	int ret = lr24_set_data_mode(rate, fast);
	if (ret) return ret;
	ol_sync_link(rate, req->data[12] & ~(FAST_FLAG | PACK_FLAG));
	if (fast) ol_sync_uncoded();
	window_turn();
	struct lr24_msg msg = { .client = client, .server = server, .seq = sequence };
	uint8_t frame[LR24_MAX_PACKET];
	bool pending_tx = false;
	for (unsigned int i = 0; mask; i++, mask >>= 1) {
		if (!(mask & 1)) {
			continue;
		}
		if (ol_sync_cancelled()) {
			if (pending_tx) {
				ret = lr24_tx_end();
				pending_tx = false;
				if (ret) break;
				ol_sync_packet(true);
			}
			/* The peer is listening at this burst's negotiated rate. */
			(void)send_error(ERROR_REPLY, sequence, -ECANCELED);
			ret = -ECANCELED;
			break;
		}
		unsigned int lane = i / MAX_WINDOW, slot = i % MAX_WINDOW;
		const struct block *part = &cached[lane];
		uint32_t offset = slot * DATA_BYTES;
		bool packed = part->wire < part->size;
		msg.type = wide ? SLIDE_FRAME : (packed ? PACK_SLOT_0 : SLOT_0) + slot;
		msg.len = MIN(DATA_BYTES, part->wire - offset);
		sys_put_le32(part->crc, msg.data);
		if (packed || wide) sys_put_le16(part->wire, msg.data + 4);
		if (wide) msg.data[6] = i;
		unsigned int header = wide ? 7 : packed ? 6 : 4;
		memcpy(msg.data + header, encoded + lane * BLOCK_BYTES + offset, msg.len);
		msg.len += header;
		/* The preceding frame is in the radio FIFO. Authenticate and
		 * encrypt its successor now, before waiting for the TX interrupt. */
		int len = lr24_encode(&msg, frame);

		if (len < 0) {
			ret = len;
			break;
		}
		if (pending_tx) {
			/* A tiny final packet can finish before the peer has read
			 * the preceding full frame's status. Only pad this tail. */
			uint32_t gap = pause[lane];
			if (!gap && len < 240 && rate == LR24_2600) gap = 300;
			ret = lr24_tx_next(frame, len, gap);
			if (!ret) ol_sync_packet(true);
		} else {
			ret = lr24_tx_begin(frame, len);
		}
		pending_tx = !ret;
		if (ret) break;
	}
	if (pending_tx) {
		int end = lr24_tx_end();
		if (!end) ol_sync_packet(true);
		if (!ret) ret = end;
	}
	int restore = lr24_set_mode(LR24_260);

	return ret ? ret : restore;
}

static uint64_t wanted_slots(const struct block parts[2])
{
	return parts[0].missing | ((uint64_t)parts[1].missing << MAX_WINDOW);
}

static int collect(struct lr24_msg *req, struct block parts[2], struct quality *quality,
		   uint32_t start)
{
	static const uint8_t packet_ms[] = {0, 30, 15, 10, 7};
	unsigned int slot_ms = packet_ms[req->data[7]];
	uint64_t pending = wanted_slots(parts);
	bool wide = req->len == SLIDE_REQ;
	bool sparse = parts[0].missing != slot_mask(parts[0].size);
	int64_t deadline = k_uptime_get() + (sparse ? 36 : 75) + slot_ms * __builtin_popcountll(pending);

	while (pending) {
		struct lr24_msg reply;
		int16_t rssi;
		int ret = receive(&reply, deadline, &rssi);

		if (ret) return ret;
		if (reply.client != client || reply.server != server || reply.seq != req->seq) continue;
		if (reply.type == ERROR_REPLY) {
			return reply.len == 1 && reply.data[0] ? -reply.data[0] : -EPROTO;
		}
		bool packed = reply.type >= PACK_SLOT_0 && reply.type < PACK_SLOT_0 + MAX_WINDOW;
		unsigned int header = wide ? 7 : packed ? 6 : 4;
		if (wide && (reply.type != SLIDE_FRAME || reply.len <= header)) continue;
		unsigned int id = wide ? reply.data[6] : reply.type - (packed ? PACK_SLOT_0 : SLOT_0);
		if (id >= (wide ? 64 : 32)) continue;
		unsigned int lane = id / MAX_WINDOW, slot = id % MAX_WINDOW;
		struct block *part = &parts[lane];

		if (!(part->missing & BIT(slot))) continue;
		if (reply.len <= header) return -EBADMSG;
		uint32_t n = wide || packed ? sys_get_le16(reply.data + 4) : part->size;
		uint32_t pos = slot * DATA_BYTES;
		if (n > part->size || pos >= n || (packed && n == part->size) ||
		    (n < part->size && !(req->data[12] & PACK_FLAG)) ||
		    reply.len != header + MIN(DATA_BYTES, n - pos) ||
		    (part->wire && (part->wire != n || part->crc != sys_get_le32(reply.data)))) {
			return -EBADMSG;
		}
		if (!quality->valid) perf.first_ms += k_uptime_get_32() - start;
		sample(quality, rssi);
		part->crc = sys_get_le32(reply.data);
		part->wire = n;
		memcpy(encoded + lane * BLOCK_BYTES + pos, reply.data + header, reply.len - header);
		part->missing &= slot_mask(n) & ~BIT(slot);
		/* Ascending slot numbers let the next request repair skipped
		 * slots without waiting for their individual timeouts. */
		pending = wanted_slots(parts) & ~(UINT64_MAX >> (63 - id));
		deadline = k_uptime_get() + 10 + slot_ms * __builtin_popcountll(pending);
	}
	return 0;
}

static struct block new_block(uint32_t size)
{
	return (struct block){ .size = size, .missing = size ? slot_mask(size) : 0 };
}

static bool decode_block(struct block *part, unsigned int lane)
{
	uint8_t *src = encoded + lane * BLOCK_BYTES;
	uint8_t *out = batch + lane * BLOCK_BYTES;
	if (part->missing || !part->wire) return false;
	if (part->wire == part->size) {
		memcpy(out, src, part->size);
	} else {
		int n = LZ4_decompress_safe((const char *)src, (char *)out, part->wire, part->size);
		if (n != (int)part->size) goto bad;
	}
	if (crc32_ieee(out, part->size) == part->crc) {
		ol_sync_encoded(part->size, part->wire);
		return true;
	}
bad:
	*part = new_block(part->size);
	return false;
}

/* A repeated sequence repairs an existing window. A new sequence advances
 * by the verified prefix and may request a repair plus fresh data at once. */
static int fetch_window(uint16_t index, uint32_t offset, struct block parts[2], bool carry)
{
	bool wide = carry || parts[1].size;
	struct lr24_msg req = {
		.type = READ_WINDOW, .client = client, .server = server, .seq = ++sequence,
		.len = wide ? SLIDE_REQ : SINGLE_REQ,
	};
	ol_sync_window(DIV_ROUND_UP(parts[0].size + parts[1].size, DATA_BYTES));
	sys_put_le16(index, req.data);
	sys_put_le32(offset, req.data + 2);
	req.data[6] = DIV_ROUND_UP(parts[0].size, DATA_BYTES);
	sys_put_le16(parts[0].size, req.data + 13);
	if (wide) sys_put_le16(parts[1].size, req.data + 19);

	for (int attempt = 0; attempt < ATTEMPTS; ++attempt) {
		if (ol_sync_cancelled()) return -ECANCELED;
		if (attempt || carry) ol_sync_repair();
		uint8_t cap = ol_sync_cap();
		if (chosen > cap) choose_rate(cap, LIMIT);
		req.data[7] = chosen;
		bool fast = !carry && !attempt && peer_fast && chosen == LR24_2600 && fast_credit >= 2;
		req.data[12] = reason | (fast ? FAST_FLAG : 0) | (peer_pack ? PACK_FLAG : 0);
		sys_put_le32(parts[0].missing, req.data + 8);
		if (wide) sys_put_le32(parts[1].missing, req.data + 15);
		uint64_t requested = wanted_slots(parts);
		uint32_t start = k_uptime_get_32();
		int ret = send(&req);

		if (ret) return ret;
		ret = lr24_set_data_mode(chosen, fast);
		if (ret) return ret;
		ol_sync_link(chosen, reason);
		if (fast) ol_sync_uncoded();
		struct quality q = {0};
		ret = lr24_stream(__builtin_popcountll(requested) > 1);
		if (!ret) ret = collect(&req, parts, &q, start);
		int restore = lr24_stream(0);
		if (!restore) restore = lr24_set_mode(LR24_260);
		if (restore || (ret && ret != -ETIMEDOUT)) return restore ? restore : ret;

		perf.requests++;
		perf.wide += wide;
		if (carry && parts[1].size && !attempt) perf.mixed++;
		perf.radio_ms += k_uptime_get_32() - start;
		if (!q.valid) perf.empty++;
		for (int i = 0; i < 2; i++) {
			uint32_t missing = parts[i].missing;
			if (!missing || !parts[i].wire) continue;
			perf.missing += __builtin_popcount(missing);
			perf.head += (missing & 1);
			perf.tail += !!(missing & BIT((parts[i].wire - 1) / DATA_BYTES));
		}
		int avg = q.valid ? q.sum / q.valid : -127;
		if (q.valid) ol_sync_quality(avg);
		if (!attempt || !q.valid) {
			unsigned int sent = 0;
			for (int i = 0; i < 2; i++) {
				uint32_t mask = requested >> (32 * i);
				if (parts[i].wire) mask &= slot_mask(parts[i].wire);
				sent += __builtin_popcount(mask);
			}
			unsigned int lost = __builtin_popcountll(wanted_slots(parts));
			if (avg < -72 || lost * 8 > sent) fast_credit = 0;
			else if (avg >= -65 && fast_credit < 2) ++fast_credit;
			adapt(avg, lost, sent);
		}
		if (!decode_block(&parts[0], 0)) continue;
		/* Only contiguous validated blocks can advance the SD cursor. */
		if (parts[1].size) (void)decode_block(&parts[1], 1);
		return 0;
	}
	return -ETIMEDOUT;
}

static int source_step(struct source *s, const struct lr24_msg *req, int rssi)
{
	struct lr24_msg *reply = &s->last;

	if (req->type != READ_WINDOW) s->retained = 0;
	reply->type = req->type | RESPONSE;
	reply->seq = req->seq;
	reply->client = client;
	reply->server = server;
	reply->len = 0;
	if (req->seq <= PROBES) {
		if (req->type != PROBE || req->len != sizeof(SD_SITE_ID) - 1 ||
		    memcmp(req->data, SD_SITE_ID, req->len)) {
			return -EACCES;
		}
		ol_sync_phase(OL_SYNC_CHECK, 0);
		sample(&s->quality, rssi);
		memcpy(reply->data, SD_SITE_ID, req->len);
		reply->len = req->len;
		return req->seq == PROBES ? check_quality(&s->quality) : 0;
	}
	if (!s->linked) {
		if (req->type != LINK_READY || req->len) {
			return -EPROTO;
		}
		s->linked = true;
		ol_sync_quality(rssi);
		return 0;
	}
	if (!s->leased) {
		return req->type == OPEN && !req->len ? source_open(s, reply) : -EPROTO;
	}
	if (s->sealed && req->type != COMMIT && req->type != KEEP) return -EPROTO;
	switch (req->type) {
	case KEEP:
		return req->len ? -EPROTO : 0;
	case MAP_CRC:
		return signatures(s, req, reply);
	case SEAL:
		if (!s->file || s->file > count || req->len != 6 ||
		    sys_get_le16(req->data) != s->file || s->offset != files[1].size ||
		    sys_get_le32(req->data + 2) != files[1].crc) return -EBADMSG;
		s->sealed = true;
		return 0;
	case READ_WINDOW:
		ol_sync_quality(rssi);
		return prepare_window(s, req);
	case READ_BLOCK:
		return s->file ? -EPROTO : source_read(s, req, reply);
	case COMMIT:
		if (!s->file) {
			reply->len = 1;
			peer_slide = req->len == 19 && sys_get_le32(req->data + 11) == SLIDE_OFFER;
			reply->data[0] = peer_slide ? SLIDE_CAP : PACK_CAP;
		}
		return source_commit(s, req);
	case FINISH:
		if (req->len || s->file != count + 1) return -EPROTO;
		ol_sync_finishing();
		/* Old receivers ignore this capability and still get the full
		 * retry window. A new receiver acknowledges receipt explicitly. */
		reply->len = 1;
		reply->data[0] = RELEASE;
		return 0;
	default:
		return -EPROTO;
	}
}

static int serve(void)
{
	struct source s = {0};
	struct lr24_msg req;
	int64_t deadline = 0;
	int ret = lr24_session_id(&server);
	bool finished = false;

	if (ret) {
		return ret;
	}
	while (!ol_sync_cancelled()) {
		int16_t rssi;
		int64_t now = k_uptime_get();

		if (deadline && now >= deadline) {
			ret = finished ? 0 : -ETIMEDOUT;
			break;
		}
		ret = receive(&req, deadline ? deadline : now + 800, &rssi);
		if (ret == -ETIMEDOUT) {
			continue;
		}
		if (ret) {
			break;
		}
		if (!client) {
			if (req.type != PROBE || req.seq != 1 || !req.client || req.server ||
			    req.len != sizeof(SD_SITE_ID) - 1 || memcmp(req.data, SD_SITE_ID, req.len)) {
				continue;
			}
			client = req.client;
		}
		if (req.client != client ||
		    (req.server != server && !(req.seq == 1 && !req.server))) {
			continue;
		}
		if (finished && req.type == RELEASE && req.server == server &&
		    req.seq == sequence + 1 && req.len == 4) {
			ol_sync_peer_age(sys_get_le32(req.data));
			struct lr24_msg ack = {
				.type = RELEASE | RESPONSE, .client = client, .server = server,
				.seq = req.seq, .len = 4,
			};
			k_msleep(TURN_MS);
			sys_put_le32(ol_sync_age(), ack.data);
			ret = lr24_send_msg(&ack);
			break;
		}
		if (req.type == ABORT && req.server == server) {
			ret = req.len == 1 && req.data[0] ? -req.data[0] : -ECANCELED;
			break;
		}
		if (req.seq == sequence && !(req.type & RESPONSE) &&
		    (req.type | RESPONSE) == s.last.type) {
			if (req.type == READ_WINDOW) {
				ol_sync_repair();
			}
			ret = send_response_batch(&s, &req);
			if (ret) {
				break;
			}
			continue;
		}
		if (req.seq != sequence + 1 || finished || (req.type & RESPONSE)) {
			continue;
		}
		sequence = req.seq;
		ret = source_step(&s, &req, rssi);
		if (ret) {
			(void)send_error(ERROR_REPLY, sequence, ret);
			break;
		}
		ret = send_response_batch(&s, &req);
		if (ret) {
			break;
		}
		if (sequence == PROBES) {
			ret = lr24_set_mode(LR24_260);
			if (ret) {
				break;
			}
			ol_sync_phase(OL_SYNC_CONNECT, 0);
			ol_sync_link(LR24_260, CONTROL);
		}
		finished = req.type == FINISH;
		/* Bound the lease after a lost cancel or a failed data link.
		 * COMMIT leaves enough time to verify a large existing file. */
		deadline = k_uptime_get() + (finished ? 2600 :
			req.type == READ_WINDOW ? 12000 : s.leased ? 90000 : 4500);
	}
	if (ol_sync_cancelled() && client && !finished) {
		(void)send_error(ERROR_REPLY, sequence + 1, -ECANCELED);
		ret = -ECANCELED;
	}
	if (s.leased) {
		(void)drain_io();
		close_inventory();
		sd_source_close();
		ol_storage_sync_end();
	}
	return ret;
}


/* B: pull by file index and byte offset. Retry a lost reply with the same
 * request sequence. A's replay cache keeps progress and commits idempotent.
 */
static int exchange(uint8_t type, const uint8_t *payload, uint8_t length,
		    struct lr24_msg *reply, int16_t *signal)
{
	struct lr24_msg req = {
		.client = client, .server = server, .type = type, .seq = ++sequence, .len = length,
	};
	int attempts = type == OPEN ? 45 : !server ? 2 : type == RELEASE ? 2 : ATTEMPTS;
	int wait_ms = type == OPEN || type == MAP_CRC ? 2000 :
		      type == PROBE ? 420 : type == RELEASE ? 60 : RETRY_MS;

	if (length > sizeof(req.data)) {
		return -EINVAL;
	}
	if (length) {
		memcpy(req.data, payload, length);
	}
	for (int attempt = 0; attempt < attempts; ++attempt) {
		if (ol_sync_cancelled()) {
			return -ECANCELED;
		}
		if (type == RELEASE) sys_put_le32(ol_sync_age(), req.data);
		int ret = send(&req);

		if (ret) {
			return ret;
		}
		int64_t end = k_uptime_get() + wait_ms;

		for (;;) {
			int16_t rssi;

			ret = receive(reply, end, &rssi);
			if (ret == -ETIMEDOUT) {
				break;
			}
			if (ret) {
				return ret;
			}
			if (reply->client != client || !reply->server ||
			    (server && reply->server != server)) {
				continue;
			}
			if (reply->seq != sequence) {
				continue;
			}
			if (reply->type == ERROR_REPLY) {
				return reply->len == 1 && reply->data[0] ? -reply->data[0] : -EPROTO;
			}
			if (reply->type != (type | RESPONSE)) {
				continue;
			}
			server = reply->server;
			if (signal) {
				*signal = rssi;
			}
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int probe(void)
{
	struct quality q = {0};
	struct lr24_msg reply;
	int ret = lr24_session_id(&client);

	if (ret) {
		return ret;
	}
	for (int i = 0; i < PROBES; ++i) {
		int16_t rssi;

		ret = exchange(PROBE, (const uint8_t *)SD_SITE_ID, sizeof(SD_SITE_ID) - 1,
			       &reply, &rssi);
		if (ret) {
			return ret;
		}
		if (reply.len != sizeof(SD_SITE_ID) - 1 ||
		    memcmp(reply.data, SD_SITE_ID, reply.len)) {
			return -EACCES;
		}
		ol_sync_phase(OL_SYNC_CHECK, 0);
		sample(&q, rssi);
		k_msleep(i + 1 == PROBES ? 8 : 20);
	}
	ret = lr24_set_mode(LR24_260);
	if (ret) {
		return ret;
	}
	ol_sync_phase(OL_SYNC_CONNECT, 0);
	ol_sync_link(LR24_260, CONTROL);
	ret = check_quality(&q);
	if (ret) {
		return ret;
	}
	/* Do not take the SD lease if only LoRa is in range. */
	int16_t rssi;

	ret = exchange(LINK_READY, NULL, 0, &reply, &rssi);
	if (!ret) {
		if (reply.len) {
			return -EPROTO;
		}
		ol_sync_quality(rssi);
		/* Use only the weaker of the LoRa and FLRC observations.
		 * Bad first-pass delivery still backs off within this window. */
		int strength = MIN(q.sum / q.valid, rssi);
		uint8_t initial = strength >= -75 ? LR24_2600 :
				  strength >= -86 ? LR24_1300 :
				  strength >= -94 ? LR24_650 : LR24_260;
		choose_rate(MIN(initial, ol_sync_cap()), START);
	}
	return ret;
}

static int download_manifest(void)
{
	const struct sd_sync_entry *entry = &files[0];
	uint32_t offset = 0, crc = 0;
	int ret = sd_mirror_begin(SD_MANIFEST_DEST_REL);

	if (ret) return ret;
	ol_sync_file(entry->path, entry->size, 0);
	while (!ret && offset < entry->size) {
		uint8_t request[6];
		struct lr24_msg reply;

		sys_put_le16(0, request);
		sys_put_le32(offset, request + 2);
		ret = exchange(READ_BLOCK, request, sizeof(request), &reply, NULL);
		if (ret) {
			break;
		}
		if (reply.len != MIN(LR24_BODY_MAX, entry->size - offset)) {
			ret = -EBADMSG;
			break;
		}
		ret = sd_mirror_write(reply.data, reply.len);
		if (ret) {
			break;
		}
		crc = crc32_ieee_update(crc, reply.data, reply.len);
		offset += reply.len;
		ol_sync_file(entry->path, entry->size, offset);
	}
	if (!ret && crc != entry->crc) {
		ret = -EBADMSG;
	}
	if (!ret) {
		ret = sd_mirror_finish(entry->size, entry->crc);
	}
	if (ret) {
		sd_mirror_abort();
	}
	return ret;
}

/* B has one active writer. The private stage either holds a replacement
 * from offset zero, or just the suffix of a verified append-only file.
 * File length on disk is only a candidate checkpoint, never a trust anchor. */
struct sink {
	char final[SD_PATH_MAX + 56], temp[SD_PATH_MAX + 56], backup[SD_PATH_MAX + 56];
	struct fs_file_t old, out;
	struct stage_writer writer;
	bool existing, writing, suffix;
	uint32_t original, base, extent, crc, seed, offset, net, reused, resumed;
	uint32_t durability, pending, last_contact;
	uint16_t index;
	uint8_t pending_blocks;
};

static int keep(struct sink *b)
{
	if (ol_sync_cancelled()) return -ECANCELED;
	if (k_uptime_get_32() - b->last_contact < 2000) return 0;
	struct lr24_msg reply;

	int ret = exchange(KEEP, NULL, 0, &reply, NULL);
	b->last_contact = k_uptime_get_32();
	return ret;
}

static int exact_read(struct fs_file_t *fp, uint8_t *buf, size_t n)
{
	uint32_t start = k_uptime_get_32();
	ssize_t got = fs_read(fp, buf, n);
	perf.io.read_ms += k_uptime_get_32() - start;
	if (got > 0) perf.io.read_bytes += got;
	return got < 0 ? got : got == n ? 0 : -EIO;
}

static int make_parent(char *path)
{
	char *p = path + sizeof(SD_MIRROR_META);

	for (; *p; p++) {
		if (*p != '/') continue;
		*p = '\0';
		struct fs_dirent info;
		int ret = fs_stat(path, &info);
		if (ret == -ENOENT) ret = fs_mkdir(path);
		else if (!ret && info.type != FS_DIR_ENTRY_DIR) ret = -ENOTDIR;
		*p = '/';
		if (ret && ret != -EEXIST) return ret;
	}
	return 0;
}

static int old_open(struct sink *b)
{
	const char *name = files[1].path;
	struct fs_dirent info;
	snprintk(b->final, sizeof(b->final), SD_MIRROR_ROOT "/%s", name);
	snprintk(b->backup, sizeof(b->backup), SD_MIRROR_META "/BACKUP/%s", name);
	int ret = fs_stat(b->final, &info);
	if (ret == -ENOENT) {
		/* A reset between the two renames leaves the previous mirror here. */
		ret = fs_stat(b->backup, &info);
		if (ret == -ENOENT) return 0;
		if (!ret && info.type == FS_DIR_ENTRY_FILE) ret = fs_rename(b->backup, b->final);
	}
	if (ret) return ret;
	if (info.type != FS_DIR_ENTRY_FILE || info.size > UINT32_MAX) return -EINVAL;
	b->original = info.size;
	fs_file_t_init(&b->old);
	ret = fs_open(&b->old, b->final, FS_O_READ);
	b->existing = !ret;
	return ret;
}

static int open_stage(struct sink *b, bool tail, bool only_if_present)
{
	struct fs_dirent info;
	const char *folder = ol_sync_benchmark() ? "SPEED" : tail ? "TAIL" : "PART";
	snprintk(b->temp, sizeof(b->temp), SD_MIRROR_META "/%s/%s", folder, files[1].path);
	int ret = fs_stat(b->temp, &info);
	/* Preserve legacy non-preallocated partials in PART/TAIL/SPEED.
	 * Reserved stages use a distinct tree with an explicit cursor. */
	if (ret == -ENOENT) {
		snprintk(b->temp, sizeof(b->temp), SD_MIRROR_META "/RESV/%s/%s", folder, files[1].path);
		snprintk(b->writer.checkpoint, sizeof(b->writer.checkpoint),
			 SD_MIRROR_META "/CP/%s/%s", folder, files[1].path);
		ret = fs_stat(b->temp, &info);
	}
	if (ret == -ENOENT && only_if_present) return 0;
	if (ret && ret != -ENOENT) return ret;
	if (!ret && info.type != FS_DIR_ENTRY_FILE) return -EINVAL;
	b->base = tail ? b->original : 0;
	b->suffix = tail;
	b->seed = tail ? b->crc : 0;
	uint32_t wanted = files[1].size - b->base;
	bool existing = !ret;
	uint32_t allocated = existing ? MIN(info.size, wanted) : 0;
	b->extent = allocated;
	if (b->writer.checkpoint[0]) {
		if (existing) {
			ret = load_cursor(&b->writer, &b->extent);
			if (ret) return ret;
		} else {
			struct fs_dirent prior;
			ret = fs_stat(b->writer.checkpoint, &prior);
			if (!ret) {
				if (prior.type != FS_DIR_ENTRY_FILE) return -EINVAL;
				ret = fs_unlink(b->writer.checkpoint);
				if (ret) return ret;
			} else if (ret != -ENOENT) return ret;
		}
	}
	uint32_t capacity, free_kib;
	ret = sd_card_space(&capacity, &free_kib);
	if (ret) return ret;
	uint64_t need = (uint64_t)wanted - allocated + (tail ? wanted : 0);
	if (need + 1024 * 1024 > (uint64_t)free_kib * 1024) return -ENOSPC;
	ret = open_private(&b->out, b->temp, FS_O_CREATE | FS_O_READ | FS_O_WRITE);
	if (ret) return ret;
	b->writing = true;
	b->writer.file = &b->out;
	b->writer.synced = b->writer.written = b->extent;
	b->durability = b->base;
	if (existing && info.size > allocated) ret = fs_truncate(&b->out, allocated);
	if (!ret && !allocated && b->writer.checkpoint[0]) {
		ret = ol_sd_allocate(&b->out, wanted, &perf.io);
	}
	if (!ret) ret = fs_seek(&b->out, 0, FS_SEEK_SET);
	return ret;
}

static int flush_pending(struct sink *b)
{
	uint32_t wait = k_uptime_get_32();
	int ret = drain_io();
	perf.sd_wait_ms += k_uptime_get_32() - wait;
	if (!ret && b->pending) {
		b->durability = MIN(b->pending, b->base + b->writer.synced);
		ol_sync_delta(DELTA_RECEIVE, b->durability, 0, 0, b->pending_blocks, 0, 0);
	}
	b->pending = 0;
	return ret;
}

/* Copy verified prefix locally only on an interior change or truncation.
 * An ordinary append never rewrites the old prefix. */
static int replace_prefix(struct sink *b)
{
	int ret = open_stage(b, false, false);
	if (!ret && b->offset) ret = fs_seek(&b->old, 0, FS_SEEK_SET);
	uint32_t left = b->offset, crc = 0;
	bool stream = ol_sync_stream_crc();
	while (!ret && left) {
		uint32_t n = MIN(BLOCK_BYTES, left);
		ret = keep(b);
		if (!ret) ret = exact_read(&b->old, other_bank(), n);
		if (!ret && stream) crc = crc32_ieee_update(crc, other_bank(), n);
		if (!ret) ret = stage_write(&b->writer, other_bank(), n);
		left -= n;
	}
	/* Check the bytes actually copied, not just the earlier comparison. */
	if (!ret && stream && crc != b->crc) ret = -EBADMSG;
	return ret;
}

static int read_at(struct fs_file_t *file, uint32_t offset, uint32_t n)
{
	off_t pos = fs_tell(file);
	int ret = pos == offset ? 0 : fs_seek(file, offset, FS_SEEK_SET);
	return ret ? ret : exact_read(file, batch, n);
}

static int receive_data(struct sink *b, uint32_t n, const uint32_t *expected, struct block *tail)
{
	uint32_t start = k_uptime_get_32();
	bool pipelined = job.active;
	bool carry = tail && tail->size;
	struct block parts[2];

	parts[0] = carry ? *tail : new_block(MIN(n, BLOCK_BYTES));
	parts[1] = new_block(n - parts[0].size);
	int ret = fetch_window(b->index, b->offset, parts, carry);
	if (!ret && expected && parts[0].crc != *expected) ret = -EBADMSG;
	if (!ret && tail) {
		if (parts[1].missing) {
			*tail = parts[1];
			n = parts[0].size;
			memcpy(encoded, encoded + BLOCK_BYTES, tail->wire);
		} else {
			*tail = (struct block){0};
		}
	}
	int prior = flush_pending(b);
	if (ret || prior) return prior ? prior : ret;
	if (fs_tell(&b->out) != b->offset - b->base) {
		ret = fs_seek(&b->out, b->offset - b->base, FS_SEEK_SET);
		if (ret) return ret;
	}
	b->crc = crc32_ieee_update(b->crc, batch, n);
	b->net += n;
	b->offset += n;
	b->last_contact = k_uptime_get_32();
	b->pending = b->offset;
	b->pending_blocks = DIV_ROUND_UP(n, BLOCK_BYTES);
	queue_io(&b->writer, batch, n);
	batch = other_bank();
	ol_sync_payload(n, k_uptime_get_32() - start);
	ol_sync_delta(DELTA_RECEIVE, b->durability, 0, 0, 0, expected != NULL, pipelined);
	ol_sync_file(files[1].path, files[1].size, b->offset);
	return 0;
}

/* Walk the actual old file or the saved partial. A signs only requested
 * ranges. The last range ends exactly at the old EOF, even mid-block. */
static int compare_until(struct sink *b, uint32_t end, bool partial)
{
	while (b->offset < end) {
		uint32_t page = MIN(end - b->offset, PAGE_BLOCKS * BLOCK_BYTES);
		uint8_t query[10];
		struct lr24_msg reply;

		sys_put_le16(b->index, query);
		sys_put_le32(b->offset, query + 2);
		sys_put_le32(page, query + 6);
		/* A retained old file has no outstanding writer. Never run this
		 * on a partially assembled destination or unverified checkpoint. */
		bool parallel = !partial && b->existing && !b->writing && !job.active &&
				fs_tell(&b->old) == b->offset;
		if (parallel) submit_io(NULL, other_bank(), page, &b->old, b->crc);
		int ret = exchange(MAP_CRC, query, sizeof(query), &reply, NULL);
		int local = parallel ? drain_io() : 0;
		if (ret || local) return ret ? ret : local;
		unsigned int blocks = DIV_ROUND_UP(page, BLOCK_BYTES);
		if (reply.len != 4 * blocks) return -EPROTO;
		b->last_contact = k_uptime_get_32();
		if (parallel) {
			unsigned int i = 0;
			while (i < blocks && job.hashes[i] == sys_get_le32(reply.data + 4 * i)) i++;
			if (i == blocks) {
				b->crc = job.rolling;
				b->offset += page;
				b->reused += page;
				b->durability = b->offset;
				ol_sync_delta(DELTA_COMPARE, b->offset, page, 0, blocks, 0, 0);
				ol_sync_file(files[1].path, files[1].size, b->offset);
				continue;
			}
		}
		for (unsigned int i = 0; page; i++) {
			uint32_t n = MIN(BLOCK_BYTES, page);
			uint32_t expected = sys_get_le32(reply.data + 4 * i);
			bool match = false, resumed = false;

			page -= n;
			ret = flush_pending(b);
			if (!ret) ret = keep(b);
			if (ret) return ret;
			if (partial) {
				ret = read_at(&b->out, b->offset - b->base, n);
				if (ret) return ret;
				resumed = match = crc32_ieee(batch, n) == expected;
			}
			if (!match && b->existing && b->offset <= b->original &&
			    n <= b->original - b->offset) {
				ret = read_at(&b->old, b->offset, n);
				if (ret) return ret;
				match = crc32_ieee(batch, n) == expected;
			}
			if (!match) {
				if (!b->writing) {
					ret = replace_prefix(b);
					if (ret) return ret;
				}
				ret = receive_data(b, n, &expected, NULL);
				if (ret) return ret;
				continue;
			}
			if (b->writing && !resumed) {
				ret = fs_seek(&b->out, b->offset - b->base, FS_SEEK_SET);
				if (!ret) ret = stage_write(&b->writer, batch, n);
				if (ret) return ret;
			}
			b->crc = crc32_ieee_update(b->crc, batch, n);
			b->offset += n;
			b->durability = b->writing ? MIN(b->offset, b->base + b->writer.synced) : b->offset;
			if (resumed) b->resumed += n;
			else b->reused += n;
			ol_sync_delta(DELTA_COMPARE, b->durability, resumed ? 0 : n, resumed ? n : 0, 1, 0, 0);
			ol_sync_file(files[1].path, files[1].size, b->offset);
		}
	}
	return flush_pending(b);
}

/* Both paths require the authenticated SEAL with the full file CRC, all
 * writes, sync and the exact length. Optionally scan the stored bytes too. */
static int check_disk(struct sink *b, struct fs_file_t *fp, uint32_t start)
{
	uint32_t left = files[1].size - b->base, crc = b->seed;
	int ret = fs_seek(fp, 0, FS_SEEK_END);
	if (ret) return ret;
	off_t end = fs_tell(fp);
	if (end < 0) return (int)end;
	if (end != (off_t)(start + left)) return -EMSGSIZE;
	if (ol_sync_stream_crc()) return 0;
	ret = fs_seek(fp, start, FS_SEEK_SET);
	while (!ret && left) {
		uint32_t n = MIN(left, BLOCK_BYTES);
		ret = keep(b);
		if (!ret) ret = exact_read(fp, batch, n);
		if (!ret) crc = crc32_ieee_update(crc, batch, n);
		left -= n;
	}
	return ret ? ret : crc == b->crc ? 0 : -EBADMSG;
}

static int append_tail(struct sink *b)
{
	struct fs_file_t final;
	struct stage_writer append = { .file = &final };
	struct fs_dirent info;
	int ret = fs_stat(b->final, &info);
	if (ret || info.size != b->base) return ret ? ret : -ESTALE;
	ret = fs_seek(&b->out, 0, FS_SEEK_SET);
	if (ret) return ret;
	fs_file_t_init(&final);
	ret = fs_open(&final, b->final, FS_O_READ | FS_O_WRITE);
	if (ret) return ret;
	ret = fs_seek(&final, b->base, FS_SEEK_SET);
	/* In fast mode validate the staged suffix on its only mandatory read.
	 * Seed with the verified original prefix and roll back on mismatch. */
	bool stream = ol_sync_stream_crc();
	uint32_t left = files[1].size - b->base, crc = b->seed;
	while (!ret && left) {
		uint32_t n = MIN(BLOCK_BYTES, left);
		ret = keep(b);
		if (!ret) ret = exact_read(&b->out, batch, n);
		if (!ret && stream) crc = crc32_ieee_update(crc, batch, n);
		if (!ret) ret = stage_write(&append, batch, n);
		left -= n;
	}
	if (!ret && stream && crc != b->crc) ret = -EBADMSG;
	if (!ret && ol_sync_cancelled()) ret = -ECANCELED;
	if (!ret) ret = stage_sync(&append, false);
	if (!ret) ret = check_disk(b, &final, b->base);
	if (ret) {
		int undo = fs_truncate(&final, b->base);
		if (!undo) undo = fs_sync(&final);
		if (undo) ret = undo;
	}
	int close_ret = fs_close(&final);
	return ret ? ret : close_ret;
}

static int publish(struct sink *b)
{
	ol_sync_delta(DELTA_VERIFY, b->offset, 0, 0, 0, 0, 0);
	int ret = stage_sync(&b->writer, false);
	if (!ret) ret = check_disk(b, &b->out, 0);
	if (ret || ol_sync_cancelled()) return ret ? ret : -ECANCELED;
	ol_sync_delta(DELTA_PUBLISH, b->offset, 0, 0, 0, 0, 0);
	if (b->suffix) ret = append_tail(b);
	int close_ret = fs_close(&b->out);
	b->writing = false;
	if (ret || close_ret) return ret ? ret : close_ret;
	if (b->suffix || ol_sync_benchmark()) {
		return fs_unlink(b->temp);
	}
	if (b->existing) {
		ret = make_parent(b->backup);
		if (ret) return ret;
		struct fs_dirent bak;
		ret = fs_stat(b->backup, &bak);
		if (!ret && bak.type != FS_DIR_ENTRY_FILE) return -EINVAL;
		if (!ret) ret = fs_unlink(b->backup);
		if (ret && ret != -ENOENT) return ret;
		ret = fs_rename(b->final, b->backup);
		if (ret) return ret;
	}
	ret = fs_rename(b->temp, b->final);
	if (b->existing) {
		if (ret) (void)fs_rename(b->backup, b->final);
		else (void)fs_unlink(b->backup);
	}
	return ret;
}

static int assemble(struct sink *b)
{
	uint32_t size = files[1].size;
	/* Benchmark with the selected verification policy in a private stage.
	 * Do not replace the normal mirror or its partial checkpoints. */
	int ret = ol_sync_benchmark() ? 0 : old_open(b);
	/* Without a published file we always need the stage. Probe and
	 * open it in one pass, including existing resumable downloads. */
	if (!ret) ret = open_stage(b, false, b->existing);
	if (!ret && b->writing) ret = compare_until(b, b->extent, true);
	if (!ret && b->existing) ret = compare_until(b, MIN(size, b->original), false);
	if (ret) return ret;
	if (!b->writing && b->existing && b->original < size) {
		ret = open_stage(b, true, false);
		if (!ret) ret = compare_until(b, b->base + b->extent, true);
	} else if (!b->writing && (!b->existing || b->original != size)) {
		ret = replace_prefix(b);
	}
	struct block tail = {0};
	while (!ret && b->offset < size) {
		uint32_t capacity = window_slots() * DATA_BYTES;
		/* Only extend a proven strong link. If it weakens, finish the
		 * outstanding block before falling back to shorter bursts. */
		bool expand = peer_slide && chosen == LR24_2600 && fast_credit >= 2;
		if (tail.size) capacity = tail.size;
		if (expand) capacity += BLOCK_BYTES;
		uint32_t n = MIN(size - b->offset, capacity);
		ret = receive_data(b, n, NULL, &tail);
	}
	uint32_t wait = k_uptime_get_32();
	int pending = flush_pending(b);
	if (b->net) ol_sync_payload(0, k_uptime_get_32() - wait);
	if (ret || pending) return ret ? ret : pending;

	uint8_t check[6];
	struct lr24_msg reply;
	sys_put_le16(b->index, check);
	sys_put_le32(b->crc, check + 2);
	ret = exchange(SEAL, check, sizeof(check), &reply, NULL);
	if (!ret && reply.len) ret = -EPROTO;
	if (!ret) files[1].crc = b->crc;
	return ret;
}

static int mirror_entry(uint16_t index)
{
	struct sink b = { .index = index, .last_contact = k_uptime_get_32() };
	const struct sd_sync_entry *entry = &files[index ? 1 : 0];
	int ret;
	bool skip = false;

	if (!index) {
		ret = download_manifest();
	} else {
		ol_sync_file(entry->path, entry->size, 0);
		ol_sync_delta(DELTA_COMPARE, 0, 0, 0, 0, 0, 0);
		ret = assemble(&b);
		int pending = flush_pending(&b);
		if (!ret) ret = pending;
		if (b.existing) {
			int closed = fs_close(&b.old);
			if (!ret) ret = closed;
		}
		skip = !b.writing;
		if (!ret && !skip) ret = publish(&b);
		if (!ret) ol_sync_delta(DELTA_IDLE, b.offset, 0, 0, 0, 0, 0);
		if (b.writing) {
			/* Graceful cancellation also commits a short final batch.
			 * A failed sync never advances the recorded extent. */
			int saved = stage_sync(&b.writer, true);
			int closed = fs_close(&b.out);
			if (saved || closed) ret = saved ? saved : closed;
		}
		if (!ret && b.writer.has_record) {
			int removed = fs_unlink(b.writer.checkpoint);
			if (removed && removed != -ENOENT) ret = removed;
		}
	}
	if (ret) return ret;

	uint8_t ack[19];
	struct lr24_msg response;
	sys_put_le16(index, ack);
	sys_put_le32(entry->size, ack + 2);
	sys_put_le32(entry->crc, ack + 6);
	ack[10] = skip;
	sys_put_le32(b.reused, ack + 11);
	sys_put_le32(b.resumed, ack + 15);
	/* Older A ignores the manifest reuse counter and answers PACK_CAP. */
	if (!index) sys_put_le32(SLIDE_OFFER, ack + 11);
	ret = exchange(COMMIT, ack, sizeof(ack), &response, NULL);
	if (!ret && !index) {
		peer_slide = response.len == 1 && response.data[0] == SLIDE_CAP;
		bool supports_pack = peer_slide || (response.len == 1 && response.data[0] == PACK_CAP);
		peer_fast = supports_pack || (response.len == 1 && response.data[0] == FAST_CAP);
		peer_pack = supports_pack && !ol_sync_raw_test();
	}
	if (!ret && index) {
		if (skip) skipped++;
		else copied++;
		bytes_done += b.net;
		progress();
	}
	return ret;
}

static int pull_all(void)
{
	struct lr24_msg ready;
	int ret = exchange(OPEN, NULL, 0, &ready, NULL);

	if (ret) {
		return ret;
	}
	if (ready.len != 16) {
		return -EPROTO;
	}
	started = true;
	ol_sync_phase(OL_SYNC_LIST, 0);
	uint32_t expected_count = sys_get_le32(ready.data + 8);
	uint32_t expected_total = sys_get_le32(ready.data + 12);

	strcpy(files[0].path, SD_MANIFEST_REL);
	files[0].size = sys_get_le32(ready.data);
	files[0].crc = sys_get_le32(ready.data + 4);
	if (!files[0].size || files[0].size > MAX_MANIFEST || expected_count >= UINT16_MAX) {
		return -E2BIG;
	}
	count = expected_count;
	total = expected_total;
	ol_sync_inventory(total);
	progress();
	ret = mirror_entry(0);
	if (!ret) ret = start_inventory(true);
	for (uint16_t i = 1; !ret && i <= count; ++i) {
		if (ol_sync_cancelled()) return -ECANCELED;
		ret = mirror_entry(i);
		if (!ret) ret = inventory_next();
	}
	if (!ret) {
		ol_sync_finishing();
		ret = exchange(FINISH, NULL, 0, &ready, NULL);
	}
	if (!ret && ready.len == 1 && ready.data[0] == RELEASE) {
		uint8_t stamp[4] = {0};
		int ack = exchange(RELEASE, stamp, sizeof(stamp), &ready, NULL);

		if (!ack && ready.len == 4) ol_sync_peer_age(sys_get_le32(ready.data));
		/* FINISH was already acknowledged. A lost optional receipt
		 * means unconfirmed remote exit, not a second file commit. */
	}
	return ret;
}

static int pull(void)
{
	int ret = probe();

	if (!ret) {
		ret = ol_storage_sync_begin();
		if (!ret) {
			ret = pull_all();
			char report[256];

			snprintk(report, sizeof(report),
				 "SITE=%s\nLINK=LORA_FLRC_DELTA\nMODE=%s\nRESULT=%s\nERROR=%d\nFILES=%u\n"
				 "COPIED=%u\nSKIPPED=%u\nBYTES=%u\n",
				 SD_SITE_ID, ol_sync_benchmark() ? "SPEED" : "MIRROR",
				 ret ? "FAIL" : "PASS", ret,
				 count, copied, skipped, bytes_done);
			if (count || !ret) {
				(void)sd_report_write(report);
			}
			close_inventory();
			sd_mirror_abort();
			ol_storage_sync_end();
		}
	}
	if (ret && server) {
		(void)send_error(ABORT, sequence, ret);
		/* If B stops during a burst, A is still transmitting. Repeat the
		 * authenticated cancellation on the rendezvous rate after TX. */
		if (started && ol_sync_cancelled()) {
			k_msleep(230);
			(void)send_error(ABORT, sequence, ret);
			k_msleep(720);
			(void)send_error(ABORT, sequence, ret);
		}
	}
	return ret;
}

int ol_transfer_run(bool source)
{
	int ret = -ECANCELED;

	perf = (struct ol_burst_stats){0};
	/* Only discovery can retry independently. A new transfer always needs
	 * fresh nonces and another two-way link-quality check. */
	while (!ol_sync_cancelled()) {
		reset_session();
		peer_slide = peer_fast = peer_pack = false;
		fast_credit = 0;
		batch = bank[0];
		chosen = LR24_260;
		reason = START;
		good_windows = 0;
		ret = lr24_set_mode(LR24_DISCOVERY);
		if (ret) {
			break;
		}
		ol_sync_link(LR24_DISCOVERY, 0);
		ret = source ? serve() : pull();
		if (!ret || started || (ret != -ETIMEDOUT && ret != -ERANGE && ret != -ENODATA)) {
			break;
		}
		ol_sync_phase(OL_SYNC_WAIT, ret);
		k_msleep(source ? 100 : 480 + (client & 255));
	}
	ol_sync_burst_stats(&perf);
	return ret;
}
