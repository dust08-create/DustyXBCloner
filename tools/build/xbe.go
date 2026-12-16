package main

import (
	"crypto/sha1"
	"debug/elf"
	"encoding/binary"
	"fmt"
	"unicode/utf16"
)

const (
	xbeMagic          = "XBEH"
	xbeBaseAddress    = 0x00010000
	xbeHeaderSize     = 0x1000
	xbeImageHdrSize   = 0x178
	xbeCertSize       = 0x1D0
	xbeSectionHdrSize = 0x38
	xbePageSize       = 0x1000

	// Standard retail XBE XOR keys (accepted by stock/Cerbios/Evox/X2/Stellar/OXOS/xemu)
	xbeXOREntryRetail = 0xA8FC57AB
	xbeXORThunkRetail = 0x5B6D40B6

	// Section flags
	xbeSecWritable   = 0x00000001
	xbeSecPreload    = 0x00000002
	xbeSecExecutable = 0x00000004
	xbeSecHeadRO     = 0x00000010
	xbeSecTailRO     = 0x00000020
)

// XBESectionSpec describes a single section to embed into the generated .xbe.
type XBESectionSpec struct {
	Name        string
	VirtualAddr uint32
	VirtualSize uint32
	Flags       uint32
	Data        []byte
}

// XBEConfig configures standalone .xbe generation.
type XBEConfig struct {
	TitleID         uint32
	TitleName       string
	EntryPoint      uint32
	KernelThunkAddr uint32
	Sections        []XBESectionSpec
}

func alignUp32(v, align uint32) uint32 {
	return (v + align - 1) &^ (align - 1)
}

// xbeSectionDigest computes the Xbox XBE SHA-1 section digest: SHA1(uint32_le(len(data)) || data).
func xbeSectionDigest(data []byte) [20]byte {
	h := sha1.New()
	var lenBuf [4]byte
	binary.LittleEndian.PutUint32(lenBuf[:], uint32(len(data)))
	h.Write(lenBuf[:])
	h.Write(data)
	var out [20]byte
	copy(out[:], h.Sum(nil))
	return out
}

