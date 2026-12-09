# Build Pool Capacity Trend and Expansion Runbook

Snapshot command: `zpool list -o name,size,alloc,free,cap`
Measured at: 2026-12-09 16:47 UTC

## Current state

| pool    | size  | alloc | free  | cap |
|---------|-------|-------|-------|-----|
| jailrun | 47.5G | 29.3G | 18.2G | 61% |

Topology at measurement: a single online data vdev with no mirror or raidz
redundancy. The pool holds the reproducible build trees, build output, overlays
and the runtime base/image caches for the CI workers. Regenerable build and
image data is the main growth driver; worker slot and home/node paths are
intentionally not recorded in this document.

## Observed trend (two windows)

- 2026-12-06 ~17:20 -> 2026-12-07 ~08:50 (~15.5 h): cap 48% -> 58% (+10 pp),
  free 24.3G -> 19.7G (-4.6G). Burst rate ~0.65 pp/h, ~0.30 G/h (~7 G/day).
  This window is consistent with one-time initial cache/image population.
- 2026-12-07 ~08:50 -> 2026-12-09 16:47 (~56 h): cap 58% -> 61% (+3 pp),
  free 19.7G -> 18.2G (-1.5G). Sustained rate ~0.054 pp/h (~1.3 pp/day),
  ~0.027 G/h (~0.6 G/day).

The burst rate is roughly an order of magnitude above the sustained rate. Do
not extrapolate the initial population burst linearly; re-baseline every
planning estimate from the latest measured snapshot.

## Time to the 80% trigger (baseline 2026-12-09: 61% cap, 18.2G free, 47.5G)

- Capacity headroom to 80%: 19 pp. Free at 80% cap is about 20% of pool size:
  0.20 x 47.5 ~= 9.5G (free consumed from the current 18.2G floor: ~8.7G).
- If the initial burst rate resumes (~0.65 pp/h, ~0.30 G/h): roughly 29 h
  (~1.2 days) to 80%; free then about 9.5G.
- At the observed sustained rate (~0.054 pp/h, ~0.027 G/h): roughly 330-355 h
  (~14 days) to 80%.

Build/cache growth is bursty and pruning or cleanup can reclaim space, so the
ETA is a planning bracket, not a deadline. The authoritative trigger is the
measured condition, not the calendar: fire the prepared action when a fresh
`zpool list` shows cap >= 80% (or free <= ~10G), or at the ETA window, whichever
comes first. Re-run the one-line measurement immediately before firing to
refresh the snapshot.

## Prepared expansion options (execute only after owner approval at trigger)

Recommended add size: a new ~100 GiB virtual disk (round hypervisor disk, about
2x the current pool; multi-week headroom even at the burst rate; matches the
scale of the largest regenerable build/cache consumer). Minimal option:
+50 GiB if disk is constrained. The exact device and final GiB are confirmed by
the build head against available hypervisor storage at trigger; nothing is
executed from this document.

Forms and risks (generic; no device or node identifiers are recorded here):

1. Add a new single-disk top-level vdev to the existing pool (online grow):
   `zpool add jailrun <new-disk>   # +100G build vdev; head confirms <new-disk>, owner approves`
   Fastest, no data move. Risks: the pool stays non-redundant and becomes a
   wider stripe; loss of any one data vdev or disk loses the pool (already the
   case, but the failure domain widens); an added top-level vdev is effectively
   permanent because vdev removal/evacuation is not reliably reversible for all
   vdev types; existing fragmentation is not reduced.
2. Add a mirrored or raidz vdev: redundancy applies only to the new leg; the
   existing single data vdev remains non-redundant, so full safety would require
   mirroring/raidz across every vdev (more disks and capacity cost, permanent).
   Generally not cost-justified for regenerable CI/build artifacts.
3. Separate new pool on the new disk and relocate the bulkiest regenerable
   datasets (build output/cache, runtime images):
   `zpool create <new-pool> <new-disk>` then move and repoint the build cache
   and image datasets. Lowest risk to the existing pool topology, isolated
   failure domain, easy rollback/repoint; costs a data move plus build-env/path
   updates, and does not grow the existing pool for the slower datasets.

Technical choice for owner/build-head approval: for a disposable, reproducible
build/jail cache pool that is already single-disk and non-redundant, optimise
for simplicity and reversibility. Prefer option 3 (separate new-disk pool for
the bulky build/cache/image data) if relocation is acceptable; otherwise option 1
(`zpool add` a new ~100G single-disk vdev) is the simplest one-line online grow.
Parity/mirror (option 2) is not cost-justified for regenerable artifacts. The
owner word and the confirmed device/size are the trigger; this document only
pre-stages the numbers and the line.
