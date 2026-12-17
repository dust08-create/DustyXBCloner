#include "part_reader.h"
#include "../boot/xbox_krnl.h"
#include "../util/mem.h"

#define DXB_SECTOR_SIZE 512u
#define DXB_READ_CHUNK  (32u * 1024u)

static uint8_t g_sector_bounce[DXB_READ_CHUNK + DXB_SECTOR_SIZE];

static void format_part_path(uint32_t idx, char *buf, size_t cap) {
    static const char prefix[] = "\\Device\\Harddisk0\\Partition";
    size_t i = 0;
    while (prefix[i] != '\0' && i + 4u < cap) {
        buf[i] = prefix[i];
        i++;
    }
    if (idx >= 10u) {
        buf[i++] = (char)('0' + (idx / 10u));
        buf[i++] = (char)('0' + (idx % 10u));
    } else {
        buf[i++] = (char)('0' + idx);
    }
    buf[i] = '\0';
}

bool dxb_part_reader_open(dxb_part_reader_t *r, uint32_t partition_index) {
    dxb_memset(r, 0, sizeof(*r));
    if (dxb_kernel_thunks.NtOpenFile == NULL || dxb_kernel_thunks.NtReadFile == NULL) {
        return false;
    }

    char path_buf[48];
    format_part_path(partition_index, path_buf, sizeof(path_buf));
    uint16_t plen = (uint16_t)dxb_strlen(path_buf);

    XBOX_ANSI_STRING astr;
    astr.Length        = plen;
    astr.MaximumLength = (uint16_t)(plen + 1u);
    astr.Buffer        = path_buf;

    XBOX_OBJECT_ATTRIBUTES oa;
    oa.RootDirectory = NULL;
    oa.ObjectName    = &astr;
    oa.Attributes    = OBJ_CASE_INSENSITIVE;

    XBOX_IO_STATUS_BLOCK iosb;
    dxb_memset(&iosb, 0, sizeof(iosb));
    HANDLE h = NULL;

    NTSTATUS st = dxb_kernel_thunks.NtOpenFile(
        &h,
        FILE_READ_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        FILE_SYNCHRONOUS_IO_NONALERT);

    if (st != STATUS_SUCCESS || h == NULL) {
        return false;
    }
    r->handle          = h;
    r->partition_index = partition_index;
    r->open            = true;
    return true;
}

size_t dxb_part_reader_read(dxb_part_reader_t *r, uint64_t byte_offset, void *dst, size_t len) {
    if (r == NULL || !r->open || r->handle == NULL || dst == NULL || len == 0u) {
        return 0u;
    }
    if (len > DXB_READ_CHUNK) {
        len = DXB_READ_CHUNK;
    }

    /* Sector-align offset and length for raw partition NtReadFile */
    uint64_t aligned_off = byte_offset & ~((uint64_t)(DXB_SECTOR_SIZE - 1u));
    uint32_t head_skip   = (uint32_t)(byte_offset - aligned_off);
    uint32_t raw_len     = (uint32_t)((head_skip + len + (DXB_SECTOR_SIZE - 1u)) & ~(DXB_SECTOR_SIZE - 1u));
    if (raw_len > sizeof(g_sector_bounce)) {
        raw_len = (uint32_t)sizeof(g_sector_bounce);
        if (head_skip >= raw_len) {
            return 0u;
        }
        len = raw_len - head_skip;
    }

    XBOX_IO_STATUS_BLOCK iosb;
    dxb_memset(&iosb, 0, sizeof(iosb));
    int64_t off_arg = (int64_t)aligned_off;

    NTSTATUS st = dxb_kernel_thunks.NtReadFile(
        r->handle, NULL, NULL, NULL,
        &iosb, g_sector_bounce, raw_len, &off_arg);

    if (st != STATUS_SUCCESS || iosb.Information <= head_skip) {
        return 0u;
    }
    size_t avail = (size_t)(iosb.Information - head_skip);
    if (avail > len) {
        avail = len;
    }
    dxb_memcpy(dst, g_sector_bounce + head_skip, avail);
    return avail;
}

void dxb_part_reader_close(dxb_part_reader_t *r) {
    if (r != NULL && r->open && r->handle != NULL) {
        if (dxb_kernel_thunks.NtClose != NULL) {
            dxb_kernel_thunks.NtClose(r->handle);
        }
        r->handle = NULL;
        r->open   = false;
    }
}
