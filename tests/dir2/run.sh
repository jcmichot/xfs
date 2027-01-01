#!/bin/bash
# Host driver for disposable QEMU guests. Never accept device arguments.
set -euo pipefail
umask 077
export LC_ALL=C
test "$#" = 0 || exit 2
: "${LINUX_KERNEL:?Debian kernel image}" "${LINUX_MODULES:?Debian modules kernel directory}"
: "${BUSYBOX:?Static busybox}" "${BSD14:?Prepared FreeBSD 14.5 sysroot}"
: "${BSD15:?Prepared FreeBSD 15.2 sysroot}" "${BUILD14:?FreeBSD 14.5 binaries}"
: "${BUILD15:?FreeBSD 15.2 binaries}" "${FAULT14:?14.5 fault build}" "${FAULT15:?15.2 fault build}"
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/dir2.XXXXXXXX")
cd "$work"
echo "Private test directory $PWD"
export TMPDIR=$PWD
bash "$here/fixtures.sh" >fixtures.log
cc -Wall -Werror -O2 -static "$here/dir2.c" -o dir2
cd xfs-dev4.????????
# Only names created above or by clone.py are passed to QEMU.
guest() {
    local log=$1 mode=$2 file
    shift 2
    local drives=()
    for file in "$@"; do
        [[ $file =~ ^[a-z0-9.-]+$ && -f $file && ! -L $file ]] || exit 10
        drives+=(-drive "file=$file,if=virtio,format=raw$mode")
    done
    timeout 900 qemu-system-x86_64 -accel tcg -vga none -display none \
        -serial stdio -m 512 -cpu max -nic none -no-reboot \
        "${boot[@]}" "${drives[@]}" >"$log.raw" 2>&1
    tr -d '\r' <"$log.raw" >"$log.txt"
}
linux_guest() {
    local script=$1 log=$2 mode=$3 marker=$4 expected=$5
    shift 5
    mkdir "$log"
    sed "/^add('init', init.encode())/i add('dir2', Path('../dir2').read_bytes())" \
        "$root/tools/recovery_init.py" >"$log/recovery_init.py"
    {
        sed '/^mount -t xfs/,$d' "$root/tools/recovery_init.sh"
        echo 'touch /XFS_DISPOSABLE_GUEST'
        cat "$here/$script.sh"
        printf '\ntrap - EXIT\npoweroff -f\n'
    } >"$log/recovery_init.sh"
    python3 "$log/recovery_init.py" "$LINUX_MODULES" "$BUSYBOX" "$log/init.cpio"
    boot=(-kernel "$LINUX_KERNEL" -initrd "$log/init.cpio" -append 'console=ttyS0 panic=1')
    guest "$log" "$mode" "$@"
    test "$(grep -c "^$marker" "$log.txt")" = "$expected"
    if grep -q RECOVERY_FAILED "$log.txt"; then exit 3; fi
}
bsd_guest() {
    local script=$1 log=$2 build=$3 marker=$4
    shift 4
    local iso=$log.iso-root
    mkdir -p "$iso"/{dev,mnt,tmp,etc,bin,sbin}
    cp -a "$sys"/{boot,lib,libexec,rescue} "$iso/"
    test -d "$iso/boot" && test ! -L "$iso/boot" || exit 12
    rm -f -- "$iso/boot/loader.conf"
    printf '%s\n' '-h' >"$iso/boot.config"
    printf '%s\n' 'console="comconsole"' 'autoboot_delay="-1"' \
        'vfs.root.mountfrom="cd9660:/dev/cd0"' 'kern.cam.boot_delay="100"' >"$iso/boot/loader.conf"
    cp "$sys"/bin/{sh,cat,ls,dd} "$iso/bin/"
    cp "$sys"/sbin/{init,kldload,mount,umount,halt} "$iso/sbin/"
    cp "$sys"/etc/{master.passwd,passwd,group} "$iso/etc/"
    cp "$build"/{xfs.ko,newfs_xfs,dir2,exercise,span} "$iso/"
    touch "$iso/XFS_DISPOSABLE_GUEST"
    cp "$here/$script.sh" "$iso/test"
    printf '#!/bin/sh\n/bin/sh /test\n/sbin/halt -p\n' >"$iso/etc/rc"
    genisoimage -quiet -R -b boot/cdboot -no-emul-boot -o "$log.iso" "$iso"
    boot=(-boot d -cdrom "$log.iso")
    guest "$log" '' "$@"
    grep "^$marker" "$log.txt"
    if [[ $marker = DONE_FAULT ]]; then
        test "$(grep -c 'COMMIT durable' "$log.txt")" = 2
    fi
}
offline() {
    local file
    for file in "$@"; do
        [[ -f $file && ! -L $file ]] || exit 11
        xfs_repair -n -m 3200 -f "$file" >"$file.repair" 2>&1
        echo "xfs_repair -n OK $file"
    done
}
linux_guest populate prepare '' READY- 2 dec bin
python3 "$here/clone.py" inputs
linux_guest fill fill-input '' READY_FULL 1 bin-fault
linux_guest full-leaf leaf-input '' READY- 2 dec-leaffault bin-leaffault
linux_guest leafn-input node-input '' READY- 2 dec bin
python3 "$here/clone.py" guests
for v in 14.5 15.2; do
    case $v in
        14.5) sys=$BSD14; build=$BUILD14; fault=$FAULT14;;
        15.2) sys=$BSD15; build=$BUILD15; fault=$FAULT15;;
    esac
    images=(dec-$v bin-$v v5-$v)
    bsd_guest native "$v-normal" "$build" DONE_DIR2 "${images[@]}"
    offline "${images[@]}"
    linux_guest linux-check "$v-check" ',readonly=on' VERIFIED- 3 "${images[@]}"
    for file in dec-$v bin-$v; do python3 "$here/physical.py" "$file" >"$file.map"; done
    images=(ld-$v lb-$v extra-$v span-$v)
    bsd_guest extra "$v-extra" "$build" DONE_EXTRA "${images[@]}"
    offline "${images[@]}"
    linux_guest extra-check "$v-extracheck" ',readonly=on' VERIFIED- 4 "${images[@]}"
    for file in v5-$v ld-$v lb-$v extra-$v; do
        python3 "$root/tests/large/mapcheck.py" "$file" >"$file.map"
    done
    python3 "$root/tests/legacy/spancheck.py" "span-$v" >"span-$v.map"
    for suffix in '' '-leaf'; do
        images=(dec-${suffix#-}fault-$v bin-${suffix#-}fault-$v)
        bsd_guest "fault$suffix" "$v-fault$suffix" "$fault" DONE_FAULT "${images[@]}"
        linux_guest "replay$suffix" "$v-replay$suffix" '' REPLAY_ 2 "${images[@]}"
        test "$(grep -c 'Ending recovery' "$v-replay$suffix.txt")" = 2
        offline "${images[@]}"
    done
done
echo 'Matrix complete. Review the transcripts and repair reports.'
