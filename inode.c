//              ---- inode.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Inodes (everything about a file, other than its name), and which blocks are part of them

#include "string.h"
#include "time.h"

#include "ext2.h"

// Find the block that an inode's in, and where. NULL: we can't
u8 *ext2_raw_inode(ext2_disk *e, u32 number, u8 **block){
	if(number == 0 || number > e->super.inodes_count){
		ext2_damaged(e, "it uses an inode that isn't there");
		return NULL;
	}
	const u32 group = (number - 1) / e->super.inodes_per_group;
	const u32 at = (number - 1) % e->super.inodes_per_group * e->inode_size;
	*block = ext2_get(e, e->groups[group].inode_table + at / e->block_size);
	return (*block != NULL) ? *block + at % e->block_size : NULL;
}

bool ext2_read_inode(ext2_disk *e, u32 number, ext2_file *file){
	u8 *block;
	const u8 *from = ext2_raw_inode(e, number, &block);
	if(from == NULL){
		return false;
	}
	file->number = number;
	memcpy(&file->i, from, sizeof(file->i));
	if(file->i.links_count == 0 || file->i.mode == 0){
		ext2_damaged(e, "something that's been deleted is in a directory");
		return false;
	}
	return true;
}

bool ext2_write_inode(ext2_disk *e, const ext2_file *file, bool is_new){
	u8 *block, *to = ext2_raw_inode(e, file->number, &block);
	if(to == NULL){
		return false;
	}
	if(is_new){
		memset(to, 0, e->inode_size); // (it can be bigger than what we know)
	}
	memcpy(to, &file->i, sizeof(file->i));
	ext2_changed_inodes(e, block);
	return true;
}

bool ext2_is_dir(const ext2_file *file){
	return (file->i.mode & MODE_TYPE) == MODE_DIR && !(file->i.flags & FLAG_EXTENTS);
}

bool ext2_is_file(const ext2_file *file){
	return (file->i.mode & MODE_TYPE) == MODE_FILE && !(file->i.flags & FLAG_EXTENTS);
}

bool ext2_is_link(const ext2_file *file){
	return (file->i.mode & MODE_TYPE) == MODE_LINK;
}

// A short one is where the numbers of blocks would be, and has no blocks (but its attributes could)
static bool is_short(const ext2_disk *e, const ext2_file *file){
	return file->i.blocks <= ((file->i.file_acl != 0) ? e->block_size / 512 : 0);
}

vfs_file_status ext2_link(ext2_disk *e, const ext2_file *file, size_t end){
	static u8 data[BLOCK_MAX];
	const u32 size = file->i.size;
	const char *to = (const char *)file->i.block;
	if(!is_short(e, file)){
		const u32 block = (file->i.flags & FLAG_EXTENTS) ? NOTHING : ext2_find_block(e, file, 0);
		if(block == NOTHING || block == 0 || size > e->block_size || !ext2_read_blocks(e, block, 1, data)){
			return vfs_file_error;
		}
		to = (const char *)data;
	}else if(size > sizeof(file->i.block)){
		return vfs_file_error;
	}
	return fs_link(end, to, size);
}

bool ext2_set_link(ext2_disk *e, ext2_file *file, const char *to, size_t length){
	ext2_set_size(e, file, length);
	if(length < sizeof(file->i.block)){
		memcpy(file->i.block, to, length);
		return true;
	}
	static u8 data[BLOCK_MAX];
	bool made;
	memset(data, 0, sizeof(data));
	memcpy(data, to, length);
	const u32 block = ext2_make_block(e, file, 0, &made);
	return block != NOTHING && ext2_write_blocks(e, block, 1, data);
}

u64 ext2_size(const ext2_file *file){
	return file->i.size | (ext2_is_file(file) ? (u64)file->i.size_high << 32 : 0);
}

void ext2_set_size(ext2_disk *e, ext2_file *file, u64 size){
	file->i.size = size;
	if(ext2_is_file(file)){
		file->i.size_high = size >> 32;
		if(size > 0x7FFFFFFF){
			e->super.feature_ro_compat |= RO_LARGE_FILE; // (it's written with the superblock)
		}
	}
}

u64 ext2_max_size(const ext2_disk *e){
	if(e->super.rev_level == REV_OLD){
		return 0x7FFFFFFF;
	}
	const u64 each = e->block_size / sizeof(u32);
	const u64 blocks = DIRECT_BLOCKS + each + each * each + each * each * each;
	// (its count is of 512 bytes, and has the blocks with numbers in too)
	const u64 most = 0xFFFFFFFFull / (e->block_size / 512) - blocks / each - each - 2;
	return ((blocks < most) ? blocks : most) * e->block_size;
}

