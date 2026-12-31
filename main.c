//              ---- main.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2008 Scott Parlane, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

// A driver for ext2, which Linux has, and ext3. (What's in an ext3's journal is used if it wasn't finished with, but we don't write
// to it yet: it's empty while we have the disk.) An ext4 is only for us if it doesn't have anything that we'd get wrong

#include "ext2.h"

int main(void){
	static const fs_driver driver = {
		.name = "EXT2",
		.type = "ext2",
		.check_at = SUPER_AT,
		.check_size = sizeof(ext2_super),
		.is_ours = ext2_is_ours,
		.start = ext2_start,
		.read = ext2_read,
		.list = ext2_list,
		.write = ext2_write,
		.tidy = ext2_tidy,
		.links = true,
		.owners = true,
	};
	return fs_driver_main(&driver);
}
