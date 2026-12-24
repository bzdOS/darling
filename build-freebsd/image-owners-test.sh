#!/bin/sh
# image-owners-test.sh - one image, one builder (no build, no overlay, no repo mutation).
# Usage: sh image-owners-test.sh [build-freebsd directory to test, default: its own]
# 1. the tree: no image that a script builds is in the generator's list (image_owners.py --check);
# 2. the generator run over a fake overlay with fake llvm tools: naming an image that has a builder fails
#    the run before anything is rebuilt; with --skip-owned it is left alone; an image without a builder,
#    a renamed copy and the builder's own pass (--owner) are processed, and an image left alone gets its
#    build reference in --work (a skipped one does not);
# 3. the data check still covers the stand-ins that are not in the generator's list.
# Prints IMAGE-OWNERS-TEST pass|fail; exit 0 only on the green path.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
D="$(cd "${1:-$HERE}" && pwd)"
T=$(mktemp -d)
trap 'rm -rf "${T}"' EXIT INT TERM
bad=0
fail() { echo "image-owners-test: $1" >&2; bad=1; }

python3 "$HERE/image_owners.py" --check "$D" || fail "the tree has an image with two builders"

mkdir -p "$T/bin" "$T/overlay/usr/lib"
printf '#!/bin/sh\nexit 0\n' > "$T/bin/fake"
chmod +x "$T/bin/fake"
for t in llvm-nm llvm-otool llvm-objdump clang ld64.lld; do ln -s fake "$T/bin/$t"; done
PATH="$T/bin:$PATH"

FW=System/Library/Frameworks
img() { mkdir -p "$T/overlay/$(dirname "$1")"; printf '\317\372\355\376' > "$T/overlay/$1"; }
OWNED="$FW/CoreImage.framework/Versions/A/CoreImage"    # build-gui.sh
PLAIN="$FW/Cocoa.framework/Versions/A/Cocoa"            # no script builds it
COPY="$FW/MediaAccessibility.framework/Versions/A/MediaAccessibility.pre-r57"
img "$OWNED"; img "$PLAIN"; img "$COPY"

gen() { python3 "$D/rebuild-stub-data.py" --overlay "$T/overlay" --work "$T/work" "$@" 2>&1; }
out=$(gen "$PLAIN" "$OWNED") && fail "the generator accepted an image that has a builder"
case "$out" in *"FAIL nothing rebuilt: $OWNED is built by build-gui.sh"*) ;; *) fail "the refusal does not name the image and its builder: $out" ;; esac
case "$out" in *"unchanged $PLAIN"*) fail "the refused run processed an image" ;; esac
out=$(gen --skip-owned "$OWNED" "$PLAIN" "$COPY") || fail "generator --skip-owned failed: $out"
case "$out" in *"skipped $OWNED"*) ;; *) fail "the generator did not skip an image that has a builder" ;; esac
case "$out" in *"unchanged $PLAIN"*) ;; *) fail "the generator did not process its own image" ;; esac
case "$out" in *"unchanged $COPY"*) ;; *) fail "the generator did not process a renamed copy" ;; esac
cmp -s "$T/work/Cocoa" "$T/overlay/$PLAIN" || fail "an image left alone has no build reference in --work"
[ ! -e "$T/work/CoreImage" ] || fail "the generator wrote a reference for an image that has another builder"
out=$(gen --owner "$OWNED") || fail "generator --owner failed: $out"
case "$out" in *"unchanged $OWNED"*) ;; *) fail "--owner did not process the builder's image" ;; esac

STANDINS="CoreData CoreImage CoreText LaunchServices MediaAccessibility OpenDirectory QuartzCore"
for n in $STANDINS; do img "$FW/$n.framework/Versions/A/$n"; done
for n in SystemConfigurationExtras cg-supl suppl; do img "usr/lib/$n.dylib"; done
listed=$(python3 "$D/check-data-as-code.py" --overlay "$T/overlay" --list-stubs) || fail "--list-stubs failed"
for n in $STANDINS; do
	case "$listed" in *"/$n.framework/Versions/A/$n"*) ;; *) fail "the data check lost $n" ;; esac
done
for n in SystemConfigurationExtras cg-supl suppl; do
	case "$listed" in *"/usr/lib/$n.dylib"*) ;; *) fail "the data check lost $n" ;; esac
done

if [ "$bad" = 0 ]; then echo "IMAGE-OWNERS-TEST pass"; else echo "IMAGE-OWNERS-TEST fail"; exit 1; fi
