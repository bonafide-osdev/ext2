//              ---- cache.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2008 ScottNZ LTD, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

// The blocks that aren't part of a file, as they're often used again: bitmaps, inodes, directories,
// and those that have the numbers of others

#include "string.h"

#include "ext2.h"

bool ext2_read_blocks(ext2_disk *e, u32 block, u32 count, void *to){
	const u32 each = e->block_size / e->disk->block_size;
	return fs_disk_read(e->disk, (u64)block * each, count * each, to);
}

bool ext2_write_blocks(ext2_disk *e, u32 block, u32 count, const void *from){
	static const u8 zeros[BLOCK_MAX];
	const u32 each = e->block_size / e->disk->block_size;
	if(from != NULL){
		return fs_disk_write(e->disk, (u64)block * each, count * each, from);
	}
	for(u32 i = 0; i < count; i++){
		if(!fs_disk_write(e->disk, (u64)(block + i) * each, each, zeros)){
			return false;
		}
	}
	return true;
}

bool ext2_flush(ext2_disk *e){
	for(write_order order = WRITE_NEW; order <= WRITE_INODES; order++){
		for(cached_block *c = e->cache; c < e->cache + CACHED; c++){
			if(c->block == 0 || !c->changed || c->order != order){
				continue;
			}
			if(!ext2_write_blocks(e, c->block, 1, c->data)){
				return false;
			}
			c->changed = false;
		}
	}
	return true;
}

// Get somewhere for a block. It's the one that hasn't been used for the longest
static cached_block *get(ext2_disk *e, u32 block, bool *here){
	cached_block *old = &e->cache[0];
	*here = false;
	for(cached_block *c = e->cache; c < e->cache + CACHED; c++){
		if(c->block == block){
			c->last_use = ++e->uses;
			*here = true;
			return c;
		}
		const u32 use = (c->block == 0) ? 0 : c->last_use;
		if(use < ((old->block == 0) ? 0 : old->last_use)){
			old = c;
		}
	}
	if(old->block != 0 && old->changed && !ext2_flush(e)){
		return NULL;
	}
	old->block = 0;
	old->changed = false;
	old->last_use = ++e->uses;
	return old;
}

u8 *ext2_get(ext2_disk *e, u32 block){
	bool here;
	if(block <= e->super.first_data_block || block >= e->super.blocks_count){
		ext2_damaged(e, "it uses a block that isn't there");
		return NULL;
	}
	cached_block *c = get(e, block, &here);
	if(c == NULL || (!here && !ext2_read_blocks(e, block, 1, c->data))){
		return NULL;
	}
	if(!here){
		c->block = block;
		c->order = WRITE_OTHERS;
	}
	return c->data;
}

u8 *ext2_get_new(ext2_disk *e, u32 block){
	bool here;
	cached_block *c = get(e, block, &here);
	if(c == NULL){
		return NULL;
	}
	memset(c->data, 0, e->block_size);
	c->block = block;
	c->changed = true;
	c->order = WRITE_NEW;
	return c->data;
}

static cached_block *find(ext2_disk *e, const u8 *data){
	cached_block *c = e->cache;
	while(c->data != data){
		c++;
	}
	return c;
}

void ext2_changed(ext2_disk *e, const u8 *data){
	cached_block *c = find(e, data);
	if(!c->changed){ // (or it could still be a new one)
		c->order = WRITE_OTHERS;
	}
	c->changed = true;
}

void ext2_changed_inodes(ext2_disk *e, const u8 *data){
	cached_block *c = find(e, data);
	c->order = WRITE_INODES;
	c->changed = true;
}

void ext2_forget(ext2_disk *e, u32 block){
	for(cached_block *c = e->cache; c < e->cache + CACHED; c++){
		if(block == 0 || c->block == block){
			c->block = 0;
			c->changed = false;
		}
	}
}
