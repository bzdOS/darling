/* csops-signature-test.c - host-side check of the Mach-O code signature reader.
 *
 * START_CSOPS_SIGNATURE_TEST
 * contract: csops_signature_parse finds the signature of a Mach-O or universal file,
 * validates every offset and length against the buffer it was given, and chooses the
 * same CodeDirectory and entitlements as the kernel; csops_signature_hash returns the
 * first 20 bytes of SHA-1, SHA-256 or SHA-384 of the CodeDirectory, and rejects any other.
 * The file is untrusted: every truncation and every 32-bit field mutation must either
 * fail or return pointers and sizes that lie inside the allocation.
 * END_CSOPS_SIGNATURE_TEST
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <darling/emulation/xnu_syscall/bsd/impl/misc/csops_signature.h>

#define NAME "CSOPS-SIGNATURE-TEST"
#define MACHO_FAT_MAGIC 0xcafebabeu
#define MACHO_MAGIC_64 0xfeedfacfu
#define MACHO_CPU_TYPE 0x01000007u
#define MACHO_LC_CODE_SIGNATURE 0x1du
#define MAGIC_CODE_DIRECTORY 0xfade0c02u
#define MAGIC_EMBEDDED_SIGNATURE 0xfade0cc0u
#define MAGIC_EMBEDDED_ENTITLEMENTS 0xfade7171u
#define SLOT_CODE_DIRECTORY 0u
#define SLOT_ENTITLEMENTS 5u
#define SLOT_ALTERNATE_SHA256 0x1000u
#define DIRECTORY_SIZE_MIN 112
#define SIG_OFFSET 48
#define SUPERBLOB_HEADER 12
#define BLOB_INDEX 8
#define CD_HASH_OFFSET 112

static int cases, failures;

static void
put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) (v >> 24);
	p[1] = (uint8_t) (v >> 16);
	p[2] = (uint8_t) (v >> 8);
	p[3] = (uint8_t) v;
}

static void
put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) v;
	p[1] = (uint8_t) (v >> 8);
	p[2] = (uint8_t) (v >> 16);
	p[3] = (uint8_t) (v >> 24);
}

static uint32_t
get_be32(const uint8_t *p)
{
	return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

static uint32_t
get_le32(const uint8_t *p)
{
	return (uint32_t) p[3] << 24 | (uint32_t) p[2] << 16 | (uint32_t) p[1] << 8 | p[0];
}

static void
put32(uint8_t *p, uint32_t v, int be)
{
	if (be)
		put_be32(p, v);
	else
		put_le32(p, v);
}

static uint32_t
get32(const uint8_t *p, int be)
{
	return be ? get_be32(p) : get_le32(p);
}

static uint32_t
hash_len(uint8_t type)
{
	if (type == 1 || type == 3)
		return 20;
	if (type == 2)
		return 32;
	return 48;
}

static uint32_t
build_directory(uint8_t *p, uint8_t hash_type, uint32_t flags, uint32_t version,
    const char *identity, const char *team_id)
{
	uint32_t hs = hash_len(hash_type);
	uint32_t ident_off = CD_HASH_OFFSET + 2 * hs;
	uint32_t team_off = 0, len;

	memset(p, 0, 512);
	put_be32(p, MAGIC_CODE_DIRECTORY);
	put_be32(p + 4, 0);
	put_be32(p + 8, version);
	put_be32(p + 12, flags);
	put_be32(p + 16, CD_HASH_OFFSET);
	put_be32(p + 20, identity ? ident_off : 0);
	put_be32(p + 24, 0);
	put_be32(p + 28, 2);
	put_be32(p + 32, 0x100);
	p[36] = (uint8_t) hs;
	p[37] = hash_type;
	p[38] = 0;
	p[39] = 12;
	if (identity)
		memcpy(p + ident_off, identity, strlen(identity) + 1);
	len = ident_off + (identity ? (uint32_t) strlen(identity) + 1 : 0);
	if (team_id)
	{
		team_off = len;
		put_be32(p + 48, team_off);
		memcpy(p + team_off, team_id, strlen(team_id) + 1);
		len += (uint32_t) strlen(team_id) + 1;
	}
	if (len < DIRECTORY_SIZE_MIN)
		len = DIRECTORY_SIZE_MIN;
	put_be32(p + 4, len);
	for (uint32_t i = 0; i < 2 * hs; i++)
		p[CD_HASH_OFFSET + i] = (uint8_t) (i * 7u + 3u);
	return len;
}

static uint32_t
build_entitlements(uint8_t *p, const char *text)
{
	uint32_t len = 8 + (uint32_t) strlen(text) + 1;

	put_be32(p, MAGIC_EMBEDDED_ENTITLEMENTS);
	put_be32(p + 4, len);
	memcpy(p + 8, text, strlen(text) + 1);
	return len;
}

static uint32_t
build_thin(uint8_t *p, const uint8_t *sig, uint32_t sig_size)
{
	put_le32(p, MACHO_MAGIC_64);
	put_le32(p + 4, MACHO_CPU_TYPE);
	put_le32(p + 8, 3);
	put_le32(p + 12, 6);
	put_le32(p + 16, 1);
	put_le32(p + 20, 16);
	put_le32(p + 24, 0);
	put_le32(p + 28, 0);
	put_le32(p + 32, MACHO_LC_CODE_SIGNATURE);
	put_le32(p + 36, 16);
	put_le32(p + 40, SIG_OFFSET);
	put_le32(p + 44, sig_size);
	if (sig && sig_size)
		memcpy(p + SIG_OFFSET, sig, sig_size);
	return SIG_OFFSET + sig_size;
}

static uint32_t
build_superblob(uint8_t *p, const uint32_t slots[], const uint8_t *blobs[],
    const uint32_t sizes[], uint32_t count)
{
	uint32_t cursor = SUPERBLOB_HEADER + count * BLOB_INDEX;
	uint32_t offsets[8];

	put_be32(p, MAGIC_EMBEDDED_SIGNATURE);
	for (uint32_t i = 0; i < count; i++)
	{
		offsets[i] = cursor;
		cursor += sizes[i];
	}
	put_be32(p + 4, cursor);
	put_be32(p + 8, count);
	for (uint32_t i = 0; i < count; i++)
	{
		put_be32(p + SUPERBLOB_HEADER + i * BLOB_INDEX, slots[i]);
		put_be32(p + SUPERBLOB_HEADER + i * BLOB_INDEX + 4, offsets[i]);
	}
	for (uint32_t i = 0; i < count; i++)
		memcpy(p + offsets[i], blobs[i], sizes[i]);
	return cursor;
}

static uint8_t *
copy_of(const uint8_t *src, size_t size)
{
	uint8_t *p = malloc(size ? size : 1);

	if (!p)
		abort();
	if (size)
		memcpy(p, src, size);
	return p;
}

static int
inside(const uint8_t *file, size_t size, const uint8_t *p, size_t len)
{
	if (!p || p < file)
		return 0;
	return (size_t) (p - file) <= size && len <= size - (size_t) (p - file);
}

static int
string_inside(const uint8_t *begin, size_t len, const char *s)
{
	if (!s || s < (const char *) begin)
		return 0;
	for (const char *p = s; p < (const char *) begin + len; p++)
		if (*p == '\0')
			return 1;
	return 0;
}

static int
invariant(const uint8_t *file, size_t size, const struct csops_signature *s)
{
	if (s->slice_offset > size || !inside(file, size, s->blob, s->blob_size) ||
	    !inside(file, size, s->directory, s->directory_size))
		return 0;
	if (s->entitlements && !inside(file, size, s->entitlements, s->entitlements_size))
		return 0;
	if (s->identity && !string_inside(s->directory, s->directory_size, s->identity))
		return 0;
	if (s->team_id && !string_inside(s->directory, s->directory_size, s->team_id))
		return 0;
	return 1;
}

static void
check(int num, const char *name, int ok)
{
	cases++;
	if (ok)
		return;
	failures++;
	fprintf(stderr, NAME " case %d %s FAIL\n", num, name);
}

static void
case_fields(const uint8_t *file, size_t size, const struct csops_signature *s,
    uint32_t cd_off, uint32_t ent_off, uint32_t sig_size)
{
	int ok = s->slice_offset == 0 && s->blob == file + SIG_OFFSET &&
	    s->blob_size == sig_size && s->directory == file + SIG_OFFSET + cd_off &&
	    s->flags == 0x33f02u && s->hash_type == 2 &&
	    s->identity && strcmp(s->identity, "com.example.test") == 0 &&
	    s->team_id && strcmp(s->team_id, "ABCDE12345") == 0 &&
	    s->entitlements == file + SIG_OFFSET + ent_off &&
	    s->entitlements_size == 8 + strlen("<dict/>") + 1 &&
	    get_be32(s->entitlements) == MAGIC_EMBEDDED_ENTITLEMENTS &&
	    invariant(file, size, s);
	uint8_t digest[20];
	static const uint8_t want[20] = {
		0x94, 0x49, 0x1c, 0xd2, 0x19, 0xc3, 0x9a, 0xeb, 0x0e, 0xcd,
		0x15, 0xd9, 0x85, 0xac, 0x59, 0x6a, 0xfd, 0xcd, 0x8f, 0x1f,
	};

	ok = ok && s->directory_size == get_be32(s->directory + 4) &&
	    csops_signature_hash(s, digest) == 0 && memcmp(digest, want, 20) == 0;
	check(1, "fields", ok);
}

static void
case_fat(const uint8_t *thin, size_t thin_size)
{
	size_t pad = 0x1000, size = 8 + 20 + pad + thin_size;
	uint8_t *file = calloc(1, size);
	struct csops_signature s;
	int ok;

	put_be32(file, MACHO_FAT_MAGIC);
	put_be32(file + 4, 1);
	put_be32(file + 8, MACHO_CPU_TYPE);
	put_be32(file + 12, 3);
	put_be32(file + 16, (uint32_t) (8 + 20 + pad));
	put_be32(file + 20, (uint32_t) thin_size);
	put_be32(file + 24, 12);
	memcpy(file + 8 + 20 + pad, thin, thin_size);
	ok = csops_signature_parse(file, size, &s) == 0 &&
	    s.slice_offset == 8 + 20 + pad && invariant(file, size, &s) &&
	    s.blob == file + s.slice_offset + SIG_OFFSET &&
	    s.directory_size == get_be32(thin + SIG_OFFSET + 28 + 4) &&
	    s.entitlements && get_be32(s.entitlements) == MAGIC_EMBEDDED_ENTITLEMENTS;
	check(2, "fat-slice", ok);
	free(file);
}

static void
case_missing_and_naked(const uint8_t *thin)
{
	uint8_t *no_cmd = copy_of(thin, SIG_OFFSET);
	uint8_t *naked = malloc(1024);
	uint32_t cd_len;
	struct csops_signature s;

	put_le32(no_cmd + 16, 0);
	put_le32(no_cmd + 20, 0);
	check(3, "no-signature-command", csops_signature_parse(no_cmd, SIG_OFFSET, &s) == -1);
	free(no_cmd);

	build_thin(naked, NULL, 0);
	cd_len = build_directory(naked + SIG_OFFSET, 2, 0xffffffffu, 0x20700u, "com.example.naked", NULL);
	put_le32(naked + 44, cd_len);
	check(3, "naked-directory", csops_signature_parse(naked, SIG_OFFSET + cd_len, &s) == 0 &&
	    s.directory == naked + SIG_OFFSET && s.directory_size == cd_len &&
	    s.entitlements == NULL && s.entitlements_size == 0 &&
	    s.team_id == NULL && strcmp(s.identity, "com.example.naked") == 0 &&
	    invariant(naked, SIG_OFFSET + cd_len, &s));
	free(naked);
}

static void
case_selection(void)
{
	uint8_t cd[512], ent[128], sig[1024], file[2048];
	uint32_t sha1_len = build_directory(cd, 1, 0, 0x20200u, "id", NULL);
	uint32_t sha1_copy_len = sha1_len;
	uint8_t *sha1_copy = copy_of(cd, sha1_len);
	uint32_t sha256_len = build_directory(cd, 2, 0, 0x20200u, "id", NULL);
	uint32_t ent_len = build_entitlements(ent, "<dict/>");
	uint32_t slots[3] = {SLOT_CODE_DIRECTORY, SLOT_ALTERNATE_SHA256, SLOT_ENTITLEMENTS};
	const uint8_t *blobs[3] = {sha1_copy, cd, ent};
	uint32_t sizes[3] = {sha1_copy_len, sha256_len, ent_len};
	uint32_t sig_len = build_superblob(sig, slots, blobs, sizes, 3);
	uint32_t file_len = build_thin(file, sig, sig_len);
	struct csops_signature s;

	check(4, "sha256-selected", csops_signature_parse(file, file_len, &s) == 0 &&
	    s.hash_type == 2 && s.directory == file + SIG_OFFSET + SUPERBLOB_HEADER + 3 * BLOB_INDEX + sha1_copy_len &&
	    invariant(file, file_len, &s));
	free(sha1_copy);

	slots[1] = SLOT_ALTERNATE_SHA256;
	blobs[0] = cd;
	sizes[0] = sha256_len;
	sig_len = build_superblob(sig, slots, blobs, sizes, 3);
	file_len = build_thin(file, sig, sig_len);
	check(4, "duplicate-sha256", csops_signature_parse(file, file_len, &s) == -1);

	{
		uint8_t ent2[128];
		uint32_t ent2_len = build_entitlements(ent2, "<dict/>");
		const uint8_t *b2[3] = {cd, ent, ent2};
		uint32_t sz2[3] = {sha256_len, ent_len, ent2_len};
		uint32_t s3[3] = {SLOT_CODE_DIRECTORY, SLOT_ENTITLEMENTS, SLOT_ENTITLEMENTS};

		sig_len = build_superblob(sig, s3, b2, sz2, 3);
		file_len = build_thin(file, sig, sig_len);
		check(4, "duplicate-entitlements", csops_signature_parse(file, file_len, &s) == -1);
	}
}

struct hash_vector
{
	const char *name;
	const uint8_t *data;
	size_t size;
};

static void
case_hashes(void)
{
	static const uint8_t fips[] =
	    "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	static const uint8_t sha1_empty[20] = {
		0xda, 0x39, 0xa3, 0xee, 0x5e, 0x6b, 0x4b, 0x0d, 0x32, 0x55,
		0xbf, 0xef, 0x95, 0x60, 0x18, 0x90, 0xaf, 0xd8, 0x07, 0x09,
	};
	static const uint8_t sha256_empty[20] = {
		0xe3, 0xb0, 0xc4, 0x42, 0x98, 0xfc, 0x1c, 0x14, 0x9a, 0xfb,
		0xf4, 0xc8, 0x99, 0x6f, 0xb9, 0x24, 0x27, 0xae, 0x41, 0xe4,
	};
	static const uint8_t sha1_abc[20] = {
		0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
		0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d,
	};
	static const uint8_t sha256_abc[20] = {
		0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41,
		0x40, 0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3,
	};
	static const uint8_t sha1_fips[20] = {
		0x84, 0x98, 0x3e, 0x44, 0x1c, 0x3b, 0xd2, 0x6e, 0xba, 0xae,
		0x4a, 0xa1, 0xf9, 0x51, 0x29, 0xe5, 0xe5, 0x46, 0x70, 0xf1,
	};
	static const uint8_t sha256_fips[20] = {
		0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8, 0xe5, 0xc0,
		0x26, 0x93, 0x0c, 0x3e, 0x60, 0x39, 0xa3, 0x3c, 0xe4, 0x59,
	};
	static const uint8_t sha1_million[20] = {
		0x34, 0xaa, 0x97, 0x3c, 0xd4, 0xc4, 0xda, 0xa4, 0xf6, 0x1e,
		0xeb, 0x2b, 0xdb, 0xad, 0x27, 0x31, 0x65, 0x34, 0x01, 0x6f,
	};
	static const uint8_t sha256_million[20] = {
		0xcd, 0xc7, 0x6e, 0x5c, 0x99, 0x14, 0xfb, 0x92, 0x81, 0xa1,
		0xc7, 0xe2, 0x84, 0xd7, 0x3e, 0x67, 0xf1, 0x80, 0x9a, 0x48,
	};
	static const uint8_t sha384_empty[20] = {
		0x38, 0xb0, 0x60, 0xa7, 0x51, 0xac, 0x96, 0x38, 0x4c, 0xd9,
		0x32, 0x7e, 0xb1, 0xb1, 0xe3, 0x6a, 0x21, 0xfd, 0xb7, 0x11,
	};
	static const uint8_t sha384_abc[20] = {
		0xcb, 0x00, 0x75, 0x3f, 0x45, 0xa3, 0x5e, 0x8b, 0xb5, 0xa0,
		0x3d, 0x69, 0x9a, 0xc6, 0x50, 0x07, 0x27, 0x2c, 0x32, 0xab,
	};
	static const uint8_t sha384_fips[20] = {
		0x33, 0x91, 0xfd, 0xdd, 0xfc, 0x8d, 0xc7, 0x39, 0x37, 0x07,
		0xa6, 0x5b, 0x1b, 0x47, 0x09, 0x39, 0x7c, 0xf8, 0xb1, 0xd1,
	};
	static const uint8_t sha1_long[20] = {
		0x68, 0x99, 0x93, 0x72, 0x7b, 0xa3, 0x73, 0x86, 0xbb, 0x03,
		0x24, 0x95, 0xe9, 0xdb, 0xdf, 0xb4, 0xdd, 0x1b, 0xa7, 0x44,
	};
	static const uint8_t sha256_long[20] = {
		0xf5, 0x43, 0x53, 0x00, 0x8a, 0x25, 0x53, 0x26, 0x2e, 0xcd,
		0xc4, 0xa3, 0x47, 0x49, 0x56, 0x3b, 0xa0, 0x95, 0x0e, 0x8b,
	};
	static const uint8_t sha384_long[20] = {
		0x18, 0x7d, 0x4e, 0x07, 0xcb, 0x30, 0x61, 0x03, 0xc6, 0x99,
		0x67, 0xbf, 0x54, 0x4d, 0x0d, 0xfb, 0xe9, 0x04, 0x25, 0x77,
	};
	static const uint8_t sha384_million[20] = {
		0x9d, 0x0e, 0x18, 0x09, 0x71, 0x64, 0x74, 0xcb, 0x08, 0x6e,
		0x83, 0x4e, 0x31, 0x0a, 0x4a, 0x1c, 0xed, 0x14, 0x9e, 0x9c,
	};
	static const struct hash_vector vectors[5] = {
		{"empty", (const uint8_t *) "", 0},
		{"abc", (const uint8_t *) "abc", 3},
		{"fips-56", fips, 56},
		{"a-112", NULL, 112},
		{"million-a", NULL, 1000000},
	};
	uint8_t *million = malloc(1000000);
	uint8_t digest[20];
	int ok = 1;

	if (!million)
		abort();
	memset(million, 'a', 1000000);
	for (int i = 0; i < 5; i++)
	{
		struct csops_signature s = {0};
		const uint8_t *data = vectors[i].data ? vectors[i].data : million;
		const uint8_t *want1[5] = {sha1_empty, sha1_abc, sha1_fips, sha1_long, sha1_million};
		const uint8_t *want2[5] = {sha256_empty, sha256_abc, sha256_fips, sha256_long, sha256_million};
		const uint8_t *want3[5] = {sha384_empty, sha384_abc, sha384_fips, sha384_long, sha384_million};

		s.directory = data;
		s.directory_size = (uint32_t) vectors[i].size;
		s.hash_type = 1;
		if (csops_signature_hash(&s, digest) != 0 || memcmp(digest, want1[i], 20) != 0)
		{
			fprintf(stderr, NAME " hash %s sha1 FAIL\n", vectors[i].name);
			ok = 0;
		}
		s.hash_type = 2;
		if (csops_signature_hash(&s, digest) != 0 || memcmp(digest, want2[i], 20) != 0)
		{
			fprintf(stderr, NAME " hash %s sha256 FAIL\n", vectors[i].name);
			ok = 0;
		}
		s.hash_type = 3;
		if (csops_signature_hash(&s, digest) != 0 || memcmp(digest, want2[i], 20) != 0)
		{
			fprintf(stderr, NAME " hash %s sha256-truncated FAIL\n", vectors[i].name);
			ok = 0;
		}
		s.hash_type = 4;
		if (csops_signature_hash(&s, digest) != 0 || memcmp(digest, want3[i], 20) != 0)
		{
			fprintf(stderr, NAME " hash %s sha384 FAIL\n", vectors[i].name);
			ok = 0;
		}
		s.hash_type = 5;
		if (csops_signature_hash(&s, digest) != -1)
		{
			fprintf(stderr, NAME " hash %s unknown type FAIL\n", vectors[i].name);
			ok = 0;
		}
	}
	check(5, "hash-vectors", ok);
	free(million);
}

static void
case_mutate(const uint8_t *thin, size_t thin_size, uint32_t cd_off, uint32_t ent_off)
{
	static const uint32_t values[4] = {0, 1, 0x7fffffffu, 0xffffffffu};
	static const struct { uint32_t off; int be; } fields[] = {
		{4, 0}, {8, 0}, {12, 0}, {16, 0}, {20, 0}, {24, 0}, {28, 0},
		{32, 0}, {36, 0}, {40, 0}, {44, 0},
		{48, 1}, {52, 1}, {56, 1}, {60, 1}, {64, 1}, {68, 1}, {72, 1},
	};
	static const uint32_t cd_fields[] = {0, 4, 8, 12, 16, 20, 24, 28, 32, 44, 48, 96, 100, 104};
	int ok = 1;
	uint8_t *buf = copy_of(thin, thin_size);
	size_t n = sizeof(fields) / sizeof(fields[0]);

	for (size_t i = 0; i < n && ok; i++)
		for (int v = 0; v < 4 && ok; v++)
		{
			struct csops_signature s;
			put32(buf + fields[i].off, values[v], fields[i].be);
			if (csops_signature_parse(buf, thin_size, &s) == 0 && !invariant(buf, thin_size, &s))
			{
				fprintf(stderr, NAME " mutate thin off=%u value=0x%x FAIL\n", fields[i].off, values[v]);
				ok = 0;
			}
			put32(buf + fields[i].off, get32(thin + fields[i].off, fields[i].be), fields[i].be);
		}
	for (size_t i = 0; i < sizeof(cd_fields) / sizeof(cd_fields[0]) && ok; i++)
		for (int v = 0; v < 4 && ok; v++)
		{
			struct csops_signature s;
			uint32_t off = SIG_OFFSET + cd_off + cd_fields[i];

			put_be32(buf + off, values[v]);
			if (csops_signature_parse(buf, thin_size, &s) == 0 && !invariant(buf, thin_size, &s))
			{
				fprintf(stderr, NAME " mutate cd off=%u value=0x%x FAIL\n", cd_fields[i], values[v]);
				ok = 0;
			}
			put_be32(buf + off, get_be32(thin + off));
		}
	for (uint32_t base = SIG_OFFSET + ent_off; base < SIG_OFFSET + ent_off + 8; base += 4)
		for (int v = 0; v < 4 && ok; v++)
		{
			struct csops_signature s;
			put_be32(buf + base, values[v]);
			if (csops_signature_parse(buf, thin_size, &s) == 0 && !invariant(buf, thin_size, &s))
			{
				fprintf(stderr, NAME " mutate ent off=%u value=0x%x FAIL\n", base - SIG_OFFSET - ent_off, values[v]);
				ok = 0;
			}
			put_be32(buf + base, get_be32(thin + base));
		}
	free(buf);

	{
		size_t fat_size = 8 + 20 + thin_size;
		uint8_t *fat = malloc(fat_size);
		static const struct { uint32_t off; int be; } fat_fields[] = {
			{0, 1}, {4, 1}, {8, 1}, {12, 1}, {16, 1}, {20, 1}, {24, 1},
		};

		put_be32(fat, MACHO_FAT_MAGIC);
		put_be32(fat + 4, 1);
		put_be32(fat + 8, MACHO_CPU_TYPE);
		put_be32(fat + 12, 3);
		put_be32(fat + 16, 8 + 20);
		put_be32(fat + 20, (uint32_t) thin_size);
		put_be32(fat + 24, 12);
		memcpy(fat + 8 + 20, thin, thin_size);
		for (size_t i = 0; i < sizeof(fat_fields) / sizeof(fat_fields[0]) && ok; i++)
		{
			uint32_t original = get32(fat + fat_fields[i].off, fat_fields[i].be);

			for (int v = 0; v < 4 && ok; v++)
			{
				struct csops_signature s;
				put32(fat + fat_fields[i].off, values[v], fat_fields[i].be);
				if (csops_signature_parse(fat, fat_size, &s) == 0 && !invariant(fat, fat_size, &s))
				{
					fprintf(stderr, NAME " mutate fat off=%u value=0x%x FAIL\n", fat_fields[i].off, values[v]);
					ok = 0;
				}
			}
			put32(fat + fat_fields[i].off, original, fat_fields[i].be);
		}
		free(fat);
	}
	check(6, "field-mutations", ok);
}

static void
case_truncations(const uint8_t *thin, size_t thin_size)
{
	int ok = 1;

	for (size_t len = 0; len <= thin_size && ok; len++)
	{
		uint8_t *buf = copy_of(thin, len);
		struct csops_signature s;

		if (csops_signature_parse(buf, len, &s) == 0 && !invariant(buf, len, &s))
		{
			fprintf(stderr, NAME " truncate len=%zu FAIL\n", len);
			ok = 0;
		}
		free(buf);
	}
	check(7, "truncations", ok);
}

/* A self-consistent CodeDirectory shorter than the kernel's minimum must be refused. */
static void
case_short_directory(void)
{
	uint8_t cd[64], sig[128], file[256];
	uint32_t sig_len, file_len;
	struct csops_signature s;

	memset(cd, 0, sizeof(cd));
	put_be32(cd, MAGIC_CODE_DIRECTORY);
	put_be32(cd + 4, 60);
	put_be32(cd + 8, 0x20200u);
	put_be32(cd + 12, 0);
	put_be32(cd + 16, 40);
	put_be32(cd + 20, 0);
	put_be32(cd + 24, 0);
	put_be32(cd + 28, 1);
	put_be32(cd + 32, 0x100);
	cd[36] = 20;
	cd[37] = 1;
	cd[39] = 12;
	sig_len = build_superblob(sig, (const uint32_t[]) {SLOT_CODE_DIRECTORY},
	    (const uint8_t *[]) {cd}, (const uint32_t[]) {60}, 1);
	file_len = build_thin(file, sig, sig_len);
	check(8, "short-directory", csops_signature_parse(file, file_len, &s) == -1);
}

