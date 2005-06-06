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
#include "vfs/vfs.h"
#include "block.h"
#include "ext2.h"
#include "diskio.h"



/* Global variables */

/* (the group descriptors of the last superblock read) */
struct ext2_group_desc_t *ext2_group_desc;



/* ext2_read_super
 *
 * Reads an Ext2 superblock and checks if it's valid
 *
 *
 * INPUT  : - None
 *
 * OUTPUT : - Pointer to a valid ext2 superblock or NULL
 */
struct superblock_t *ext2_read_super (device_details_t *request) {

	unsigned							blocksize, db_count;
	struct superblock_t			*superblock;
	struct ext2_superblock_t	*ext2_superblock;


	ext2_superblock = malloc(sizeof(struct ext2_superblock_t));
	if (!ext2_superblock) {
		printf_bochs("ext2_read_super: not enough memory to allocate 'ext2_superblock'\n");
		return NULL;
	}

	superblock = malloc(sizeof(struct superblock_t));
	if (!superblock) {
		free(ext2_superblock);	/* (svn r717 took this out, leaking it) */
		printf_bochs("ext2_read_super: not enough memory to allocate 'superblock'\n");
		return NULL;
	}

	/* (the superblock is 1024 bytes in: sectors 2 and 3) */
	if (!disk_read((char *)ext2_superblock, request->handler, request->did, 2, 2)) {
		printf_bochs("ext2_read_super: cannot read superblock\n");
		goto on_error;
	}

	/* Check if 'superblock' is valid */
	if (ext2_superblock->magic != EXT2_SUPER_MAGIC) {
		printf_bochs("ext2_read_super: Bad magic number (0x%x)\n", (unsigned)ext2_superblock->magic);
		goto on_error;
	}

	if (ext2_superblock->log_block_size > 2) {
		printf_bochs("ext2_read_super: logical block size is invalid (%u)\n", (unsigned)ext2_superblock->log_block_size);
		goto on_error;
	}

	if (ext2_superblock->free_blocks_count > ext2_superblock->blocks_count) {
		printf_bochs("ext2_read_super: free blocks count (%u) > blocks count (%u)\n",
						(unsigned)ext2_superblock->free_blocks_count, (unsigned)ext2_superblock->blocks_count);
		goto on_error;
	}

	/* (the group count is divided by it, and there must be blocks past the first) */
	if (ext2_superblock->blocks_per_group == 0 ||
		ext2_superblock->first_data_block >= ext2_superblock->blocks_count) {
		printf_bochs("ext2_read_super: no block groups (blocks per group %u, first block %u, blocks %u)\n",
						(unsigned)ext2_superblock->blocks_per_group, (unsigned)ext2_superblock->first_data_block,
						(unsigned)ext2_superblock->blocks_count);
		goto on_error;
	}

	if (ext2_superblock->rev_level > 0) {
		dprintf("WARNING: EXT2-fs: superblock has revision level > 0 (%u)\n", (unsigned)ext2_superblock->rev_level);
	}

	if (ext2_superblock->state & EXT2_ERROR_FS) {
		dprintf("EXT2-fs: root filesystem not cleanly unmounted (did %u)\n", (unsigned)request->did);
		dprintf("Please run e2fsck under Linux and retry\n");
		goto on_error;
	}

	/* (log_block_size is 0, 1 or 2 here) */
	blocksize = 1024u << ext2_superblock->log_block_size;

	/* Fill 'superblock' */
	superblock->inodes_per_block = blocksize / sizeof(struct ext2_inode_t);
	superblock->groups_count     = (ext2_superblock->blocks_count - ext2_superblock->first_data_block - 1) /
											 ext2_superblock->blocks_per_group + 1;
	superblock->desc_per_block   = blocksize / sizeof(struct ext2_group_desc_t);
	superblock->real_sb          = ext2_superblock;
	superblock->next             = NULL;
	superblock->prev             = NULL;

	db_count = (superblock->groups_count + superblock->desc_per_block - 1) /
					superblock->desc_per_block;

	/* Allocate memory for group descriptors */
	free(ext2_group_desc);
	ext2_group_desc = malloc(superblock->groups_count * sizeof(struct ext2_group_desc_t));
	if (!ext2_group_desc) {
		dprintf("ext2_read_super: not enough memory to allocate 'ext2_group_desc'\n");
		goto on_error;
	}
	memset(ext2_group_desc, 0, superblock->groups_count * sizeof(struct ext2_group_desc_t));

