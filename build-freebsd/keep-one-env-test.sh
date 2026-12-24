#!/bin/sh
# keep-one-check.sh must never list build/darling.env for removal, while a stale dummy log is listed.
D=$(dirname "$0")
R=$(mktemp -d "${TMPDIR:-/tmp}/keepone-env.XXXXXX") || exit 2
. "$D/keep-one-sandbox.sh"; keepone_sandbox "$R"
mkdir -p "$R/build" "$R/backup" "$R/build/scratch" "$R/build/exp-removable"
echo x >"$R/build/darling.env"; echo x >"$R/build/dummy-stale.png"
touch -t 202001010000 "$R/build/darling.env" "$R/build/dummy-stale.png"
touch -t 202001010000 "$R/build/scratch" "$R/build/exp-removable"
out=$(KEEPONE_ROOT="$R" sh "$D/keep-one-check.sh" --list)
v=pass
case "$out" in *darling.env*) v=fail;; esac
case "$out" in *"$R/build/scratch"*) v=fail;; esac
case "$out" in *"$R/build/exp-removable"*) ;; *) v=fail;; esac
case "$out" in *dummy-stale.png*) ;; *) v=fail;; esac
rm -f "$R/build/darling.env" "$R/build/dummy-stale.png"; rmdir "$R/build/scratch" "$R/build/exp-removable" "$R/build" "$R/backup" "$R"
echo "KEEPONE-ENV-TEST $v"
[ $v = pass ]
