//              ---- test.c ----
// this source code (making up part of the test of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// test IMAGE [WRITES]: start using this disk, as the driver does, and finish with it again. WRITES is how many blocks can be written before
// the computer "stops". Returns 0: it can be written to, 1: it can only be read, 2: it can't be used, 3: it stopped. (test.py uses this)
// test IMAGE change SEED WRITES MOST LOG: make random changes until it stops. MOST is how many blocks can be changed before the journal has to
// have them. LOG is where to say what was done
// test IMAGE check SEED LOG: is everything on it as it was after one of those changes, that isn't before the last sync ?

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ext2.h"

static int image;
static long left = -1;
static const char *log_path;
static u32 random_state;

static u32 random_number(u32 below){
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state % below;
}

// What's been written since the last sync. A disk can do those in any order, so if it stops, any of them could be there
#define UNSAFE_MAX 4096
static struct {
	u64 at;
	size_t size;
	u8 *data; // what was there
} unsafe[UNSAFE_MAX];
static size_t unsafe_count;
static bool any_order;

static void stopped(void);

bool fs_disk_read(fs_disk *disk, u64 block, u32 count, void *to){
	const size_t size = (size_t)count * disk->block_size;
	return block + count <= disk->blocks && pread(image, to, size, block * disk->block_size) == (ssize_t)size;
}

bool fs_disk_write(fs_disk *disk, u64 block, u32 count, const void *from){
	const size_t size = (size_t)count * disk->block_size;
	if(!disk->writable){
		printf("WRONG: it wrote to a disk that's read-only\n");
		exit(9);
	}
	if(left == 0){
		stopped();
	}
	left -= (left > 0);
	if(any_order){
		if(unsafe_count == UNSAFE_MAX){
			printf("WRONG: that's a lot without a sync\n");
			exit(9);
		}
		u8 *was = malloc(size);
		if(pread(image, was, size, block * disk->block_size) != (ssize_t)size){
			exit(9);
		}
		unsafe[unsafe_count].at = block * disk->block_size;
		unsafe[unsafe_count].size = size;
		unsafe[unsafe_count++].data = was;
	}
	return block + count <= disk->blocks && pwrite(image, from, size, block * disk->block_size) == (ssize_t)size;
}

bool fs_disk_sync(fs_disk *disk){
	(void)disk;
	if(left == 0){ // (this is when what's written last is there, and what it needs might not be)
		stopped();
	}
	left -= (left > 0);
	while(unsafe_count > 0){
		free(unsafe[--unsafe_count].data);
	}
	return true;
}

vfs_file_status fs_link(size_t end, const char *to, size_t length){
	(void)end;
	(void)to;
	(void)length;
	return vfs_file_link;
}

// ---- Random changes ----

#define FILES 14
#define DIRS 3
#define CHANGES 400
#define WRITE_MAX 16384
typedef struct {
	bool there;
	u32 id; // what's in it depends on this
	u32 size;
	u32 mode;
} model_file;
// What there should be. The files are /dN/fM, and the directories can go too
typedef struct {
	bool dirs[DIRS];
	model_file files[DIRS][FILES];
} model;

typedef enum { ADD, REWRITE, DELETE, RENAME, MAKE_DIR, DELETE_DIR, SET_MODE, SYNC } change_kind;
typedef struct {
	change_kind kind;
	u32 dir, file, to_dir, to_file, count, mode;
} change;

static struct {
	u32 synced, started; // how many changes were safe, and had been started
	u8 status[CHANGES];
} done;

static change next_change(void){
	static const u8 kinds[] = { ADD, ADD, ADD, ADD, ADD, ADD, ADD, ADD, ADD, ADD, REWRITE, REWRITE, DELETE, DELETE, DELETE, RENAME, RENAME, MAKE_DIR,
		MAKE_DIR, DELETE_DIR, SET_MODE, SYNC };
	static u32 dir, file;
	const change_kind kind = kinds[random_number(sizeof(kinds))];
	if(random_number(4) == 0){ // (usually it's the same one again, so some of them are large)
		dir = random_number(DIRS);
		file = random_number(FILES);
	}
	return (change){ kind, dir, file, random_number(DIRS), random_number(FILES), 1 + random_number(WRITE_MAX), random_number(01000) };
}

static u8 content(u32 id, u32 at){
	return (at < 4) ? id >> (at * 8) : (id * 7 + at * 13 + (at >> 8) * 5);
}

static void name(char *to, u32 dir, u32 file){
	sprintf(to, "d%u/f%u", (unsigned)dir, (unsigned)file);
}

