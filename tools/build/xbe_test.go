package main

import (
	"bytes"
	"encoding/binary"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"
)

func TestBuildXBERoundTrip(t *testing.T) {
	payload := []byte{0x90, 0x90, 0xC3, 0x00}
	xbe, err := BuildXBE(XBEConfig{
		TitleID:         0x44584201,
		TitleName:       "DustyXBCloner",
		EntryPoint:      0x00011000,
		KernelThunkAddr: 0x00011040,
		Sections: []XBESectionSpec{
			{
				Name:        ".text",
				VirtualAddr: 0x00011000,
				VirtualSize: 0x2000,
				Flags:       xbeSecWritable | xbeSecPreload | xbeSecExecutable,
				Data:        payload,
			},
		},
	})
	if err != nil {
		t.Fatalf("BuildXBE failed: %v", err)
	}

	if string(xbe[0:4]) != "XBEH" {
		t.Fatalf("bad magic: %q", string(xbe[0:4]))
	}
	if base := binary.LittleEndian.Uint32(xbe[0x104:]); base != xbeBaseAddress {
		t.Fatalf("bad base address: 0x%08x", base)
	}
	if hdrSize := binary.LittleEndian.Uint32(xbe[0x108:]); hdrSize != xbeHeaderSize {
		t.Fatalf("bad header size: 0x%x", hdrSize)
	}
	if nSec := binary.LittleEndian.Uint32(xbe[0x11C:]); nSec != 1 {
		t.Fatalf("expected 1 section, got %d", nSec)
	}

	gotEntry := binary.LittleEndian.Uint32(xbe[0x128:]) ^ xbeXOREntryRetail
	if gotEntry != 0x00011000 {
		t.Fatalf("decoded entry point = 0x%08x, want 0x00011000", gotEntry)
	}
	gotThunk := binary.LittleEndian.Uint32(xbe[0x158:]) ^ xbeXORThunkRetail
	if gotThunk != 0x00011040 {
		t.Fatalf("decoded thunk addr = 0x%08x, want 0x00011040", gotThunk)
	}
	if peBase := binary.LittleEndian.Uint32(xbe[0x13C:]); peBase != xbeBaseAddress {
		t.Fatalf("PEBaseAddress = 0x%08x, want 0x%08x", peBase, xbeBaseAddress)
	}
	if dbgW := binary.LittleEndian.Uint32(xbe[0x154:]); dbgW <= xbeBaseAddress {
		t.Fatalf("DebugUnicodeFileNameAddress not set: 0x%08x", dbgW)
	}
	if numLibs := binary.LittleEndian.Uint32(xbe[0x160:]); numLibs != 1 {
		t.Fatalf("NumberOfLibraryVersions = %d, want 1", numLibs)
	}
	kernLibAddr := binary.LittleEndian.Uint32(xbe[0x168:])
	if kernLibAddr <= xbeBaseAddress || string(xbe[kernLibAddr-xbeBaseAddress:kernLibAddr-xbeBaseAddress+8]) != "XBOXKRNL" {
		t.Fatalf("KernelLibraryVersion missing XBOXKRNL at 0x%08x", kernLibAddr)
	}

	// Verify section SHA-1 digest
	secHdrOff := binary.LittleEndian.Uint32(xbe[0x120:]) - xbeBaseAddress
	rawAddr := binary.LittleEndian.Uint32(xbe[secHdrOff+0x0C:])
	rawSize := binary.LittleEndian.Uint32(xbe[secHdrOff+0x10:])
	if rawAddr != 0x1000 || rawSize != uint32(len(payload)) {
		t.Fatalf("unexpected raw range: off=0x%x size=%d", rawAddr, rawSize)
	}
	wantDigest := xbeSectionDigest(payload)
	gotDigest := xbe[secHdrOff+0x24 : secHdrOff+0x38]
	if !bytes.Equal(gotDigest, wantDigest[:]) {
		t.Fatalf("section SHA-1 mismatch: got %x want %x", gotDigest, wantDigest)
	}
}

func TestBuildXBEWithKernelSection(t *testing.T) {
	xbe, err := BuildXBE(XBEConfig{
		EntryPoint:      0x00011000,
		KernelThunkAddr: 0x00011100,
		Sections: []XBESectionSpec{
			{
				Name:        ".text",
				VirtualAddr: 0x00011000,
				Flags:       xbeSecWritable | xbeSecPreload | xbeSecExecutable,
				Data:        []byte{0xEB, 0xFE},
			},
			{
				Name:        "H7KRNL",
				VirtualAddr: 0x00200000,
				Flags:       xbeSecWritable | xbeSecPreload,
				Data:        bytes.Repeat([]byte{0xAA}, 512),
			},
		},
	})
	if err != nil {
		t.Fatalf("BuildXBE with H7KRNL failed: %v", err)
	}
	if nSec := binary.LittleEndian.Uint32(xbe[0x11C:]); nSec != 2 {
		t.Fatalf("expected 2 sections, got %d", nSec)
	}
}

func TestKernelThunkOrdinals(t *testing.T) {
	entryPath := filepath.Join("..", "..", "src", "boot", "entry.S")
	raw, err := os.ReadFile(entryPath)
	if err != nil {
		t.Fatalf("read %s: %v", entryPath, err)
	}

	idx := strings.Index(string(raw), "dxb_kernel_thunks:")
	if idx < 0 {
		t.Fatalf("dxb_kernel_thunks label not found in entry.S")
	}
	tableText := string(raw)[idx:]

	re := regexp.MustCompile(`\.long\s+0x([0-9A-Fa-f]+)`)
	matches := re.FindAllStringSubmatch(tableText, -1)

	wantOrdinals := []uint32{
		1,   // AvGetSavedDataAddress
		2,   // AvSendTVEncoderOption
		3,   // AvSetDisplayMode
		45,  // HalReadSMBusValue
		49,  // HalReturnToFirmware
		151, // KeStallExecutionProcessor
		166, // MmAllocateContiguousMemoryEx
		171, // MmFreeContiguousMemory
		173, // MmGetPhysicalAddress
		177, // MmMapIoSpace
		181, // MmQueryStatistics
		187, // NtClose
		196, // NtDeviceIoControlFile
		202, // NtOpenFile
		219, // NtReadFile
		324, // XboxKrnlVersion
		326, // XeImageFileName
	}

	if len(matches) != len(wantOrdinals)+1 {
		t.Fatalf("expected %d thunk entries + 1 terminator, got %d", len(wantOrdinals), len(matches))
	}

	for i, wantOrd := range wantOrdinals {
		v, err := strconv.ParseUint(matches[i][1], 16, 32)
		if err != nil {
			t.Fatalf("parse thunk %d: %v", i, err)
		}
		wantVal := uint64(0x80000000 | wantOrd)
		if v != wantVal {
			t.Errorf("thunk[%d] = 0x%08x (ordinal %d), want 0x%08x (ordinal %d)",
				i, v, v&0x7FFFFFFF, wantVal, wantOrd)
		}
	}

	term, err := strconv.ParseUint(matches[len(wantOrdinals)][1], 16, 32)
	if err != nil || term != 0 {
		t.Fatalf("expected 0x00000000 terminator, got 0x%08x (err=%v)", term, err)
	}
}
