/*
 * DustyXBCloner XBE Entry Point & Kernel Thunk Table (i686 freestanding)
 *
 * The Go XBE builder locates:
 *   - `_start` as the XBE EntryPoint
 *   - `dxb_kernel_thunks` as the XBE KernelImageThunkAddress
 */
.section .text.entry, "ax"
.global _start
.extern dxb_main

_start:
    /* Preserve host kernel stack, clear direction flag, zero .bss, call dxb_main */
    cld
    movl $__bss_start, %edi
    movl $__bss_end, %ecx
    subl %edi, %ecx
    shrl $2, %ecx
    xorl %eax, %eax
    rep stosl

    call dxb_main

.Lhalt:
    pause
    jmp .Lhalt

/*
 * Kernel import thunk table (must match dxb_kernel_thunks_t in xbox_krnl.h).
 * Each dword is (0x80000000 | ordinal); the Xbox kernel loader patches each
 * slot with the resolved kernel export address before calling _start.
 */
.section .kthunks, "aw"
.align 4
.global dxb_kernel_thunks
dxb_kernel_thunks:
    .long 0x80000001  /* 1:   AvGetSavedDataAddress */
    .long 0x80000002  /* 2:   AvSendTVEncoderOption */
    .long 0x80000003  /* 3:   AvSetDisplayMode */
    .long 0x8000002D  /* 45:  HalReadSMBusValue */
    .long 0x80000031  /* 49:  HalReturnToFirmware */
    .long 0x80000097  /* 151: KeStallExecutionProcessor */
    .long 0x800000A4  /* 164: LaunchDataPage */
    .long 0x800000A6  /* 166: MmAllocateContiguousMemoryEx */
    .long 0x800000AB  /* 171: MmFreeContiguousMemory */
    .long 0x800000AD  /* 173: MmGetPhysicalAddress */
    .long 0x800000B1  /* 177: MmMapIoSpace */
    .long 0x800000B2  /* 178: MmPersistContiguousMemory */
    .long 0x800000B5  /* 181: MmQueryStatistics */
    .long 0x800000BB  /* 187: NtClose */
    .long 0x800000BE  /* 190: NtCreateFile */
    .long 0x800000C4  /* 196: NtDeviceIoControlFile */
    .long 0x800000CA  /* 202: NtOpenFile */
    .long 0x800000DB  /* 219: NtReadFile */
    .long 0x800000EC  /* 236: NtWriteFile */
    .long 0x80000144  /* 324: XboxKrnlVersion */
    .long 0x80000146  /* 326: XeImageFileName */
    .long 0x00000000  /* Terminator */
