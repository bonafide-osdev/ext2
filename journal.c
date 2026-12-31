//              ---- journal.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// ext3's journal. A change is written there first, as a list of whole blocks and where they go, with a commit after it. Only then is it
// written to where it goes. So if the computer stops, what has a commit is done again, and the rest never happened. (All of its
// numbers are big endian, unlike everything else on the disk)

#include "stdio.h"
#include "stdlib.h"
#include "string.h"
#include "time.h"

#include "ext2.h"

#define JOURNAL_MAGIC 0xC03B3998
enum { JOURNAL_BLOCKS = 1, JOURNAL_COMMIT, JOURNAL_SUPER_1, JOURNAL_SUPER_2, JOURNAL_REVOKED };
#define JOURNAL_CAN_REVOKE 1 // (feature_incompat) the only one that we know

typedef struct {
	u32 magic;
	u32 type;
	u32 sequence; // which change it's part of
} journal_header;

typedef struct {
	journal_header header;
	u32 block_size;
	u32 count; // of its blocks
	u32 first; // that isn't this one
	u32 sequence; // the first change that's in it
	u32 start; // and where (0: there aren't any)
	u32 error;
	// (JOURNAL_SUPER_2 only)
	u32 feature_compat, feature_incompat, feature_ro_compat;
} journal_super;

// (JOURNAL_BLOCKS) these are after the header, and the blocks themselves are after that block
typedef struct {
	u32 block; // where it goes
	u32 flags;
} journal_tag;
#define TAG_ESCAPED 1 // it started with JOURNAL_MAGIC, so that's 0 in the journal
#define TAG_SAME_ID 2 // (or there are 16 more bytes after this)
#define TAG_LAST 8

// (JOURNAL_REVOKED) the numbers of blocks, which aren't to be written by this change or any before it. (They were freed, and
// could be in a file now)
typedef struct {
	journal_header header;
	u32 size; // with this
	u32 blocks[];
} journal_revoked;

typedef struct {
	u32 block, sequence;
} revoked;

typedef struct {
	ext2_disk *e;
	ext2_file file;
	u32 first, count; // which blocks go around
	u32 end; // the first change that isn't all there
	revoked *revoked;
	size_t revoked_count, revoked_max;
	u32 written;
} journal;

static u32 big(u32 number){
	return __builtin_bswap32(number);
}

static bool read_block(journal *j, u32 index, void *to){
	const u32 block = ext2_find_block(j->e, &j->file, index);
	return block != 0 && block != NOTHING && ext2_read_blocks(j->e, block, 1, to);
}

static u32 after(const journal *j, u32 index, u32 count){
	return j->first + (index - j->first + count) % (j->count - j->first);
}

static bool is_before(u32 a, u32 b){
	return (s32)(a - b) < 0; // (they go around)
}

static bool add_revoked(journal *j, const journal_revoked *r, u32 sequence){
	const u32 size = big(r->size);
	if(size < sizeof(*r) || size > j->e->block_size){
		return false;
	}
	const size_t count = (size - sizeof(*r)) / sizeof(u32);
	if(j->revoked_count + count > j->revoked_max){
		const size_t max = (j->revoked_count + count) * 2;
		revoked *more = realloc(j->revoked, max * sizeof(*more));
		if(more == NULL){
			return false;
		}
		j->revoked = more;
		j->revoked_max = max;
	}
	for(size_t i = 0; i < count; i++){
		j->revoked[j->revoked_count++] = (revoked){ big(r->blocks[i]), sequence };
	}
	return true;
}

static int in_order(const void *a, const void *b){
	const revoked *x = a, *y = b;
	if(x->block != y->block){
		return (x->block < y->block) ? -1 : 1;
	}
	return (x->sequence == y->sequence) ? 0 : is_before(x->sequence, y->sequence) ? -1 : 1;
}

