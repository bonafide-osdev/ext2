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

	unsigned							blocksize, db_count;
	struct ext2_superblock_t	*superblock;


	superblock = malloc(sizeof(struct ext2_superblock_t));
	if (!superblock) {
		printf_bochs("ext2_read_super: not enough memory to allocate superblock\n");
		return NULL;
	}

	/* (the superblock is 1024 bytes in: sectors 2 and 3) */
	if (!disk_read((char *)superblock, request->device_handler, request->did, 2, 2)) {
		printf_bochs("ext2_read_super: cannot read superblock\n");
		goto on_error;
	}

	/* Check if 'superblock' is valid */
	if (superblock->magic != EXT2_SUPER_MAGIC) {
		printf_bochs("ext2_read_super: Bad magic number (0x%x)\n", (unsigned)superblock->magic);
		goto on_error;
	}

	if (superblock->log_block_size > 2) {
		printf_bochs("ext2_read_super: logical block size is invalid (%u)\n", (unsigned)superblock->log_block_size);
		goto on_error;
	}

	if (superblock->free_blocks_count > superblock->blocks_count) {
		printf_bochs("ext2_read_super: free blocks count (%u) > blocks count (%u)\n",
						(unsigned)superblock->free_blocks_count, (unsigned)superblock->blocks_count);
		goto on_error;
	}

	if (superblock->rev_level > 0) {
		dprintf("WARNING: EXT2-fs: superblock has revision level > 0 (%u)\n", (unsigned)superblock->rev_level);
	}

	if (superblock->state & EXT2_ERROR_FS) {
		dprintf("EXT2-fs: root filesystem not cleanly unmounted (did %u)\n", (unsigned)request->did);
		dprintf("Please run e2fsck under Linux and retry\n");
		goto on_error;
	}

	/* (log_block_size is 0, 1 or 2 here) */
	blocksize = 1024u << superblock->log_block_size;

	db_count = 0; /* FIXME !!! */

	#ifdef DEBUG_EXT2_READ_SUPER
		dprintf("EXT2: revision %u.%u  inode count: %u  block count: %u\n",
				(unsigned)superblock->rev_level, (unsigned)superblock->minor_rev_level,
				(unsigned)superblock->inodes_count, (unsigned)superblock->blocks_count);
		dprintf("EXT2: block size: %u  first block: %u  db_count: %u\n",
				blocksize, (unsigned)superblock->first_data_block, db_count);
		printf_bochs("EXT2: root fs: revision %u.%u  inode count: %u  block count: %u\n",
				(unsigned)superblock->rev_level, (unsigned)superblock->minor_rev_level,
				(unsigned)superblock->inodes_count, (unsigned)superblock->blocks_count);
		printf_bochs("EXT2: block size: %u  first block: %u  db_count: %u\n",
				blocksize, (unsigned)superblock->first_data_block, db_count);
	#else
		(void)blocksize;
		(void)db_count;
	#endif

	return superblock;


on_error:
	/* (svn fell through and returned the superblock it had rejected) */
	free(superblock);
	return NULL;

}
