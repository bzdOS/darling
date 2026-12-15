/* mldr-const-lookup.h - lookup helpers over the generated constant tables.
 *
 * The tables live in build-freebsd/const-schema/const-tables.generated.h and
 * are generated from ONE schema (const-schema.toml) by gen-from-schema.py.
 * A consumer keeps its own fallback semantics and only asks the schema for
 * the translated value: no table is written by hand any more.
 *
 * START_CONST_LOOKUP
 * contract: mldr_xlate_src_value / mldr_xlate_dst_value return a record's
 * numeric side: the integer field when the schema wrote a number, else the
 * value of the symbolic expression field (parsed with strtol). A record with
 * neither returns 0 - callers that translate by name check the fields
 * themselves.
 * END_CONST_LOOKUP
 */
#ifndef MLDR_CONST_LOOKUP_H
#define MLDR_CONST_LOOKUP_H

#include <stdlib.h>
#include <string.h>

#include "const-tables.generated.h"

static inline long
mldr_xlate_src_value(const mldr_const_xlate_entry *e)
{
	return e->src_expr ? strtol(e->src_expr, NULL, 0) : e->src_value;
}

static inline long
mldr_xlate_dst_value(const mldr_const_xlate_entry *e)
{
	return e->dst_expr ? strtol(e->dst_expr, NULL, 0) : e->dst_value;
}

/* START_CONST_ENTRY_FIND
 * contract: mldr_xlate_entry_by_src / mldr_xlate_entry_by_name return the
 * first record of a generated table matching a numeric source value or a
 * source constant name; NULL when the table has no such record. A consumer
 * uses them to keep the one schema as its only source of the constant's value
 * instead of restating the number.
 * END_CONST_ENTRY_FIND */
static inline const mldr_const_xlate_entry *
mldr_xlate_entry_by_src(const mldr_const_xlate_entry *t, size_t n, long src_value)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (mldr_xlate_src_value(&t[i]) == src_value)
			return &t[i];
	return NULL;
}

static inline const mldr_const_xlate_entry *
mldr_xlate_entry_by_name(const mldr_const_xlate_entry *t, size_t n,
    const char *src_const)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (t[i].src_const != NULL && strcmp(t[i].src_const, src_const) == 0)
			return &t[i];
	return NULL;
}

#endif
