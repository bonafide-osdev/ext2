//              ---- super.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2008 Scott Parlane, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"

#include "ext2.h"

// Can we use it at all ?
static bool check_super(const ext2_super *s, const fs_disk *disk){
	if(s->magic != EXT2_MAGIC){
		return false;
	}
	if(s->rev_level > REV_DYNAMIC || (s->rev_level == REV_DYNAMIC && (s->feature_incompat & ~(INCOMPAT_FILETYPE | INCOMPAT_RECOVER)) != 0)){
		// (ext4 always has)
		printf("EXT2: it has something that we don't know (0x%x)\n", (unsigned)s->feature_incompat);
		return false;
	}
	const u32 inode_size = (s->rev_level == REV_OLD) ? OLD_INODE_SIZE : s->inode_size;
	if(s->log_block_size > 2 || (1024u << s->log_block_size) % disk->block_size != 0){
		printf("EXT2: can't use blocks of that size\n");
		return false;
	}
	const u32 block_size = 1024u << s->log_block_size;
	if(s->log_frag_size != s->log_block_size || s->first_data_block != (block_size == 1024 ? 1 : 0)
	   || s->blocks_per_group == 0 || s->blocks_per_group > block_size * 8 || s->inodes_per_group == 0
	   || s->inodes_per_group > block_size * 8 || inode_size < OLD_INODE_SIZE || inode_size > block_size
	   || (inode_size & (inode_size - 1)) != 0 || s->blocks_count <= s->first_data_block + 1){
		printf("EXT2: its superblock doesn't make sense\n");
		return false;
	}
	if((u64)s->blocks_count * block_size > disk->blocks * disk->block_size){
		printf("EXT2: it doesn't fit on the disk\n");
		return false;
	}
	const u32 groups = (s->blocks_count - s->first_data_block - 1) / s->blocks_per_group + 1;
	if((u64)groups * s->inodes_per_group != s->inodes_count){
		printf("EXT2: it has the wrong number of inodes\n");
		return false;
	}
	return true;
}

bool ext2_is_ours(const fs_disk *disk, const void *data, char label[16]){
	const ext2_super *s = data;
	if(!check_super(s, disk)){
		return false;
	}
	if(s->rev_level != REV_OLD){
		memcpy(label, s->volume_name, 15);
	}
	return true;
}

static bool read_super(ext2_disk *e){
	static u64 first[BLOCK_MAX / sizeof(u64)]; // (the disk's blocks can be bigger than it)
	fs_disk *disk = e->disk;
	const u32 size = disk->block_size, count = (size < SUPER_AT) ? SUPER_AT / size : 1;
	if(size > BLOCK_MAX || !fs_disk_read(disk, SUPER_AT / size, count, first)){
		return false;
	}
	memcpy(&e->super, (const char *)first + SUPER_AT % size, sizeof(e->super));
	return true;
}

static bool write_super(ext2_disk *e){
	static u64 first[BLOCK_MAX / sizeof(u64)];
	fs_disk *disk = e->disk;
	const u32 size = disk->block_size, count = (size < SUPER_AT) ? SUPER_AT / size : 1;
	if(!fs_disk_read(disk, SUPER_AT / size, count, first)){
		return false;
	}
	memcpy((char *)first + SUPER_AT % size, &e->super, sizeof(e->super));
	return fs_disk_write(disk, SUPER_AT / size, count, first);
}

u32 ext2_group_blocks(const ext2_disk *e){
	return (e->group_count * sizeof(ext2_group) + e->block_size - 1) / e->block_size;
}

// Get the superblock and the groups again, as they could have been in the journal
static bool read_again(ext2_disk *e){
	const ext2_super old = e->super;
	const ext2_super *s = &e->super;
	return read_super(e) && check_super(s, e->disk) && s->log_block_size == old.log_block_size && s->blocks_count == old.blocks_count
		&& s->inodes_count == old.inodes_count && s->inodes_per_group == old.inodes_per_group && s->blocks_per_group == old.blocks_per_group
		&& s->rev_level == old.rev_level && s->inode_size == old.inode_size
		&& ext2_read_blocks(e, s->first_data_block + 1, ext2_group_blocks(e), e->groups);
}

// It has a journal that has to be used first
static bool recover(ext2_disk *e){
	if(!e->disk->writable){
		printf("EXT2: it wasn't finished with properly, and we can't write to it to put that right\n");
		return false;
	}
	if(!ext2_replay(e) || !read_again(e)){
		return false;
	}
	e->super.feature_incompat &= ~INCOMPAT_RECOVER;
	return write_super(e) && fs_disk_sync(e->disk);
}

static bool check_groups(const ext2_disk *e){
	const u32 table = ((u64)e->super.inodes_per_group * e->inode_size + e->block_size - 1) / e->block_size;
	for(u32 i = 0; i < e->group_count; i++){
		const ext2_group *g = &e->groups[i];
		if(!ext2_is_block(e, g->block_bitmap) || !ext2_is_block(e, g->inode_bitmap) || !ext2_is_block(e, g->inode_table)
		   || table > e->super.blocks_count - g->inode_table){
			return false;
		}
	}
	return true;
}

static void stop(ext2_disk *e){
	if(e->cache != NULL){
		free(e->cache[0].data);
	}
	free(e->cache);
	free(e->journal);
	free(e->groups);
	free(e->groups_changed);
	free(e);
}