	dprintf("EXT2: Group descriptors cache is %u bytes\n", (unsigned)(superblock->groups_count * sizeof(struct ext2_group_desc_t)));

	#ifdef DEBUG_EXT2_READ_SUPER
		dprintf("EXT2: revision %u.%u  inode count=%u  block count=%u\n",
				(unsigned)ext2_superblock->rev_level, (unsigned)ext2_superblock->minor_rev_level,
				(unsigned)ext2_superblock->inodes_count, (unsigned)ext2_superblock->blocks_count);
		dprintf("EXT2: block size=%u  first block=%u  groups_count=%u  db_count=%u\n",
				blocksize, (unsigned)ext2_superblock->first_data_block, (unsigned)superblock->groups_count, db_count);

		printf_bochs("EXT2: Group descriptors cache is %u bytes\n", (unsigned)(superblock->groups_count * sizeof(struct ext2_group_desc_t)));
		printf_bochs("EXT2: root fs: revision %u.%u  inode count=%u  block count=%u\n",
				(unsigned)ext2_superblock->rev_level, (unsigned)ext2_superblock->minor_rev_level,
				(unsigned)ext2_superblock->inodes_count, (unsigned)ext2_superblock->blocks_count);
		printf_bochs("EXT2: block size=%u  first block=%u  groups_count=%u  db_count=%u\n",
				blocksize, (unsigned)ext2_superblock->first_data_block, (unsigned)superblock->groups_count, db_count);
	#else
		(void)db_count;
	#endif

	if (ext2_superblock->rev_level == EXT2_DYNAMIC_REV) {
		dprintf("EXT2: inode_size=%u feature_compat=0x%x\nEXT2: feature_incompat=0x%x feature_ro_compat=0x%x\n",
					(unsigned)ext2_superblock->inode_size, (unsigned)ext2_superblock->feature_compat,
					(unsigned)ext2_superblock->feature_incompat, (unsigned)ext2_superblock->feature_ro_compat);
		printf_bochs("EXT2: inode_size=%u feature_compat=0x%x\nEXT2: feature_incompat=0x%x feature_ro_compat=0x%x\n",
					(unsigned)ext2_superblock->inode_size, (unsigned)ext2_superblock->feature_compat,
					(unsigned)ext2_superblock->feature_incompat, (unsigned)ext2_superblock->feature_ro_compat);
	}

	return superblock;


on_error:
	/* (svn fell through and returned the superblock it had rejected) */
	free(ext2_superblock);
	free(superblock);
	return NULL;

}





/*
 * ext2_free_super
 *
 * Frees what ext2_read_super returned, with the group descriptors
 */
void ext2_free_super (struct superblock_t *sb) {

	if (sb == NULL)
		return;

	free(sb->real_sb);
	free(sb);
	free(ext2_group_desc);
	ext2_group_desc = NULL;

}





/*
 * ext2_get_group_desc
 *
 */
struct ext2_group_desc_t *ext2_get_group_desc (struct superblock_t *sb, u32 block_group) {

	u32 group_desc, desc;


	if (sb == NULL) {
		dprintf("ext2_get_group_desc: sb == NIL\n");
		return NULL;
	}
	else {
		if (sb->real_sb ==  NULL) {
			dprintf("ext2_get_group_desc: sb->real_sb == NIL\n");
			return NULL;
		}
	}

	if (block_group >= sb->groups_count) {
		dprintf("ext2_get_group_desc: trying to get group desc #%u\n", (unsigned)block_group);
		return NULL;
	}

	/* (which block of descriptors, and where in it: for loading them) */
	group_desc = block_group / sb->desc_per_block;
	desc       = block_group % sb->desc_per_block;

	#ifdef DEBUG_EXT2_GET_GROUP_DESC
		printf_bochs("ext2_get_group_desc: group_desc=%u  desc=%u\n", (unsigned)group_desc, (unsigned)desc);
	#else
		(void)group_desc;
		(void)desc;
	#endif

	if (!ext2_group_desc[block_group].block_bitmap) {
		#ifdef DEBUG_EXT2_GET_GROUP_DESC
			printf_bochs("ext2_get_group_desc: Group descriptor not loaded\n");
		#endif
		/*
		 * Each block group can be found at the block address ((group_number - 1)* blocks_per_group)
		 */
		return NULL;
	}

	/* (the cache has one descriptor per group: svn indexed it by the descriptor block) */
	return &ext2_group_desc[block_group];

}
