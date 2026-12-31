//              ---- dir.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Directories: files that have the names of others

#include "string.h"
#include "time.h"

#include "ext2.h"

// How much room an entry needs
static u32 entry_size(size_t name_length){
	return (sizeof(ext2_entry) + name_length + 3) & ~3u;
}

static bool is_entry(const ext2_disk *e, const ext2_entry *entry, u32 at){
	return entry->rec_len >= sizeof(ext2_entry) && entry->rec_len % 4 == 0 && entry->rec_len <= e->block_size - at
		&& entry_size(entry->name_len) <= entry->rec_len;
}

int ext2_go_through(ext2_disk *e, const ext2_file *dir, ext2_each each, void *data){
	const u32 count = ext2_size(dir) / e->block_size;
	for(u32 i = 0; i < count; i++){
		const u32 block = ext2_find_block(e, dir, i);
		if(block == NOTHING){
			return -1;
		}
		if(block == 0){
			continue; // (there's nothing in it)
		}
		ext2_place place = { .block = block };
		while(place.at < e->block_size){
			const u8 *all = ext2_get(e, block); // (it might not be there after each one)
			if(all == NULL){
				return -1;
			}
			const ext2_entry *entry = (const ext2_entry *)(all + place.at);
			if(place.at + sizeof(ext2_entry) > e->block_size || !is_entry(e, entry, place.at)){
				ext2_damaged(e, "a directory doesn't make sense");
				return -1;
			}
			const u32 next = place.at + entry->rec_len;
			const int r = each(e, entry, &place, data);
			if(r != 1){
				return r;
			}
			place.before = place.at;
			place.at = next;
		}
	}
	return 1;
}

struct search {
	const char *name;
	size_t length;
	u32 number;
	ext2_place place;
};

static int is_it(ext2_disk *e, const ext2_entry *entry, const ext2_place *place, void *data){
	struct search *s = data;
	(void)e;
	if(entry->inode == 0 || entry->name_len != s->length || memcmp(entry->name, s->name, s->length) != 0){
		return 1;
	}
	s->number = entry->inode;
	s->place = *place;
	return 0;
}

int ext2_find_in(ext2_disk *e, const ext2_file *dir, const char *name, size_t length, u32 *number, ext2_place *place){
	struct search s = { .name = name, .length = length };
	const int r = ext2_go_through(e, dir, is_it, &s);
	if(r < 0){
		return -1;
	}
	*number = s.number;
	*place = s.place;
	return s.number != 0;
}

vfs_file_status ext2_not_found(int found){
	return (found == 0) ? vfs_file_not_found : (found == NOT_ALLOWED) ? vfs_file_not_allowed : vfs_file_error;
}

int ext2_find(ext2_disk *e, const char *path, size_t path_length, ext2_file *file){
	const char *start = path, *end = path + path_length;
	if(!ext2_read_inode(e, ROOT_INODE, file)){
		return -1;
	}
	while(1){
		bool slash = false;
		while(path < end && *path == '/'){
			path++;
			slash = true;
		}
		if(path == end){
			return !slash || ext2_is_dir(file); // ("file/" isn't one)
		}
		size_t length = 0;
		while(path + length < end && path[length] != '/'){
			length++;
		}
		u32 number;
		ext2_place place;
		if(!ext2_is_dir(file)){
			return 0;
		}
		if(!ext2_allowed(e, file, MAY_RUN)){
			return NOT_ALLOWED;
		}
		const int r = ext2_find_in(e, file, path, length, &number, &place);
		if(r != 1){
			return r;
		}
		if(!ext2_read_inode(e, number, file)){
			return -1;
		}
		path += length;
		if(path < end && ext2_is_link(file)){
			return (ext2_link(e, file, path - start) == vfs_file_link) ? 0 : -1;
		}
	}
}

static bool is_dot(const ext2_entry *entry){
	return entry->name_len <= 2 && memcmp(entry->name, "..", entry->name_len) == 0;
}

static int is_nothing(ext2_disk *e, const ext2_entry *entry, const ext2_place *place, void *data){
	(void)e;
	(void)place;
	(void)data;
	return entry->inode == 0 || is_dot(entry);
}

int ext2_is_empty(ext2_disk *e, const ext2_file *dir){
	return ext2_go_through(e, dir, is_nothing, NULL);
}

// Somewhere that has enough room for a new entry
struct room {
	u32 needed;
	bool found;
	ext2_place place;
};

static int has_room(ext2_disk *e, const ext2_entry *entry, const ext2_place *place, void *data){
	struct room *r = data;
	(void)e;
	const u32 used = (entry->inode != 0) ? entry_size(entry->name_len) : 0;
	if(entry->rec_len - used < r->needed){
		return 1;
	}
	r->found = true;
	r->place = *place;
	return 0;
}

static void set_entry(const ext2_disk *e, u8 *to, u32 rec_len, const char *name, size_t length, u32 number, u8 type){
	const bool types = (e->super.rev_level != REV_OLD && (e->super.feature_incompat & INCOMPAT_FILETYPE));
	ext2_entry *entry = (ext2_entry *)to;
	*entry = (ext2_entry){
		.inode = number,
		.rec_len = rec_len,
		.name_len = length,
		.file_type = types ? type : 0,
	};
	memcpy(entry->name, name, length);
}

static bool dir_changed(ext2_disk *e, ext2_file *dir){
	dir->i.mtime = dir->i.ctime = time(NULL);
	dir->i.flags &= ~FLAG_INDEX;
	return ext2_write_inode(e, dir, false);
}