int
main(void)
{
	uint8_t cd[512], ent[128], sig[1024], file[2048];
	uint32_t cd_len, ent_len, sig_len, file_len;
	struct csops_signature s;
	uint32_t slots[2] = {SLOT_CODE_DIRECTORY, SLOT_ENTITLEMENTS};
	const uint8_t *blobs[2];
	uint32_t sizes[2];

	cd_len = build_directory(cd, 2, 0xffffffffu, 0x20700u, "com.example.test", "ABCDE12345");
	ent_len = build_entitlements(ent, "<dict/>");
	blobs[0] = cd;
	blobs[1] = ent;
	sizes[0] = cd_len;
	sizes[1] = ent_len;
	sig_len = build_superblob(sig, slots, blobs, sizes, 2);
	file_len = build_thin(file, sig, sig_len);

	if (csops_signature_parse(file, file_len, &s) != 0)
	{
		fprintf(stderr, NAME " baseline FAIL\n");
		return 1;
	}
	case_fields(file, file_len, &s, SUPERBLOB_HEADER + 2 * BLOB_INDEX,
	    SUPERBLOB_HEADER + 2 * BLOB_INDEX + cd_len, sig_len);
	case_fat(file, file_len);
	case_missing_and_naked(file);
	case_selection();
	case_hashes();
	case_mutate(file, file_len, SUPERBLOB_HEADER + 2 * BLOB_INDEX,
	    SUPERBLOB_HEADER + 2 * BLOB_INDEX + cd_len);
	case_truncations(file, file_len);
	case_short_directory();
	if (failures)
	{
		printf(NAME " fail cases=%d failures=%d\n", cases, failures);
		return 1;
	}
	printf(NAME " pass cases=%d\n", cases);
	return 0;
}
