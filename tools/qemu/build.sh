#!/bin/sh
# Build qemu-system-arm with our board into ext/qemu/build (plan: docs/qemu-plan.md).
# Re-runnable: updates our files, re-applies patches, rebuilds incrementally.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
Q=${KP_QEMU_SRC:-$ROOT/ext/qemu}  # another checkout (for example a git worktree of ext/qemu) builds apart

if [ ! -e "$Q/.git" ]; then
    TAG=$(git ls-remote --tags https://gitlab.com/qemu-project/qemu.git 'v*' |
        sed 's|.*refs/tags/||' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V | tail -1)
    echo "cloning QEMU $TAG"
    git clone -q --depth 1 --branch "$TAG" https://gitlab.com/qemu-project/qemu.git "$Q"
fi

# Back to pristine tracked files, then add ours (idempotent).
git -C "$Q" checkout -q -- .
cp -r "$ROOT"/qemu/hw "$Q"/
printf '\nconfig KP\n    bool\n    default y\n    depends on TCG && ARM\n    select A9MPCORE\n    select PL310\n    select SDHCI\n    select UNIMP\n' >> "$Q/hw/arm/Kconfig"
printf "arm_common_ss.add(when: 'CONFIG_KP', if_true: files('kp.c'))\n" >> "$Q/hw/arm/meson.build"
# The hook table and the stubs use ARM CPU state: arm_common_ss, not system_ss.
ours() { (cd "$ROOT/qemu/hw/misc" && ls kp-*.c | grep $1 -E '^kp-(hook|stub-)' | sed "s/.*/'&',/" | tr -d '\n'); }
printf "system_ss.add(when: 'CONFIG_KP', if_true: files(%s))\n" "$(ours -v)" >> "$Q/hw/misc/meson.build"
# jpeg: libjpeg, which QEMU finds for VNC; the JPEG stub encodes with it (kp-stub-jpeg.c). x264: the movie codec (kp-stub-h264.c);
# libavcodec: movie playback, optional
printf "arm_common_ss.add(when: 'CONFIG_KP', if_true: [files(%s), jpeg, dependency('x264'), dependency('libavcodec', required: false), dependency('libavutil', required: false)])\n" "$(ours '')" >> "$Q/hw/misc/meson.build"
for p in "$ROOT"/qemu/patches/*.patch; do
    [ -e "$p" ] || continue
    echo "patch $p"
    git -C "$Q" apply "$p"
done

mkdir -p "$Q/build"
cd "$Q/build"
[ -f build.ninja ] || ../configure --target-list=arm-softmmu --disable-docs --disable-tools \
    --disable-guest-agent --disable-werror
ninja qemu-system-arm
echo "$Q/build/qemu-system-arm"
