# Native xfs_repair validation

Historical dev6 results. The dev7 native repair binary and new GEOM tests
are recorded in [tests/geom](../geom/README.md).

Disposable regular images only, with QEMU TCG, FreeBSD GENERIC amd64
14.5 and 15.2, and Debian 13 xfsprogs 6.13.0 for independent verification.
The two binaries were separately built for their respective FreeBSD
versions. No Linux compatibility ABI is used by the repair program.

Each guest ran:
- V5 clean, 512 MiB Linux-created image: native -n returns 0.
- V5 with AG 1 AGF version field zeroed, invalidating CRC: native -n returns 1;
  repair in explicit opt-in write mode, native -n returns 0.
- V4 with the same AGF version field corruption: native -n returns 1;
  repair in explicit opt-in write mode, native -n returns 0.
- V4 20 TB and 20 TiB, both from the driver's actual fragmented final
  AG tests: native -n returns 0 (3500 MiB memory limit).
- Refusal of write mode without opt-in and refusal of character devices.

For each bad 512 MiB image, the guest compared every 4 KiB block against a
separate pristine copy after -n: there were no differences. After repair
it emitted the changed blocks, 28 for V5 and 16 for V4. verify.py applied
only these changes to freshly created offline Debian copies of the original
bad images. Debian xfs_repair -n returned 0 for each of the four repaired
copies; their transcripts and compressed byte-level changes are included.

The fixtures were prepared under /tmp (regular files): create 512 MiB
images using mkfs.xfs, with -m crc=0 -n ftype=0 for V4. To reproduce the
bad cases, zero four bytes at offset 32768*4096 + 512 + 4 (AG 1 AGF
version). First confirm the fixture geometry with xfs_db; never apply
this operation to a real disk or an existing image. For large V4
inputs use the outputs from tests/freespace.

sparse.py serializes allocated ranges; restore.c reconstructs them
inside a FreeBSD tmpfs mount from a new path only. changed.c compares
the whole small images and writes verified changed block records.
guest-test.sh contains the executed native test. run-guest is the
lab-specific QEMU launcher requiring the existing disposable FreeBSD
ISO root from the freespace tests and the matching static binaries
and fixture streams. verify.py is run on Debian 13 with the original
bad images and the unfiltered serial transcript (or the delta data).
Nothing was attached to physical storage.

The first default-prefetch run stalled in phase 3. The final port uses
the upstream no-prefetch path, does not suppress any consistency
checks and retains both upstream CRC and hash self-tests.

Additional V5 large-image test: both native repair binaries also
checked the driver's actual 20 TB and 20 TiB V5 outputs in no-modify
mode with 3500 MiB memory limit. Both images contain the 55-file/55-AG
workload and the sparse tail beyond logical 16 TiB. All four checks
returned zero; see the *-large-v5.txt transcripts.
