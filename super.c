/*
 * fs/ext2/super.c	Version 0.0		Mar 21, 2005
 *
 * Written by Gregory 'GaLi' Cavelier
 *
 *
 * EXT2 superblock routines and important functions
 *
 *
 * NOTE: parts of this code are adapted from Linux
 */


#include "types.h"
#include "diag.h"
#include "os.h"
#include "malloc.h"
#include "uvfs.h"
#include "block.h"
#include "ext2.h"



/* ext2_read_super
 *
 * Reads an Ext2 superblock and checks if it's valid
 *
 *
 * INPUT  : - None
 *
 * OUTPUT : - Pointer to a valid ext2 superblock or NULL
 */
struct ext2_superblock_t *ext2_read_super (detectfs_request	*request) {

	struct ext2_superblock_t *superblock;


	superblock = malloc(sizeof(struct ext2_superblock_t));
	if (!superblock) {
		printf_bochs("ext2_read_super: not enough memory to allocate superblock\n");
		return NULL;
	}

	/* (the superblock is 1024 bytes in: sectors 2 and 3) */
	if (!disk_read((char *)superblock, request->device_handler, request->did, 2, 2)) {
		dprintf("ext2: couldn't read the superblock\n");
		free(superblock);
		return NULL;
	}

	if (superblock->magic != EXT2_SUPER_MAGIC) {
		dprintf("ext2: 0x%x != magic (0xEF53)\n", (unsigned)superblock->magic);
		free(superblock);
		return NULL;
	}

	return superblock;

}
