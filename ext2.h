//              ---- ext2.h ----
// this source code (making up part of the EXT2 driver)
// is copyright 2008 Scott Parlane, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#ifndef ext2_h
#define ext2_h

#include "sys/types.h"
#include "vfs/driver.h"

// ---- what's on the disk ----

#define EXT2_MAGIC 0xEF53
#define SUPER_AT 1024 // (in bytes, whatever size the blocks are)

// state
#define STATE_VALID 1 // it was finished with properly
#define STATE_ERRORS 2

// rev_level
#define REV_OLD 0 // (it doesn't have what's after def_resgid)
#define REV_DYNAMIC 1

#define OLD_INODE_SIZE 128
#define OLD_FIRST_INODE 11
#define ROOT_INODE 2

// feature_compat
#define COMPAT_ATTRIBUTES 0x08 // there can be files with other attributes
#define COMPAT_JOURNAL 0x04 // it's an ext3
// feature_incompat: we can't use one that has any others
#define INCOMPAT_RECOVER 0x04 // what's in its journal has to be written before it's used
#define INCOMPAT_FILETYPE 0x02 // directory entries say what they're for
// feature_ro_compat: we can't write to one that has any others
#define RO_SPARSE_SUPER 0x01 // not every group has a copy of the superblock
#define RO_LARGE_FILE 0x02 // some file is 2 GiB or more

typedef struct {
	u32 inodes_count;
	u32 blocks_count;
	u32 r_blocks_count; // (kept for root)
	u32 free_blocks_count;
	u32 free_inodes_count;
	u32 first_data_block; // the one that the superblock's in
	u32 log_block_size; // (0 is 1024)
	u32 log_frag_size;
	u32 blocks_per_group;
	u32 frags_per_group;
	u32 inodes_per_group;
	u32 mtime; // when it was mounted
	u32 wtime; // and written
	u16 mnt_count;
	u16 max_mnt_count;
	u16 magic;
	u16 state;
	u16 errors; // what to do about them
	u16 minor_rev_level;
	u32 lastcheck;
	u32 checkinterval;
	u32 creator_os;
	u32 rev_level;
	u16 def_resuid;
	u16 def_resgid;
	// (REV_DYNAMIC only)
	u32 first_inode; // that isn't for something special
	u16 inode_size;
	u16 block_group_nr;
	u32 feature_compat; // (these don't matter if we don't know them)
	u32 feature_incompat;
	u32 feature_ro_compat;
	u8 uuid[16];
	char volume_name[16];
	char last_mounted[64];
	u32 algorithm_usage_bitmap;
	u8 prealloc[2];
	u16 reserved_groups;
	u8 journal_uuid[16];
	u32 journal_inode; // (COMPAT_JOURNAL) the file that it's in
	u32 journal_device; // (or it's on another disk)
	u32 last_orphan; // an inode that has something to be finished: its dtime is the next one
	u32 reserved[197];
} ext2_super;

typedef struct {
	u32 block_bitmap;
	u32 inode_bitmap;
	u32 inode_table;
	u16 free_blocks_count;
	u16 free_inodes_count;
	u16 used_dirs_count;
	u16 pad;
	u32 reserved[3];
} ext2_group;

// mode
#define MODE_TYPE 0xF000
#define MODE_FILE 0x8000
#define MODE_DIR 0x4000
#define MODE_LINK 0xA000

// flags
#define FLAG_IMMUTABLE 0x10
#define FLAG_APPEND 0x20
#define FLAG_INDEX 0x1000 // a directory that has an index. (We don't use or update that, so it's turned off)
#define FLAG_EXTENTS 0x80000 // (ext4's: what's in block isn't what we know)

#define DIRECT_BLOCKS 12
#define LEVELS 3 // of blocks that have the numbers of others
#define LINK_MAX 32000

