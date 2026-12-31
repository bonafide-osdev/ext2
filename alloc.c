//              ---- alloc.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Which blocks and inodes are used. Each group has a bitmap of its own for both of them

#include "string.h"

#include "ext2.h"

bool ext2_is_block(const ext2_disk *e, u32 block){
	return block > e->super.first_data_block && block < e->super.blocks_count;
}

static void group_changed(ext2_disk *e, u32 group){
	e->groups_changed[group * sizeof(ext2_group) / e->block_size] = true;
}

static u32 blocks_in(const ext2_disk *e, u32 group){
	const u32 left = e->super.blocks_count - e->super.first_data_block - group * e->super.blocks_per_group;
	return (left < e->super.blocks_per_group) ? left : e->super.blocks_per_group;
}

static bool has_free(const ext2_disk *e, u32 blocks){
	u32 count = 0;
	for(u32 i = 0; i < e->group_count && count < blocks; i++){
		count += e->groups[i].free_blocks_count;
	}
	return count >= blocks;
}

bool ext2_has_room(ext2_disk *e, u32 blocks){
	if(has_free(e, blocks)){
		return true;
	}
	return e->journal != NULL && e->journal->freed_count > 0 && ext2_commit(e) && has_free(e, blocks);
}

// Set the first bit that isn't, from start (and then before it). Returns which, or NOTHING
static u32 take_bit(ext2_disk *e, u32 bitmap, u32 count, u32 start){
	u8 *bits = ext2_get(e, bitmap);
	if(bits == NULL){
		return NOTHING;
	}
	start = (start < count) ? start : 0;
	for(u32 i = 0; i < count; i++){
		const u32 bit = (start + i < count) ? start + i : start + i - count;
		if(bits[bit / 8] == 0xFF && bit % 8 == 0 && i + 8 <= count && bit + 8 <= count){
			i += 7; // (all of those are)
			continue;
		}
		if(!(bits[bit / 8] & (1 << (bit % 8)))){
			bits[bit / 8] |= 1 << (bit % 8);
			ext2_changed(e, bits);
			return bit;
		}
	}
	return NOTHING;
}

static bool clear_bit(ext2_disk *e, u32 bitmap, u32 bit){
	u8 *bits = ext2_get(e, bitmap);
	if(bits == NULL){
		return false;
	}
	if(!(bits[bit / 8] & (1 << (bit % 8)))){
		ext2_damaged(e, "something is used that was free");
		return false;
	}
	bits[bit / 8] &= ~(1 << (bit % 8));
	ext2_changed(e, bits);
	return true;
}

u32 ext2_new_block(ext2_disk *e, u32 near){
	const u32 at = ext2_is_block(e, near) ? near - e->super.first_data_block : 0;
	const u32 first = at / e->super.blocks_per_group;
	for(u32 i = 0; i < e->group_count; i++){
		const u32 group = (first + i) % e->group_count;
		ext2_group *g = &e->groups[group];
		if(g->free_blocks_count == 0){
			continue;
		}
		const u32 bit = take_bit(e, g->block_bitmap, blocks_in(e, group), (i == 0) ? at % e->super.blocks_per_group : 0);
		if(bit == NOTHING){
			ext2_damaged(e, "a group doesn't have the free blocks that it says");
			return 0;
		}
		g->free_blocks_count--;
		group_changed(e, group);
		const u32 block = e->super.first_data_block + group * e->super.blocks_per_group + bit;
		if(!ext2_is_block(e, block)){
			ext2_damaged(e, "the superblock is free");
			return 0;
		}
		return block;
	}
	return 0;
}

static void free_now(ext2_disk *e, u32 block){
	const u32 at = block - e->super.first_data_block, group = at / e->super.blocks_per_group;
	if(clear_bit(e, e->groups[group].block_bitmap, at % e->super.blocks_per_group)){
		e->groups[group].free_blocks_count++;
		group_changed(e, group);
	}
}

// If the computer stops before the journal has this, whatever has that block now still needs what's in it. So it has to look like
// it's used until then
static void free_later(ext2_disk *e, u32 block){
	ext2_journal *j = e->journal;
	const u32 group = (block - e->super.first_data_block) / e->super.blocks_per_group;
	freed_blocks *last = &j->freed[(j->freed_count > 0) ? j->freed_count - 1 : 0];
	j->freed_groups += !j->in_group[group];
	j->in_group[group] = true;
	if(j->freed_count > 0 && last->first + last->count == block){
		last->count++;
	}else if(j->freed_count > 0 && last->first == block + 1){
		last->first--;
		last->count++;
	}else if(j->freed_count < FREED_MAX){
		j->freed[j->freed_count++] = (freed_blocks){ block, 1 };
	}else{
		ext2_damaged(e, "too many blocks were freed at once"); // (ext2_is_full makes sure that it doesn't happen)
	}
}

void ext2_free_waiting(ext2_disk *e){
	ext2_journal *j = e->journal;
	for(u32 i = 0; i < j->freed_count; i++){
		for(u32 n = 0; n < j->freed[i].count && !e->failed; n++){
			free_now(e, j->freed[i].first + n);
		}
	}
	j->freed_count = j->freed_groups = 0;
	memset(j->in_group, 0, e->group_count * sizeof(bool));
}

void ext2_free_block(ext2_disk *e, u32 block){
	if(!ext2_is_block(e, block)){
		ext2_damaged(e, "it uses a block that isn't there");
		return;
	}
	ext2_forget(e, block);
	if(e->journal != NULL){
		free_later(e, block);
	}else{
		free_now(e, block);
	}
}

u32 ext2_new_inode(ext2_disk *e, u32 parent, bool directory){
	const u32 per_group = e->super.inodes_per_group;
	u32 group = (parent - 1) / per_group;
	// Files are near the directory that they're in, but directories go where there's the most room
	for(u32 i = 0; directory && i < e->group_count; i++){
		const ext2_group *g = &e->groups[i], *best = &e->groups[group];
		if(g->free_inodes_count > 0 && (best->free_inodes_count == 0 || g->free_blocks_count > best->free_blocks_count)){
			group = i;
		}
	}
	for(u32 i = 0; i < e->group_count; i++, group = (group + 1) % e->group_count){
		ext2_group *g = &e->groups[group];
		if(g->free_inodes_count == 0){
			continue;
		}
		const u32 bit = take_bit(e, g->inode_bitmap, per_group, 0);
		const u32 number = group * per_group + bit + 1;
		if(bit == NOTHING || number < ((e->super.rev_level == REV_OLD) ? OLD_FIRST_INODE : e->super.first_inode)){
			ext2_damaged(e, "a group doesn't have the free inodes that it says");
			return 0;
		}
		g->free_inodes_count--;
		g->used_dirs_count += directory;
		group_changed(e, group);
		return number;
	}
	return 0;
}

void ext2_free_inode(ext2_disk *e, u32 number, bool directory){
	const u32 group = (number - 1) / e->super.inodes_per_group;
	if(clear_bit(e, e->groups[group].inode_bitmap, (number - 1) % e->super.inodes_per_group)){
		e->groups[group].free_inodes_count++;
		e->groups[group].used_dirs_count -= directory;
		group_changed(e, group);
	}
}
