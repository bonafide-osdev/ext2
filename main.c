#include "types.h"
#include "diag.h"
#include "os.h"
#include "malloc.h"
#include "uvfs.h"

#define ext2_superblock_magic 0xEF53

typedef struct{
  unsigned long  s_inodes_count;
  unsigned long  s_blocks_count;
  unsigned long  s_r_blocks_count;
  unsigned long  s_free_blocks_count;
  unsigned long  s_free_inodes_count;
  unsigned long  s_first_data_block;
  unsigned long  s_log_block_size;
  long           s_log_frag_size;
  unsigned long  s_blocks_per_group;
  unsigned long  s_frags_per_group;
  unsigned long  s_inodes_per_group;
  unsigned long  s_mtime;
  unsigned long  s_wtime;
  unsigned short s_mnt_count;
  short          s_max_mnt_count;
  unsigned short s_magic;
  unsigned short s_state;
  unsigned short s_errors;
  unsigned short s_pad;
  unsigned long  s_lastcheck;
  unsigned long  s_checkinterval;
  unsigned long  s_reserved[238];
} ext2_superblock;

static thread_num vfs;

void entry(void){
	u32 code;
	thread_num sender;
	detectfs_request request;
	
	set_ipc_name("FS-EXT2");
	
	vfs = get_vfs();
	
	char name[] = "ext2";
	send_ipc(vfs, CODE_vfs_add_fs, name, sizeof(name), NULL, 0);  //let vfs know we exist (i wouldnt send it something its not meant to know)
	
	while(1){
		receive_ipc(&sender, &code, &request, sizeof(detectfs_request), NULL, 0);
		if(code == CODE_vfs_detect_fs){
			u32 lba = 2;
			
			char *buffer = (char *) malloc(1024);
			if (request.device_handler.pid == INVALID_PID || request.device_handler.tid == INVALID_TID)
			{
				dprintf("Invalid device handler!\n");
				send_ipc(sender, 0, NULL, 0, NULL, 0);
				free(buffer);
				continue;
			}
			send_ipc(request.device_handler, request.readcode, &lba, 4, NULL, 0);
			receive_ipc_from(request.device_handler, &code, buffer, 512, NULL, 0);
			
			if(((ext2_superblock *)buffer)->s_magic == ext2_superblock_magic){
				send_ipc(sender, 1, NULL, 0, NULL, 0);
			}else{
				dprintf("ext2: 0x%x != magic (0xEF53)\n", (int)((ext2_superblock *)buffer)->s_magic);
				send_ipc(sender, 0, NULL, 0, NULL, 0);
			}
			free(buffer);
			
		}else{
			dprintf("ext2: unknown IPC code 0x%x\n", (int)code);
		}
	}
}
