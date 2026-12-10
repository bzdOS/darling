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

#endif
