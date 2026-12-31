//              ---- owner.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// Whose files are, and who else can use them. (vfs/file.h says what the rules are. They're the same as Linux's, but for what's
// the system's own)

#include "string.h"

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

// ---- lists of others ----

// How Linux keeps one: its version, and then these, in this order. Those for the owner, group, limit and everyone else are only
// the first half of one
#define ACL_VERSION 1
#define ACL_OWNER 0x01 // (as in its mode)
#define ACL_USER 0x02
#define ACL_GROUP 0x04 // (its own one)
#define ACL_OTHER_GROUP 0x08
#define ACL_LIMIT 0x10 // the most that any users, or groups, can do
#define ACL_EVERYONE 0x20
typedef struct {
	u16 what;
	u16 may;
	u32 id;
} acl_entry;

#define ACL_MAX 100 // (more than fit in ATTR_MAX, but for the short ones)
typedef struct {
	u32 count; // (0: there isn't one)
	acl_entry entries[ACL_MAX];
} acl;

static bool has_id(const acl_entry *a){
	return a->what == ACL_USER || a->what == ACL_OTHER_GROUP;
}

static bool read_acl(ext2_disk *e, const ext2_file *file, u8 kind, acl *to){
	static u8 data[ATTR_MAX];
	u32 version;
	to->count = 0;
	const int size = ext2_get_attr(e, file, kind, data, sizeof(data));
	if(size <= 0){
		return size == 0;
	}
	if(size < (int)sizeof(version)){
		return false;
	}
	memcpy(&version, data, sizeof(version));
	for(int at = sizeof(version); at < size; ){
		acl_entry *a = &to->entries[to->count];
		if(version != ACL_VERSION || to->count == ACL_MAX || at + 4 > size){
			return false;
		}
		*a = (acl_entry){ 0 };
		memcpy(a, data + at, 4);
		at += 4;
		if(has_id(a)){
			if(at + 4 > size){
				return false;
			}
			memcpy(&a->id, data + at, 4);
			at += 4;
		}
		to->count++;
	}
	return true;
}

static vfs_file_status write_acl(ext2_disk *e, ext2_file *file, u8 kind, const acl *from){
	static u8 data[ATTR_MAX];
	const u32 version = ACL_VERSION;
	u32 size = 0;
	if(from->count > 0){
		memcpy(data, &version, sizeof(version));
		size = sizeof(version);
	}
	for(u32 i = 0; i < from->count; i++){
		const u32 length = has_id(&from->entries[i]) ? 8 : 4;
		if(size + length > sizeof(data)){
			return vfs_file_full;
		}
		memcpy(data + size, &from->entries[i], length);
		size += length;
	}
	return ext2_set_attr(e, file, kind, data, size);
}

// The one of these that there's only one of. NULL: it doesn't have it
static acl_entry *find_entry(acl *a, u16 what){
	for(u32 i = 0; i < a->count; i++){
		if(a->entries[i].what == what){
			return &a->entries[i];
		}
	}
	return NULL;
}

// What the mode's three parts are for: the middle one is the limit, if there is one
static acl_entry *mode_entry(acl *a, u32 part){
	acl_entry *limit = (part == 1) ? find_entry(a, ACL_LIMIT) : NULL;
	return (limit != NULL) ? limit : find_entry(a, (part == 2) ? ACL_OWNER : (part == 1) ? ACL_GROUP : ACL_EVERYONE);
}

static bool acl_allows(acl *a, u32 user, u32 own_group, u32 what){
	const acl_entry *limit = find_entry(a, ACL_LIMIT);
	const u32 most = (limit != NULL) ? limit->may : 7;
	bool in_group = false;
	for(u32 i = 0; i < a->count; i++){
		const acl_entry *one = &a->entries[i];
		if(one->what == ACL_USER && one->id == user){
			return (one->may & most & what) == what;
		}
		if((one->what == ACL_GROUP && own_group == user) || (one->what == ACL_OTHER_GROUP && one->id == user)){
			in_group = true;
			if((one->may & most & what) == what){
				return true;
			}
		}
	}
	const acl_entry *everyone = find_entry(a, ACL_EVERYONE);
	return !in_group && everyone != NULL && (everyone->may & what) == what;
}

bool ext2_allowed(ext2_disk *e, const ext2_file *file, u32 what){
	static acl a;
	const u32 user = e->disk->user, owner = ext2_owner(file);
	if(user == 0 || owner == 0){
		return true;
	}
	if(owner == user){
		return ((e->disk->flags & VFS_FILE_OPEN) && !ext2_is_dir(file)) || ((file->i.mode >> 6) & what) == what;
	}
	if(!read_acl(e, file, ATTR_ACL, &a)){
		return false;
	}
	if(a.count > 0){
		return acl_allows(&a, user, group(file), what);
	}
	return ((file->i.mode >> ((group(file) == user) ? 3 : 0)) & what) == what;
}

vfs_file_status ext2_set_mode(ext2_disk *e, ext2_file *file, u32 mode){
	static acl a;
	if(!read_acl(e, file, ATTR_ACL, &a)){
		return vfs_file_error;
	}
	for(u32 part = 0; a.count > 0 && part < 3; part++){
		acl_entry *one = mode_entry(&a, part);
		if(one == NULL){
			return vfs_file_error;
		}
		one->may = (mode >> part * 3) & 7;
	}
	file->i.mode = (file->i.mode & MODE_TYPE) | mode;
	return (a.count > 0) ? write_acl(e, file, ATTR_ACL, &a) : vfs_file_ok;
}

