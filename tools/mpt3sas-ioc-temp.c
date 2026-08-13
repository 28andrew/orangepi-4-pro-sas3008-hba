/* Read the SAS3008 IOC temperature via /dev/mpt3ctl (MPT3COMMAND ioctl),
 * MPI2 Config request for IO Unit Page 7.
 *   gcc -O2 -o mpt3sas-ioc-temp mpt3sas-ioc-temp.c && sudo ./mpt3sas-ioc-temp
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

struct mpt3_ioctl_header {
	uint32_t ioc_number;
	uint32_t port_number;
	uint32_t max_data_size;
};

struct mpt3_ioctl_command {
	struct mpt3_ioctl_header hdr;
	uint32_t timeout;
	void *reply_frame_buf_ptr;
	void *data_in_buf_ptr;
	void *data_out_buf_ptr;
	void *sense_data_ptr;
	uint32_t max_reply_bytes;
	uint32_t data_in_size;
	uint32_t data_out_size;
	uint32_t max_sense_bytes;
	uint32_t data_sge_offset;
	uint8_t mf[1];   /* must stay [1]: the ioctl number encodes sizeof() */
};

#define MPT3COMMAND _IOWR('L', 20, struct mpt3_ioctl_command)
#define MF_ROOM 128  /* extra space we actually allocate for the request */

/* MPI2 config request, fixed part (through PageAddress, no SGE) = 0x1C bytes */
struct mpi2_config_req {
	uint8_t  action;        /* 0x00 */
	uint8_t  sgl_flags;
	uint8_t  chain_offset;
	uint8_t  function;      /* 0x04 = CONFIG */
	uint16_t ext_page_length;
	uint8_t  ext_page_type;
	uint8_t  msg_flags;
	uint8_t  vp_id;
	uint8_t  vf_id;
	uint16_t reserved1;
	uint8_t  reserved2;
	uint8_t  proxy_vf_id;
	uint16_t reserved4;
	uint32_t reserved3;
	/* page header */
	uint8_t  page_version;  /* 0x14 */
	uint8_t  page_length;
	uint8_t  page_number;
	uint8_t  page_type;
	uint32_t page_address;  /* 0x18 */
	/* PageBufferSGE follows at 0x1C; kernel builds it from data bufs */
} __attribute__((packed));

#define SGE_OFFSET_DWORDS (0x1C / 4)

static int do_config(int fd, struct mpi2_config_req *req,
		     uint8_t *reply, uint8_t *data_in, uint32_t data_in_size)
{
	uint8_t buf[sizeof(struct mpt3_ioctl_command) + MF_ROOM];
	struct mpt3_ioctl_command *cmd = (struct mpt3_ioctl_command *)buf;
	memset(buf, 0, sizeof(buf));
	cmd->hdr.ioc_number = 0;
	cmd->hdr.port_number = 0;
	cmd->hdr.max_data_size = sizeof(buf);
	cmd->timeout = 10;
	cmd->reply_frame_buf_ptr = reply;
	cmd->max_reply_bytes = 64;
	cmd->data_in_buf_ptr = data_in_size ? data_in : NULL;
	cmd->data_in_size = data_in_size;
	cmd->data_sge_offset = SGE_OFFSET_DWORDS;
	memcpy(cmd->mf, req, sizeof(*req));
	if (ioctl(fd, MPT3COMMAND, cmd) < 0) {
		perror("MPT3COMMAND");
		return -1;
	}
	uint16_t ioc_status = (uint16_t)(reply[0x0E] | (reply[0x0F] << 8)) & 0x7FFF;
	if (ioc_status != 0) {
		fprintf(stderr, "IOCStatus 0x%04x\n", ioc_status);
		return -1;
	}
	return 0;
}

int main(void)
{
	int fd = open("/dev/mpt3ctl", O_RDWR);
	if (fd < 0) { perror("/dev/mpt3ctl"); return 1; }

	uint8_t reply[64];
	struct mpi2_config_req req;

	/* direct READ_CURRENT with a generous buffer; some SAS3 firmware
	 * rejects the zero-length SGE of a separate PAGE_HEADER step through
	 * the ctl passthrough, so skip it and supply the expected length */
	uint32_t nbytes = 48;             /* IO Unit Page 7 is < 48 bytes */
	uint8_t *page = calloc(1, nbytes);
	memset(&req, 0, sizeof(req)); memset(reply, 0, sizeof(reply));
	req.function = 0x04;              /* MPI2_FUNCTION_CONFIG */
	req.action = 0x01;                /* PAGE_READ_CURRENT */
	req.page_type = 0x00;             /* IO_UNIT */
	req.page_number = 7;
	req.page_length = nbytes / 4;     /* in dwords */
	if (do_config(fd, &req, reply, page, nbytes)) return 1;

	uint16_t temp = (uint16_t)(page[0x10] | (page[0x11] << 8));
	uint8_t units = page[0x12];
	const char *u = units == 2 ? "C" : units == 1 ? "F" : "?(not present)";
	printf("SAS3008 IOC temperature: %u %s\n", temp, u);
	return 0;
}
