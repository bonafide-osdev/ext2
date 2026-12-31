//              ---- file.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Reading and writing files

#include "string.h"
#include "time.h"

#include "ext2.h"

vfs_file_status ext2_read(fs_disk *disk, const char *path, u64 offset, void *to, u32 *count, u64 *size){
	ext2_disk *e = disk->fs;
	ext2_file file;
	const int found = ext2_find(e, path, strlen(path), &file);
	if(found != 1){
		return ext2_not_found(found);
	}
	if((disk->flags & VFS_FILE_SHARES) && !ext2_is_link(&file)){
		const int shares = ext2_get_shares(e, &file, to, *count / sizeof(vfs_share));
		*count = (shares > 0) ? shares * sizeof(vfs_share) : 0;
		*size = *count;
		return (shares >= 0) ? vfs_file_ok : vfs_file_error;
	}
	if(ext2_is_dir(&file)){
		return vfs_file_is_directory;
	}
	if(ext2_is_link(&file)){
		return ext2_link(e, &file, strlen(path));
	}
	if(!ext2_is_file(&file)){
		return vfs_file_error; // (it's a device)
	}
	if(*count > 0 && !ext2_allowed(e, &file, MAY_READ)){
		return vfs_file_not_allowed; // (anyone who can get to it can ask how big it is)
	}
	*size = ext2_size(&file);
	const u64 left = (offset < *size) ? *size - offset : 0;
	*count = (left < *count) ? left : *count;
	const u32 bs = e->block_size;
	for(u32 done = 0; done < *count; ){
		const u32 index = (offset + done) / bs, skip = (offset + done) % bs, wanted = *count - done;
		const u32 block = ext2_find_block(e, &file, index);
		if(block == NOTHING){
			return vfs_file_error;
		}
		u32 length = (wanted < bs - skip) ? wanted : bs - skip;
		if(block == 0){
			memset((char *)to + done, 0, length);
		}else if(length < bs){
			static u8 part[BLOCK_MAX];
			if(!ext2_read_blocks(e, block, 1, part)){
				return vfs_file_error;
			}
			memcpy((char *)to + done, part + skip, length);
		}else{
			// As many as are together
			u32 blocks = 1;
			while((blocks + 1) * bs <= wanted && ext2_find_block(e, &file, index + blocks) == block + blocks){
				blocks++;
			}
			if(!ext2_read_blocks(e, block, blocks, (char *)to + done)){
				return vfs_file_error;
			}
			length = blocks * bs;
		}
		done += length;
	}
	return vfs_file_ok;
}

// Write to one of a file's blocks. (from is NULL: it's 0)
static bool write_part(ext2_disk *e, ext2_file *file, u32 index, u32 skip, const char *from, u32 length){
	bool made;
	const u32 block = ext2_make_block(e, file, index, &made);
	static u8 all[BLOCK_MAX];
	if(block == NOTHING){
		return false;
	}
	if(made){
		memset(all, 0, e->block_size);
	}else if(!ext2_read_blocks(e, block, 1, all)){
		return false;
	}
	if(from != NULL){
		memcpy(all + skip, from, length);
	}else{
		memset(all + skip, 0, length);
	}
	return ext2_write_blocks(e, block, 1, all);
}

static bool write_whole(ext2_disk *e, ext2_file *file, u32 index, u32 count, const char *from){
	const u32 bs = e->block_size;
	u32 first = 0, together = 0;
	for(u32 i = 0; i <= count; i++){
		bool made;
		const u32 block = (i < count) ? ext2_make_block(e, file, index + i, &made) : 0;
		if(block == NOTHING){
			return false;
		}
		if(together > 0 && block == first + together){
			together++;
			continue;
		}
		if(together > 0 && !ext2_write_blocks(e, first, together, from + (i - together) * bs)){
			return false;
		}
		first = block;
		together = 1;
	}
	return true;
}

// How many blocks could be needed to write this much (with those that have the numbers of others)
static u32 blocks_needed(const ext2_disk *e, u32 count){
	return count / e->block_size + 2 + LEVELS * 2;
}

