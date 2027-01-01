# Source only in the private fixture directory after normal inputs are created.
for image in {ld,lb,span,extra}-{14.5,15.2}; do
    [[ ! -e $image && ! -L $image ]] || exit 5
done
truncate -s 20T extra-14.5
truncate -s 20000000000000 extra-15.2
for v in 14.5 15.2; do
    truncate -s 400M "span-$v"
    mkfs.xfs -K -l size=64m -m crc=0 -n ftype=1 -d agcount=4 "span-$v"
    truncate -s 20000000000000 "ld-$v"
    truncate -s 20T "lb-$v"
    for image in "ld-$v" "lb-$v"; do
        mkfs.xfs -K -l size=64m -m rmapbt=1,reflink=1 -d agsize=256g "$image"
    done
done