bool ext2_start(fs_disk *disk){
	ext2_disk *e = calloc(1, sizeof(*e));
	if(e == NULL){
		return false;
	}
	e->disk = disk;
	if(!read_super(e) || !check_super(&e->super, disk)){
		free(e);
		return false;
	}
	const ext2_super *s = &e->super;
	e->block_size = 1024u << s->log_block_size;
	e->inode_size = (s->rev_level == REV_OLD) ? OLD_INODE_SIZE : s->inode_size;
	e->group_count = s->inodes_count / s->inodes_per_group;
	e->groups = malloc((size_t)ext2_group_blocks(e) * e->block_size);
	e->groups_changed = calloc(ext2_group_blocks(e), sizeof(bool));
	if(e->groups == NULL || e->groups_changed == NULL || !ext2_make_cache(e, CACHED)
	   || !ext2_read_blocks(e, s->first_data_block + 1, ext2_group_blocks(e), e->groups)){
		stop(e);
		return false;
	}
	if(!check_groups(e)){
		printf("EXT2: its groups don't make sense\n");
		stop(e);
		return false;
	}
	if(s->rev_level != REV_OLD && (s->feature_incompat & INCOMPAT_RECOVER) && (!recover(e) || !check_groups(e))){
		printf("EXT2: so it can't be used until e2fsck has fixed it\n");
		stop(e);
		return false;
	}
	const char *why = NULL;
	if(!(s->state & STATE_VALID) || (s->state & STATE_ERRORS)){
		why = "it wasn't finished with properly, so it needs e2fsck";
	}else if(s->rev_level != REV_OLD && (s->feature_ro_compat & ~(RO_SPARSE_SUPER | RO_LARGE_FILE)) != 0){
		why = "it has something that we don't know";
	}
	if(why != NULL && disk->writable){
		printf("EXT2: it's read-only, as %s\n", why);
		disk->writable = false;
	}
	disk->fs = e;
	const bool has_journal = s->rev_level != REV_OLD && (s->feature_compat & COMPAT_JOURNAL);
	if(disk->writable && has_journal && !ext2_open_journal(e)){
		printf("EXT2: so it's used without its journal\n");
	}
	if(disk->writable && has_journal && s->last_orphan != 0){
		ext2_finish_orphans(e); // (it's read-only if that doesn't work)
	}
	printf("EXT2: found '%.16s', with %u blocks of %u bytes in %u groups\n", (s->rev_level == REV_OLD) ? "" : s->volume_name,
		(unsigned)s->blocks_count, (unsigned)e->block_size, (unsigned)e->group_count);
	return true;
}

// Until we say otherwise, the disk needs to be checked if the computer stops
bool ext2_mark(ext2_disk *e){
	e->changing = true;
	if(e->marked){
		return true;
	}
	e->marked = true;
	if(e->journal != NULL){
		e->super.feature_incompat |= INCOMPAT_RECOVER;
		return write_super(e) && fs_disk_sync(e->disk) && ext2_begin_journal(e);
	}
	e->super.state &= ~STATE_VALID;
	return write_super(e) && fs_disk_sync(e->disk);
}

void ext2_damaged(ext2_disk *e, const char *what){
	if(!e->failed){
		printf("EXT2: %s, so the disk is damaged. It's read-only until e2fsck has fixed it\n", what);
	}
	// (what's waiting to be written is from before that, unless it's part of a change)
	if(e->disk->writable && !e->failed && !e->changing){
		if(e->journal != NULL){
			ext2_commit(e); // (this doesn't come back here to do it again, as it's a change too)
		}else{
			ext2_flush(e);
		}
	}
	e->failed = true;
	if(e->disk->writable && (e->journal == NULL || read_super(e))){ // (what we have could be part of what won't be written)
		// (so others know too)
		e->super.state = (e->super.state & ~STATE_VALID) | STATE_ERRORS;
		write_super(e);
	}
	e->disk->writable = false;
}

void ext2_count_free(ext2_disk *e){
	ext2_super *s = &e->super;
	s->free_blocks_count = s->free_inodes_count = 0;
	for(u32 i = 0; i < e->group_count; i++){
		s->free_blocks_count += e->groups[i].free_blocks_count;
		s->free_inodes_count += e->groups[i].free_inodes_count;
	}
	s->wtime = time(NULL);
}

bool ext2_tidy(fs_disk *disk){
	ext2_disk *e = disk->fs;
	if(!e->marked){
		return !e->failed;
	}
	if(e->failed || !disk->writable || !ext2_flush(e)){
		return false;
	}
	if(e->journal != NULL){
		if(!ext2_commit(e) || !ext2_end_journal(e)){
			return false;
		}
		e->super.feature_incompat &= ~INCOMPAT_RECOVER;
		e->marked = false;
		return write_super(e);
	}
	const ext2_super *s = &e->super;
	ext2_count_free(e);
	for(u32 i = 0; i < ext2_group_blocks(e); i++){
		if(e->groups_changed[i]){
			if(!ext2_write_blocks(e, s->first_data_block + 1 + i, 1, (const u8 *)e->groups + (size_t)i * e->block_size)){
				return false;
			}
			e->groups_changed[i] = false;
		}
	}
	// (all of that has to be there before it says so)
	if(!fs_disk_sync(disk)){
		return false;
	}
	e->super.state |= STATE_VALID;
	e->marked = false;
	return write_super(e);
}