static vfs_file_status write_data(ext2_disk *e, ext2_file *file, u64 at, const char *data, u32 count){
	const u32 bs = e->block_size;
	const u64 old_size = ext2_size(file);
	if(at > ext2_max_size(e) || count > ext2_max_size(e) - at){
		return vfs_file_full;
	}
	// What's after its end in its last block should be 0, but might not be
	if(at > old_size && old_size % bs != 0){
		const u32 index = old_size / bs, block = ext2_find_block(e, file, index);
		if(block == NOTHING || (block != 0 && !write_part(e, file, index, old_size % bs, NULL, bs - old_size % bs))){
			return vfs_file_error;
		}
	}
	for(u32 done = 0, length; done < count; done += length){
		const u32 index = (at + done) / bs, skip = (at + done) % bs, left = count - done;
		bool ok;
		if(skip == 0 && left >= bs){
			length = left / bs * bs;
			ok = write_whole(e, file, index, left / bs, data + done);
		}else{
			length = (left < bs - skip) ? left : bs - skip;
			ok = write_part(e, file, index, skip, data + done, length);
		}
		if(!ok){
			return vfs_file_error;
		}
	}
	if(at + count > old_size){
		ext2_set_size(e, file, at + count);
	}
	return vfs_file_ok;
}

// Something in a directory, that's been asked for
struct target {
	char path[VFS_PATH_MAX];
	const char *name; // (in path)
	ext2_file dir; // that it's in
	ext2_file file;
	ext2_place place;
	bool exists;
};

// Find it, or where it would be
static vfs_file_status find_target(ext2_disk *e, const char *path, bool directory, struct target *t){
	strcpy(t->path, path);
	for(size_t length = strlen(t->path); directory && length > 0 && t->path[length - 1] == '/'; ){
		t->path[--length] = '\0'; // (these don't matter)
	}
	const char *slash = strrchr(t->path, '/');
	t->name = (slash != NULL) ? slash + 1 : t->path;
	const size_t length = strlen(t->name);
	const int found = ext2_find(e, t->path, t->name - t->path, &t->dir);
	if(found != 1){
		return ext2_not_found(found);
	}
	if(length == 0){
		return directory ? vfs_file_exists : vfs_file_is_directory; // (it's the root one)
	}
	if(length > NAME_MAX_EXT2 || strcmp(t->name, ".") == 0 || strcmp(t->name, "..") == 0){
		return vfs_file_bad_name;
	}
	if(!ext2_allowed(e, &t->dir, MAY_RUN)){
		return vfs_file_not_allowed;
	}
	u32 number;
	const int there = ext2_find_in(e, &t->dir, t->name, length, &number, &t->place);
	if(there < 0 || (there == 1 && !ext2_read_inode(e, number, &t->file))){
		return vfs_file_error;
	}
	t->exists = (there == 1);
	return vfs_file_ok;
}

static bool can_change(const ext2_file *file){
	return !(file->i.flags & (FLAG_IMMUTABLE | FLAG_APPEND));
}

// It isn't being made after all, and it has no blocks yet
static void unmake(ext2_disk *e, struct target *t, bool directory){
	t->file.i.links_count = 0;
	t->file.i.dtime = time(NULL);
	if(ext2_free_attrs(e, &t->file) && ext2_write_inode(e, &t->file, true)){
		ext2_free_inode(e, t->file.number, directory);
	}
}

// Get an inode for something new
static vfs_file_status make(ext2_disk *e, const vfs_file_ask *ask, struct target *t, u16 type, u16 mode){
	const bool directory = (type == MODE_DIR);
	u32 not = 0;
	if((ask->mode & VFS_MODE_KNOWN) && type != MODE_LINK){
		mode = ask->mode & VFS_MODE_ALL;
		not = (ask->mode >> VFS_MODE_NOT) & 0777;
	}
	const u32 number = ext2_new_inode(e, t->dir.number, directory);
	if(number == 0){
		return e->failed ? vfs_file_error : vfs_file_full;
	}
	const u32 now = time(NULL);
	t->file = (ext2_file){
		.number = number,
		.i = {
			.mode = type | mode,
			.links_count = directory ? 2 : 1,
			.atime = now,
			.ctime = now,
			.mtime = now,
		},
	};
	ext2_set_owner(&t->file, e->disk->user);
	if(type == MODE_LINK){
		return vfs_file_ok;
	}
	// (what was there before mustn't look like it's this one's)
	if(!ext2_write_inode(e, &t->file, true)){
		return vfs_file_error;
	}
	const vfs_file_status status = ext2_inherit(e, &t->dir, &t->file, mode, not);
	if(status == vfs_file_full){
		unmake(e, t, directory);
	}
	return status;
}

