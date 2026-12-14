#!/usr/bin/env bash
# Make a dedicated, growable ext4 image without mounting it or requiring host root.
set -euo pipefail
umask 077
[[ $# == 1 && $EUID -ne 0 ]]
cd "$(realpath -e "$1")"
[[ ! -e oci.img && ! -L oci.img && -s root/root/chopin-tiny.tar ]]
sha256sum -c --quiet SHA256SUMS
truncate -s 2G oci.img
bwrap --unshare-all --die-with-parent --uid 0 --gid 0 --ro-bind / / \
    --tmpfs /tmp --dev /dev --proc /proc --bind "$PWD" /mnt --chdir /mnt \
    mkfs.ext4 -q -L chopin-oci -b 4096 -m 0 -d root -E root_owner=0:0 oci.img
e2fsck -fn oci.img
debugfs -R 'stat /usr/bin/dockerd' oci.img 2>/dev/null | grep -E 'User: +0 +Group: +0 '
sha256sum oci.img >image.sha256
du -h oci.img
