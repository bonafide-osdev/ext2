//              ---- cache.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// The blocks that aren't part of a file, as they're often used again: bitmaps, inodes, directories,
// and those that have the numbers of others

#include "stdlib.h"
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

bool ext2_make_cache(ext2_disk *e, u32 count){
	cached_block *cache = calloc(count, sizeof(*cache));
	u8 *data = malloc((size_t)count * e->block_size);
	if(cache == NULL || data == NULL){
		free(cache);
		free(data);
		return false;
	}
	for(u32 i = 0; i < count; i++){
		cache[i].data = data + (size_t)i * e->block_size;
	}
	if(e->cache != NULL){
		free(e->cache[0].data);
		free(e->cache);
	}
	e->cache = cache;
	e->cached = count;
	return true;
}

bool ext2_flush(ext2_disk *e){
	if(e->journal != NULL){
		return true;
	}
	for(write_order order = WRITE_NEW; order <= WRITE_INODES; order++){
		for(cached_block *c = e->cache; c < e->cache + e->cached; c++){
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
	cached_block *old = NULL;
	*here = false;
	for(cached_block *c = e->cache; c < e->cache + e->cached; c++){
		if(c->block == block){
			c->last_use = ++e->uses;
			*here = true;
			return c;
		}
		if(e->journal != NULL && c->changed){
			continue; // (it can't be written yet)
		}
		if(old == NULL || (old->block != 0 && (c->block == 0 || c->last_use < old->last_use))){
			old = c;
		}
	}
	if(old == NULL || (old->block != 0 && old->changed && !ext2_flush(e))){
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
	for(cached_block *c = e->cache; c < e->cache + e->cached; c++){
		if(block == 0 || c->block == block){
			c->block = 0;
			c->changed = false;
		}
	}
}
