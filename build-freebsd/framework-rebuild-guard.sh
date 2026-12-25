#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/framework-rebuild-guard.sh
# PURPOSE: an installed image follows its sources: rebuild it when their content changed, and prove it.
# INTENT: one row of the stage list = one build command, all the images it installs, all the sources it reads.
#         Staleness is content only: a branch switch touches files without changing them.
#         An image is a path under the overlay, build:<path> under $BUILD, or src:<path> under the tree. A source
#         is a path under the tree, build:<path> under $BUILD, submodule:<name> or tool:<name>. A row of
#         resources:<framework> alone stands for every resource that framework lists.
# DEPENDENCIES: framework-stage-list.txt, submodule-sync.py --key, framework-resources.py --list (rows of resources),
#               md5, stat, freebsd-version.
# PUBLIC_API: framework-rebuild-guard.sh [--rebuild [image]|--check|--key|--nm <binary> <expected-kct>]
#             framework-rebuild-guard.sh --inputs <image> | --record <image> <inputs>
#   --rebuild  run the command of every stale row once and record md5 + sources of each image; with <image>, only
#              the row that lists it
#   --check    fail with the image name when an installed image is not the recorded build of these sources
#   --key      installed==recorded md5 of every image, for a PROVENANCE line
#   --inputs   fingerprint of the sources of the row that lists <image>, for a build that records itself
#   --record   record the md5 of <image> as built from the sources with fingerprint <inputs>
#   Env: DARLING_SRC_DIR, OVERLAY, BUILD (as in build-gui.sh); FRAMEWORK_LIST, FRAMEWORK_MD5, FRAMEWORK_LOG,
#        FRAMEWORK_BUILD_MD5 (record of the build: images; default FRAMEWORK_MD5), FRAMEWORK_TOOL_PATH (where
#        tool:<name> is looked up).
# END_AI_HEADER

D=$(cd "$(dirname "$0")" && pwd -P)
exec python3 "$D/framework_rebuild_guard.py" "$@"
