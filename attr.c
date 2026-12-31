//              ---- attr.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Files' other attributes. The only ones that we use say which other users can use a file (Linux's ACLs), but we keep the
// rest. They can be in a block, which files that have all the same ones can share, or after the inode, if there's
// room. (We only put them in a block, as Linux's ext2 only looks there)

#include "string.h"

#include "ext2.h"

typedef struct {
	u8 name_length;
	u8 kind; // what the start of its name is. (ATTR_ACL and ATTR_NEW_ACL are all of it)
	u16 value_at;
	u32 value_block; // (always 0)
	u32 value_size;
	u32 hash;
	char name[];
} attr_entry;

// Where some are: the entries are from first, and the values are at the end
typedef struct {
	u8 *base; // what value_at is from
	u32 first, size;
} attr_area;

static u32 entry_size(const attr_entry *a){
	return (sizeof(*a) + a->name_length + 3) & ~3u;
}

static u32 value_room(u32 size){
	return (size + 3) & ~3u;
}

// Get the entry that's at a place, and change that to where the next is. NULL: there are no more. (*bad: it doesn't make sense)
static attr_entry *next_entry(const attr_area *area, u32 *at, bool *bad){
	attr_entry *a = (attr_entry *)(area->base + *at);
	u32 end;
	*bad = true;
	if(*at + sizeof(u32) > area->size){
		return NULL;
	}
	memcpy(&end, a, sizeof(end));
	if(end == 0){
		*bad = false;
		return NULL;
	}
	if(*at + sizeof(*a) > area->size || *at + entry_size(a) + sizeof(u32) > area->size || a->value_block != 0
	   || a->value_size > area->size || a->value_at > area->size - a->value_size){
		return NULL;
	}
	*bad = false;
	*at += entry_size(a);
	return a;
}

// Where they are in the block (NULL: we can't read it)
static bool get_block(ext2_disk *e, u32 block, attr_area *area){
	*area = (attr_area){ .base = ext2_get(e, block), .first = sizeof(ext2_attr), .size = e->block_size };
	const ext2_attr *head = (const ext2_attr *)area->base;
	if(head == NULL){
		return false;
	}
	if(head->magic != ATTR_MAGIC || head->refcount == 0 || head->blocks != 1){
		ext2_damaged(e, "a file's attributes don't make sense");
		return false;
	}
	return true;
}

// The same, after the inode. *there: does it have any ?
static bool get_inode(ext2_disk *e, const ext2_file *file, attr_area *area, u8 **block, bool *there){
	u16 extra;
	u32 magic;
	*there = false;
	if(e->inode_size <= OLD_INODE_SIZE){
		return true;
	}
	u8 *inode = ext2_raw_inode(e, file->number, block);
	if(inode == NULL){
		return false;
	}
	memcpy(&extra, inode + OLD_INODE_SIZE, sizeof(extra));
	const u32 start = OLD_INODE_SIZE + extra + sizeof(magic);
	if(extra == 0 || extra % 4 != 0 || start + sizeof(u32) > e->inode_size){
		return true;
	}
	memcpy(&magic, inode + start - sizeof(magic), sizeof(magic));
	*there = (magic == ATTR_MAGIC);
	*area = (attr_area){ .base = inode + start, .size = e->inode_size - start };
	return true;
}

// Copy one's value, if it's here. Returns its size, 0 or -1
static int find_value(ext2_disk *e, const attr_area *area, u8 kind, u8 *to, u32 max){
	bool bad;
	u32 at = area->first;
	const attr_entry *a;
	while((a = next_entry(area, &at, &bad)) != NULL){
		if(a->kind == kind && a->name_length == 0){
			if(a->value_size > max){
				return -1;
			}
			memcpy(to, area->base + a->value_at, a->value_size);
			return a->value_size;
		}
	}
	if(bad){
		ext2_damaged(e, "a file's attributes don't make sense");
	}
	return bad ? -1 : 0;
}

static u32 turn(u32 hash, u32 by){
	return (hash << by) | (hash >> (32 - by));
}

// (it's of its name, which is empty, and its value)
static u32 value_hash(const u8 *value, u32 size){
	u32 hash = 0;
	for(u32 i = 0; i < size; i += sizeof(u32)){
		u32 part;
		memcpy(&part, value + i, sizeof(part));
		hash = turn(hash, 16) ^ part;
	}
	return hash;
}

