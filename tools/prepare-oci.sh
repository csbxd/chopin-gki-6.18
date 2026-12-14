#!/usr/bin/env bash
# Create an independent Alpine container root and a local test image for Docker.
# The installer and repository signature checks run in a rootless user namespace.
set -euo pipefail
umask 077
if [[ $# != 2 || $(uname -m) != aarch64 || $EUID == 0 ]]; then
    echo 'Run as an ordinary aarch64 user: prepare-oci.sh ALPINE_MINIROOTFS NEW_DIRECTORY' >&2
    exit 2
fi
archive=$(realpath -e "$1")
dest=$(realpath -m "$2")
echo "d5b86450b26f7c28fd3a9384615e5b7054d1fb16addcabd8444478598dfb7672  $archive" | sha256sum -c -
mkdir "$dest"
cd "$dest"
mkdir root
tar -xpf "$archive" --no-same-owner -C root
run() {
    bwrap --unshare-all --share-net --die-with-parent --uid 0 --gid 0 --bind "$PWD/root" / \
        --proc /proc --dev /dev --ro-bind /etc/resolv.conf /etc/resolv.conf \
        --clearenv --setenv PATH /usr/sbin:/usr/bin:/sbin:/bin --setenv HOME /root \
        --setenv TMPDIR /tmp --chdir / "$@"
}
run /bin/sh -ec 'umask 022; exec apk --no-cache add alpine-base ca-certificates \
    bash coreutils python3 procps-ng curl docker-engine docker-cli containerd runc \
    busybox-static iproute2 iptables iptables-legacy nftables ipset ipvsadm squashfs-tools \
    attr acl zstd tar tini findmnt'
run /bin/sh -ec 'docker --version; dockerd --version; runc --version; containerd --version'
run /sbin/apk --no-network list --installed | LC_ALL=C sort > installed.txt
(
    umask 022
    printf '\nrc_sys="lxc"\nrc_provide="loopback net"\n' >>root/etc/rc.conf
    echo chopin-oci >root/etc/hostname
    cat >root/etc/inittab <<'INIT'
::sysinit:/sbin/openrc sysinit
::sysinit:/sbin/openrc boot
::wait:/sbin/openrc default
::shutdown:/sbin/openrc shutdown
INIT
    # Assemble a tiny, local userspace. Never pull an image from a registry.
    mkdir -p tiny/{bin,etc,proc,sys,dev,tmp,run,work,root}
    chmod 1777 tiny/tmp
    cp root/bin/busybox.static tiny/bin/busybox
    for applet in sh echo cat mkdir ls sleep sha256sum id uname httpd wget ip grep wc test head; do
        ln -s busybox "tiny/bin/$applet"
    done
    printf 'root:x:0:0:root:/root:/bin/sh\nnobody:x:65534:65534:nobody:/tmp:/bin/sh\n' >tiny/etc/passwd
    printf 'root:x:0:\nnobody:x:65534:\n' >tiny/etc/group
    tar --numeric-owner --owner=0 --group=0 -C tiny -cf root/root/chopin-tiny.tar .
)
# The lab starts as container root and never needs BusyBox's setuid helper.
chmod 0755 root/bin/bbsuid
tar --numeric-owner --owner=0 --group=0 -C root -cf - . | gzip -1n >oci.tar.gz
sha256sum installed.txt oci.tar.gz root/root/chopin-tiny.tar >SHA256SUMS