// It's not in its directory any more, so free what it has if that was its last name
static vfs_file_status release(ext2_disk *e, struct target *t){
	const bool directory = ext2_is_dir(&t->file);
	t->file.i.links_count = directory ? 0 : t->file.i.links_count - 1;
	t->file.i.ctime = time(NULL);
	if(t->file.i.links_count > 0){
		return ext2_write_inode(e, &t->file, false) ? vfs_file_ok : vfs_file_error;
	}
	if(directory){ // (its ".." was one of these)
		t->dir.i.links_count--;
		if(!ext2_write_inode(e, &t->dir, false)){
			return vfs_file_error;
		}
	}
	t->file.i.dtime = t->file.i.ctime;
	if(!ext2_free_blocks(e, &t->file) || !ext2_free_attrs(e, &t->file)){
		return vfs_file_error;
	}
	t->file.i.blocks = 0;
	if(!ext2_write_inode(e, &t->file, false)){
		return vfs_file_error;
	}
	ext2_free_inode(e, t->file.number, directory);
	return vfs_file_ok;
}

static vfs_file_status delete(ext2_disk *e, struct target *t){
	return (ext2_remove_entry(e, &t->dir, &t->place) && ext2_flush(e)) ? release(e, t) : vfs_file_error;
}

static vfs_file_status change_directory(ext2_disk *e, const vfs_file_ask *ask, struct target *t){
	if(ask->flags & VFS_FILE_DELETE){
		if(!t->exists){
			return vfs_file_not_found;
		}
		if(!ext2_is_dir(&t->file)){
			return vfs_file_not_directory;
		}
		if(!e->disk->writable || !can_change(&t->file) || !can_change(&t->dir)){
			return vfs_file_read_only;
		}
		if(!ext2_can_remove(e, &t->dir, &t->file)){
			return vfs_file_not_allowed;
		}
		const int empty = ext2_is_empty(e, &t->file);
		if(empty != 1){
			return (empty == 0) ? vfs_file_not_empty : vfs_file_error;
		}
		return ext2_mark(e) ? delete(e, t) : vfs_file_error;
	}
	if(t->exists){
		return vfs_file_exists;
	}
	if(!(ask->flags & VFS_FILE_CREATE)){
		return vfs_file_not_found;
	}
	if(!e->disk->writable || !can_change(&t->dir)){
		return vfs_file_read_only;
	}
	if(!ext2_allowed(e, &t->dir, MAY_WRITE)){
		return vfs_file_not_allowed;
	}
	if(!ext2_has_room(e, blocks_needed(e, 0) * 2) || t->dir.i.links_count >= LINK_MAX){
		return vfs_file_full;
	}
	if(!ext2_mark(e)){
		return vfs_file_error;
	}
	const vfs_file_status status = make(e, ask, t, MODE_DIR, 0755);
	if(status != vfs_file_ok){
		return status;
	}
	t->dir.i.links_count++; // (for its "..")
	return (ext2_make_dir(e, &t->file, t->dir.number) && ext2_write_inode(e, &t->file, false) && ext2_flush(e)
		&& ext2_add_entry(e, &t->dir, t->name, &t->file)) ? vfs_file_ok : vfs_file_error;
}

static vfs_file_status change_file(ext2_disk *e, const vfs_file_ask *ask, struct target *t, u64 *size){
	const bool is_new = !t->exists;
	if(!is_new && (ask->flags & VFS_FILE_NEW)){
		return vfs_file_exists;
	}
	if(!is_new && ext2_is_dir(&t->file)){
		return vfs_file_is_directory;
	}
	if(is_new && (!(ask->flags & VFS_FILE_CREATE) || (ask->flags & VFS_FILE_DELETE))){
		return vfs_file_not_found;
	}
	if(!is_new && ext2_is_link(&t->file) && !(ask->flags & VFS_FILE_DELETE)){
		return ext2_link(e, &t->file, strlen(ask->path));
	}
	const bool changes_dir = is_new || (ask->flags & VFS_FILE_DELETE), link = (ask->flags & VFS_FILE_LINK);
	if(!e->disk->writable || (!is_new && !can_change(&t->file)) || (changes_dir && !can_change(&t->dir))){
		return vfs_file_read_only;
	}
	if((ask->flags & VFS_FILE_DELETE) ? !ext2_can_remove(e, &t->dir, &t->file) : !ext2_allowed(e, is_new ? &t->dir : &t->file, MAY_WRITE)){
		return vfs_file_not_allowed;
	}
	if(ask->flags & VFS_FILE_DELETE){
		return ext2_mark(e) ? delete(e, t) : vfs_file_error;
	}
	if(!is_new && !ext2_is_file(&t->file)){
		return vfs_file_error; // (it's a device)
	}
	const bool truncate = !is_new && (ask->flags & VFS_FILE_TRUNCATE) && (ext2_size(&t->file) > 0 || t->file.i.blocks > 0);
	const u32 needed = blocks_needed(e, ask->count) + (is_new ? blocks_needed(e, 0) : 0);
	if(!truncate && (is_new || ask->count > 0) && !ext2_has_room(e, needed)){
		return vfs_file_full;
	}
	if(!ext2_mark(e)){
		return vfs_file_error;
	}
	if(is_new){
		const vfs_file_status status = make(e, ask, t, link ? MODE_LINK : MODE_FILE, link ? 0777 : 0644);
		if(status != vfs_file_ok){
			return status;
		}
	}else if(truncate){
		if(!ext2_free_blocks(e, &t->file) || !ext2_flush(e)){
			return vfs_file_error;
		}
		if(ask->count > 0 && !ext2_has_room(e, needed)){
			return vfs_file_full;
		}
	}
	vfs_file_status status = vfs_file_ok;
	if(link){
		status = ext2_set_link(e, &t->file, ask->data, ask->count) ? vfs_file_ok : vfs_file_error;
	}else if(ask->count > 0){
		status = write_data(e, &t->file, (ask->flags & VFS_FILE_APPEND) ? ext2_size(&t->file) : ask->offset, ask->data, ask->count);
	}
	if(status == vfs_file_full && is_new){
		unmake(e, t, false); // (it's too big for a file, so nothing else has changed)
	}
	if(status != vfs_file_ok){
		return status;
	}
	t->file.i.mtime = t->file.i.ctime = time(NULL);
	if(!ext2_write_inode(e, &t->file, is_new && link)
	   || (is_new && (!ext2_flush(e) || !ext2_add_entry(e, &t->dir, t->name, &t->file)))){
		return vfs_file_error;
	}
	*size = ext2_size(&t->file);
	return vfs_file_ok;
}

