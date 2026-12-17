#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include <time.h>

#include "khash.h"
#include "hash64.h"

/*
 * NOTE: this module is NOT internally thread-safe.
 * The caller (main.cpp) MUST hold the global lock around every call
 * to any firewall_* function, including firewall_init / firewall_free
 * and the firewall_set_* functions.
 */

#define FIREWALL_DEFAULT_LIGHT_TIMEOUT      (4 * 60)
#define FIREWALL_DEFAULT_HEAVY_TIMEOUT      (3600 * 4)
#define FIREWALL_DEFAULT_LIGHT_THRESHOLD    2
#define FIREWALL_DEFAULT_HEAVY_THRESHOLD    10
#define FIREWALL_DEFAULT_RPM_THRESHOLD      200

KHASH_MAP_INIT_INT64(ip_list, uint32_t)

struct firewall_container {
	khash_t(ip_list) *rotation_1_light;
	khash_t(ip_list) *rotation_2_light;
	time_t rotation_light_timestamp;

	khash_t(ip_list) *rotation_1_heavy;
	khash_t(ip_list) *rotation_2_heavy;
	time_t rotation_heavy_timestamp;

	khash_t(ip_list) *always_block;

	khash_t(ip_list) *requests_per_minute_count;
	time_t requests_per_minute_timestamp;

	khash_t(ip_list) *flagged;

	uint32_t rotation_light_timeout;
	uint32_t rotation_heavy_timeout;
	uint32_t rotation_light_threshold;
	uint32_t rotation_heavy_threshold;
	uint32_t requests_per_minute_threshold;

	uint32_t rotation_light_epoch;
	uint32_t rotation_heavy_epoch;

	uint64_t hash_seed;
};

static inline uint32_t _firewall_add(uint32_t a, uint32_t b) {
	uint64_t s = (uint64_t)a + (uint64_t)b;
	return (s > UINT32_MAX) ? UINT32_MAX : (uint32_t)s;
}

static inline int _firewall_to_int(uint64_t v) {
	return (v > (uint64_t)INT_MAX) ? INT_MAX : (int)v;
}

void firewall_free(struct firewall_container *container) {
	if (!container)
		return;

	if (container->rotation_1_light)
		kh_destroy(ip_list, container->rotation_1_light);

	if (container->rotation_2_light)
		kh_destroy(ip_list, container->rotation_2_light);

	if (container->rotation_1_heavy)
		kh_destroy(ip_list, container->rotation_1_heavy);

	if (container->rotation_2_heavy)
		kh_destroy(ip_list, container->rotation_2_heavy);

	if (container->always_block)
		kh_destroy(ip_list, container->always_block);

	if (container->requests_per_minute_count)
		kh_destroy(ip_list, container->requests_per_minute_count);

	if (container->flagged)
		kh_destroy(ip_list, container->flagged);

	free(container);
}

struct firewall_container *firewall_init(uint32_t rotation_light_timeout, uint32_t rotation_heavy_timeout, uint32_t rotation_light_threshold, uint32_t rotation_heavy_threshold, uint32_t requests_per_minute_threshold) {
	if ((!rotation_light_timeout) || (!rotation_heavy_timeout))
		return NULL;

	struct firewall_container *container = (struct firewall_container *)malloc(sizeof(struct firewall_container));
	if (!container)
		return NULL;

	memset(container, 0, sizeof(struct firewall_container));

	container->rotation_1_light = kh_init(ip_list);
	container->rotation_2_light = kh_init(ip_list);
	container->rotation_1_heavy = kh_init(ip_list);
	container->rotation_2_heavy = kh_init(ip_list);
	container->always_block = kh_init(ip_list);
	container->requests_per_minute_count = kh_init(ip_list);
	container->flagged = kh_init(ip_list);

	if ((!container->rotation_1_light) || (!container->rotation_2_light) ||
	    (!container->rotation_1_heavy) || (!container->rotation_2_heavy) ||
	    (!container->always_block) || (!container->requests_per_minute_count) ||
	    (!container->flagged)) {
		firewall_free(container);
		return NULL;
	}

	container->rotation_light_timeout = rotation_light_timeout;
	container->rotation_heavy_timeout = rotation_heavy_timeout;
	container->rotation_light_threshold = rotation_light_threshold;
	container->rotation_heavy_threshold = rotation_heavy_threshold;
	container->requests_per_minute_threshold = requests_per_minute_threshold;

	time_t now = time(NULL);

	container->rotation_light_timestamp = now + rotation_light_timeout;
	container->rotation_heavy_timestamp = now + rotation_heavy_timeout;
	container->requests_per_minute_timestamp = now + 60;

