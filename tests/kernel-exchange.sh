#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The BOOT checks mount only regular files created by this hosted job.
set -euo pipefail
export LC_ALL=C
out=$(mktemp -d)
cleanup() {
    if ! mountpoint -q "$out/media/mnt"; then rm -rf "$out"; fi
}
trap cleanup EXIT
mkdir "$out/gfs2"
cp "$1" "$out/gfs2/GFS2.so"
common=$PWD/.exchange-common/include
(
    cd .boot
    cc -std=c11 -O2 -Wall -Wextra -Werror -I"$common" tests/released_media.c -ldl -o "$out/create"
    cc -std=c11 -O2 -Wall -Wextra -Werror -fno-tree-loop-distribute-patterns -I"$common" \
        tests/common_v2_media_test.c src/core/common_v2_{elf,module,memory}.c -o "$out/check"
)
bash .boot/tests/native/prepare.sh "$out" gfs2
for origin in provider native; do
    if ! bash .boot/tests/native/linux.sh "$out" gfs2 "$origin"; then
        python3 tests/inspect-exchange.py "$out/media/$origin.img"
        exit 1
    fi
    rmdir "$out/media/mnt"
done
cd "$out/media"
# Damage a resource group counter in the disposable provider volume
# after Linux has updated the journal. Reject before changing any data.
python3 - <<'PY'
with open("provider.img", "r+b") as f:
    f.seek(17*4096)
    assert f.read(8) == bytes.fromhex("0116197000000002")
    f.seek(17*4096+31)
    old=f.read(1)[0]
    f.seek(-1, 1)
    f.write(bytes([old ^ 1]))
PY
if "$out/create" --exchange provider.img "$out/gfs2/GFS2.so" gfs2 512 refused.img \
    /PROOF.BIN driver.bin /NEW.BIN created.bin; then
    echo "Corrupt GFS2 resource group accepted" >&2
    exit 1
fi
cmp provider.img refused.img
echo GFS2_CORRUPT_GROUP_REFUSAL_PASS
