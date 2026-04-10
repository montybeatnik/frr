// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RIFT - TIE database scaffolding.
 */
#include <zebra.h>

#include <inttypes.h>
#include <arpa/inet.h>

#include "linklist.h"
#include "memory.h"
#include "vty.h"

#include "riftd/rift_tie.h"

bool rift_tie_key_equal(const struct rift_tie_key *a, const struct rift_tie_key *b)
{
	return a->originator == b->originator && a->type == b->type &&
	       a->tie_nr == b->tie_nr;
}

enum rift_tie_update_action rift_tie_update_decide(bool has_old, uint32_t old_seq,
						   uint32_t old_lifetime,
						   uint32_t new_seq,
						   uint32_t new_lifetime)
{
	if (!has_old)
		return RIFT_TIE_ACT_ADD;

	/* RFC 9692 Section 6.3.4: higher sequence wins for same TIE key. */
	if (new_seq > old_seq)
		return RIFT_TIE_ACT_REPLACE;
	if (new_seq < old_seq)
		return RIFT_TIE_ACT_IGNORE;

	/* Same sequence: allow lifetime refresh bookkeeping. */
	if (new_lifetime != old_lifetime)
		return RIFT_TIE_ACT_REFRESH;

	return RIFT_TIE_ACT_IGNORE;
}

const char *rift_tie_update_action_name(enum rift_tie_update_action action)
{
	switch (action) {
	case RIFT_TIE_ACT_ADD:
		return "Add";
	case RIFT_TIE_ACT_REPLACE:
		return "Replace";
	case RIFT_TIE_ACT_REFRESH:
		return "Refresh";
	case RIFT_TIE_ACT_IGNORE:
		return "Ignore";
	}

	return "Unknown";
}

static struct rift_tie *rift_tie_db_lookup(struct rift_tie_db *db,
					   const struct rift_tie_key *key)
{
	struct listnode *node;
	struct rift_tie *tie;

	for (ALL_LIST_ELEMENTS_RO(db->ties, node, tie)) {
		if (rift_tie_key_equal(&tie->key, key))
			return tie;
	}

	return NULL;
}

void rift_tie_db_init(struct rift_tie_db *db)
{
	memset(db, 0, sizeof(*db));
	db->ties = list_new();
}

void rift_tie_db_finish(struct rift_tie_db *db)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_tie *tie;

	if (!db->ties)
		return;

	for (ALL_LIST_ELEMENTS(db->ties, node, next, tie))
		XFREE(MTYPE_TMP, tie);
	list_delete(&db->ties);
	memset(db, 0, sizeof(*db));
}

size_t rift_tie_db_count(const struct rift_tie_db *db)
{
	if (!db->ties)
		return 0;

	return listcount(db->ties);
}

int rift_tie_db_upsert(struct rift_tie_db *db, const struct rift_tie *new_tie,
		       enum rift_tie_update_action *action_out)
{
	struct rift_tie *old_tie;
	enum rift_tie_update_action action;

	old_tie = rift_tie_db_lookup(db, &new_tie->key);
	action = rift_tie_update_decide(old_tie != NULL, old_tie ? old_tie->seq : 0,
				       old_tie ? old_tie->lifetime : 0, new_tie->seq,
				       new_tie->lifetime);
	if (action_out)
		*action_out = action;

	switch (action) {
	case RIFT_TIE_ACT_ADD: {
		struct rift_tie *tie = XCALLOC(MTYPE_TMP, sizeof(*tie));
		*tie = *new_tie;
		tie->updated_at = time(NULL);
		listnode_add(db->ties, tie);
		db->add_count++;
		break;
	}
	case RIFT_TIE_ACT_REPLACE:
	case RIFT_TIE_ACT_REFRESH:
		*old_tie = *new_tie;
		old_tie->updated_at = time(NULL);
		if (action == RIFT_TIE_ACT_REPLACE)
			db->replace_count++;
		else
			db->refresh_count++;
		break;
	case RIFT_TIE_ACT_IGNORE:
		db->ignore_count++;
		break;
	}

