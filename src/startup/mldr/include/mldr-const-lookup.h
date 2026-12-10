/* mldr-const-lookup.h - lookup helpers over the generated constant tables.
 *
 * The tables live in build-freebsd/const-schema/const-tables.generated.h and
 * are generated from ONE schema (const-schema.toml) by gen-from-schema.py.
 * A consumer keeps its own fallback semantics and only asks the schema for
 * the translated value: no table is written by hand any more.
 *
 * START_CONST_LOOKUP
 * contract: mldr_xlate_lookup finds the pair by src_const and, when want_dst
 * is non-empty, only accepts a pair whose dst_const is that name. It returns
 * the dst_value as written in the schema, or returns_fallback when the pair is
 * absent (the caller keeps its own error/drop behaviour on that sentinel).
 * END_CONST_LOOKUP
 */
#ifndef MLDR_CONST_LOOKUP_H
#define MLDR_CONST_LOOKUP_H

#include "const-tables.generated.h"

#define MLDR_XLATE_NONE (-0x7fffffffL)

static inline long
mldr_xlate_lookup(const mldr_const_xlate_entry *tab, size_t n,
    const char *src_const, const char *want_dst, long returns_fallback)
{
	for (size_t i = 0; i < n; i++) {
		if (strcmp(tab[i].src_const, src_const) != 0)
			continue;
		if (want_dst != NULL && want_dst[0] != '\0'
		    && strcmp(tab[i].dst_const, want_dst) != 0)
			continue;
		if (tab[i].dst_value[0] == '\0')
			return returns_fallback;
		return strtol(tab[i].dst_value, NULL, 0);
	}
	return returns_fallback;
}

#define MLDR_XLATE(tab, src_const, want_dst, fallback) \
	mldr_xlate_lookup(tab, sizeof(tab) / sizeof((tab)[0]), \
	    src_const, want_dst, fallback)

#endif