	// no srand(): it reseeds the global PRNG of the whole process.
	// mix time, the container address and rand() instead.
	uint64_t seed = (uint64_t)now;
	seed = (seed << 32) ^ (seed >> 7);
	seed ^= (uint64_t)(uintptr_t)container;
	seed ^= ((uint64_t)rand() << 31) ^ (uint64_t)rand();
	container->hash_seed = seed;

	return container;
}

// ---- setters (caller must hold the lock) ----
void firewall_set_light_threshold(struct firewall_container *container, uint32_t value) {
	if (!container)
		return;
	container->rotation_light_threshold = value ? value : FIREWALL_DEFAULT_LIGHT_THRESHOLD;
}

void firewall_set_heavy_threshold(struct firewall_container *container, uint32_t value) {
	if (!container)
		return;
	container->rotation_heavy_threshold = value ? value : FIREWALL_DEFAULT_HEAVY_THRESHOLD;
}

void firewall_set_light_timeout(struct firewall_container *container, uint32_t value) {
	if (!container)
		return;
	container->rotation_light_timeout = value ? value : FIREWALL_DEFAULT_LIGHT_TIMEOUT;
	container->rotation_light_timestamp = time(NULL) + container->rotation_light_timeout;
}

void firewall_set_heavy_timeout(struct firewall_container *container, uint32_t value) {
	if (!container)
		return;
	container->rotation_heavy_timeout = value ? value : FIREWALL_DEFAULT_HEAVY_TIMEOUT;
	container->rotation_heavy_timestamp = time(NULL) + container->rotation_heavy_timeout;
}

void firewall_set_requests_per_minute_threshold(struct firewall_container *container, uint32_t value) {
	if (!container)
		return;
	container->requests_per_minute_threshold = value ? value : FIREWALL_DEFAULT_RPM_THRESHOLD;
}

static khash_t(ip_list) *_firewall_get_light_rotation(struct firewall_container *container, int switch_to_next_epoch_after_half_timeout) {
	uint32_t epoch = container->rotation_light_epoch;
	if (switch_to_next_epoch_after_half_timeout) {
		time_t half = container->rotation_light_timeout / 2;
		if ((half > 0) && (time(NULL) >= (container->rotation_light_timestamp - half)))
			epoch ++;
	}
	if (epoch % 2 == 0)
		return container->rotation_1_light;

	return container->rotation_2_light;
}

static inline uint64_t _firewall_hash(struct firewall_container *container, const char *str) {
	if (!str)
		return hash64(str, 0, container->hash_seed);

	return hash64(str, strlen(str), container->hash_seed);
}

static khash_t(ip_list) *_firewall_get_heavy_rotation(struct firewall_container *container, int switch_to_next_epoch_after_half_timeout) {
	uint32_t epoch = container->rotation_heavy_epoch;
	if (switch_to_next_epoch_after_half_timeout) {
		time_t half = container->rotation_heavy_timeout / 2;
		// fixed: was compared against rotation_heavy_timeout instead of the timestamp
		if ((half > 0) && (time(NULL) >= (container->rotation_heavy_timestamp - half)))
			epoch ++;
	}
	if (epoch % 2 == 0)
		return container->rotation_1_heavy;

	return container->rotation_2_heavy;
}

static uint64_t _firewall_check(khash_t(ip_list) *epoch, uint64_t ip_hash) {
	khint_t k = kh_get(ip_list, epoch, ip_hash);

	if (k == kh_end(epoch))
		return 0;

	return (uint64_t)kh_value(epoch, k);
}

// returns 0 on success, -1 if the insertion failed (out of memory)
static int _firewall_set(khash_t(ip_list) *epoch, uint64_t ip_hash, uint32_t value) {
	int absent = 0;
	khint_t k = kh_put(ip_list, epoch, ip_hash, &absent);

	if (absent < 0)
		return -1;

	kh_value(epoch, k) = value;
	return 0;
}

void firewall_check_threshold(struct firewall_container *container) {
	if (!container)
		return;

	time_t now = time(NULL);

	if (now >= container->rotation_light_timestamp) {
		khash_t(ip_list) *old_epoch = _firewall_get_light_rotation(container, 0);
		kh_clear(ip_list, old_epoch);

		kh_clear(ip_list, container->flagged);

		container->rotation_light_timestamp = now + container->rotation_light_timeout;
		container->rotation_light_epoch ++;
	}

	if (now >= container->rotation_heavy_timestamp) {
		khash_t(ip_list) *old_epoch = _firewall_get_heavy_rotation(container, 0);
		kh_clear(ip_list, old_epoch);

		container->rotation_heavy_timestamp = now + container->rotation_heavy_timeout;
		container->rotation_heavy_epoch ++;
	}

	if (now >= container->requests_per_minute_timestamp) {
		kh_clear(ip_list, container->requests_per_minute_count);
		container->requests_per_minute_timestamp = now + 60;
	}
}