// Build what an area should have: all of what's in from (NULL: nothing) but this kind, and then that with a new value (size is 0:
// without it). They're in order. Returns how many there are, or -1: there isn't room
static int build(ext2_disk *e, const attr_area *from, attr_area *to, u8 kind, const u8 *value, u32 size){
	u32 at = (from != NULL) ? from->first : 0, put = to->first, end = to->size;
	int count = 0;
	bool bad = false, added = (size == 0);
	while(1){
		const attr_entry *old = (from != NULL) ? next_entry(from, &at, &bad) : NULL;
		if(bad){
			ext2_damaged(e, "a file's attributes don't make sense");
			return -1;
		}
		if(old != NULL && old->kind == kind && old->name_length == 0){
			continue;
		}
		const bool ours = !added && (old == NULL || old->kind > kind || (old->kind == kind && old->name_length > 0));
		const attr_entry new = { .kind = kind, .value_size = size, .hash = value_hash(value, size) };
		for(int i = ours ? 0 : 1; i < 2; i++){
			const attr_entry *a = (i == 0) ? &new : old;
			if(a == NULL){
				break;
			}
			const u32 length = entry_size(a), room = value_room(a->value_size);
			if(put + length + sizeof(u32) + room > end){
				return -1;
			}
			end -= room;
			attr_entry *made = (attr_entry *)(to->base + put);
			memcpy(made, a, sizeof(*a) + a->name_length);
			made->value_at = (a->value_size > 0) ? end : 0;
			memcpy(to->base + end, (i == 0) ? value : from->base + old->value_at, a->value_size);
			put += length;
			count++;
		}
		added = added || ours;
		if(old == NULL){
			return count;
		}
	}
}

static u32 block_hash(const attr_area *area){
	u32 hash = 0, at = area->first;
	const attr_entry *a;
	bool bad;
	while((a = next_entry(area, &at, &bad)) != NULL){
		if(a->hash == 0){
			return 0; // (then it isn't shared)
		}
		hash = turn(hash, 16) ^ a->hash;
	}
	return hash;
}

int ext2_get_attr(ext2_disk *e, const ext2_file *file, u8 kind, u8 *to, u32 max){
	attr_area area;
	u8 *block;
	bool there;
	if(!get_inode(e, file, &area, &block, &there)){
		return -1;
	}
	const int size = there ? find_value(e, &area, kind, to, max) : 0;
	if(size != 0 || file->i.file_acl == 0){
		return size;
	}
	return get_block(e, file->i.file_acl, &area) ? find_value(e, &area, kind, to, max) : -1;
}

bool ext2_free_attrs(ext2_disk *e, ext2_file *file){
	const u32 block = file->i.file_acl;
	attr_area area;
	if(block == 0){
		return true;
	}
	if(!get_block(e, block, &area)){
		return false;
	}
	ext2_attr *head = (ext2_attr *)area.base;
	if(head->refcount > 1){
		head->refcount--;
		ext2_changed(e, area.base);
	}else{
		ext2_free_block(e, block);
	}
	file->i.file_acl = 0;
	file->i.blocks -= e->block_size / 512;
	return true;
}

vfs_file_status ext2_set_attr(ext2_disk *e, ext2_file *file, u8 kind, const u8 *value, u32 size){
	static u8 data[BLOCK_MAX] __attribute__((aligned(8)));
	attr_area old, new = { .base = data, .first = sizeof(ext2_attr), .size = e->block_size };
	const u32 block = file->i.file_acl;
	memset(data, 0, sizeof(data));
	if(block != 0 && !get_block(e, block, &old)){
		return vfs_file_error;
	}
	const bool shared = (block != 0 && ((const ext2_attr *)old.base)->refcount > 1);
	const int count = build(e, (block != 0) ? &old : NULL, &new, kind, value, size);
	if(count < 0){
		return e->failed ? vfs_file_error : vfs_file_full;
	}
	if(count == 0){
		if(!ext2_free_attrs(e, file)){
			return vfs_file_error;
		}
	}else{
		*(ext2_attr *)data = (ext2_attr){ .magic = ATTR_MAGIC, .refcount = 1, .blocks = 1, .hash = block_hash(&new) };
		u8 *to;
		if(block == 0 || shared){
			const u32 made = ext2_new_block(e, (block != 0) ? block : e->super.first_data_block + 1
				+ (file->number - 1) / e->super.inodes_per_group * e->super.blocks_per_group);
			if(made == 0){
				return e->failed ? vfs_file_error : vfs_file_full;
			}
			if(shared && !ext2_free_attrs(e, file)){
				return vfs_file_error;
			}
			to = ext2_get_new(e, made);
			file->i.file_acl = made;
			file->i.blocks += e->block_size / 512;
			e->super.feature_compat |= COMPAT_ATTRIBUTES; // (it's written with the superblock)
		}else{
			to = ext2_get(e, block);
		}
		if(to == NULL){
			return vfs_file_error;
		}
		memcpy(to, data, e->block_size);
		ext2_changed(e, to);
	}
	// (one that's after the inode would be found first)
	bool there;
	u8 *inodes;
	if(!get_inode(e, file, &old, &inodes, &there)){
		return vfs_file_error;
	}
	if(there){
		new = (attr_area){ .base = data, .size = old.size };
		memset(data, 0, sizeof(data));
		if(build(e, &old, &new, kind, NULL, 0) < 0){
			return vfs_file_error;
		}
		memcpy(old.base, data, old.size);
		ext2_changed_inodes(e, inodes);
	}
	return vfs_file_ok;
}
