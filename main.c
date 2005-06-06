#include "types.h"
#include "diag.h"
#include "os.h"
#include "malloc.h"
#include "vfs/vfs.h"
#include "block.h"
#include "ext2.h"


static thread_num vfs;

void entry(void) {
	u32							code;
	thread_num					sender;
	device_details_t			request;
	struct superblock_t		*superblock;
	static char					name[] = "ext2";


	#ifdef DEBUG_EXT2_IPC
		printf_bochs("ext2: initializing\n");
	#endif

	set_ipc_name("FS-EXT2");

	vfs = get_vfs();

	/* let vfs know we exist (i wouldn't send it something its not meant to know) */
	send_ipc(vfs, VFS_dev_add_fs, name, sizeof(name), NULL, 0);

	while (1) {
		receive_ipc(&sender, &code, &request, sizeof(device_details_t), NULL, 0);
		switch (code) {
			case VFS_dev_detect_fs:
				#ifdef DEBUG_EXT2_IPC
					printf_bochs("ext2: checking for valid fs\n");
				#endif
				// Check to see that the device has a valid pid/tid
				if (request.handler.pid == INVALID_PID || request.handler.tid == INVALID_TID) {
					dprintf("EXT2: VFS_dev_detect_fs: Invalid device handler!\n");
					printf_bochs("EXT2: VFS_dev_detect_fs: Invalid device handler!\n");
					send_ipc(sender, 0, NULL, 0, NULL, 0);
				}
				// Everything looks good, so let's tell VFS that the specified device has an ext2 fs on it
				else {
					/* (the vfs waits for the answer: 1 when it is ext2) */
					superblock = ext2_read_super(&request);
					send_ipc(sender, superblock ? 1 : 0, NULL, 0, NULL, 0);
					ext2_free_super(superblock);
				}
				break;
			default:
				#ifdef DEBUG_EXT2_IPC
					dprintf("ext2: unknown IPC code 0x%x\n", (unsigned)code);
					printf_bochs("ext2: unknown IPC code 0x%x\n", (unsigned)code);
				#endif
				send_ipc(sender, 0, NULL, 0, NULL, 0);
				break;
		}

	}
}