// BuildXBE packs a clean, spec-compliant standalone Original Xbox .xbe image.
func BuildXBE(cfg XBEConfig) ([]byte, error) {
	if len(cfg.Sections) == 0 {
		return nil, fmt.Errorf("xbe: at least one section is required")
	}
	if cfg.EntryPoint < xbeBaseAddress {
		return nil, fmt.Errorf("xbe: invalid entry point 0x%08x", cfg.EntryPoint)
	}
	if cfg.KernelThunkAddr < xbeBaseAddress {
		return nil, fmt.Errorf("xbe: invalid kernel thunk address 0x%08x", cfg.KernelThunkAddr)
	}
	if cfg.TitleID == 0 {
		cfg.TitleID = 0x44584201 // "DXB\x01"
	}
	if cfg.TitleName == "" {
		cfg.TitleName = "DustyXBCloner"
	}

	certOff := uint32(xbeImageHdrSize)
	secTblOff := alignUp32(certOff+xbeCertSize, 4)
	nSecs := uint32(len(cfg.Sections))
	refWordsOff := secTblOff + nSecs*xbeSectionHdrSize
	namesOff := alignUp32(refWordsOff+nSecs*4, 4)

	nameOffsets := make([]uint32, len(cfg.Sections))
	curNameOff := namesOff
	for i, s := range cfg.Sections {
		if s.Name == "" {
			return nil, fmt.Errorf("xbe: section %d has empty name", i)
		}
		nameOffsets[i] = curNameOff
		curNameOff += uint32(len(s.Name)) + 1
	}

	debugStrOff := alignUp32(curNameOff, 4)
	debugName := "DustyXBCloner.xbe"
	debugWideOff := alignUp32(debugStrOff+uint32(len(debugName))+1, 2)
	libsOff := alignUp32(debugWideOff+uint32(len(debugName)+1)*2, 4)
	hdrEnd := libsOff + 16
	if hdrEnd > xbeHeaderSize {
		return nil, fmt.Errorf("xbe: header overflow (0x%x > 0x%x)", hdrEnd, xbeHeaderSize)
	}

	// Layout section raw offsets & compute SizeOfImage
	rawOffsets := make([]uint32, len(cfg.Sections))
	rawSizes := make([]uint32, len(cfg.Sections))
	virtSizes := make([]uint32, len(cfg.Sections))
	curRaw := uint32(xbeHeaderSize)
	maxVA := uint32(xbeBaseAddress + xbeHeaderSize)

	for i, s := range cfg.Sections {
		if s.VirtualAddr < xbeBaseAddress+xbeHeaderSize || s.VirtualAddr%xbePageSize != 0 {
			return nil, fmt.Errorf("xbe: section %q VA 0x%08x must be page-aligned >= 0x%08x", s.Name, s.VirtualAddr, xbeBaseAddress+xbeHeaderSize)
		}
		rs := uint32(len(s.Data))
		vs := s.VirtualSize
		if vs < rs {
			vs = rs
		}
		vs = alignUp32(vs, xbePageSize)
		rawOffsets[i] = curRaw
		rawSizes[i] = rs
		virtSizes[i] = vs
		curRaw = alignUp32(curRaw+rs, xbePageSize)
		if end := s.VirtualAddr + vs; end > maxVA {
			maxVA = end
		}
	}

	sizeOfImage := alignUp32(maxVA-xbeBaseAddress, xbePageSize)

	entryValid := false
	thunkValid := false
	for i, s := range cfg.Sections {
		secEnd := s.VirtualAddr + virtSizes[i]
		if cfg.EntryPoint >= s.VirtualAddr && cfg.EntryPoint < s.VirtualAddr+rawSizes[i] &&
			(s.Flags&(xbeSecPreload|xbeSecExecutable)) == (xbeSecPreload|xbeSecExecutable) {
			entryValid = true
		}
		if cfg.KernelThunkAddr >= s.VirtualAddr && cfg.KernelThunkAddr+4 <= s.VirtualAddr+rawSizes[i] &&
			(s.Flags&(xbeSecPreload|xbeSecWritable)) == (xbeSecPreload|xbeSecWritable) &&
			cfg.KernelThunkAddr < secEnd {
			thunkValid = true
		}
	}
	if !entryValid {
		return nil, fmt.Errorf("xbe: entry point 0x%08x not in an executable preloaded section", cfg.EntryPoint)
	}
	if !thunkValid {
		return nil, fmt.Errorf("xbe: kernel thunk table 0x%08x not in a writable preloaded section", cfg.KernelThunkAddr)
	}

	out := make([]byte, curRaw)

	// 1. Image Header (0x000..0x177) — matches hardware-proven standalone XBE layout
	copy(out[0x000:0x004], []byte(xbeMagic))
	binary.LittleEndian.PutUint32(out[0x104:], xbeBaseAddress)
	binary.LittleEndian.PutUint32(out[0x108:], xbeHeaderSize)
	binary.LittleEndian.PutUint32(out[0x10C:], sizeOfImage)
	binary.LittleEndian.PutUint32(out[0x110:], xbeImageHdrSize)
	binary.LittleEndian.PutUint32(out[0x114:], 0x5F000000) // Deterministic build timestamp
	binary.LittleEndian.PutUint32(out[0x118:], xbeBaseAddress+certOff)
	binary.LittleEndian.PutUint32(out[0x11C:], nSecs)
	binary.LittleEndian.PutUint32(out[0x120:], xbeBaseAddress+secTblOff)
	binary.LittleEndian.PutUint32(out[0x124:], 0x00000000) // No utility-drive mount/format, no 64 MB cap
	binary.LittleEndian.PutUint32(out[0x128:], cfg.EntryPoint^xbeXOREntryRetail)
	binary.LittleEndian.PutUint32(out[0x12C:], 0)
	binary.LittleEndian.PutUint32(out[0x130:], 0x00020000) // PEStackCommit (128 KiB)
	binary.LittleEndian.PutUint32(out[0x134:], 0x00100000) // PEHeapReserve (1 MiB)
	binary.LittleEndian.PutUint32(out[0x138:], 0x00010000) // PEHeapCommit (64 KiB)
	binary.LittleEndian.PutUint32(out[0x13C:], xbeBaseAddress)
	binary.LittleEndian.PutUint32(out[0x140:], sizeOfImage)
	binary.LittleEndian.PutUint32(out[0x144:], 0)
	binary.LittleEndian.PutUint32(out[0x148:], 0x5F000000)
	binary.LittleEndian.PutUint32(out[0x14C:], xbeBaseAddress+debugStrOff)
	binary.LittleEndian.PutUint32(out[0x150:], xbeBaseAddress+debugStrOff)
	binary.LittleEndian.PutUint32(out[0x154:], xbeBaseAddress+debugWideOff)
	binary.LittleEndian.PutUint32(out[0x158:], cfg.KernelThunkAddr^xbeXORThunkRetail)
	binary.LittleEndian.PutUint32(out[0x15C:], 0)
	binary.LittleEndian.PutUint32(out[0x160:], 1) // 1 library version: XBOXKRNL
	binary.LittleEndian.PutUint32(out[0x164:], xbeBaseAddress+libsOff)
	binary.LittleEndian.PutUint32(out[0x168:], xbeBaseAddress+libsOff)

	// 2. Certificate (0x178..0x347, 0x1D0 bytes)
	binary.LittleEndian.PutUint32(out[certOff+0x00:], xbeCertSize)
	binary.LittleEndian.PutUint32(out[certOff+0x04:], 0x5F000000)
	binary.LittleEndian.PutUint32(out[certOff+0x08:], cfg.TitleID)
	u16 := utf16.Encode([]rune(cfg.TitleName))
	if len(u16) > 39 {
		u16 = u16[:39]
	}
	for i, ch := range u16 {
		binary.LittleEndian.PutUint16(out[certOff+0x0C+uint32(i)*2:], ch)
	}
	binary.LittleEndian.PutUint32(out[certOff+0x9C:], 0x400003FF) // AllowedMedia (HDD/DVD/CD/non-secure HDD)
	binary.LittleEndian.PutUint32(out[certOff+0xA0:], 7)          // GameRegion (All)
	binary.LittleEndian.PutUint32(out[certOff+0xA4:], 0xFFFFFFFF) // GameRatings
	binary.LittleEndian.PutUint32(out[certOff+0xAC:], 1)          // Version

	// 3. Section Headers + Names + Raw Payloads
	for i, s := range cfg.Sections {
		off := secTblOff + uint32(i)*xbeSectionHdrSize
		binary.LittleEndian.PutUint32(out[off+0x00:], s.Flags)
		binary.LittleEndian.PutUint32(out[off+0x04:], s.VirtualAddr)
		binary.LittleEndian.PutUint32(out[off+0x08:], virtSizes[i])
		binary.LittleEndian.PutUint32(out[off+0x0C:], rawOffsets[i])
		binary.LittleEndian.PutUint32(out[off+0x10:], rawSizes[i])
		binary.LittleEndian.PutUint32(out[off+0x14:], xbeBaseAddress+nameOffsets[i])
		binary.LittleEndian.PutUint32(out[off+0x18:], 0) // SectionRefCount
		binary.LittleEndian.PutUint32(out[off+0x1C:], xbeBaseAddress+refWordsOff+uint32(i)*4)
		binary.LittleEndian.PutUint32(out[off+0x20:], xbeBaseAddress+refWordsOff+uint32(i)*4+2)
		digest := xbeSectionDigest(s.Data)
		copy(out[off+0x24:off+0x38], digest[:])

		copy(out[nameOffsets[i]:], []byte(s.Name))
		out[nameOffsets[i]+uint32(len(s.Name))] = 0

		copy(out[rawOffsets[i]:rawOffsets[i]+rawSizes[i]], s.Data)
	}

	// 4. Debug strings (ASCII + UTF-16LE) and XBOXKRNL library version record
	copy(out[debugStrOff:], []byte(debugName))
	for i, r := range debugName {
		binary.LittleEndian.PutUint16(out[debugWideOff+uint32(i)*2:], uint16(r))
	}
	copy(out[libsOff:], []byte("XBOXKRNL"))
	binary.LittleEndian.PutUint16(out[libsOff+8:], 1)
	binary.LittleEndian.PutUint16(out[libsOff+10:], 0)
	binary.LittleEndian.PutUint16(out[libsOff+12:], 0x0F47)
	binary.LittleEndian.PutUint16(out[libsOff+14:], 0x4001)
	return out, nil
}