// Was it, by that change or a later one ?
static bool is_revoked(const journal *j, u32 block, u32 sequence){
	size_t low = 0, high = j->revoked_count; // (the last one for this block is just before where these meet)
	while(low < high){
		const size_t middle = (low + high) / 2;
		if(j->revoked[middle].block <= block){
			low = middle + 1;
		}else{
			high = middle;
		}
	}
	return low > 0 && j->revoked[low - 1].block == block && !is_before(j->revoked[low - 1].sequence, sequence);
}

static bool write_one(journal *j, u32 from, const journal_tag *tag, u32 sequence){
	static u32 data[BLOCK_MAX / sizeof(u32)];
	const u32 to = big(tag->block);
	if(is_revoked(j, to, sequence)){
		return true;
	}
	if(to >= j->e->super.blocks_count || !read_block(j, from, data)){
		return false;
	}
	if(big(tag->flags) & TAG_ESCAPED){
		data[0] = big(JOURNAL_MAGIC);
	}
	j->written++;
	return ext2_write_blocks(j->e, to, 1, data);
}

// The blocks that this one is a list of. Returns how many, or -1. (writes: write them too)
static int go_through_tags(journal *j, const u8 *list, u32 at, u32 sequence, bool writes){
	int count = 0;
	for(u32 offset = sizeof(journal_header); offset + sizeof(journal_tag) <= j->e->block_size; ){
		journal_tag tag;
		memcpy(&tag, list + offset, sizeof(tag));
		count++;
		if(writes && !write_one(j, after(j, at, count), &tag, sequence)){
			return -1;
		}
		if(big(tag.flags) & TAG_LAST){
			break;
		}
		offset += sizeof(tag) + ((big(tag.flags) & TAG_SAME_ID) ? 0 : 16);
	}
	return count;
}

// Look at each of the changes
typedef enum { FIND_END, FIND_REVOKED, WRITE } pass;
static bool go_through(journal *j, const journal_super *s, pass what){
	static u32 data[BLOCK_MAX / sizeof(u32)];
	const journal_header *h = (const journal_header *)data;
	u32 at = big(s->start), sequence = big(s->sequence);
	// (one that's damaged could go around for ever)
	for(u32 seen = 0; seen < j->count && (what == FIND_END || sequence != j->end); ){
		if(!read_block(j, at, data)){
			return false;
		}
		if(big(h->magic) != JOURNAL_MAGIC || big(h->sequence) != sequence){
			break; // (it's from longer ago)
		}
		int more = 0;
		if(big(h->type) == JOURNAL_BLOCKS){
			more = go_through_tags(j, (const u8 *)data, at, sequence, what == WRITE);
		}else if(big(h->type) == JOURNAL_COMMIT){
			sequence++;
		}else if(big(h->type) != JOURNAL_REVOKED){
			break;
		}else if(what == FIND_REVOKED && !add_revoked(j, (const journal_revoked *)data, sequence)){
			return false;
		}
		if(more < 0){
			return false;
		}
		seen += 1 + more;
		at = after(j, at, 1 + more);
	}
	if(what == FIND_END){
		j->end = sequence;
	}
	return what == FIND_END || sequence == j->end;
}

static bool check(const journal *j, const journal_super *s){
	const u32 type = big(s->header.type);
	if(big(s->header.magic) != JOURNAL_MAGIC || (type != JOURNAL_SUPER_1 && type != JOURNAL_SUPER_2) || big(s->block_size) != j->e->block_size
	   || j->first == 0 || j->count <= j->first + 1 || (u64)j->count * j->e->block_size > ext2_size(&j->file)
	   || (s->start != 0 && (big(s->start) < j->first || big(s->start) >= j->count))){
		printf("EXT2: its journal doesn't make sense\n");
		return false;
	}
	if(type == JOURNAL_SUPER_2 && (big(s->feature_incompat) & ~JOURNAL_CAN_REVOKE) != 0){
		printf("EXT2: its journal has something that we don't know (0x%x)\n", (unsigned)big(s->feature_incompat));
		return false;
	}
	return true;
}