typedef struct {
	u16 mode;
	u16 uid;
	u32 size;
	u32 atime;
	u32 ctime;
	u32 mtime;
	u32 dtime; // when it was deleted
	u16 gid;
	u16 links_count;
	u32 blocks; // how many it uses (of 512 bytes)
	u32 flags;
	u32 osd1;
	u32 block[DIRECT_BLOCKS + LEVELS];
	u32 generation;
	u32 file_acl; // a block with its other attributes
	u32 size_high; // (for files)
	u32 faddr;
	u32 fragment;
	u16 uid_high;
	u16 gid_high;
	u32 osd2;
} ext2_inode;

#define ATTR_MAGIC 0xEA020000
// which attribute
#define ATTR_ACL 2 // who can use it
#define ATTR_NEW_ACL 3 // (for a directory) and what's made in it
#define ATTR_MAX 1024 // (the most that we'd use of one)
typedef struct {
	u32 magic;
	u32 refcount; // how many inodes have it
	u32 blocks; // (always 1)
	u32 hash;
	u32 checksum; // (ext4's)
	u32 pad[3];
} ext2_attr;

// (its size is a multiple of 4)
typedef struct {
	u32 inode; // (0: there isn't one)
	u16 rec_len; // how far away the next one is
	u8 name_len;
	u8 file_type; // (without INCOMPAT_FILETYPE, 0)
	char name[];
} ext2_entry;

#define NAME_MAX_EXT2 255
#define TYPE_DIR 2

_Static_assert(sizeof(ext2_super) == 1024, "the superblock is 1024 bytes");
_Static_assert(sizeof(ext2_inode) == 128, "an inode is 128 bytes");
_Static_assert(sizeof(ext2_group) == 32, "a group descriptor is 32 bytes");

// ---- what we have ----

#define BLOCK_MAX 4096
#define CACHED 32
#define CACHED_JOURNAL 256 // (with a journal, those that have been changed stay until they're all written to it)
#define CHANGED_MAX 128 // when that is, if nothing else says so first
#define FREED_MAX 1024
#define NOTHING 0xFFFFFFFF // what a block's number is if we couldn't find it

// The order to write them in, so that nothing on the disk is about something that isn't there yet if the computer
// stops: blocks that nothing on the disk uses yet, what uses those, and then the inodes that use them all
typedef enum { WRITE_NEW, WRITE_OTHERS, WRITE_INODES } write_order;

typedef struct {
	u32 block; // (0: there isn't one here)
	bool changed;
	write_order order;
	u32 last_use;
	u8 *data;
} cached_block;

// Blocks that have been freed. Until the disk says so, they can't be used for something else
typedef struct {
	u32 first, count;
} freed_blocks;

// An ext3's journal, while we have the disk. (We only use the start of it, as it's empty again after each time)
#define JOURNAL_USED (CACHED_JOURNAL * 2 + 16)
typedef struct {
	u32 blocks[JOURNAL_USED]; // where they are. The first has what it says about itself
	u32 first; // the number (in the journal) of the one after that
	u32 sequence; // of the next change
	u32 most; // CHANGED_MAX
	freed_blocks freed[FREED_MAX];
	u32 freed_count;
	u32 freed_groups; // how many groups they're in
	bool in_group[]; // and which
} ext2_journal;

typedef struct {
	fs_disk *disk;
	ext2_super super;
	ext2_group *groups;
	bool *groups_changed; // which of the blocks that those are in
	u32 group_count;
	u32 block_size;
	u32 inode_size;
	bool changing; // are we in the middle of it ?
	bool marked; // does the disk say that we haven't ?
	bool failed; // did something go wrong that we can't undo ?
	cached_block *cache; // (not of what's in files)
	u32 cached;
	ext2_journal *journal; // NULL: there isn't one, or we can't write to it
	u32 uses;
} ext2_disk;

// An inode, in memory
typedef struct {
	u32 number;
	ext2_inode i;
} ext2_file;

// Where a directory's entry is
typedef struct {
	u32 block;
	u32 at;
	u32 before; // where the one before it in the block is (the same: there isn't one)
} ext2_place;