// BuildXBEFromELF loads an i686 ELF32 binary, extracts its flat PT_LOAD image,
// resolves `_start` and `dxb_kernel_thunks`, and packs a standalone .xbe.
func BuildXBEFromELF(elfPath string, extraSections []XBESectionSpec) ([]byte, error) {
	f, err := elf.Open(elfPath)
	if err != nil {
		return nil, fmt.Errorf("open elf: %w", err)
	}
	defer f.Close()

	if f.Class != elf.ELFCLASS32 || f.Machine != elf.EM_386 {
		return nil, fmt.Errorf("elf must be 32-bit i386 (got class=%v machine=%v)", f.Class, f.Machine)
	}

	syms, err := f.Symbols()
	if err != nil {
		return nil, fmt.Errorf("read elf symbols: %w", err)
	}
	var entryVA, thunkVA uint32
	for _, s := range syms {
		switch s.Name {
		case "_start":
			entryVA = uint32(s.Value)
		case "dxb_kernel_thunks":
			thunkVA = uint32(s.Value)
		}
	}
	if entryVA == 0 {
		entryVA = uint32(f.Entry)
	}
	if thunkVA == 0 {
		return nil, fmt.Errorf("elf missing required symbol dxb_kernel_thunks")
	}

	var sections []XBESectionSpec
	for _, p := range f.Progs {
		if p.Type != elf.PT_LOAD || p.Memsz == 0 {
			continue
		}
		va := uint32(p.Vaddr)
		if va%xbePageSize != 0 {
			return nil, fmt.Errorf("elf PT_LOAD VA 0x%08x is not page-aligned", va)
		}
		seg := make([]byte, p.Filesz)
		if p.Filesz > 0 {
			if _, err := p.ReadAt(seg, 0); err != nil {
				return nil, fmt.Errorf("read PT_LOAD at 0x%x: %w", p.Vaddr, err)
			}
		}
		name := ".text"
		flags := uint32(xbeSecPreload | xbeSecExecutable)
		if (p.Flags & elf.PF_W) != 0 {
			name = ".data"
			flags = xbeSecWritable | xbeSecPreload
			if (p.Flags & elf.PF_X) != 0 {
				flags |= xbeSecExecutable
			}
		}
		sections = append(sections, XBESectionSpec{
			Name:        name,
			VirtualAddr: va,
			VirtualSize: uint32(p.Memsz),
			Flags:       flags,
			Data:        seg,
		})
	}
	if len(sections) == 0 {
		return nil, fmt.Errorf("elf has no PT_LOAD segments")
	}
	sections = append(sections, extraSections...)

	return BuildXBE(XBEConfig{
		TitleID:         0x44584201,
		TitleName:       "DustyXBCloner",
		EntryPoint:      entryVA,
		KernelThunkAddr: thunkVA,
		Sections:        sections,
	})
}
