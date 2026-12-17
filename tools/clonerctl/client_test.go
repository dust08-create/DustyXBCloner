// Copyright (C) 2026 DustyXBCloner contributors
// SPDX-License-Identifier: GPL-2.0-only
package main

import (
	"bytes"
	"encoding/binary"
	"hash/crc32"
	"net"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

type mockDevServer struct {
	pc         net.PacketConn
	mu         sync.Mutex
	logs       string
	uploaded   []byte
	relaunched bool
	dropFirst  bool
	dropped    bool
	stopCh     chan struct{}
}

func startMockDevServer(t *testing.T, logs string, dropFirst bool) *mockDevServer {
	t.Helper()
	pc, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen udp: %v", err)
	}
	s := &mockDevServer{
		pc:        pc,
		logs:      logs,
		dropFirst: dropFirst,
		stopCh:    make(chan struct{}),
	}
	go s.serve()
	t.Cleanup(func() {
		close(s.stopCh)
		_ = pc.Close()
	})
	return s
}

func (s *mockDevServer) port() int {
	return s.pc.LocalAddr().(*net.UDPAddr).Port
}

func (s *mockDevServer) serve() {
	buf := make([]byte, 2048)
	var curBuf []byte
	for {
		_ = s.pc.SetReadDeadline(time.Now().Add(50 * time.Millisecond))
		n, addr, err := s.pc.ReadFrom(buf)
		if err != nil {
			select {
			case <-s.stopCh:
				return
			default:
				continue
			}
		}
		if n < HeaderLen || !bytes.Equal(buf[0:4], protoMagic[:]) {
			continue
		}

		s.mu.Lock()
		if s.dropFirst && !s.dropped {
			s.dropped = true
			s.mu.Unlock()
			continue
		}
		s.mu.Unlock()

		cmd := buf[4]
		seq := binary.LittleEndian.Uint16(buf[6:8])
		reply := func(status byte, payload []byte) {
			out := make([]byte, HeaderLen+len(payload))
			copy(out[0:4], protoMagic[:])
			out[4] = cmd | 0x80
			out[5] = status
			binary.LittleEndian.PutUint16(out[6:8], seq)
			copy(out[8:], payload)
			_, _ = s.pc.WriteTo(out, addr)
		}

		switch cmd {
		case CmdPing, CmdStatus:
			reply(StatusOK, []byte(`{"app":"DustyXBCloner","version":"0.1.4-dev","dev":true,"ip":"127.0.0.1","hostname":"dustyxbcloner.local","http_port":80,"ram_mb":64,"eeprom_ok":true,"partition_count":2,"log_total":42,"partitions":[{"i":1,"l":"E:","mb":4881},{"i":2,"l":"C:","mb":500}]}`))

		case CmdLogs:
			off := uint32(0)
			if n >= 12 {
				off = binary.LittleEndian.Uint32(buf[8:12])
			}
			avail := uint32(len(s.logs))
			chunk := ""
			if off < avail {
				end := off + 32 // small chunk size to test multi-packet pagination
				if end > avail {
					end = avail
				}
				chunk = s.logs[off:end]
			}
			p := make([]byte, 10+len(chunk))
			binary.LittleEndian.PutUint32(p[0:4], avail)
			binary.LittleEndian.PutUint32(p[4:8], avail)
			binary.LittleEndian.PutUint16(p[8:10], uint16(len(chunk)))
			copy(p[10:], chunk)
			reply(StatusOK, p)

		case CmdPutBegin:
			total := binary.LittleEndian.Uint32(buf[8:12])
			curBuf = make([]byte, total)
			p := make([]byte, 4)
			reply(StatusOK, p)

		case CmdPutChunk:
			off := binary.LittleEndian.Uint32(buf[8:12])
			dlen := binary.LittleEndian.Uint16(buf[12:14])
			copy(curBuf[off:off+uint32(dlen)], buf[14:14+dlen])
			p := make([]byte, 12)
			binary.LittleEndian.PutUint32(p[0:4], off)
			binary.LittleEndian.PutUint32(p[4:8], uint32(dlen))
			reply(StatusOK, p)

		case CmdPutEnd:
			expSz := binary.LittleEndian.Uint32(buf[8:12])
			expCRC := binary.LittleEndian.Uint32(buf[12:16])
			actCRC := crc32.ChecksumIEEE(curBuf)
			p := make([]byte, 8)
			binary.LittleEndian.PutUint32(p[0:4], uint32(len(curBuf)))
			binary.LittleEndian.PutUint32(p[4:8], actCRC)
			if uint32(len(curBuf)) != expSz || actCRC != expCRC {
				reply(StatusCRCErr, p)
			} else {
				s.mu.Lock()
				s.uploaded = append([]byte(nil), curBuf...)
				s.mu.Unlock()
				reply(StatusOK, p)
			}

		case CmdRelaunch:
			s.mu.Lock()
			s.relaunched = true
			s.mu.Unlock()
			reply(StatusOK, nil)
		}
	}
}

func TestClonerCtlStatusLogsAndRun(t *testing.T) {
	wantLogs := strings.Repeat("boot: line ok\nprobe: part E: 4881MB\n", 4)
	srv := startMockDevServer(t, wantLogs, true)

	c := NewClient("127.0.0.1", srv.port())
	c.Timeout = 150 * time.Millisecond
	c.MaxRetries = 4

	// Status should succeed even with first packet dropped
	st, _, err := c.Status()
	if err != nil {
		t.Fatalf("Status failed: %v", err)
	}
	if !st.Dev || st.HTTPPort != 80 || st.PartitionCount != 2 || st.Hostname != "dustyxbcloner.local" {
		t.Fatalf("unexpected status: %+v", st)
	}

	// Logs should paginate cleanly across multiple packets
	gotLogs, err := c.Logs()
	if err != nil {
		t.Fatalf("Logs failed: %v", err)
	}
	if gotLogs != wantLogs {
		t.Fatalf("Logs mismatch: got %d bytes, want %d bytes", len(gotLogs), len(wantLogs))
	}

	// RunXBE uploads multi-chunk XBE and triggers relaunch
	fakeXBE := make([]byte, 2500)
	copy(fakeXBE[0:4], []byte("XBEH"))
	for i := 4; i < len(fakeXBE); i++ {
		fakeXBE[i] = byte((i * 17) & 0xFF)
	}
	xbePath := filepath.Join(t.TempDir(), "test.xbe")
	if err := os.WriteFile(xbePath, fakeXBE, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := c.RunXBE(xbePath); err != nil {
		t.Fatalf("RunXBE failed: %v", err)
	}

	srv.mu.Lock()
	defer srv.mu.Unlock()
	if !bytes.Equal(srv.uploaded, fakeXBE) {
		t.Fatalf("uploaded XBE bytes mismatch (got %d bytes)", len(srv.uploaded))
	}
	if !srv.relaunched {
		t.Fatalf("expected relaunch command to be received")
	}
}

func TestClonerCtlRejectsNonXBE(t *testing.T) {
	c := NewClient("127.0.0.1", DefaultPort)
	if err := c.PutXBE([]byte("NOT_AN_XBE_FILE_AT_ALL_000000000000000000000000000000000000000000000")); err == nil {
		t.Fatalf("expected PutXBE to reject non-XBEH payload")
	}
}