vfs_file_status ext2_inherit(ext2_disk *e, const ext2_file *dir, ext2_file *file, u32 mode, u32 not){
	static acl a;
	if(!read_acl(e, dir, ATTR_NEW_ACL, &a)){
		return vfs_file_error;
	}
	if(a.count == 0){
		file->i.mode = (file->i.mode & MODE_TYPE) | (mode & ~not);
		return vfs_file_ok;
	}
	vfs_file_status status = ext2_is_dir(file) ? write_acl(e, file, ATTR_NEW_ACL, &a) : vfs_file_ok;
	for(u32 part = 0; part < 3; part++){
		acl_entry *one = mode_entry(&a, part);
		if(one == NULL){
			return vfs_file_error;
		}
		one->may &= mode >> part * 3;
		mode = (mode & ~(7u << part * 3)) | (u32)one->may << part * 3;
	}
	file->i.mode = (file->i.mode & MODE_TYPE) | mode;
	return (status == vfs_file_ok) ? write_acl(e, file, ATTR_ACL, &a) : status;
}

int ext2_get_shares(ext2_disk *e, const ext2_file *file, vfs_share *to, size_t max){
	static acl a;
	size_t count = 0;
	for(u8 kind = ATTR_ACL; kind <= (ext2_is_dir(file) ? ATTR_NEW_ACL : ATTR_ACL); kind++){
		if(!read_acl(e, file, kind, &a)){
			return -1;
		}
		const acl_entry *limit = find_entry(&a, ACL_LIMIT);
		for(u32 i = 0; i < a.count; i++){
			if(a.entries[i].what != ACL_USER){
				continue;
			}
			size_t at = 0;
			while(at < count && to[at].user != a.entries[i].id){
				at++;
			}
			if(at == max){
				return count;
			}
			if(at == count){
				to[count++] = (vfs_share){ .user = a.entries[i].id };
			}
			// (if it's only for new ones, that's all that it says)
			to[at].may |= (kind == ATTR_ACL) ? (a.entries[i].may & ((limit != NULL) ? limit->may : 7)) : VFS_SHARE_NEW;
		}
	}
	return count;
}

// Make a list with these users, and the groups that were in the old one
static bool make_acl(const ext2_file *file, const acl *old, const vfs_share *shares, size_t count, u32 needs, acl *to){
	u32 own = (file->i.mode >> 3) & 7, limit = 0;
	to->count = 0;
	to->entries[to->count++] = (acl_entry){ .what = ACL_OWNER, .may = (file->i.mode >> 6) & 7 };
	for(u32 last = 0; ; ){ // (in the order of their numbers)
		const vfs_share *next = NULL;
		for(size_t i = 0; i < count; i++){
			if((shares[i].may & needs) == needs && shares[i].user > last && (next == NULL || shares[i].user < next->user)){
				next = &shares[i];
			}
		}
		if(next == NULL){
			break;
		}
		last = next->user;
		limit |= next->may & 7;
		to->entries[to->count++] = (acl_entry){ .what = ACL_USER, .may = next->may & 7, .id = last };
	}
	for(u32 i = 0; i < old->count; i++){
		own = (old->entries[i].what == ACL_GROUP) ? old->entries[i].may : own;
	}
	to->entries[to->count++] = (acl_entry){ .what = ACL_GROUP, .may = own };
	for(u32 i = 0; i < old->count; i++){
		if(old->entries[i].what == ACL_OTHER_GROUP){
			if(to->count > ACL_MAX - 3){
				return false;
			}
			limit |= old->entries[i].may;
			to->entries[to->count++] = old->entries[i];
		}
	}
	if(to->count > 2){
		to->entries[to->count++] = (acl_entry){ .what = ACL_LIMIT, .may = limit | own };
	}
	to->entries[to->count++] = (acl_entry){ .what = ACL_EVERYONE, .may = file->i.mode & 7 };
	return true;
}

bool ext2_good_shares(const ext2_file *file, const vfs_share *shares, size_t count){
	for(size_t i = 0; i < count; i++){
		if(shares[i].user == 0 || (shares[i].may & ~(7u | VFS_SHARE_NEW)) != 0 || ((shares[i].may & VFS_SHARE_NEW) && !ext2_is_dir(file))){
			return false;
		}
		for(size_t j = 0; j < i; j++){
			if(shares[j].user == shares[i].user){
				return false;
			}
		}
	}
	return count <= VFS_SHARES_MAX;
}

vfs_file_status ext2_set_shares(ext2_disk *e, ext2_file *file, const vfs_share *shares, size_t count){
	static acl old, new;
	vfs_file_status status = vfs_file_ok;
	for(u8 kind = ATTR_NEW_ACL; status == vfs_file_ok && kind >= ATTR_ACL; kind--){ // (the second changes the mode)
		if(kind == ATTR_NEW_ACL && !ext2_is_dir(file)){
			continue;
		}
		if(!read_acl(e, file, kind, &old)){
			return vfs_file_error;
		}
		if(!make_acl(file, &old, shares, count, (kind == ATTR_ACL) ? 0 : VFS_SHARE_NEW, &new)){
			return vfs_file_full;
		}
		if(kind == ATTR_ACL){
			const u32 middle = mode_entry(&new, 1)->may;
			file->i.mode = (file->i.mode & ~(7u << 3)) | middle << 3;
		}
		new.count = (new.count > 3) ? new.count : 0; // (then the mode says it all)
		status = write_acl(e, file, kind, &new);
	}
	return status;
}

bool ext2_can_remove(ext2_disk *e, const ext2_file *dir, const ext2_file *file){
	if(!ext2_allowed(e, dir, MAY_WRITE | MAY_RUN)){
		return false;
	}
	const u32 user = e->disk->user, owner = ext2_owner(dir);
	return (owner != 0 && !(dir->i.mode & MODE_STICKY)) || owner == user || ext2_is_owner(e, file);
}