// super.c
bool ext2_is_ours(const fs_disk *disk, const void *data, char label[16]);
bool ext2_start(fs_disk *disk);
bool ext2_tidy(fs_disk *disk);
bool ext2_mark(ext2_disk *e); // we're about to change something
void ext2_count_free(ext2_disk *e); // the superblock says how much there is
u32 ext2_group_blocks(const ext2_disk *e); // how many blocks say where the groups are
void ext2_damaged(ext2_disk *e, const char *what); // it isn't how it should be, so don't write to it

// cache.c
// Get a block that isn't part of a file. It's only there until some others have been. NULL: it can't be read
u8 *ext2_get(ext2_disk *e, u32 block);
u8 *ext2_get_new(ext2_disk *e, u32 block); // the same, but it's all 0
void ext2_changed(ext2_disk *e, const u8 *data); // it needs to be written
void ext2_changed_inodes(ext2_disk *e, const u8 *data); // the same, for one that has inodes
// Write them all, in order. (It doesn't do anything if there's a journal: they're all changed at once)
bool ext2_flush(ext2_disk *e);
bool ext2_make_cache(ext2_disk *e, u32 count);
void ext2_forget(ext2_disk *e, u32 block); // it's not one of those any more (0: none of them are)
// Blocks that are part of files. from is NULL: it's all 0
bool ext2_read_blocks(ext2_disk *e, u32 block, u32 count, void *to);
bool ext2_write_blocks(ext2_disk *e, u32 block, u32 count, const void *from);

// journal.c
// (ext3) It wasn't finished with, so do what its journal says. false: we can't, so it can't be used
bool ext2_replay(ext2_disk *e);
// Then finish with the files that were being deleted, or made shorter. false: it's damaged
bool ext2_finish_orphans(ext2_disk *e);

bool ext2_open_journal(ext2_disk *e); // it's all right, so use it from now on. false: we can't
bool ext2_begin_journal(ext2_disk *e); // it's about to be used
bool ext2_commit(ext2_disk *e); // everything that's been changed is on the disk after this, or none of it
bool ext2_end_journal(ext2_disk *e); // it's empty now
// Has so much been changed that it has to be written before there's more ?
bool ext2_is_full(const ext2_disk *e);
// What was asked for has been done
bool ext2_end_change(ext2_disk *e);

// alloc.c
bool ext2_is_block(const ext2_disk *e, u32 block); // could it be part of a file ?
bool ext2_has_room(ext2_disk *e, u32 blocks); // (only between changes, as it could have to commit)
u32 ext2_new_block(ext2_disk *e, u32 near); // 0: there aren't any
void ext2_free_block(ext2_disk *e, u32 block);
void ext2_free_waiting(ext2_disk *e); // those that were waiting for the journal
u32 ext2_new_inode(ext2_disk *e, u32 parent, bool directory);
void ext2_free_inode(ext2_disk *e, u32 number, bool directory);

// owner.c
#define MAY_READ 4
#define MAY_WRITE 2
#define MAY_RUN 1 // (for a directory: use what's in it)
u32 ext2_owner(const ext2_file *file);
void ext2_set_owner(ext2_file *file, u32 user);
bool ext2_allowed(ext2_disk *e, const ext2_file *file, u32 what); // can whoever's asking do all of these ?
// Can they take this out of its directory ?
bool ext2_can_remove(ext2_disk *e, const ext2_file *dir, const ext2_file *file);
bool ext2_is_owner(const ext2_disk *e, const ext2_file *file); // can they say who else can use it ?

vfs_file_status ext2_set_mode(ext2_disk *e, ext2_file *file, u32 mode);
// Something new has its mode, but for what it gets from its directory. (Its inode has to have been written)
vfs_file_status ext2_inherit(ext2_disk *e, const ext2_file *dir, ext2_file *file, u32 mode, u32 not);
// Which other users can use it. Returns how many, or -1
int ext2_get_shares(ext2_disk *e, const ext2_file *file, vfs_share *to, size_t max);
bool ext2_good_shares(const ext2_file *file, const vfs_share *shares, size_t count); // do these make sense ?
vfs_file_status ext2_set_shares(ext2_disk *e, ext2_file *file, const vfs_share *shares, size_t count);

