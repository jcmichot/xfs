KMOD= xfs
SRCS= xfs.c vnode_if.h

# Use the requested kernel location, not the default ports module directory.
KMODDIR?= /boot/kernel
XFS_SBINDIR?= /usr/local/sbin
CLEANFILES+= newfs_xfs

# The included repair executable is built for a specific FreeBSD release.
# Override XFS_REPAIR_BIN to install a separately built native executable.
XFS_RELEASE!= uname -r | cut -d- -f1
XFS_REPAIR_BIN?= ${.CURDIR}/../bin/${XFS_RELEASE}/xfs_repair

.include <bsd.kmod.mk>

# Build the userland formatter with userland flags, never kernel CFLAGS.
all: newfs_xfs
newfs_xfs: ${.CURDIR}/newfs_xfs.c
	${CC} -O2 -Wall -Wextra -o ${.TARGET} ${.ALLSRC}

# Preserve the standard kernel installation (including kldxref).
# Check prerequisites before either the module or tools are installed.
beforeinstall: xfs-install-check
xfs-install-check: newfs_xfs .PHONY
	@test "${MACHINE_ARCH}" = amd64 || { echo "Supported architecture: amd64" >&2; exit 1; }
	@test -x "${XFS_REPAIR_BIN}" || { echo "No xfs_repair for this release: ${XFS_REPAIR_BIN}" >&2; exit 1; }
	@test -f "${.OBJDIR}/xfs.ko" || { echo "Build xfs.ko with make first" >&2; exit 1; }
	@if [ ! -d "${DESTDIR}${KMODDIR}" ]; then ${INSTALL} -d -o ${KMODOWN} -g ${KMODGRP} -m 0755 "${DESTDIR}${KMODDIR}"; fi
	@if [ ! -d "${DESTDIR}${XFS_SBINDIR}" ]; then ${INSTALL} -d -o ${BINOWN} -g ${BINGRP} -m 0755 "${DESTDIR}${XFS_SBINDIR}"; fi

realinstall: xfs-install-tools
.ORDER: beforeinstall xfs-install-tools
xfs-install-tools: .PHONY
	${INSTALL} -o ${BINOWN} -g ${BINGRP} -m 0755 "${.OBJDIR}/newfs_xfs" "${DESTDIR}${XFS_SBINDIR}/newfs_xfs"
	${INSTALL} -o ${BINOWN} -g ${BINGRP} -m 0755 "${XFS_REPAIR_BIN}" "${DESTDIR}${XFS_SBINDIR}/xfs_repair"