int firewall_is_blocked(struct firewall_container *container, const char *tag) {
	if (!container)
		return -1;

	firewall_check_threshold(container);

	uint64_t ip_hash = _firewall_hash(container, tag);

	uint64_t count = _firewall_check(container->rotation_1_heavy, ip_hash) + _firewall_check(container->rotation_2_heavy, ip_hash);

	if (count >= container->rotation_heavy_threshold)
		return 1;

	count = _firewall_check(container->rotation_1_light, ip_hash) + _firewall_check(container->rotation_2_light, ip_hash);

	if (count >= container->rotation_light_threshold)
		return 1;

	count = _firewall_check(container->requests_per_minute_count, ip_hash);
	if (count >= container->requests_per_minute_threshold)
		return 1;

	return _firewall_to_int(_firewall_check(container->always_block, ip_hash));
}

int firewall_light_block(struct firewall_container *container, const char *tag, int counter) {
	if (!container)
		return -1;

	if (counter <= 0)
		counter = 1;

	firewall_check_threshold(container);

	uint64_t ip_hash = _firewall_hash(container, tag);

	khash_t(ip_list) *epoch = _firewall_get_light_rotation(container, 1);

	uint64_t count = _firewall_check(epoch, ip_hash);

	if (count >= container->rotation_light_threshold)
		return _firewall_to_int(count);

	count = _firewall_add((uint32_t)count, (uint32_t)counter);

	_firewall_set(epoch, ip_hash, (uint32_t)count);

	return _firewall_to_int(count);
}

int firewall_heavy_block(struct firewall_container *container, const char *tag, int counter) {
	if (!container)
		return -1;

	if (counter <= 0)
		counter = 1;

	firewall_check_threshold(container);

	uint64_t ip_hash = _firewall_hash(container, tag);

	khash_t(ip_list) *epoch = _firewall_get_heavy_rotation(container, 1);

	uint64_t count = _firewall_check(epoch, ip_hash);

	if (count >= container->rotation_heavy_threshold)
		return _firewall_to_int(count);

	count = _firewall_add((uint32_t)count, (uint32_t)counter);

	_firewall_set(epoch, ip_hash, (uint32_t)count);

	return _firewall_to_int(count);
}

int firewall_always_block(struct firewall_container *container, const char *tag) {
	if (!container)
		return -1;

	firewall_check_threshold(container);

	uint64_t ip_hash = _firewall_hash(container, tag);

	khash_t(ip_list) *epoch = container->always_block;

	uint64_t count = _firewall_check(epoch, ip_hash);

	if (count > 0)
		return _firewall_to_int(count);

	_firewall_set(epoch, ip_hash, 1);

	return 1;
}

int firewall_inc_request_count(struct firewall_container *container, const char *tag) {
	if (!container)
		return 0;

	firewall_check_threshold(container);

	uint64_t ip_hash = _firewall_hash(container, tag);

	uint32_t count = _firewall_add((uint32_t)_firewall_check(container->requests_per_minute_count, ip_hash), 1);

	_firewall_set(container->requests_per_minute_count, ip_hash, count);

	return (count > container->requests_per_minute_threshold);
}

int firewall_flag(struct firewall_container *container, const char *tag, int counter) {
	if (!container)
		return 0;

	firewall_check_threshold(container);

	uint64_t ip_hash = _firewall_hash(container, tag);

	khint_t k = kh_get(ip_list, container->flagged, ip_hash);

	if (k == kh_end(container->flagged)) {
		if (counter > 0) {
			if (_firewall_set(container->flagged, ip_hash, (uint32_t)counter) < 0)
				return 0;

			return counter;
		}
		return 0;
	}

	uint32_t count = kh_value(container->flagged, k);

	if (counter > 0)
		count = _firewall_add(count, (uint32_t)counter);
	else
		count = 0;

	if (count) {
		kh_value(container->flagged, k) = count;
	} else {
		kh_del(ip_list, container->flagged, k);
	}

	return _firewall_to_int(count);
}

int firewall_is_flagged(struct firewall_container *container, const char *tag) {
	if (!container)
		return -1;

	firewall_check_threshold(container);

	return _firewall_to_int(_firewall_check(container->flagged, _firewall_hash(container, tag)));
}
