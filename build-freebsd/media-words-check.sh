#!/bin/sh
# media-words-check.sh - host check of darwin_media.h against the two net/if_media.h it translates between.
# START_MEDIA_WORDS_CHECK
# contract: every Ethernet and 802.11 subtype the host header names is translated; a name both headers have must
# get Darwin's number, a name Darwin lacks must get IFM_OTHER (Ethernet) or IFM_AUTO (802.11). One line
# MEDIA-WORDS pass|fail; exit 0 only on pass. MEDIA_WORDS_HEADER and MEDIA_WORDS_HOST replace the two inputs.
# END_MEDIA_WORDS_CHECK
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/.." && pwd)
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
HEADER="${MEDIA_WORDS_HEADER:-$SRC/src/startup/mldr/darwin_media.h}"
HOST="${MEDIA_WORDS_HOST:-/usr/include/net/if_media.h}"

OUT=$(mktemp -d -t media-words-check.XXXXXX)
trap 'rm -rf "$OUT"' EXIT INT TERM

python3 - "$HOST" "$SRC/src/external/xnu/bsd/net/if_media.h" >"$OUT/rows.h" <<'PY'
import re
import sys

ROW = re.compile(r"#\s*define\s+(IFM_(?!ETH_)\w+)\s+(?:IFM_X\((\d+)\)|(\d+))(?=\s|$)")
TYPE = re.compile(r"#\s*define\s+(IFM_(?:ETHER|TOKEN|FDDI|IEEE80211|ATM))\s+0x")


def subtypes(path):
    """name -> number of every subtype, by network type; the shared ones come after the last type"""
    found, current = {}, None
    for line in open(path):
        kind = TYPE.match(line)
        if kind:
            current = kind.group(1)
        elif "Shared media sub-types" in line:
            current = None
        row = ROW.match(line)
        if row and current:
            found.setdefault(current, {})[row.group(1)] = int(row.group(2) or row.group(3))
    return found


host, darwin = subtypes(sys.argv[1]), subtypes(sys.argv[2])
for kind, missing in (("IFM_ETHER", 31), ("IFM_IEEE80211", 0)):
    for name in host[kind]:
        print("{ %s | %s, 0x%x, %d, \"%s\" }," % (
            kind, name, 0x20 if kind == "IFM_ETHER" else 0x80, darwin[kind].get(name, missing), name))
PY

cat >"$OUT/check.c" <<C
#include <stdio.h>
#include <stdint.h>
#include "$HEADER"

static const struct { uint32_t host, type, number; const char *name; } rows[] = {
#include "rows.h"
};

static int failed;

static void
same(const char *name, uint32_t got, uint32_t want)
{
    if (got != want) {
        printf("media-words: %s is 0x%x, Darwin has 0x%x\n", name, got, want);
        failed++;
    }
}

int
main(void)
{
    unsigned count = sizeof(rows) / sizeof(rows[0]);
    uint32_t options = 0x30000000 | IFM_FDX | IFM_LOOP;

    for (unsigned i = 0; i < count; i++) {
        uint32_t want = rows[i].type | (rows[i].number & 0x1f) | ((rows[i].number & 0x1e0) << 11);
        same(rows[i].name, darwin_media_word(rows[i].host), want);
        same(rows[i].name, darwin_media_word(rows[i].host | options), want | options);
        same(rows[i].name, darwin_media_compat(want), rows[i].number > 31 ? (rows[i].type | 31) : want);
    }
    same("IFM_NONE", darwin_media_word(IFM_NONE), 2);
    same("IFM_ETHER autoselect", darwin_media_word(IFM_ETHER | IFM_AUTO), 0x20);
    same("receive pause", darwin_media_word(IFM_ETHER | IFM_1000_T | IFM_ETH_RXPAUSE), 0x400030);
    same("master", darwin_media_word(IFM_ETHER | IFM_1000_T | IFM_ETH_MASTER), 0x30);
    same("another type", darwin_media_word(IFM_ATM | IFM_ATM_UTP_25), IFM_ATM);
    printf("MEDIA-WORDS %s names=%u failed=%d\n", failed || count < 100 ? "fail" : "pass", count, failed);
    return failed || count < 100;
}
C
clang -std=gnu11 -O1 -Wall -Wextra -include sys/types.h -I "$OUT" -o "$OUT/check" "$OUT/check.c"
"$OUT/check"
