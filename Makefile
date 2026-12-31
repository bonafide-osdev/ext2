MODULE_NAME = ext2
C_CODE = main.c attr.c owner.c super.c journal.c cache.c alloc.c inode.c dir.c file.c
ASM_CODE =
CLEAN =
ALL_TARGETS =

LDOPTS = $(STAGING)/lib/libfsdriver.a $(STAGING)/lib/libdevmgr.a
ALL_OBJS = $(STAGING)/lib/libfsdriver.a $(STAGING)/lib/libdevmgr.a

include $(BUILD_HELPERS)/Makefile.user
