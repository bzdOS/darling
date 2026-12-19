#!/bin/sh
# framework-rebuild-guard.sh - rebuild a staged framework when its source changed since the
# installed binary was built, and gate that installed == freshly-built md5 for every framework
# in the stage list. The old chain compared only overlay/stub-data md5s, so a merged source
# change left a stale binary running (class: stale stage binary).
# usage: framework-rebuild-guard.sh [--rebuild|--check|--key|--nm <binary> <expected-kct>]
# Env: DARLING_SRC_DIR, OVERLAY, BUILD (same meaning as build-gui.sh);
#      FRAMEWORK_LIST (default $SRC/build-freebsd/framework-stage-list.txt)
#      FRAMEWORK_MD5  (default $BUILD/framework-build-md5.txt)
#      FRAMEWORK_LOG  (default $BUILD/framework-rebuild.log)
# Stage-list line: binary-relpath-under-OVERLAY | source-relpaths-under-SRC | build-command(sh -c)
# START_FRAMEWORK_REBUILD_GUARD
# Contract: one entry per staged framework that a source change can affect. --rebuild installs a
# fresh binary when any listed source hash changed, the binary is missing, or its md5 drifted from
# the recorded build; --check fails with the framework name on any installed-vs-build mismatch.
# END_FRAMEWORK_REBUILD_GUARD

mode="${1:---check}"
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd -P)}"
OVERLAY="${OVERLAY:-}"
BUILD="${BUILD:-}"
LIST="${FRAMEWORK_LIST:-$SRC/build-freebsd/framework-stage-list.txt}"
MD5F="${FRAMEWORK_MD5:-$BUILD/framework-build-md5.txt}"
LOG="${FRAMEWORK_LOG:-$BUILD/framework-rebuild.log}"
[ -f "$LIST" ] || { echo "FRAMEWORK-GUARD FAIL no stage list $LIST"; exit 1; }
[ -n "$OVERLAY" ] && [ -n "$BUILD" ] || { echo "FRAMEWORK-GUARD FAIL OVERLAY/BUILD unset"; exit 1; }

m() { md5 -q "$1" 2>/dev/null || echo none; }
mt() { [ -f "$1" ] && stat -f %m "$1" 2>/dev/null || echo 0; }
log() { printf '%s %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')" "$*" >>"$LOG"; }
fields() { grep -m1 "^$1 " "$MD5F" 2>/dev/null || :; }
rec_inst() { fields "$1" | awk '{print $2}'; }
rec_src() { fields "$1" | awk '{print $3}'; }
record() {
	_tmp=$(mktemp "${MD5F}.XXXXXX") || return 1
	[ -f "$MD5F" ] && grep -v "^$1 " "$MD5F" >"$_tmp" || : >"$_tmp"
	printf '%s %s %s\n' "$1" "$2" "$3" >>"$_tmp"
	mv -f "$_tmp" "$MD5F"
}
src_hash() {
	_h=""; for s in $1; do _h="${_h}${s}:$(m "$SRC/$s") "; done
	printf '%s' "$_h" | md5 -q
}

if [ "$mode" = "--nm" ]; then
	_bin="${2:-}"; _want="${3:-10}"
	[ -f "$_bin" ] || { echo "STAGECHK FAIL framework=CoreText nm=missing"; exit 1; }
	_got=$(nm -g "$_bin" 2>/dev/null | grep -c ' _kCT')
	if [ "$_got" != "$_want" ]; then
		echo "STAGECHK FAIL framework=CoreText nm_kCT=$_got expected=$_want"; exit 1
	fi
	echo "FRAMEWORK-NM ok framework=CoreText kCT=$_got"; exit 0
fi

rc=0
while IFS='|' read -r rel srcs cmd; do
	rel=$(printf '%s' "$rel" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')
	case "$rel" in ''|'#'*) continue;; esac
	srcs=$(printf '%s' "$srcs" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')
	cmd=$(printf '%s' "$cmd" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')
	name=$(basename "$rel")
	inst="$OVERLAY/$rel"
	ib=$(m "$inst"); imt=$(mt "$inst"); sh=$(src_hash "$srcs")
	ri=$(rec_inst "$rel"); rs=$(rec_src "$rel")
	smt=0; for s in $srcs; do _t=$(mt "$SRC/$s"); [ "$_t" -gt "$smt" ] 2>/dev/null && smt=$_t; done

	if [ "$mode" = "--rebuild" ]; then
		why=keep
		[ ! -f "$inst" ] && why=missing
		if [ "$why" = keep ] && [ -z "$rs" ]; then why=no-record; fi
		if [ "$why" = keep ] && [ "$smt" -gt "$imt" ] 2>/dev/null; then why=source-newer; fi
		if [ "$why" = keep ] && [ "$sh" != "$rs" ]; then why=source-changed; fi
		if [ "$why" = keep ] && [ "$ri" != "$ib" ]; then why=md5-drift; fi
		if [ "$why" = keep ]; then
			log "KEEP fw=$name installed=$ib src_hash=$sh bin_mtime=$imt"; echo "FRAMEWORK-REBUILD keep fw=$name installed=$ib"; continue
		fi
		[ -z "$cmd" ] && { echo "STAGECHK FAIL framework=$name rebuild-command-empty"; rc=1; continue; }
		log "REBUILD fw=$name reason=$why src_hash=$sh src_mtime=$smt bin_mtime=$imt md5_before=$ib"
		if ! (cd "$SRC" && env SRC="$SRC" OVERLAY="$OVERLAY" BUILD="$BUILD" sh -c "$cmd") >>"$LOG" 2>&1; then
			log "REBUILD FAIL fw=$name reason=$why"; echo "STAGECHK FAIL framework=$name rebuild=FAIL reason=$why"; rc=1; continue
		fi
		nb=$(m "$inst"); record "$rel" "$nb" "$sh" || { echo "STAGECHK FAIL framework=$name record=FAIL"; rc=1; continue; }
		log "REBUILD OK fw=$name md5_before=$ib md5_after=$nb src_hash=$sh"; echo "FRAMEWORK-REBUILD rebuilt fw=$name reason=$why md5_before=$ib md5_after=$nb"
		continue
	fi

	if [ "$mode" = "--key" ]; then
		printf 'fw=%s:%s==%s ' "$name" "$ib" "${ri:-none}"
		continue
	fi

	if [ "$mode" = "--check" ]; then
		if [ ! -f "$inst" ] || [ "$ib" = none ]; then
			echo "STAGECHK FAIL framework=$name installed=$ib reason=missing"; rc=1
		elif [ -z "$ri" ]; then
			echo "STAGECHK FAIL framework=$name installed=$ib reason=no-build-record"; rc=1
		elif [ "$ib" != "$ri" ]; then
			echo "STAGECHK FAIL framework=$name installed=$ib build=$ri reason=installed-vs-build"; rc=1
		elif [ "$sh" != "$rs" ]; then
			echo "STAGECHK FAIL framework=$name installed=$ib reason=source-changed"; rc=1
		else
			echo "FRAMEWORK-CHK ok framework=$name installed=$ib build=$ri"
		fi
		continue
	fi

	echo "FRAMEWORK-GUARD FAIL unknown mode $mode"; exit 1
done <<EOT
$(cat "$LIST")
EOT
exit "$rc"
