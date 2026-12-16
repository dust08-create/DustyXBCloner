#ifndef DUSTYXBCLONER_BOOT_XBOX_KRNL_H
#define DUSTYXBCLONER_BOOT_XBOX_KRNL_H

#include <stdint.h>

/*
 * Minimal Original Xbox kernel ABI declarations for Stage 1 Host Pre-Boot Probe.
 * All imports are resolved through the XBE kernel thunk table (dxb_kernel_thunks)
 * patched by the host Xbox BIOS kernel before entry.
 */

typedef int32_t  NTSTATUS;
typedef uint32_t ULONG;
typedef uint16_t USHORT;
typedef uint8_t  UCHAR;
typedef void    *HANDLE;
typedef void    *PVOID;

#define STATUS_SUCCESS                  ((NTSTATUS)0x00000000)
#define OBJ_CASE_INSENSITIVE            0x00000040u
#define FILE_SYNCHRONOUS_IO_NONALERT    0x00000020u
#define FILE_READ_DATA                  0x00000001u
#define SYNCHRONIZE                     0x00100000u
#define FILE_SHARE_READ                 0x00000001u
#define FILE_SHARE_WRITE                0x00000002u

/* Standard Xbox IOCTL_DISK_GET_PARTITION_INFO */
#define IOCTL_DISK_GET_PARTITION_INFO   0x00074004u

/* Standard Xbox SMBus address for the 256-byte EEPROM */
#define XBOX_SMBUS_EEPROM_ADDR          0xA8u

/* HalReturnToFirmware routines */
#define HalQuickRebootRoutine           2u
#define HalRebootRoutine                3u

typedef struct {
    USHORT Length;
    USHORT MaximumLength;
    char  *Buffer;
} XBOX_ANSI_STRING;

typedef struct {
    HANDLE            RootDirectory;
    XBOX_ANSI_STRING *ObjectName;
    ULONG             Attributes;
} XBOX_OBJECT_ATTRIBUTES;

typedef struct {
    NTSTATUS Status;
    ULONG    Information;
} XBOX_IO_STATUS_BLOCK;

typedef struct {
    int64_t StartingOffset;
    int64_t PartitionLength;
    ULONG   HiddenSectors;
    ULONG   PartitionNumber;
    UCHAR   PartitionType;
    UCHAR   BootIndicator;
    UCHAR   RecognizedPartition;
    UCHAR   RewritePartition;
} XBOX_PARTITION_INFORMATION;

typedef struct {
    ULONG Length;
    ULONG TotalPhysicalPages;
    ULONG AvailablePages;
    ULONG VirtualMemoryBytesCommitted;
    ULONG VirtualMemoryBytesReserved;
    ULONG CachePagesCommitted;
    ULONG PoolPagesCommitted;
    ULONG StackPagesCommitted;
    ULONG ImagePagesCommitted;
} XBOX_MM_STATISTICS;

typedef struct {
    USHORT Major;
    USHORT Minor;
    USHORT Build;
    USHORT Qfe;
} XBOX_KRNL_VERSION;

/*
 * Kernel thunk table populated by the host Xbox kernel at load time.
 * Layout must match entry.S exactly!
 */
typedef struct {
    PVOID    (__attribute__((stdcall)) *AvGetSavedDataAddress)(void);
    void     (__attribute__((stdcall)) *AvSendTVEncoderOption)(
        PVOID register_base, ULONG option, ULONG param, ULONG *result);
    ULONG    (__attribute__((stdcall)) *AvSetDisplayMode)(
        PVOID register_base, ULONG step, ULONG mode, ULONG format, ULONG pitch, ULONG frame_buffer);
    NTSTATUS (__attribute__((stdcall)) *HalReadSMBusValue)(UCHAR dev_addr, UCHAR cmd_code, UCHAR read_word, ULONG *value);
    void     (__attribute__((stdcall)) *HalReturnToFirmware)(ULONG routine);
    void     (__attribute__((stdcall)) *KeStallExecutionProcessor)(ULONG microseconds);
    PVOID    (__attribute__((stdcall)) *MmAllocateContiguousMemoryEx)(
        ULONG number_of_bytes, ULONG lowest_addr, ULONG highest_addr,
        ULONG alignment, ULONG protect);
    void     (__attribute__((stdcall)) *MmFreeContiguousMemory)(PVOID base_addr);
    ULONG    (__attribute__((stdcall)) *MmGetPhysicalAddress)(PVOID base_addr);
    PVOID    (__attribute__((stdcall)) *MmMapIoSpace)(ULONG phys_addr, ULONG number_of_bytes, ULONG protect);
    NTSTATUS (__attribute__((stdcall)) *MmQueryStatistics)(XBOX_MM_STATISTICS *stats);
    NTSTATUS (__attribute__((stdcall)) *NtClose)(HANDLE handle);
    NTSTATUS (__attribute__((stdcall)) *NtDeviceIoControlFile)(
        HANDLE file_handle, HANDLE event, PVOID apc_routine, PVOID apc_ctx,
        XBOX_IO_STATUS_BLOCK *io_status, ULONG ioctl_code,
        PVOID in_buf, ULONG in_len, PVOID out_buf, ULONG out_len);
    NTSTATUS (__attribute__((stdcall)) *NtOpenFile)(
        HANDLE *file_handle, ULONG desired_access,
        XBOX_OBJECT_ATTRIBUTES *obj_attr, XBOX_IO_STATUS_BLOCK *io_status,
        ULONG share_access, ULONG open_options);
    NTSTATUS (__attribute__((stdcall)) *NtReadFile)(
        HANDLE file_handle, HANDLE event, PVOID apc_routine, PVOID apc_ctx,
        XBOX_IO_STATUS_BLOCK *io_status, PVOID buffer, ULONG length,
        const int64_t *byte_offset);
    XBOX_KRNL_VERSION *XboxKrnlVersion;
    XBOX_ANSI_STRING  *XeImageFileName;
    ULONG              Terminator;
} dxb_kernel_thunks_t;

extern dxb_kernel_thunks_t dxb_kernel_thunks;

#endif /* DUSTYXBCLONER_BOOT_XBOX_KRNL_H */