static bool replay(journal *j, u32 *first_block, journal_super *s){
	if(!go_through(j, s, FIND_END) || !go_through(j, s, FIND_REVOKED)){
		return false;
	}
	if(j->revoked_count > 0){
		qsort(j->revoked, j->revoked_count, sizeof(*j->revoked), in_order);
	}
	// (until it's all written, and safe, the journal still says to do it again)
	if(!go_through(j, s, WRITE) || !fs_disk_sync(j->e->disk)){
		return false;
	}
	printf("EXT2: it wasn't finished with properly, so what's in its journal has been done again (changes: %u, blocks: %u)\n",
		(unsigned)(j->end - big(s->sequence)), (unsigned)j->written);
	s->sequence = big(j->end + 1);
	s->start = 0;
	const u32 block = ext2_find_block(j->e, &j->file, 0);
	return block != 0 && block != NOTHING && ext2_write_blocks(j->e, block, 1, first_block) && fs_disk_sync(j->e->disk);
}

bool ext2_replay(ext2_disk *e){
	static u32 first_block[BLOCK_MAX / sizeof(u32)];
	journal_super *s = (journal_super *)first_block;
	journal j = { .e = e };
	if(!(e->super.feature_compat & COMPAT_JOURNAL) || e->super.journal_inode == 0){
		printf("EXT2: its journal is on another disk\n");
		return false;
	}
	if(!ext2_read_inode(e, e->super.journal_inode, &j.file) || !ext2_is_file(&j.file) || (j.file.i.flags & FLAG_EXTENTS)
	   || !read_block(&j, 0, first_block)){
		printf("EXT2: couldn't read its journal\n");
		return false;
	}
	j.first = big(s->first);
	j.count = big(s->count);
	if(!check(&j, s)){
		return false;
	}
	const bool ok = (s->start == 0) || replay(&j, first_block, s);
	free(j.revoked);
	if(!ok){
		printf("EXT2: couldn't do what's in its journal\n");
	}
	// (they could all have been changed)
	ext2_forget(e, 0);
	return ok && !e->failed;
}

// ---- Files that weren't finished with ----

// It was deleted while something had it open, or it was being made shorter
static bool finish_orphan(ext2_disk *e, ext2_file *file){
	if(file->i.links_count > 0){
		file->i.dtime = 0;
		return (!ext2_is_file(file) || ext2_trim(e, file)) && ext2_write_inode(e, file, false);
	}
	const bool directory = ext2_is_dir(file);
	file->i.dtime = time(NULL);
	if(!ext2_free_blocks(e, file) || !ext2_free_attrs(e, file)){
		return false;
	}
	file->i.blocks = 0;
	if(!ext2_write_inode(e, file, false)){
		return false;
	}
	ext2_free_inode(e, file->number, directory);
	return !e->failed;
}

// (ext2_read_inode is only for what has a name)
static bool read_orphan(ext2_disk *e, u32 number, ext2_file *file){
	u8 *block;
	const u8 *from = ext2_raw_inode(e, number, &block);
	if(from == NULL){
		return false;
	}
	file->number = number;
	memcpy(&file->i, from, sizeof(file->i));
	return file->i.mode != 0 && !(file->i.flags & FLAG_EXTENTS);
}

bool ext2_finish_orphans(ext2_disk *e){
	u32 count = 0;
	bool ok = ext2_mark(e);
	while(ok && e->super.last_orphan != 0){
		ext2_file file;
		// (each is only there once, unless it's damaged)
		ok = count++ < e->super.inodes_count && read_orphan(e, e->super.last_orphan, &file);
		const u32 next = ok ? file.i.dtime : 0;
		ok = ok && finish_orphan(e, &file);
		e->super.last_orphan = ok ? next : e->super.last_orphan;
	}
	if(!ok){
		ext2_damaged(e, "it has a file that couldn't be finished with");
	}else{
		printf("EXT2: finished with files that were being deleted or made shorter: %u\n", (unsigned)count);
	}
	e->changing = false;
	return ok && ext2_tidy(e->disk);
}