// What it should have done, if it could
static void do_model(model *m, const change *c, u32 number, vfs_file_status status){
	model_file *f = &m->files[c->dir][c->file];
	if(status != vfs_file_ok){
		if(status == vfs_file_full && c->kind == REWRITE && f->there){
			f->size = 0; // (that was done first)
		}
		return;
	}
	if(c->kind == ADD || c->kind == REWRITE){
		if(!f->there || c->kind == REWRITE || f->size == 0){
			const u32 mode = f->there ? f->mode : 0644;
			*f = (model_file){ true, number + 1, 0, mode };
		}
		f->size += c->count;
	}else if(c->kind == DELETE){
		f->there = false;
	}else if(c->kind == RENAME){
		model_file *to = &m->files[c->to_dir][c->to_file];
		if(to != f){
			*to = *f;
			f->there = false;
		}
	}else if(c->kind == MAKE_DIR || c->kind == DELETE_DIR){
		m->dirs[c->dir] = (c->kind == MAKE_DIR);
	}else if(c->kind == SET_MODE){
		f->mode = c->mode;
	}
}

static vfs_file_status do_change(fs_disk *disk, const model *m, const change *c, u32 number){
	static struct {
		vfs_file_ask ask;
		char data[WRITE_MAX];
	} a;
	const model_file *f = &m->files[c->dir][c->file];
	u64 size;
	memset(&a.ask, 0, sizeof(a.ask));
	name(a.ask.path, c->dir, c->file);
	if(c->kind == ADD || c->kind == REWRITE){
		const bool again = !f->there || c->kind == REWRITE || f->size == 0;
		a.ask.flags = VFS_FILE_CREATE | ((c->kind == REWRITE) ? VFS_FILE_TRUNCATE : 0);
		a.ask.offset = again ? 0 : f->size;
		a.ask.count = c->count;
		for(u32 i = 0; i < c->count; i++){
			a.data[i] = content(again ? number + 1 : f->id, a.ask.offset + i);
		}
	}else if(c->kind == DELETE){
		a.ask.flags = VFS_FILE_DELETE;
	}else if(c->kind == RENAME){
		a.ask.flags = VFS_FILE_RENAME;
		name(a.data, c->to_dir, c->to_file);
		a.ask.count = strlen(a.data) + 1;
	}else if(c->kind == MAKE_DIR || c->kind == DELETE_DIR){
		a.ask.flags = VFS_FILE_DIRECTORY | ((c->kind == MAKE_DIR) ? VFS_FILE_CREATE : VFS_FILE_DELETE);
		sprintf(a.ask.path, "d%u", (unsigned)c->dir);
	}else if(c->kind == SET_MODE){
		a.ask.flags = VFS_FILE_MODE;
		a.ask.offset = c->mode;
	}else{
		return (ext2_tidy(disk) && fs_disk_sync(disk)) ? vfs_file_ok : vfs_file_error;
	}
	return ext2_write(disk, &a.ask, &size);
}

static void save(void){
	FILE *f = fopen(log_path, "wb");
	if(f == NULL || fwrite(&done, sizeof(done), 1, f) != 1 || fclose(f) != 0){
		exit(9);
	}
}

// Any of those could be there, or not. (Put back what was there before some of them, from the last)
static void stopped(void){
	const u32 keep = random_number(101); // (%)
	while(unsafe_count > 0){
		unsafe_count--;
		if(random_number(100) >= keep
		   && pwrite(image, unsafe[unsafe_count].data, unsafe[unsafe_count].size, unsafe[unsafe_count].at) != (ssize_t)unsafe[unsafe_count].size){
			exit(9);
		}
	}
	if(log_path != NULL){
		save();
	}
	exit(3);
}

static int make_changes(fs_disk *disk, u32 seed){
	static model m;
	u32 from = seed;
	any_order = true;
	for(u32 i = 0; i < CHANGES; i++){
		const u32 other = random_state; // (the same changes, however much is written)
		random_state = from;
		const change c = next_change();
		from = random_state;
		random_state = other;
		done.status[i] = vfs_file_ok; // (if it stops in this one, it could still have been done)
		done.started = i + 1;
		const vfs_file_status status = do_change(disk, &m, &c, i);
		if(status == vfs_file_error || !disk->writable){
			printf("WRONG: change %u failed\n", (unsigned)i);
			return 9;
		}
		done.status[i] = status;
		do_model(&m, &c, i, status);
		if(c.kind == SYNC || (random_number(40) == 0 && ext2_tidy(disk) && fs_disk_sync(disk))){
			done.synced = i + 1;
		}
	}
	stopped();
	return 0;
}

