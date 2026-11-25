#!/bin/sh
# Build qemu-system-arm with our board into ext/qemu/build (plan: docs/qemu-plan.md).
# Re-runnable: updates our files, re-applies patches, rebuilds incrementally.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
Q=$ROOT/ext/qemu

if [ ! -d "$Q/.git" ]; then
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
printf "system_ss.add(when: 'CONFIG_KP', if_true: files(%s))\n" \
    "$(cd "$ROOT/qemu/hw/misc" && printf "'%s'," kp-*.c)" >> "$Q/hw/misc/meson.build"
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
