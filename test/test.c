//              ---- test.c ----
// this source code (making up part of the test of the EXT2 driver)
// is copyright 2026 Scott Parlane
// SPDX-License-Identifier: GPL-3.0-only

// test IMAGE [WRITES]: start using this disk, as the driver does, and finish with it again. WRITES is how many blocks can be written before
// the computer "stops". Returns 0: it can be written to, 1: it can only be read, 2: it can't be used, 3: it stopped. (test.py uses this)

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ext2.h"

static int image;
static long left = -1;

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
		exit(3);
	}
	left -= (left > 0);
	return block + count <= disk->blocks && pwrite(image, from, size, block * disk->block_size) == (ssize_t)size;
}

bool fs_disk_sync(fs_disk *disk){
	(void)disk;
	return true;
}

vfs_file_status fs_link(size_t end, const char *to, size_t length){
	(void)end;
	(void)to;
	(void)length;
	return vfs_file_link;
}

int main(int argc, char **argv){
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
	if(!ext2_tidy(&disk)){
		return 1;
	}
	return disk.writable ? 0 : 1;
}