// Give it a name in another directory (or the same one), and then take out the old one. If the computer
// stops between those it has both, and nothing's lost. (With a journal, it does them both at once)
static vfs_file_status rename_file(ext2_disk *e, const vfs_file_ask *ask, struct target *from){
	static struct target to, old;
	const char *path = ask->data;
	if(ask->count == 0 || ask->count > VFS_PATH_MAX || path[ask->count - 1] != '\0'){
		return vfs_file_bad_name;
	}
	if(!from->exists){
		return vfs_file_not_found;
	}
	const bool directory = ext2_is_dir(&from->file);
	const size_t length = strlen(from->path);
	if(directory && strncmp(path, from->path, length) == 0 && path[length] == '/'){
		return vfs_file_bad_name; // (it can't be in itself)
	}
	vfs_file_status status = find_target(e, path, directory, &to);
	if(status != vfs_file_ok){
		fs_link(0, ".", 1); // (VFS has followed this path's links, so it isn't to do that with the old one)
		return status;
	}
	if(to.exists && to.file.number == from->file.number){
		return vfs_file_ok;
	}
	if(to.exists && (directory || ext2_is_dir(&to.file))){
		return vfs_file_exists;
	}
	if(!e->disk->writable || !can_change(&from->file) || !can_change(&from->dir) || !can_change(&to.dir)
	   || (to.exists && !can_change(&to.file))){
		return vfs_file_read_only;
	}
	if(!ext2_can_remove(e, &from->dir, &from->file) || !ext2_allowed(e, &to.dir, MAY_WRITE)
	   || (to.exists && !ext2_can_remove(e, &to.dir, &to.file))){
		return vfs_file_not_allowed;
	}
	const bool moves = directory && to.dir.number != from->dir.number;
	if(!ext2_has_room(e, blocks_needed(e, 0)) || (moves && to.dir.i.links_count >= LINK_MAX)){
		return vfs_file_full;
	}
	if(!ext2_mark(e)){
		return vfs_file_error;
	}
	// (what the old one had goes last. That can be in more than one part, and by then the name has to be this file's)
	const bool replaces = to.exists;
	if(replaces){
		old = to;
		if(!ext2_remove_entry(e, &to.dir, &to.place) || !ext2_flush(e) || find_target(e, path, directory, &to) != vfs_file_ok){
			return vfs_file_error;
		}
	}
	to.dir.i.links_count += moves; // (for its "..")
	if(!ext2_add_entry(e, &to.dir, to.name, &from->file) || !ext2_flush(e)){
		return vfs_file_error;
	}
	// (what we knew of the old one could have changed, if it's in the same directory)
	if(find_target(e, ask->path, true, from) != vfs_file_ok || !from->exists){
		return vfs_file_error;
	}
	if(moves && !ext2_set_parent(e, &from->file, to.dir.number)){
		return vfs_file_error;
	}
	from->dir.i.links_count -= moves;
	from->file.i.ctime = time(NULL);
	if(!ext2_remove_entry(e, &from->dir, &from->place) || !ext2_write_inode(e, &from->file, false)){
		return vfs_file_error;
	}
	return (replaces && ext2_flush(e)) ? release(e, &old) : replaces ? vfs_file_error : vfs_file_ok;
}

