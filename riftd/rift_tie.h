// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef FRR_RIFTD_RIFT_TIE_H
#define FRR_RIFTD_RIFT_TIE_H

#include <stdbool.h>
#include <stdint.h>
#include <netinet/in.h>
#include <time.h>

#include "riftd/rift_logic.h"

struct list;
struct vty;

enum rift_tie_type {
	RIFT_TIE_TYPE_NODE = 1,
	RIFT_TIE_TYPE_PREFIX = 2,
};

enum rift_tie_update_action {
	RIFT_TIE_ACT_ADD = 0,
	RIFT_TIE_ACT_REPLACE,
	RIFT_TIE_ACT_REFRESH,
	RIFT_TIE_ACT_IGNORE,
};

struct rift_tie_key {
	uint32_t originator;
	uint16_t type;
	uint32_t tie_nr;
};

struct rift_tie {
	struct rift_tie_key key;
	uint32_t seq;
	uint32_t lifetime;
	uint8_t level;
	bool has_prefix;
	struct in_addr prefix;
	uint8_t prefixlen;
	uint32_t metric;
	bool self_originated;
	enum rift_neighbor_direction source_direction;
	bool has_source_peer;
	struct in_addr source_peer_addr;
	time_t updated_at;
};

struct rift_tie_db {
	struct list *ties;
	uint32_t add_count;
	uint32_t replace_count;
	uint32_t refresh_count;
	uint32_t ignore_count;
	uint32_t expire_count;
};

bool rift_tie_key_equal(const struct rift_tie_key *a, const struct rift_tie_key *b);
enum rift_tie_update_action rift_tie_update_decide(bool has_old, uint32_t old_seq,
						   uint32_t old_lifetime,
						   uint32_t new_seq,
						   uint32_t new_lifetime);
const char *rift_tie_update_action_name(enum rift_tie_update_action action);

void rift_tie_db_init(struct rift_tie_db *db);
void rift_tie_db_finish(struct rift_tie_db *db);
size_t rift_tie_db_count(const struct rift_tie_db *db);
int rift_tie_db_upsert(struct rift_tie_db *db, const struct rift_tie *tie,
		       enum rift_tie_update_action *action_out);
bool rift_tie_db_remove(struct rift_tie_db *db, const struct rift_tie_key *key);
size_t rift_tie_db_expire(struct rift_tie_db *db, time_t now);
typedef int (*rift_tie_iter_cb)(const struct rift_tie *tie, void *arg);
typedef const char *(*rift_tie_origin_name_cb)(uint32_t originator, uint8_t level,
					       char *buf, size_t buflen,
					       void *arg);
void rift_tie_db_foreach(const struct rift_tie_db *db, rift_tie_iter_cb cb,
			 void *arg);
void rift_tie_db_show(struct vty *vty, const struct rift_tie_db *db, bool detail,
		      rift_tie_origin_name_cb name_cb, void *name_cb_arg);

#endif /* FRR_RIFTD_RIFT_TIE_H */