// Which numbers to follow to get to a block. Returns how many there are after the inode's own, or -1
static int find_path(const ext2_disk *e, u32 index, u32 path[LEVELS + 1]){
	const u32 each = e->block_size / sizeof(u32);
	if(index < DIRECT_BLOCKS){
		path[0] = index;
		return 0;
	}
	u64 left = index - DIRECT_BLOCKS, size = each;
	for(int level = 1; level <= LEVELS; level++, size *= each){
		if(left < size){
			path[0] = DIRECT_BLOCKS + level - 1;
			for(int i = level; i > 0; i--){
				path[i] = left % each;
				left /= each;
			}
			return level;
		}
		left -= size;
	}
	return -1;
}

u32 ext2_find_block(ext2_disk *e, const ext2_file *file, u32 index){
	u32 path[LEVELS + 1];
	const int levels = find_path(e, index, path);
	if(levels < 0){
		return 0;
	}
	u32 block = file->i.block[path[0]];
	for(int i = 1; i <= levels && block != 0; i++){
		const u32 *numbers = (const u32 *)ext2_get(e, block);
		if(numbers == NULL){
			return NOTHING;
		}
		block = numbers[path[i]];
	}
	if(block != 0 && !ext2_is_block(e, block)){
		ext2_damaged(e, "it uses a block that isn't there");
		return NOTHING;
	}
	return block;
}

static u32 add_block(ext2_disk *e, ext2_file *file, u32 near){
	const u32 block = ext2_new_block(e, near);
	if(block == 0){
		return NOTHING;
	}
	file->i.blocks += e->block_size / 512;
	return block;
}

u32 ext2_make_block(ext2_disk *e, ext2_file *file, u32 index, bool *made){
	u32 path[LEVELS + 1];
	const int levels = find_path(e, index, path);
	*made = false;
	if(levels < 0){
		return NOTHING;
	}
	// (after the one that's before it, or at least in the same group as the inode)
	u32 near = (index > 0) ? ext2_find_block(e, file, index - 1) : 0;
	if(near == NOTHING){
		return NOTHING;
	}
	near = (near != 0) ? near + 1 : e->super.first_data_block + 1
		+ (file->number - 1) / e->super.inodes_per_group * e->super.blocks_per_group;
	u32 in = 0; // the block that the number's in (0: the inode)
	u32 block = file->i.block[path[0]];
	for(int i = 0; ; i++){
		if(block == 0){
			block = add_block(e, file, near);
			if(block == NOTHING || (i < levels && ext2_get_new(e, block) == NULL)){
				return NOTHING;
			}
			near = block + 1;
			if(in == 0){
				file->i.block[path[0]] = block;
			}else{
				u8 *numbers = ext2_get(e, in);
				if(numbers == NULL){
					return NOTHING;
				}
				((u32 *)numbers)[path[i]] = block;
				ext2_changed(e, numbers);
			}
			*made = (i == levels);
		}
		if(i == levels){
			break;
		}
		const u32 *numbers = (const u32 *)ext2_get(e, block);
		if(numbers == NULL){
			return NOTHING;
		}
		in = block;
		block = numbers[path[i + 1]];
	}
	if(!ext2_is_block(e, block)){
		ext2_damaged(e, "it uses a block that isn't there");
		return NOTHING;
	}
	return block;
}

// Free a block, and if it has the numbers of others, those too
static void free_tree(ext2_disk *e, u32 block, int levels){
	const u32 each = e->block_size / sizeof(u32);
	for(u32 i = 0; levels > 0 && i < each && !e->failed; i++){
		const u32 *numbers = (const u32 *)ext2_get(e, block); // (it might not be there after each one)
		if(numbers == NULL){
			return;
		}
		if(numbers[i] != 0){
			free_tree(e, numbers[i], levels - 1);
		}
	}
	if(!e->failed){
		ext2_free_block(e, block);
	}
}

