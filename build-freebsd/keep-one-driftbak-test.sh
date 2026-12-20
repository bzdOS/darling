#!/bin/sh
# keep-one-check.sh: drift backups under submodule-snapshots/ — of one name only the newest
# archive and its .sig stay; the two older *.tar.drift-bak* copies are candidates
# (drift_dups=2), --apply removes exactly them and the verdict returns to pass.
D=$(dirname "$0")
R=$(mktemp -d /tmp/keepone-driftbak.XXXXXX) || exit 2
mkdir -p "$R/build" "$R/submodule-snapshots"; S=$R/submodule-snapshots
printf "KEEPONE_FILES='keep.tsv'\nKEEPONE_BACKUPS='keep.dylib'\n" >"$R/build/keepone.env"
for t in 20200101T000000Z 20200102T000000Z 20200103T000000Z; do
	head -c 3000 /dev/zero >"$S/sub.tar.drift-bak.$t"
	touch -t "$(printf '%s' "$t" | tr -d 'TZ' | cut -c1-12)" "$S/sub.tar.drift-bak.$t"
done
printf 'sig\n' >"$S/sub.tar.drift-bak.20200103T000000Z.sig"
touch -t 202001030100 "$S/sub.tar.drift-bak.20200103T000000Z.sig"
v=pass
out=$(KEEPONE_ROOT="$R" sh "$D/keep-one-check.sh")
case "$out" in *" drift_dups=2"*) ;; *) v=fail; echo "$out";; esac
lc=$(KEEPONE_ROOT="$R" sh "$D/keep-one-check.sh" --list | grep -c 'drift-bak')
[ "$lc" = 2 ] || { v=fail; echo "--list drift lines=$lc"; }
KEEPONE_ROOT="$R" sh "$D/keep-one-check.sh" --apply-check >/dev/null || { v=fail; echo "apply-check refused"; }
ap=$(KEEPONE_ROOT="$R" sh "$D/keep-one-check.sh" --apply 2>&1) || { v=fail; echo "$ap"; }
n=$(ls "$S" | grep -c 'drift-bak')
[ "$n" = 2 ] || { v=fail; echo "after apply entries=$n: $(ls "$S" | tr '\n' ' ')"; }
out=$(KEEPONE_ROOT="$R" sh "$D/keep-one-check.sh")
case "$out" in *" drift_dups=0"*) ;; *) v=fail; echo "$out";; esac
rm -rf "$R"
echo "KEEPONE-DRIFTBAK-TEST $v"
[ $v = pass ]
