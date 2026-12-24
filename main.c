//              ---- main.c ----
// this source code (making up part of the EXT2 driver)
// is copyright 2008 ScottNZ LTD, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

// A driver for ext2, which Linux has. ext3 and ext4 are only for us if they don't have anything
// that we'd get wrong: an ext3 that was finished with properly can be written to as well

// TODO: files have owners, and who can use them, but we don't look at that. (What we make is root's)
// TODO: symbolic links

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
	};
	return fs_driver_main(&driver);
}
