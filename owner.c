//              ---- owner.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Whose files are, and who can use them. (vfs/file.h says what the rules are)

#include "ext2.h"

#define MODE_STICKY 01000

u32 ext2_owner(const ext2_file *file){
	return file->i.uid | (u32)file->i.uid_high << 16;
}

static u32 group(const ext2_file *file){
	return file->i.gid | (u32)file->i.gid_high << 16;
}

void ext2_set_owner(ext2_file *file, u32 user){
	file->i.uid = file->i.gid = user;
	file->i.uid_high = file->i.gid_high = user >> 16;
}

bool ext2_is_owner(const ext2_disk *e, const ext2_file *file){
	const u32 user = e->disk->user, owner = ext2_owner(file);
	return user == 0 || owner == 0 || owner == user;
}

bool ext2_allowed(const ext2_disk *e, const ext2_file *file, u32 what){
	const u32 user = e->disk->user, owner = ext2_owner(file);
	if(user == 0 || owner == 0){
		return true;
	}
	if(owner == user && (e->disk->flags & VFS_FILE_OPEN) && !ext2_is_dir(file)){
		return true;
	}
	const u32 shift = (owner == user) ? 6 : (group(file) == user) ? 3 : 0;
	return ((file->i.mode >> shift) & what) == what;
}

bool ext2_can_remove(const ext2_disk *e, const ext2_file *dir, const ext2_file *file){
	if(!ext2_allowed(e, dir, MAY_WRITE | MAY_RUN)){
		return false;
	}
	const u32 user = e->disk->user, owner = ext2_owner(dir);
	return (owner != 0 && !(dir->i.mode & MODE_STICKY)) || owner == user || ext2_is_owner(e, file);
}
