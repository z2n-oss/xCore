#!/usr/bin/env bash
# Save a release build for pinned, paired experiments outside the build tree.
set -euo pipefail

dest=${1:?Supply a new directory for this variant}
mkdir -- "$dest"
mkdir -- "$dest/checks"

git rev-parse HEAD > "$dest/commit"
git diff HEAD --no-ext-diff --no-textconv -- boot common include kernel libc user tests tools bench scripts xmake.lua > "$dest/variant.patch"
while IFS= read -r -d '' file; do
    git diff --no-index /dev/null "$file" >> "$dest/variant.patch" || test "$?" -eq 1
done < <(git ls-files --others --exclude-standard -z boot common include kernel libc user tests tools bench scripts)

xmake f -m release
xmake build scaling
xmake build locks
build=build/release
cp -p "$build"/{scaling,locks,kernel.elf,locks-kernel.elf,xcore.img,boot.xar} "$dest/"
"$build/mkimage" volume "$dest/locks.img" "$build/BOOTX64.EFI" "$dest/locks-kernel.elf" \
    "$dest/boot.xar" boot/xcore.cfg
cd "$dest"
sha256sum commit variant.patch scaling locks xcore.img locks.img kernel.elf locks-kernel.elf boot.xar > SHA256SUMS