bool ext2_free_blocks(ext2_disk *e, ext2_file *file){
	u32 old[DIRECT_BLOCKS + LEVELS];
	memcpy(old, file->i.block, sizeof(old));
	const u32 attributes = (file->i.file_acl != 0) ? e->block_size / 512 : 0;
	const u32 mode = file->i.mode & MODE_TYPE;
	// (a short link has where it goes there instead, and devices have their numbers)
	const bool used = (mode == MODE_FILE || mode == MODE_DIR || (mode == MODE_LINK && !is_short(e, file)));
	if(used && e->journal != NULL){
		ext2_set_size(e, file, 0);
		return ext2_trim(e, file) && ext2_write_inode(e, file, false);
	}
	if(used){
		memset(file->i.block, 0, sizeof(file->i.block));
		file->i.blocks = attributes;
	}
	ext2_set_size(e, file, 0);
	// (nothing else can have them until the disk says that this doesn't)
	if(!ext2_write_inode(e, file, false) || !ext2_flush(e)){
		return false;
	}
	for(u32 i = 0; used && i < DIRECT_BLOCKS + LEVELS && !e->failed; i++){
		if(old[i] != 0){
			free_tree(e, old[i], (i < DIRECT_BLOCKS) ? 0 : i - DIRECT_BLOCKS + 1);
		}
	}
	return !e->failed && e->disk->writable;
}

// Free what's in one of those that isn't in the first 'keep' blocks of the file. start is which of them it starts with. *number is 0
// if that's all of it. Returns how many were freed
static u32 trim_tree(ext2_disk *e, u32 *number, int levels, u64 start, u64 keep){
	const u32 each = e->block_size / sizeof(u32);
	u32 freed = 0;
	u64 part = 1; // (how much of the file each of its numbers is for)
	for(int i = 1; i < levels; i++){
		part *= each;
	}
	if(*number == 0 || start + ((levels > 0) ? part * each : 1) <= keep){
		return 0;
	}
	// (from the end, so that what's left makes sense if it has to stop)
	for(u32 i = each; levels > 0 && i-- > 0 && !e->failed; ){
		u8 *numbers = ext2_get(e, *number); // (it might not be there after each one)
		if(numbers == NULL){
			return freed;
		}
		const u32 was = ((u32 *)numbers)[i];
		if(was == 0){
			continue;
		}
		u32 now = was;
		freed += trim_tree(e, &now, levels - 1, start + i * part, keep);
		if(now != was){
			numbers = ext2_get(e, *number);
			if(numbers == NULL){
				return freed;
			}
			((u32 *)numbers)[i] = now;
			ext2_changed(e, numbers);
		}
		if(ext2_is_full(e)){
			return freed;
		}
	}
	if(start >= keep && !e->failed && !ext2_is_full(e)){
		ext2_free_block(e, *number);
		*number = 0;
		freed++;
	}
	return freed;
}

static void trim_all(ext2_disk *e, ext2_file *file, u64 keep){
	const u32 each = e->block_size / sizeof(u32);
	u64 start[DIRECT_BLOCKS + LEVELS], size = each;
	for(u32 i = 0; i < DIRECT_BLOCKS + LEVELS; i++){
		start[i] = (i <= DIRECT_BLOCKS) ? i : start[i - 1] + size;
		size *= (i > DIRECT_BLOCKS) ? each : 1;
	}
	for(u32 i = DIRECT_BLOCKS + LEVELS; i-- > 0 && !e->failed && !ext2_is_full(e); ){
		const int levels = (i < DIRECT_BLOCKS) ? 0 : i - DIRECT_BLOCKS + 1;
		file->i.blocks -= trim_tree(e, &file->i.block[i], levels, start[i], keep) * (e->block_size / 512);
	}
}

bool ext2_trim(ext2_disk *e, ext2_file *file){
	const u32 in_last = ext2_size(file) % e->block_size;
	const u64 keep = (ext2_size(file) + e->block_size - 1) / e->block_size;
	const u32 dtime = file->i.dtime;
	bool added = false;
	trim_all(e, file, keep);
	while(!e->failed && ext2_is_full(e)){
		// It's too much to do at once. So if the computer stops between these, the disk has to say that it isn't finished
		if(!added && e->super.last_orphan != file->number){
			file->i.dtime = e->super.last_orphan;
			e->super.last_orphan = file->number;
			added = true;
		}
		if(!ext2_write_inode(e, file, false) || !ext2_commit(e)){
			return false;
		}
		trim_all(e, file, keep);
	}
	if(added){
		e->super.last_orphan = file->i.dtime;
		file->i.dtime = dtime;
	}
	// (if it's made longer again, what's after the end has to be 0)
	const u32 last = (in_last != 0 && !e->failed) ? ext2_find_block(e, file, keep - 1) : 0;
	static u8 data[BLOCK_MAX];
	if(last != 0 && last != NOTHING){
		if(!ext2_read_blocks(e, last, 1, data)){
			return false;
		}
		memset(data + in_last, 0, e->block_size - in_last);
		if(!ext2_write_blocks(e, last, 1, data)){
			return false;
		}
	}
	return !e->failed && last != NOTHING;
}
