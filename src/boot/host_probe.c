#include "handoff.h"
#include "xbox_krnl.h"
#include "../storage/part_table.h"
#include "../util/dev_log.h"
#include "../util/mem.h"

/* NV2A PCRTC_START register gives current display scanout offset in physical RAM */
#define NV2A_PCRTC_START_MMIO 0xFD600800u

static void build_partition_path(uint32_t index, char *buf, size_t cap) {
    static const char prefix[] = "\\Device\\Harddisk0\\Partition";
    size_t i = 0;
    while (prefix[i] != '\0' && i + 4 < cap) {
        buf[i] = prefix[i];
        i++;
    }
    if (index >= 10u) {
        buf[i++] = (char)('0' + (index / 10u));
        buf[i++] = (char)('0' + (index % 10u));
    } else {
        buf[i++] = (char)('0' + index);
    }
    buf[i] = '\0';
}

static size_t cstr_len(const char *s) {
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

void dxb_host_probe(oxos_handoff_block_t *out) {
    dxb_memset(out, 0, sizeof(*out));

    /* 1. Capture host XboxKrnlVersion */
    if (dxb_kernel_thunks.XboxKrnlVersion != NULL) {
        out->krnl_major = dxb_kernel_thunks.XboxKrnlVersion->Major;
        out->krnl_minor = dxb_kernel_thunks.XboxKrnlVersion->Minor;
        out->krnl_build = dxb_kernel_thunks.XboxKrnlVersion->Build;
        out->krnl_qfe   = dxb_kernel_thunks.XboxKrnlVersion->Qfe;
    }

    /* 2. Capture launch path from XeImageFileName */
    if (dxb_kernel_thunks.XeImageFileName != NULL &&
        dxb_kernel_thunks.XeImageFileName->Buffer != NULL) {
        size_t len = dxb_kernel_thunks.XeImageFileName->Length;
        if (len >= OXOS_LAUNCH_PATH_MAX) {
            len = OXOS_LAUNCH_PATH_MAX - 1u;
        }
        dxb_memcpy(out->launch_path, dxb_kernel_thunks.XeImageFileName->Buffer, len);
        out->launch_path[len] = '\0';
    }

    /* 3. Detect 64 MB vs 128 MB RAM via MmQueryStatistics */
    out->ram_total_bytes = 64u * 1024u * 1024u;
    if (dxb_kernel_thunks.MmQueryStatistics != NULL) {
        XBOX_MM_STATISTICS stats;
        dxb_memset(&stats, 0, sizeof(stats));
        stats.Length = sizeof(stats);
        if (dxb_kernel_thunks.MmQueryStatistics(&stats) == STATUS_SUCCESS &&
            stats.TotalPhysicalPages > 0u) {
            uint32_t bytes = stats.TotalPhysicalPages * 4096u;
            if (bytes >= 96u * 1024u * 1024u) {
                out->ram_total_bytes = 128u * 1024u * 1024u;
                out->flags |= OXOS_HANDOFF_FLAG_RAM_128MB;
            } else {
                out->ram_total_bytes = 64u * 1024u * 1024u;
            }
        }
    }

    /* 4. Capture active NV2A framebuffer physical address (mask upper NV2A flags) */
    {
        uint32_t fb_phys = 0u;
        volatile const uint32_t *pcrtc = (volatile const uint32_t *)NV2A_PCRTC_START_MMIO;
        fb_phys = (*pcrtc) & 0x07FFFFFFu;
        if (fb_phys == 0u && dxb_kernel_thunks.AvGetSavedDataAddress != NULL) {
            void *p = dxb_kernel_thunks.AvGetSavedDataAddress();
            if (p != NULL) {
                fb_phys = ((uint32_t)(uintptr_t)p) & 0x07FFFFFFu;
            }
        }
        if (fb_phys != 0u && fb_phys < out->ram_total_bytes) {
            out->fb_phys_addr = fb_phys;
            out->fb_width     = 640u;
            out->fb_height    = 480u;
            out->fb_pitch     = 640u * 4u;
            out->flags       |= OXOS_HANDOFF_FLAG_FB_VALID;
        }
    }

    /* 5. Read 256-byte EEPROM via SMBus 0xA8 */
    if (dxb_kernel_thunks.HalReadSMBusValue != NULL) {
        bool all_ok = true;
        for (uint32_t off = 0; off < OXOS_EEPROM_SIZE; off++) {
            ULONG val = 0;
            NTSTATUS st = dxb_kernel_thunks.HalReadSMBusValue(
                XBOX_SMBUS_EEPROM_ADDR, (UCHAR)off, 0u, &val);
            if (st != STATUS_SUCCESS) {
                all_ok = false;
                break;
            }
            out->eeprom[off] = (uint8_t)(val & 0xFFu);
        }
        if (all_ok) {
            out->flags |= OXOS_HANDOFF_FLAG_EEPROM_OK;
        }
    }

    /* 6. Probe \Device\Harddisk0\Partition0 .. Partition14 */
    out->partition_count = 0;
    uint8_t sector0[512];
    bool have_sector0 = false;
    dxb_memset(sector0, 0, sizeof(sector0));

    if (dxb_kernel_thunks.NtOpenFile != NULL &&
        dxb_kernel_thunks.NtDeviceIoControlFile != NULL &&
        dxb_kernel_thunks.NtClose != NULL) {
        for (uint32_t idx = 0; idx < OXOS_MAX_PARTITIONS; idx++) {
            oxos_partition_entry_t *pe = &out->partitions[idx];
            pe->partition_index = idx;
            if (idx >= 6u) {
                pe->flags |= OXOS_PART_FLAG_EXTENDED;
            }

            char path_buf[48];
            build_partition_path(idx, path_buf, sizeof(path_buf));
            uint16_t plen = (uint16_t)cstr_len(path_buf);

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
                pe->nt_status = st;
                continue;
            }

            XBOX_PARTITION_INFORMATION pinfo;
            dxb_memset(&pinfo, 0, sizeof(pinfo));
            dxb_memset(&iosb, 0, sizeof(iosb));

            st = dxb_kernel_thunks.NtDeviceIoControlFile(
                h, NULL, NULL, NULL,
                &iosb,
                IOCTL_DISK_GET_PARTITION_INFO,
                NULL, 0u,
                &pinfo, sizeof(pinfo));

            if (st == STATUS_SUCCESS && pinfo.PartitionLength > 0) {
                pe->starting_offset_bytes = (uint64_t)pinfo.StartingOffset;
                pe->length_bytes          = (uint64_t)pinfo.PartitionLength;
                pe->hidden_sectors        = pinfo.HiddenSectors;
                pe->flags                |= OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
                pe->nt_status             = STATUS_SUCCESS;
                out->partition_count++;
            } else {
                pe->nt_status = st;
                if (idx == 0u) {
                    /* Whole-disk fallback via IOCTL_DISK_GET_DRIVE_GEOMETRY */
                    XBOX_DISK_GEOMETRY geom;
                    dxb_memset(&geom, 0, sizeof(geom));
                    dxb_memset(&iosb, 0, sizeof(iosb));
                    NTSTATUS gst = dxb_kernel_thunks.NtDeviceIoControlFile(
                        h, NULL, NULL, NULL,
                        &iosb,
                        IOCTL_DISK_GET_DRIVE_GEOMETRY,
                        NULL, 0u,
                        &geom, sizeof(geom));
                    if (gst == STATUS_SUCCESS && geom.Cylinders > 0 && geom.BytesPerSector > 0u) {
                        uint64_t total_bytes = (uint64_t)geom.Cylinders *
                                               (uint64_t)geom.TracksPerCylinder *
                                               (uint64_t)geom.SectorsPerTrack *
                                               (uint64_t)geom.BytesPerSector;
                        if (total_bytes > 0u) {
                            pe->starting_offset_bytes = 0u;
                            pe->length_bytes          = total_bytes;
                            pe->hidden_sectors        = 0u;
                            pe->flags                |= OXOS_PART_FLAG_PRESENT | OXOS_PART_FLAG_READABLE;
                            pe->nt_status             = STATUS_SUCCESS;
                            out->partition_count++;
                        }
                    }
                }
            }

            /* Read sector 0 of Partition0 for LBA48/Cerbios ****PARTINFO**** fallback */
            if (idx == 0u && dxb_kernel_thunks.NtReadFile != NULL) {
                int64_t zero_off = 0;
                dxb_memset(&iosb, 0, sizeof(iosb));
                NTSTATUS rst = dxb_kernel_thunks.NtReadFile(
                    h, NULL, NULL, NULL,
                    &iosb, sector0, sizeof(sector0), &zero_off);
                if (rst == STATUS_SUCCESS && iosb.Information >= sizeof(sector0)) {
                    have_sector0 = true;
                }
            }

            dxb_kernel_thunks.NtClose(h);
        }

        if (have_sector0) {
            if (dxb_parse_xbox_parttable(sector0, out)) {
                dxb_log_line("probe: parsed ****PARTINFO**** LBA48 table from Partition0 sector 0");
            }
        }
    }

    {
        char log_line[96];
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, log_line, sizeof(log_line));
        dxb_sb_puts(&sb, "probe: ram=");
        dxb_sb_put_u64(&sb, out->ram_total_bytes / (1024u * 1024u));
        dxb_sb_puts(&sb, "MB eeprom=");
        dxb_sb_puts(&sb, (out->flags & OXOS_HANDOFF_FLAG_EEPROM_OK) ? "ok" : "err");
        dxb_sb_puts(&sb, " parts=");
        dxb_sb_put_u64(&sb, out->partition_count);
        dxb_sb_puts(&sb, " p1_st=0x");
        dxb_sb_put_hex(&sb, (uint32_t)out->partitions[1].nt_status, 8);
        dxb_sb_puts(&sb, " p2_st=0x");
        dxb_sb_put_hex(&sb, (uint32_t)out->partitions[2].nt_status, 8);
        dxb_log_line(log_line);
    }

    oxos_handoff_finalize(out);
}
