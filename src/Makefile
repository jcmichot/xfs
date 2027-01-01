KMOD= xfs
SRCS= xfs.c vnode_if.h

.include <bsd.kmod.mk>

# Userland formatter, independent of the kernel build.
newfs_xfs: newfs_xfs.c
	${CC} -O2 -Wall -Wextra -o ${.TARGET} ${.ALLSRC}