bool ext2_add_entry(ext2_disk *e, ext2_file *dir, const char *name, const ext2_file *file){
	const u32 number = file->number;
	// (from its mode: a pipe, a device, a directory, another sort of device, a file, a link and a socket)
	static const u8 types[16] = { [1] = 5, [2] = 3, [4] = TYPE_DIR, [6] = 4, [8] = 1, [10] = 7, [12] = 6 };
	const u8 type = types[file->i.mode >> 12];
	const size_t length = strlen(name);
	struct room r = { .needed = entry_size(length) };
	if(ext2_go_through(e, dir, has_room, &r) < 0){
		return false;
	}
	u8 *all;
	if(r.found){
		all = ext2_get(e, r.place.block);
		if(all == NULL){
			return false;
		}
		ext2_entry *old = (ext2_entry *)(all + r.place.at);
		const u32 used = (old->inode != 0) ? entry_size(old->name_len) : 0, left = old->rec_len - used;
		if(used > 0){
			old->rec_len = used;
		}
		set_entry(e, all + r.place.at + used, left, name, length, number, type);
	}else{
		bool made;
		const u32 index = ext2_size(dir) / e->block_size, block = ext2_make_block(e, dir, index, &made);
		if(block == NOTHING || (all = ext2_get_new(e, block)) == NULL){
			return false;
		}
		set_entry(e, all, e->block_size, name, length, number, type);
		ext2_set_size(e, dir, (u64)(index + 1) * e->block_size);
	}
	ext2_changed(e, all);
	return dir_changed(e, dir);
}

bool ext2_remove_entry(ext2_disk *e, ext2_file *dir, const ext2_place *place){
	u8 *all = ext2_get(e, place->block);
	if(all == NULL){
		return false;
	}
	ext2_entry *entry = (ext2_entry *)(all + place->at);
	if(place->before != place->at){
		((ext2_entry *)(all + place->before))->rec_len += entry->rec_len;
	}
	entry->inode = 0;
	ext2_changed(e, all);
	return dir_changed(e, dir);
}

bool ext2_set_parent(ext2_disk *e, const ext2_file *dir, u32 parent){
	u32 number;
	ext2_place place;
	u8 *all = (ext2_find_in(e, dir, "..", 2, &number, &place) == 1) ? ext2_get(e, place.block) : NULL;
	if(all == NULL){
		return false;
	}
	((ext2_entry *)(all + place.at))->inode = parent;
	ext2_changed(e, all);
	return true;
}

bool ext2_make_dir(ext2_disk *e, ext2_file *dir, u32 parent){
	bool made;
	const u32 block = ext2_make_block(e, dir, 0, &made);
	u8 *all = (block != NOTHING) ? ext2_get_new(e, block) : NULL;
	if(all == NULL){
		return false;
	}
	const u32 first = entry_size(1);
	set_entry(e, all, first, ".", 1, dir->number, TYPE_DIR);
	set_entry(e, all + first, e->block_size - first, "..", 2, parent, TYPE_DIR);
	ext2_set_size(e, dir, e->block_size);
	return true;
}

static vfs_file_entry about(const ext2_file *file, const char *name, size_t length){
	vfs_file_entry entry = {
		.size = ext2_is_dir(file) ? 0 : ext2_size(file),
		.directory = ext2_is_dir(file) ? VFS_ENTRY_DIRECTORY : ext2_is_link(file) ? VFS_ENTRY_LINK : VFS_ENTRY_FILE,
		.time = file->i.mtime,
		.owner = ext2_owner(file),
		.mode = VFS_MODE_KNOWN | (file->i.mode & VFS_MODE_ALL),
	};
	memcpy(entry.name, name, length);
	return entry;
}

struct list {
	vfs_file_entry *to;
	size_t skip, max, count;
};

static int list_one(ext2_disk *e, const ext2_entry *entry, const ext2_place *place, void *data){
	struct list *l = data;
	ext2_file file;
	(void)place;
	if(entry->inode == 0 || is_dot(entry)){
		return 1;
	}
	if(l->skip > 0){
		l->skip--;
		return 1;
	}
	if(l->count == l->max){
		return 0;
	}
	char name[NAME_MAX_EXT2];
	const size_t length = entry->name_len;
	memcpy(name, entry->name, length);
	if(!ext2_read_inode(e, entry->inode, &file)){
		return -1;
	}
	l->to[l->count++] = about(&file, name, length);
	return 1;
}

int ext2_list(fs_disk *disk, const char *path, size_t first, vfs_file_entry *to, size_t max){
	ext2_disk *e = disk->fs;
	struct list l = { .to = to, .skip = first, .max = max };
	ext2_file file;
	const size_t length = strlen(path);
	const int found = ext2_find(e, path, length, &file);
	if(found != 1){
		return (found == NOT_ALLOWED) ? -2 : -1;
	}
	if(ext2_is_link(&file) && ext2_link(e, &file, length) != vfs_file_link){
		return -1;
	}
	if(ext2_is_dir(&file) && (disk->flags & VFS_FILE_ITSELF)){
		if(first == 0 && max > 0){
			to[l.count++] = about(&file, "", 0);
		}
	}else if(ext2_is_dir(&file)){
		if(!ext2_allowed(e, &file, MAY_READ)){
			return -2;
		}
		ext2_go_through(e, &file, list_one, &l);
	}else if(first == 0 && max > 0){
		const char *slash = strrchr(path, '/'), *name = (slash != NULL) ? slash + 1 : path;
		to[l.count++] = about(&file, name, strlen(name));
	}
	return l.count;
}