static void look(fs_disk *disk, model *m){
	static u8 data[1 << 20];
	char path[32];
	for(u32 d = 0; d < DIRS; d++){
		u32 count = 0;
		u64 size = 0;
		sprintf(path, "d%u", (unsigned)d);
		m->dirs[d] = (ext2_read(disk, path, 0, data, &count, &size) == vfs_file_is_directory);
		for(u32 i = 0; i < FILES; i++){
			model_file *f = &m->files[d][i];
			name(path, d, i);
			count = sizeof(data);
			const vfs_file_status status = ext2_read(disk, path, 0, data, &count, &size);
			*f = (model_file){ .there = (status == vfs_file_ok) };
			if(status == vfs_file_not_found){
				continue;
			}
			ext2_file file;
			if(status != vfs_file_ok || size != count || ext2_find(disk->fs, path, strlen(path), &file) != 1){
				printf("WRONG: %s can't be read\n", path);
				exit(9);
			}
			f->size = size;
			f->mode = file.i.mode & 0777;
			// (one that's shorter than its id only has some of it)
			for(u32 at = 0; at < 4 && at < size; at++){
				f->id |= (u32)data[at] << (at * 8);
			}
			for(u32 at = 0; at < size && size >= 4; at++){
				if(data[at] != content(f->id, at)){
					printf("WRONG: %s (%u bytes) has something else in it at %u\n", path, (unsigned)size, (unsigned)at);
					exit(9);
				}
			}
		}
	}
}

static bool same(const model *a, const model *b){
	for(u32 d = 0; d < DIRS; d++){
		if(a->dirs[d] != b->dirs[d]){
			return false;
		}
		for(u32 i = 0; i < FILES; i++){
			const model_file *x = &a->files[d][i], *y = &b->files[d][i];
			const u32 known = (x->size >= 4) ? 0xFFFFFFFF : (1u << (x->size * 8)) - 1;
			if(x->there != y->there || (x->there && (x->size != y->size || (x->mode & 0777) != (y->mode & 0777) || ((x->id ^ y->id) & known) != 0))){
				return false;
			}
		}
	}
	return true;
}

static void say_differences(const model *found, const model *m, u32 after){
	for(u32 d = 0; d < DIRS; d++){
		for(u32 i = 0; i < FILES; i++){
			const model_file *x = &found->files[d][i], *y = &m->files[d][i];
			if(x->there != y->there || x->size != y->size || x->id != y->id){
				printf("after %u, d%u/f%u should be (%d, id %u, %u bytes), not (%d, id %u, %u bytes)\n", (unsigned)after, (unsigned)d, (unsigned)i,
					y->there, (unsigned)y->id, (unsigned)y->size, x->there, (unsigned)x->id, (unsigned)x->size);
			}
		}
	}
}

static int check_changes(fs_disk *disk, u32 seed){
	static model found, m;
	FILE *f = fopen(log_path, "rb");
	if(f == NULL || fread(&done, sizeof(done), 1, f) != 1){
		return 9;
	}
	fclose(f);
	look(disk, &found);
	random_state = seed;
	for(u32 i = 0; i <= done.started; i++){
		if(i >= done.synced && same(&found, &m)){
			printf("as it was after %u (%u to %u)\n", (unsigned)i, (unsigned)done.synced, (unsigned)done.started);
			return 0;
		}
		if(i + 1 >= done.started){
			say_differences(&found, &m, i);
		}
		if(i < CHANGES){
			const change c = next_change();
			// (making it empty first can be done separately)
			if(i + 1 >= done.synced && c.kind == REWRITE && m.files[c.dir][c.file].there){
				model empty = m;
				empty.files[c.dir][c.file].size = 0;
				if(same(&found, &empty)){
					printf("%u was half done\n", (unsigned)i);
					return 0;
				}
			}
			// (the one that it stopped in could have done all of it)
			do_model(&m, &c, i, done.status[i]);
		}
	}
	printf("WRONG: it isn't as it was after any of changes %u to %u\n", (unsigned)done.synced, (unsigned)done.started);
	return 9;
}

int main(int argc, char **argv){
	const bool changes = (argc == 7 && strcmp(argv[2], "change") == 0), checks = (argc == 5 && strcmp(argv[2], "check") == 0);
	struct stat s;
	u8 super[1024];
	char label[17] = "";
	const bool readonly = (argc == 3 && strcmp(argv[2], "readonly") == 0);
	image = (argc >= 2) ? open(argv[1], O_RDWR) : -1;
	if(image < 0 || fstat(image, &s) != 0){
		return 9;
	}
	left = (argc == 3 && !readonly) ? atol(argv[2]) : -1;
	fs_disk disk = { .blocks = s.st_size / 512, .block_size = 512, .writable = !readonly };
	if(pread(image, super, sizeof(super), SUPER_AT) != sizeof(super) || !ext2_is_ours(&disk, super, label) || !ext2_start(&disk)){
		return 2;
	}
	if(changes){
		ext2_disk *e = disk.fs;
		const u32 seed = atol(argv[3]);
		if(e->journal == NULL || !disk.writable){
			return 2;
		}
		left = atol(argv[4]);
		e->journal->most = atol(argv[5]);
		log_path = argv[6];
		random_state = seed * 31 + left + 1;
		return make_changes(&disk, seed);
	}
	if(checks){
		log_path = argv[4];
		return check_changes(&disk, atol(argv[3]));
	}
	if(!ext2_tidy(&disk)){
		return 1;
	}
	return disk.writable ? 0 : 1;
}