// Say when it was changed, or who can use it
static vfs_file_status set_about(ext2_disk *e, const vfs_file_ask *ask, struct target *t){
	ext2_has_room(e, 1); // (it could need one, and then it's too late to wait for those that were freed)
	if(!t->exists){
		return vfs_file_not_found;
	}
	if(!e->disk->writable || !can_change(&t->file)){
		return vfs_file_read_only;
	}
	if(ask->flags & VFS_FILE_OWNER){
		if(e->disk->user != 0){
			return vfs_file_not_allowed;
		}
		ext2_set_owner(&t->file, ask->offset);
	}else if(ask->flags & VFS_FILE_MODE){
		if(!ext2_is_owner(e, &t->file)){
			return vfs_file_not_allowed;
		}
		if(!ext2_is_link(&t->file)){ // (anyone can use those: it's where they go that matters)
			const vfs_file_status status = ext2_mark(e) ? ext2_set_mode(e, &t->file, ask->offset & VFS_MODE_ALL) : vfs_file_error;
			if(status != vfs_file_ok){
				return status;
			}
		}
	}else if(ask->flags & VFS_FILE_SHARES){
		if(!ext2_is_owner(e, &t->file) || ext2_owner(&t->file) == 0){
			return vfs_file_not_allowed; // (what's the system's is everyone's already)
		}
		if(ext2_is_link(&t->file)){
			return ext2_link(e, &t->file, strlen(ask->path));
		}
		const size_t count = ask->count / sizeof(vfs_share);
		// (this has to be before anything's changed: if that fails, the disk can't be written to any more)
		if(ask->count % sizeof(vfs_share) != 0 || !ext2_good_shares(&t->file, (const vfs_share *)ask->data, count)){
			return vfs_file_bad_name;
		}
		if(!ext2_mark(e)){
			return vfs_file_error;
		}
		const vfs_file_status status = ext2_set_shares(e, &t->file, (const vfs_share *)ask->data, count);
		if(status != vfs_file_ok){
			return status;
		}
	}else{
		if(!ext2_is_owner(e, &t->file) && !ext2_allowed(e, &t->file, MAY_WRITE)){
			return vfs_file_not_allowed;
		}
		t->file.i.mtime = ask->offset;
	}
	t->file.i.ctime = time(NULL);
	return (ext2_mark(e) && ext2_write_inode(e, &t->file, false)) ? vfs_file_ok : vfs_file_error;
}

vfs_file_status ext2_write(fs_disk *disk, const vfs_file_ask *ask, u64 *size){
	static struct target t;
	ext2_disk *e = disk->fs;
	const bool renames = (ask->flags & VFS_FILE_RENAME) != 0;
	const bool sets = (ask->flags & (VFS_FILE_TIME | VFS_FILE_MODE | VFS_FILE_OWNER | VFS_FILE_SHARES)) != 0;
	const bool directory = renames || sets || (ask->flags & VFS_FILE_DIRECTORY) != 0; // (it could be one)
	e->changing = false;
	vfs_file_status status = find_target(e, ask->path, directory, &t);
	if(status == vfs_file_ok){
		status = renames ? rename_file(e, ask, &t) : sets ? set_about(e, ask, &t) : directory ? change_directory(e, ask, &t) : change_file(e, ask, &t, size);
	}else if(sets && status == vfs_file_exists){
		status = vfs_file_ok; // (nobody sees when the root one was)
	}else if(directory && status == vfs_file_exists && (renames || (ask->flags & VFS_FILE_DELETE))){
		status = vfs_file_bad_name; // (the root one always stays)
	}
	// What's written to a file that's there already can wait for ext2_tidy, as usually there's more to come. If the
	// computer stops before that, what was added to the file is lost, but nothing else is
	const bool only_data = (!directory || sets) && t.exists && (ask->flags & (VFS_FILE_DELETE | VFS_FILE_TRUNCATE)) == 0;
	// (with a journal it all waits, and then it all happens at once)
	const bool waits = only_data && status == vfs_file_ok;
	if(e->changing && status != vfs_file_error && !((e->journal != NULL) ? ext2_end_change(e) : (waits || ext2_flush(e)))){
		status = vfs_file_error;
	}
	if(status == vfs_file_error && e->changing){
		// (some of it could have been done, so what's here might not be what's there)
		ext2_damaged(e, "a change couldn't be finished");
		ext2_forget(e, 0);
	}
	e->changing = false;
	return status;
}