	return 0;
}

bool rift_tie_db_remove(struct rift_tie_db *db, const struct rift_tie_key *key)
{
	struct rift_tie *tie;

	tie = rift_tie_db_lookup(db, key);
	if (!tie)
		return false;

	listnode_delete(db->ties, tie);
	XFREE(MTYPE_TMP, tie);
	return true;
}

size_t rift_tie_db_expire(struct rift_tie_db *db, time_t now)
{
	struct listnode *node;
	struct listnode *next;
	struct rift_tie *tie;
	size_t expired = 0;

	if (!db->ties)
		return 0;

	for (ALL_LIST_ELEMENTS(db->ties, node, next, tie)) {
		time_t age;

		/* RFC 9692 Section 6.3.4:
		 * remove TIEs whose remaining lifetime reaches zero.
		 */
		if (tie->lifetime == 0)
			continue;

		age = now - tie->updated_at;
		if (age < 0)
			continue;
		if ((uint32_t)age < tie->lifetime)
			continue;

		listnode_delete(db->ties, tie);
		XFREE(MTYPE_TMP, tie);
		expired++;
	}

	db->expire_count += (uint32_t)expired;
	return expired;
}

void rift_tie_db_foreach(const struct rift_tie_db *db, rift_tie_iter_cb cb,
			 void *arg)
{
	struct listnode *node;
	struct rift_tie *tie;

	if (!db->ties || !cb)
		return;

	for (ALL_LIST_ELEMENTS_RO(db->ties, node, tie)) {
		if (cb(tie, arg) != 0)
			return;
	}
}

void rift_tie_db_show(struct vty *vty, const struct rift_tie_db *db, bool detail,
		      rift_tie_origin_name_cb name_cb, void *name_cb_arg)
{
	struct listnode *node;
	struct rift_tie *tie;
	time_t now = time(NULL);

	vty_out(vty, "RIFT TIE database\n");
	vty_out(vty, "  entries: %zu\n", rift_tie_db_count(db));
	vty_out(vty, "  adds/replaces/refreshes/ignores/expires: %" PRIu32
		 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32 "/%" PRIu32 "\n",
		db->add_count, db->replace_count, db->refresh_count,
		db->ignore_count, db->expire_count);

	if (!detail || !db->ties || listcount(db->ties) == 0)
		return;

	vty_out(vty, "%-10s %-20s %-6s %-8s %-8s %-9s %-5s %-8s\n",
		"Originator", "Node", "Type", "TIE-NR", "Seq", "Lifetime",
		"Lvl", "Age");
	for (ALL_LIST_ELEMENTS_RO(db->ties, node, tie)) {
		char prefixbuf[INET_ADDRSTRLEN];
		char namebuf[96];
		const char *name = "-";

		if (name_cb)
			name = name_cb(tie->key.originator, tie->level, namebuf,
				       sizeof(namebuf), name_cb_arg);

		vty_out(vty, "%-10" PRIu32 " %-20s %-6u %-8" PRIu32 " %-8" PRIu32
			 " %-9" PRIu32 " %-5u %-8ld",
			tie->key.originator, name ? name : "-", tie->key.type,
			tie->key.tie_nr, tie->seq, tie->lifetime, tie->level,
			(long)(now - tie->updated_at));
		if (tie->key.type == RIFT_TIE_TYPE_PREFIX && tie->has_prefix) {
			prefixbuf[0] = '\0';
			inet_ntop(AF_INET, &tie->prefix, prefixbuf,
				  sizeof(prefixbuf));
			vty_out(vty, " prefix=%s/%u metric=%" PRIu32, prefixbuf,
				tie->prefixlen, tie->metric);
		}
		if (tie->self_originated)
			vty_out(vty, " self\n");
		else
			vty_out(vty, "\n");
	}
}
