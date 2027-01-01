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
    sed "/^add('init', init.encode())/i add('dir2', Path('dir2').read_bytes())\nadd('seed', Path('../seed').read_bytes())" \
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
        test "$(grep -c 'COMMIT durable' "$log.txt")" = "$#"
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
