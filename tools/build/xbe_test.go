package main

import (
	"archive/zip"
	"bytes"
	"debug/elf"
	"encoding/binary"
	"encoding/json"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"
)

func TestBuildXBERoundTrip(t *testing.T) {
	payload := make([]byte, 0x48)
	payload[0] = 0x90
	payload[1] = 0x90
	payload[2] = 0xC3
	binary.LittleEndian.PutUint32(payload[0x40:], 0x80000001)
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
		KernelThunkAddr: 0x00012000,
		Sections: []XBESectionSpec{
			{
				Name:        ".text",
				VirtualAddr: 0x00011000,
				Flags:       xbeSecPreload | xbeSecExecutable,
				Data:        []byte{0xEB, 0xFE, 0x00, 0x00},
			},
			{
				Name:        ".data",
				VirtualAddr: 0x00012000,
				Flags:       xbeSecWritable | xbeSecPreload,
				Data:        []byte{0x01, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00},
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
	if nSec := binary.LittleEndian.Uint32(xbe[0x11C:]); nSec != 3 {
		t.Fatalf("expected 3 sections, got %d", nSec)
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
		164, // LaunchDataPage
		166, // MmAllocateContiguousMemoryEx
		171, // MmFreeContiguousMemory
		173, // MmGetPhysicalAddress
		177, // MmMapIoSpace
		178, // MmPersistContiguousMemory
		181, // MmQueryStatistics
		187, // NtClose
		190, // NtCreateFile
		196, // NtDeviceIoControlFile
		202, // NtOpenFile
		219, // NtReadFile
		236, // NtWriteFile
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

func TestBuildXBERejectsBadEntryOrThunk(t *testing.T) {
	// Entry in non-executable section must fail
	if _, err := BuildXBE(XBEConfig{
		EntryPoint:      0x00012000,
		KernelThunkAddr: 0x00012010,
		Sections: []XBESectionSpec{
			{
				Name:        ".data",
				VirtualAddr: 0x00012000,
				Flags:       xbeSecWritable | xbeSecPreload,
				Data:        make([]byte, 32),
			},
		},
	}); err == nil {
		t.Fatalf("expected error for non-executable entry point")
	}

	// Thunk table in non-writable section must fail
	if _, err := BuildXBE(XBEConfig{
		EntryPoint:      0x00011000,
		KernelThunkAddr: 0x00011010,
		Sections: []XBESectionSpec{
			{
				Name:        ".text",
				VirtualAddr: 0x00011000,
				Flags:       xbeSecPreload | xbeSecExecutable,
				Data:        make([]byte, 32),
			},
		},
	}); err == nil {
		t.Fatalf("expected error for non-writable kernel thunk table")
	}
}

// buildTestELF32 constructs a minimal valid 32-bit i386 ELF with separate RX (.text)
// and RW (.data) PT_LOAD segments, `_start`, and `dxb_kernel_thunks` for unit testing.
func buildTestELF32(entryBytes, thunkBytes []byte) []byte {
	const (
		ehdrSize = 52
		phdrSize = 32
		textVA   = 0x00011000
		dataVA   = 0x00012000
		textOff  = 0x1000
		dataOff  = 0x2000
		symOff   = 0x2100
		strOff   = 0x2200
		shstrOff = 0x2280
		shdrOff  = 0x2300
	)
	strtab := "\x00_start\x00dxb_kernel_thunks\x00"
	shstrtab := "\x00.text\x00.data\x00.symtab\x00.strtab\x00.shstrtab\x00"

	buf := make([]byte, shdrOff+6*40)
	// ELF32 header
	copy(buf[0:4], []byte{0x7F, 'E', 'L', 'F'})
	buf[4] = byte(elf.ELFCLASS32)
	buf[5] = byte(elf.ELFDATA2LSB)
	buf[6] = byte(elf.EV_CURRENT)
	binary.LittleEndian.PutUint16(buf[16:], uint16(elf.ET_EXEC))
	binary.LittleEndian.PutUint16(buf[18:], uint16(elf.EM_386))
	binary.LittleEndian.PutUint32(buf[20:], 1)
	binary.LittleEndian.PutUint32(buf[24:], textVA)
	binary.LittleEndian.PutUint32(buf[28:], ehdrSize)
	binary.LittleEndian.PutUint32(buf[32:], shdrOff)
	binary.LittleEndian.PutUint16(buf[40:], ehdrSize)
	binary.LittleEndian.PutUint16(buf[42:], phdrSize)
	binary.LittleEndian.PutUint16(buf[44:], 2)
	binary.LittleEndian.PutUint16(buf[46:], 40)
	binary.LittleEndian.PutUint16(buf[48:], 6)
	binary.LittleEndian.PutUint16(buf[50:], 5)

	// PT_LOAD 0: .text (PF_R | PF_X = 5)
	p0 := ehdrSize
	binary.LittleEndian.PutUint32(buf[p0+0:], uint32(elf.PT_LOAD))
	binary.LittleEndian.PutUint32(buf[p0+4:], textOff)
	binary.LittleEndian.PutUint32(buf[p0+8:], textVA)
	binary.LittleEndian.PutUint32(buf[p0+12:], textVA)
	binary.LittleEndian.PutUint32(buf[p0+16:], uint32(len(entryBytes)))
	binary.LittleEndian.PutUint32(buf[p0+20:], uint32(len(entryBytes)))
	binary.LittleEndian.PutUint32(buf[p0+24:], uint32(elf.PF_R|elf.PF_X))
	binary.LittleEndian.PutUint32(buf[p0+28:], 0x1000)

	// PT_LOAD 1: .data + .bss (PF_R | PF_W = 6)
	p1 := ehdrSize + phdrSize
	binary.LittleEndian.PutUint32(buf[p1+0:], uint32(elf.PT_LOAD))
	binary.LittleEndian.PutUint32(buf[p1+4:], dataOff)
	binary.LittleEndian.PutUint32(buf[p1+8:], dataVA)
	binary.LittleEndian.PutUint32(buf[p1+12:], dataVA)
	binary.LittleEndian.PutUint32(buf[p1+16:], uint32(len(thunkBytes)))
	binary.LittleEndian.PutUint32(buf[p1+20:], uint32(len(thunkBytes))+0x2000)
	binary.LittleEndian.PutUint32(buf[p1+24:], uint32(elf.PF_R|elf.PF_W))
	binary.LittleEndian.PutUint32(buf[p1+28:], 0x1000)

	copy(buf[textOff:], entryBytes)
	copy(buf[dataOff:], thunkBytes)
	copy(buf[strOff:], []byte(strtab))
	copy(buf[shstrOff:], []byte(shstrtab))

	// Elf32_Sym: null, _start, dxb_kernel_thunks
	s1 := symOff + 16
	binary.LittleEndian.PutUint32(buf[s1+0:], 1) // "_start"
	binary.LittleEndian.PutUint32(buf[s1+4:], textVA)
	buf[s1+12] = byte(elf.STB_GLOBAL) << 4
	binary.LittleEndian.PutUint16(buf[s1+14:], 1)

	s2 := symOff + 32
	binary.LittleEndian.PutUint32(buf[s2+0:], uint32(strings.Index(strtab, "dxb_kernel_thunks")))
	binary.LittleEndian.PutUint32(buf[s2+4:], dataVA)
	buf[s2+12] = byte(elf.STB_GLOBAL) << 4
	binary.LittleEndian.PutUint16(buf[s2+14:], 2)

	// Section headers: 0=null, 1=.text, 2=.data, 3=.symtab, 4=.strtab, 5=.shstrtab
	writeShdr := func(idx int, nameOff, typ, flags, addr, off, size, link, entsize uint32) {
		o := shdrOff + idx*40
		binary.LittleEndian.PutUint32(buf[o+0:], nameOff)
		binary.LittleEndian.PutUint32(buf[o+4:], typ)
		binary.LittleEndian.PutUint32(buf[o+8:], flags)
		binary.LittleEndian.PutUint32(buf[o+12:], addr)
		binary.LittleEndian.PutUint32(buf[o+16:], off)
		binary.LittleEndian.PutUint32(buf[o+20:], size)
		binary.LittleEndian.PutUint32(buf[o+24:], link)
		binary.LittleEndian.PutUint32(buf[o+36:], entsize)
	}
	writeShdr(1, uint32(strings.Index(shstrtab, ".text")), uint32(elf.SHT_PROGBITS), uint32(elf.SHF_ALLOC|elf.SHF_EXECINSTR), textVA, textOff, uint32(len(entryBytes)), 0, 0)
	writeShdr(2, uint32(strings.Index(shstrtab, ".data")), uint32(elf.SHT_PROGBITS), uint32(elf.SHF_ALLOC|elf.SHF_WRITE), dataVA, dataOff, uint32(len(thunkBytes)), 0, 0)
	writeShdr(3, uint32(strings.Index(shstrtab, ".symtab")), uint32(elf.SHT_SYMTAB), 0, 0, symOff, 3*16, 4, 16)
	writeShdr(4, uint32(strings.Index(shstrtab, ".strtab")), uint32(elf.SHT_STRTAB), 0, 0, strOff, uint32(len(strtab)), 0, 0)
	writeShdr(5, uint32(strings.Index(shstrtab, ".shstrtab")), uint32(elf.SHT_STRTAB), 0, 0, shstrOff, uint32(len(shstrtab)), 0, 0)
	return buf
}

func verifyXBELayoutAndThunks(t *testing.T, xbe []byte, wantOrdinals []uint32) {
	t.Helper()
	if len(xbe) < xbeHeaderSize || len(xbe)%xbePageSize != 0 {
		t.Fatalf("bad xbe size %#x", len(xbe))
	}
	if string(xbe[0:4]) != "XBEH" {
		t.Fatalf("bad magic %q", string(xbe[0:4]))
	}
	base := binary.LittleEndian.Uint32(xbe[0x104:])
	hdrSize := binary.LittleEndian.Uint32(xbe[0x108:])
	imgSize := binary.LittleEndian.Uint32(xbe[0x10C:])
	imgHdrSize := binary.LittleEndian.Uint32(xbe[0x110:])
	certAddr := binary.LittleEndian.Uint32(xbe[0x118:])
	nSec := binary.LittleEndian.Uint32(xbe[0x11C:])
	secAddr := binary.LittleEndian.Uint32(xbe[0x120:])
	initFlags := binary.LittleEndian.Uint32(xbe[0x124:])
	entry := binary.LittleEndian.Uint32(xbe[0x128:]) ^ xbeXOREntryRetail
	thunk := binary.LittleEndian.Uint32(xbe[0x158:]) ^ xbeXORThunkRetail
	nonKernel := binary.LittleEndian.Uint32(xbe[0x15C:])

	if base != xbeBaseAddress || hdrSize != xbeHeaderSize || imgHdrSize != xbeImageHdrSize {
		t.Fatalf("unexpected header geometry: base=%#x hdr=%#x ihdr=%#x", base, hdrSize, imgHdrSize)
	}
	if initFlags != 0 {
		t.Fatalf("InitFlags = %#x, want 0 (no utility drive mount)", initFlags)
	}
	if nonKernel != 0 {
		t.Fatalf("NonKernelImportDirAddr = %#x, want 0", nonKernel)
	}
	if certAddr < base || certAddr+xbeCertSize > base+hdrSize {
		t.Fatalf("certificate %#x outside headers", certAddr)
	}
	if secAddr < base || secAddr+nSec*xbeSectionHdrSize > base+hdrSize {
		t.Fatalf("section headers %#x (%d) outside headers", secAddr, nSec)
	}
	if nSec < 2 {
		t.Fatalf("expected split .text and .data sections (>=2), got %d", nSec)
	}

	var foundEntry, foundThunk bool
	var maxVA uint32
	for i := uint32(0); i < nSec; i++ {
		off := (secAddr - base) + i*xbeSectionHdrSize
		flags := binary.LittleEndian.Uint32(xbe[off+0x00:])
		va := binary.LittleEndian.Uint32(xbe[off+0x04:])
		vs := binary.LittleEndian.Uint32(xbe[off+0x08:])
		ra := binary.LittleEndian.Uint32(xbe[off+0x0C:])
		rs := binary.LittleEndian.Uint32(xbe[off+0x10:])
		nameVA := binary.LittleEndian.Uint32(xbe[off+0x14:])
		hsp := binary.LittleEndian.Uint32(xbe[off+0x1C:])
		tsp := binary.LittleEndian.Uint32(xbe[off+0x20:])
		if va+vs > maxVA {
			maxVA = va + vs
		}
		if nameVA < base || nameVA >= base+hdrSize || hsp < base || tsp < base || tsp >= base+hdrSize {
			t.Fatalf("section %d metadata pointers outside headers", i)
		}
		if int(ra+rs) > len(xbe) {
			t.Fatalf("section %d raw data past EOF", i)
		}
		wantDigest := xbeSectionDigest(xbe[ra : ra+rs])
		if !bytes.Equal(xbe[off+0x24:off+0x38], wantDigest[:]) {
			t.Fatalf("section %d SHA-1 digest mismatch", i)
		}
		if i == 0 {
			if flags != (xbeSecPreload | xbeSecExecutable) {
				t.Fatalf("section 0 flags = %#x, want %#x", flags, xbeSecPreload|xbeSecExecutable)
			}
			if entry >= va && entry < va+rs {
				foundEntry = true
				eOff := ra + (entry - va)
				if xbe[eOff] != 0xFC { // cld at _start
					t.Fatalf("entry byte = 0x%02x, want 0xFC (cld)", xbe[eOff])
				}
			}
		}
		if i == 1 {
			if flags != (xbeSecWritable | xbeSecPreload) {
				t.Fatalf("section 1 flags = %#x, want %#x", flags, xbeSecWritable|xbeSecPreload)
			}
			if thunk >= va && thunk+uint32((len(wantOrdinals)+1)*4) <= va+rs {
				foundThunk = true
				tOff := ra + (thunk - va)
				for idx, ord := range wantOrdinals {
					got := binary.LittleEndian.Uint32(xbe[tOff+uint32(idx)*4:])
					want := uint32(0x80000000 | ord)
					if got != want {
						t.Fatalf("thunk[%d] = %#08x, want %#08x", idx, got, want)
					}
				}
				term := binary.LittleEndian.Uint32(xbe[tOff+uint32(len(wantOrdinals))*4:])
				if term != 0 {
					t.Fatalf("thunk terminator = %#08x, want 0", term)
				}
			}
		}
	}
	if imgSize != alignUp32(maxVA-base, xbePageSize) {
		t.Fatalf("SizeOfImage = %#x, want %#x", imgSize, alignUp32(maxVA-base, xbePageSize))
	}
	if !foundEntry {
		t.Fatalf("decoded EntryPoint %#08x not in executable section 0", entry)
	}
	if !foundThunk {
		t.Fatalf("decoded KernelImageThunkAddr %#08x not in writable section 1", thunk)
	}
}

func TestBuildXBEFromELFValidatedLayout(t *testing.T) {
	wantOrdinals := []uint32{1, 2, 3, 45, 49, 151, 164, 166, 171, 173, 177, 178, 181, 187, 190, 196, 202, 219, 236, 324, 326}
	thunkBuf := make([]byte, (len(wantOrdinals)+1)*4)
	for i, ord := range wantOrdinals {
		binary.LittleEndian.PutUint32(thunkBuf[i*4:], 0x80000000|ord)
	}
	elfBytes := buildTestELF32([]byte{0xFC, 0xF3, 0x90, 0xEB, 0xFC}, thunkBuf)
	elfPath := filepath.Join(t.TempDir(), "test.elf")
	if err := os.WriteFile(elfPath, elfBytes, 0o644); err != nil {
		t.Fatal(err)
	}
	xbe, err := BuildXBEFromELF(elfPath, nil)
	if err != nil {
		t.Fatalf("BuildXBEFromELF failed: %v", err)
	}
	verifyXBELayoutAndThunks(t, xbe, wantOrdinals)
}

func TestRealTargetBuildXBELayoutIfToolchainPresent(t *testing.T) {
	if _, err := findTool(os.Getenv("TOOLCHAIN_BIN"), "i686-elf-gcc"); err != nil {
		t.Skip("i686-elf-gcc not available on PATH/TOOLCHAIN_BIN")
	}
	if _, err := findTool(os.Getenv("TOOLCHAIN_BIN"), "i686-elf-ld"); err != nil {
		t.Skip("i686-elf-ld not available on PATH/TOOLCHAIN_BIN")
	}
	if _, err := findTool(os.Getenv("TOOLCHAIN_BIN"), "clang"); err != nil {
		t.Skip("clang not available on PATH")
	}

	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatal(err)
	}
	tmpDir := t.TempDir()
	wantOrdinals := []uint32{1, 2, 3, 45, 49, 151, 164, 166, 171, 173, 177, 178, 181, 187, 190, 196, 202, 219, 236, 324, 326}

	// 1. Release build (with -package): must NOT contain remote-debug/relaunch symbols/strings
	outRel := filepath.Join(tmpDir, "DustyXBCloner.xbe")
	cmd := exec.Command("go", "run", ".", "-root", repoRoot, "-out", outRel, "-package")
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("release target build failed: %v\n%s", err, string(out))
	}
	relXBE, err := os.ReadFile(outRel)
	if err != nil {
		t.Fatal(err)
	}
	verifyXBELayoutAndThunks(t, relXBE, wantOrdinals)
	if bytes.Contains(relXBE, []byte("cloner_dev.xbe")) || bytes.Contains(relXBE, []byte("dev: relaunch scheduled")) {
		t.Fatalf("release XBE unexpectedly contains dev control/relaunch strings")
	}
	zipBytes, err := os.ReadFile(filepath.Join(tmpDir, releaseZipName))
	if err != nil {
		t.Fatalf("read release zip: %v", err)
	}
	verifyReleaseZip(t, zipBytes, relXBE)

	// 2. Dev build (-dev): must contain dev control/relaunch support
	outDev := filepath.Join(tmpDir, "DustyXBCloner-dev.xbe")
	cmdDev := exec.Command("go", "run", ".", "-root", repoRoot, "-dev", "-out", outDev)
	if out, err := cmdDev.CombinedOutput(); err != nil {
		t.Fatalf("dev target build failed: %v\n%s", err, string(out))
	}
	devXBE, err := os.ReadFile(outDev)
	if err != nil {
		t.Fatal(err)
	}
	verifyXBELayoutAndThunks(t, devXBE, wantOrdinals)
	if !bytes.Contains(devXBE, []byte("cloner_dev.xbe")) {
		t.Fatalf("dev XBE missing expected cloner_dev.xbe target path")
	}
}

func verifyReleaseZip(t *testing.T, zipBytes, wantXBE []byte) {
	t.Helper()
	zr, err := zip.NewReader(bytes.NewReader(zipBytes), int64(len(zipBytes)))
	if err != nil {
		t.Fatalf("open release zip: %v", err)
	}
	files := make(map[string][]byte, len(zr.File))
	for _, f := range zr.File {
		rc, err := f.Open()
		if err != nil {
			t.Fatalf("open zip entry %s: %v", f.Name, err)
		}
		data, err := io.ReadAll(rc)
		rc.Close()
		if err != nil {
			t.Fatalf("read zip entry %s: %v", f.Name, err)
		}
		files[f.Name] = data
	}
	if len(files) != 3 {
		t.Fatalf("expected 3 entries in release zip, got %d", len(files))
	}
	gotXBE, ok := files["DustyXBCloner/default.xbe"]
	if !ok || !bytes.Equal(gotXBE, wantXBE) {
		t.Fatalf("DustyXBCloner/default.xbe missing or does not match release XBE")
	}
	readme, ok := files["DustyXBCloner/README.txt"]
	if !ok || !strings.Contains(string(readme), `D:\`) || !strings.Contains(strings.ToLower(string(readme)), "rename") {
		t.Fatalf("DustyXBCloner/README.txt missing expected launch dir D:\\ or rename note")
	}
	oauthRaw, ok := files["DustyXBCloner/oauth.example.json"]
	if !ok {
		t.Fatalf("DustyXBCloner/oauth.example.json missing")
	}
	var oauth struct {
		ClientID     string `json:"client_id"`
		ClientSecret string `json:"client_secret"`
	}
	if err := json.Unmarshal(oauthRaw, &oauth); err != nil {
		t.Fatalf("parse oauth.example.json: %v", err)
	}
	if oauth.ClientID != "YOUR_TV_CLIENT_ID.apps.googleusercontent.com" || oauth.ClientSecret != "YOUR_TV_CLIENT_SECRET" {
		t.Fatalf("unexpected oauth.example.json placeholders: %+v", oauth)
	}
}

func TestBuildReleaseZip(t *testing.T) {
	if _, err := BuildReleaseZip([]byte("NOTXBE")); err == nil {
		t.Fatalf("expected BuildReleaseZip to reject invalid XBE payload")
	}
	fakeXBE := append([]byte("XBEH"), bytes.Repeat([]byte{0x00}, 64)...)
	zipBytes, err := BuildReleaseZip(fakeXBE)
	if err != nil {
		t.Fatalf("BuildReleaseZip failed: %v", err)
	}
	verifyReleaseZip(t, zipBytes, fakeXBE)
}
