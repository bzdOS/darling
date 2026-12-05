#!/bin/sh
# tmp-run-sweep.sh - sweep stale /tmp/darling-run.* dirs (mtime>120 min, no live
# darlingserver naming the dir) at series start and print
# "TMP-RUN-SWEEP freed=<n> dirs=<m>" so the series log records the cleanup.
# Sourced by chrome-series.sh and chrome-sr-batch.sh (the block is identical
# for both call sites).
# Contract: every /tmp/darling-run.* dir with no live darlingserver naming it
# and an mtime older than 120 min is removed with sudo -n rm -rf.
# input: none (the caller's shell provides /tmp, find, pgrep, sudo).
# output: _tmpsweep_dirs = dirs seen, _tmpsweep_freed = dirs removed, and the
# TMP-RUN-SWEEP line.
# sideEffects: removes stale /tmp/darling-run.* dirs.
# START_TMP_RUN_SWEEP
# sweep stale /tmp/darling-run.* left by killed chrome runs (mtime>120 min, no live darlingserver).
# Prints TMP-RUN-SWEEP so the series log records the cleanup.
_tmpsweep_dirs=0; _tmpsweep_freed=0
for _td in /tmp/darling-run.*; do
	[ -d "$_td" ] || continue
	_tmpsweep_dirs=$((_tmpsweep_dirs+1))
	_tm=$(find "$_td" -maxdepth 0 -mtime +120m 2>/dev/null)
	[ -n "$_tm" ] || continue
	_tlive=$(pgrep -af "darlingserver $_td " 2>/dev/null | head -1)
	[ -z "$_tlive" ] || continue
	if /usr/local/bin/sudo -n rm -rf "$_td" 2>/dev/null; then
		_tmpsweep_freed=$((_tmpsweep_freed+1))
	fi
done
echo "TMP-RUN-SWEEP freed=$_tmpsweep_freed dirs=$_tmpsweep_dirs"
# END_TMP_RUN_SWEEP