// attr.c
// Get one of a file's other attributes. Returns its size, 0: it doesn't have it, or -1
int ext2_get_attr(ext2_disk *e, const ext2_file *file, u8 kind, u8 *to, u32 max);
// Change it (size is 0: take it away). The inode has to be written after this
vfs_file_status ext2_set_attr(ext2_disk *e, ext2_file *file, u8 kind, const u8 *value, u32 size);
bool ext2_free_attrs(ext2_disk *e, ext2_file *file); // all of them (that aren't after the inode)

// inode.c
u8 *ext2_raw_inode(ext2_disk *e, u32 number, u8 **block); // all of it, and the block that it's in
bool ext2_read_inode(ext2_disk *e, u32 number, ext2_file *file);
bool ext2_write_inode(ext2_disk *e, const ext2_file *file, bool is_new);
u64 ext2_size(const ext2_file *file);
void ext2_set_size(ext2_disk *e, ext2_file *file, u64 size);
u64 ext2_max_size(const ext2_disk *e);
bool ext2_is_dir(const ext2_file *file);
bool ext2_is_file(const ext2_file *file);
bool ext2_is_link(const ext2_file *file);
// The link's what's up to end in a path: get where it goes, and tell VFS
vfs_file_status ext2_link(ext2_disk *e, const ext2_file *file, size_t end);
bool ext2_set_link(ext2_disk *e, ext2_file *file, const char *to, size_t length); // (it's new)
// Which block has this part of a file. 0: it's a hole (so it's all 0). NOTHING: we couldn't find out
u32 ext2_find_block(ext2_disk *e, const ext2_file *file, u32 index);
// The same, but it's made if it isn't there. (*made: it was, and what's in it needs to be written)
u32 ext2_make_block(ext2_disk *e, ext2_file *file, u32 index, bool *made);
bool ext2_free_blocks(ext2_disk *e, ext2_file *file); // all of them. (Its inode's written first)
bool ext2_trim(ext2_disk *e, ext2_file *file); // those that are after its end. (Its inode has to be written after this)

// dir.c
// Go through a directory. 1: carry on. 0: stop. -1: something's wrong
typedef int (*ext2_each)(ext2_disk *e, const ext2_entry *entry, const ext2_place *place, void *data);
int ext2_go_through(ext2_disk *e, const ext2_file *dir, ext2_each each, void *data);
// These return 1: it did it, 0: it isn't there, -1: something's wrong, NOT_ALLOWED: whoever's asking can't look
#define NOT_ALLOWED -2
int ext2_find_in(ext2_disk *e, const ext2_file *dir, const char *name, size_t length, u32 *number, ext2_place *place);
// (if there's a link before the end of it, VFS is told, and it isn't there)
int ext2_find(ext2_disk *e, const char *path, size_t length, ext2_file *file);
vfs_file_status ext2_not_found(int found); // what to say if ext2_find didn't
int ext2_is_empty(ext2_disk *e, const ext2_file *dir);
bool ext2_add_entry(ext2_disk *e, ext2_file *dir, const char *name, const ext2_file *file);
bool ext2_remove_entry(ext2_disk *e, ext2_file *dir, const ext2_place *place);
bool ext2_set_parent(ext2_disk *e, const ext2_file *dir, u32 parent); // change its ".."
bool ext2_make_dir(ext2_disk *e, ext2_file *dir, u32 parent); // put "." and ".." in it
int ext2_list(fs_disk *disk, const char *path, size_t first, vfs_file_entry *to, size_t max);

// file.c
vfs_file_status ext2_read(fs_disk *disk, const char *path, u64 offset, void *to, u32 *count, u64 *size);
vfs_file_status ext2_write(fs_disk *disk, const vfs_file_ask *ask, u64 *size);

#endif
