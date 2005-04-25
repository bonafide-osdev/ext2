#ifndef EXT2_H
#define EXT2_H

#include "types.h"
#include "vfs/vfs.h"


/* Debug symbols */
#define DEBUG_EXT2_IPC
#define DEBUG_EXT2_READ_SUPER
#define DEBUG_EXT2_GET_GROUP_DESC




/* File system states */
#define EXT2_VALID_FS	1	/* Unmounted cleanly */
#define EXT2_ERROR_FS	2	/* Errors detected */



/*
 * Revision levels
 */
#define EXT2_GOOD_OLD_REV			0	/* The good old (original) format */
#define EXT2_DYNAMIC_REV			1	/* V2 format w/ dynamic inode sizes */

#define EXT2_CURRENT_REV			EXT2_GOOD_OLD_REV
#define EXT2_MAX_SUPP_REV			EXT2_DYNAMIC_REV

#define EXT2_GOOD_OLD_INODE_SIZE	128


/* Special inode numbers */
#define EXT2_BAD_INO					1	/* Bad blocks inode */
#define EXT2_ROOT_INO				2	/* Root inode */
#define EXT2_ACL_IDX_INO			3	/* ACL inode */
#define EXT2_ACL_DATA_INO			4	/* ACL inode */
#define EXT2_BOOT_LOADER_INO		5	/* Boot loader inode */
#define EXT2_UNDEL_DIR_INO			6	/* Undelete directory inode */


/* First non-reserved inode for old ext2 filesystems */
#define EXT2_GOOD_OLD_FIRST_INO	11


/* The second extended file system magic number */
#define EXT2_SUPER_MAGIC			0xEF53


/* Ext2 directory file types.  Only the low 3 bits are used.  The
 * other bits are reserved for now. */
#define EXT2_FT_UNKNOWN		0
#define EXT2_FT_REG_FILE	1
#define EXT2_FT_DIR			2
#define EXT2_FT_CHRDEV		3
#define EXT2_FT_BLKDEV		4
#define EXT2_FT_FIFO			5
#define EXT2_FT_SOCK			6
#define EXT2_FT_SYMLINK		7
#define EXT2_FT_MAX			8


/*
 * Constants relative to the data blocks
 */
#define EXT2_NDIR_BLOCKS	12
#define EXT2_IND_BLOCK		EXT2_NDIR_BLOCKS
#define EXT2_DIND_BLOCK		(EXT2_IND_BLOCK + 1)
#define EXT2_TIND_BLOCK		(EXT2_DIND_BLOCK + 1)
#define EXT2_N_BLOCKS		(EXT2_TIND_BLOCK + 1)


#define EXT2_LINK_MAX		32000






struct ext2_superblock_t {		/* 1024 bytes */
	u32 inodes_count;						/* Inodes count */
	u32 blocks_count;						/* Blocks count */
	u32 r_blocks_count;					/* Reserved blocks count */
	u32 free_blocks_count;				/* Free blocks count */
	u32 free_inodes_count;				/* Free inodes count */
	u32 first_data_block;				/* First Data Block */
	u32 log_block_size;					/* Block size */
	u32 log_frag_size;					/* Fragment size */
	u32 blocks_per_group;				/* # Blocks per group */
	u32 frags_per_group;					/* # Fragments per group */
	u32 inodes_per_group;				/* # Inodes per group */
	u32 mtime;								/* Mount time */
	u32 wtime;								/* Write time */
	u16 mnt_count;							/* Mount count */
	u16 max_mnt_count;					/* Maximal mount count */
	u16 magic;								/* Magic signature */
	u16 state;								/* File system state */
	u16 errors;								/* Behaviour when detecting errors */
	u16 minor_rev_level;					/* minor revision level */
	u32 lastcheck;							/* time of last check */
	u32 checkinterval;					/* max. time between checks */
	u32 creator_os;						/* OS */
	u32 rev_level;							/* Revision level */
	u16 def_resuid;						/* Default uid for reserved blocks */
	u16 def_resgid;						/* Default gid for reserved blocks */
	/*
	 * These fields are for EXT2_DYNAMIC_REV superblocks only.
	 *
	 * Note: the difference between the compatible feature set and
	 * the incompatible feature set is that if there is a bit set
	 * in the incompatible feature set that the kernel doesn't
	 * know about, it should refuse to mount the filesystem.
	 * 
	 * e2fsck's requirements are more strict; if it doesn't know
	 * about a feature in either the compatible or incompatible
	 * feature set, it must abort and not try to meddle with
	 * things it doesn't understand...
	 */
	u32 first_inode;						/* First non-reserved inode */
	u16 inode_size;						/* size of inode structure */
	u16 block_group_nr;					/* block group # of this superblock */
	u32 feature_compat;					/* compatible feature set */
	u32 feature_incompat;				/* incompatible feature set */
	u32 feature_ro_compat;				/* readonly-compatible feature set */
	u8  uuid[16];							/* 128-bit uuid for volume */
	u8  volume_name[16];					/* volume name */
	u8  last_mounted[64];				/* directory where last mounted */
	u32 algorithm_usage_bitmap;		/* For compression */
	u32 reserved[205];
};





struct superblock_t {
	struct ext2_superblock_t	*real_sb;
	u32								inodes_per_block;
	u32								groups_count;
	u32								desc_per_block;
	struct superblock_t			*next;
	struct superblock_t			*prev;
};






struct ext2_inode_t {		/* 128 bytes */
	u16 mode;
	u16 uid;
	u32 size;					/* Size in bytes */
	u32 atime;					/* Access time */
	u32 ctime;					/* Creation time */
	u32 mtime;					/* Modification time */
	u32 dtime;					/* Deletion time */
	u16 gid;
	u16 links_count;
	u32 blocks;					/* Blocks (512 bytes) count */
	u32 flags;
	u32 reserved1;
	u32 block[15];				/* Pointers to blocks */
	u32 version;
	u32 file_acl;
	u32 dir_acl;
	u32 faddr;					/* Fragment address */
	u8  frag;					/* Fragment number */
	u8  fsize;					/* Fragment size */
	u16 pad1;
	u32 reserved2[2];
};





struct ext2_group_desc_t {		/* 32 bytes */
	u32 block_bitmap;
	u32 inode_bitmap;
	u32 inode_table;
	u16 free_blocks_count;
	u16 free_inodes_count;
	u16 used_dirs_count;
	u16 pad;
	u32 reserved[3];
};





struct ext2_dir_entry_t {
	u32 inode;
	u16 rec_len;
	u8  name_len;
	u8  file_type;
	u8  name[255];
};






struct superblock_t *ext2_read_super (device_details_t *request);
void ext2_free_super (struct superblock_t *sb);
struct ext2_group_desc_t *ext2_get_group_desc (struct superblock_t *sb, u32 block_group);

bool disk_read(char *buffer, thread_num device_handler, u32 did, unsigned long long sector, u32 numsects);

_Static_assert(sizeof(struct ext2_superblock_t) == 1024, "the superblock is 1024 bytes");
_Static_assert(sizeof(struct ext2_inode_t) == 128, "an inode is 128 bytes");
_Static_assert(sizeof(struct ext2_group_desc_t) == 32, "a group descriptor is 32 bytes");

#endif
