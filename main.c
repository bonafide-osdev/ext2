#include "types.h"
#include "diag.h"
#include "os.h"
#include "malloc.h"
#include "uvfs.h"
#include "block.h"
#include "ext2.h"


static thread_num vfs;

// (the device driver answers with code 1 when it has read the sectors)
bool disk_read(char *buffer, thread_num device_handler, u32 did, unsigned long long sector, u32 numsects) {

	u32						code;
	struct block_request	diskrequest;

	diskrequest.did      = did;
	diskrequest.sector   = sector;
	diskrequest.nbsector = numsects;
	diskrequest.buffer   = buffer;	/* (only meaningful to a driver in the same process) */

	send_ipc(device_handler, CODE_disk_read, &diskrequest, sizeof(struct block_request), NULL, 0);

	// (the reply can come from any of the driver's threads)
	device_handler.tid = INVALID_TID;
	receive_ipc_from(device_handler, &code, buffer, (numsects * 512), NULL, 0);

	return code == 1;
}



void entry(void) {
	u32							code;
	thread_num					sender;
	detectfs_request			request;
	struct superblock_t		*superblock;
	static char					name[] = "ext2";


	set_ipc_name("FS-EXT2");

	vfs = get_vfs();

	/* let vfs know we exist (i wouldn't send it something its not meant to know) */
	send_ipc(vfs, CODE_vfs_add_fs, name, sizeof(name), NULL, 0);

	while (1) {

		receive_ipc(&sender, &code, &request, sizeof(detectfs_request), NULL, 0);

		switch (code) {

			case CODE_vfs_detect_fs:
				if (request.device_handler.pid == INVALID_PID || request.device_handler.tid == INVALID_TID) {
					dprintf("EXT2: CODE_vfs_detect_fs: Invalid device handler!\n");
					printf_bochs("EXT2: CODE_vfs_detect_fs: Invalid device handler!\n");
					send_ipc(sender, 0, NULL, 0, NULL, 0);
				}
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
