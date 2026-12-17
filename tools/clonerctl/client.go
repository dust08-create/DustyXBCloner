// Copyright (C) 2026 DustyXBCloner contributors
// SPDX-License-Identifier: GPL-2.0-only
package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"hash/crc32"
	"net"
	"os"
	"time"
)

const (
	DefaultPort = 7722
	HeaderLen   = 8
	ChunkMax    = 1024

	CmdPing     byte = 0x01
	CmdStatus   byte = 0x02
	CmdLogs     byte = 0x03
	CmdPutBegin byte = 0x10
	CmdPutChunk byte = 0x11
	CmdPutEnd   byte = 0x12
	CmdRelaunch byte = 0x20

	StatusOK       byte = 0x00
	StatusBadReq   byte = 0x01
	StatusIOErr    byte = 0x02
	StatusBadState byte = 0x03
	StatusCRCErr   byte = 0x04
	StatusBadMagic byte = 0x05
)

var protoMagic = [4]byte{'D', 'X', 'B', 'C'}

type PartitionInfo struct {
	Index int    `json:"i"`
	Label string `json:"l"`
	MB    uint64 `json:"mb"`
}

type StatusResp struct {
	App            string          `json:"app"`
	Version        string          `json:"version"`
	Dev            bool            `json:"dev"`
	IP             string          `json:"ip"`
	Hostname       string          `json:"hostname"`
	HTTPPort       int             `json:"http_port"`
	RAMMB          int             `json:"ram_mb"`
	EEPROMOK       bool            `json:"eeprom_ok"`
	PartitionCount int             `json:"partition_count"`
	LogTotal       uint32          `json:"log_total"`
	Partitions     []PartitionInfo `json:"partitions"`
}

type Client struct {
	Addr       string
	Timeout    time.Duration
	MaxRetries int
	seq        uint16
}

func NewClient(host string, port int) *Client {
	if port <= 0 {
		port = DefaultPort
	}
	return &Client{
		Addr:       net.JoinHostPort(host, fmt.Sprintf("%d", port)),
		Timeout:    800 * time.Millisecond,
		MaxRetries: 5,
	}
}

func (c *Client) exchange(conn net.Conn, cmd byte, payload []byte) (byte, []byte, error) {
	c.seq++
	seq := c.seq

	pkt := make([]byte, HeaderLen+len(payload))
	copy(pkt[0:4], protoMagic[:])
	pkt[4] = cmd
	pkt[5] = 0
	binary.LittleEndian.PutUint16(pkt[6:8], seq)
	copy(pkt[8:], payload)

	respBuf := make([]byte, 1500)
	retries := c.MaxRetries
	if retries < 1 {
		retries = 1
	}
	timeout := c.Timeout
	if timeout <= 0 {
		timeout = 800 * time.Millisecond
	}

	var lastErr error
	for attempt := 0; attempt < retries; attempt++ {
		if _, err := conn.Write(pkt); err != nil {
			lastErr = err
			continue
		}
		_ = conn.SetReadDeadline(time.Now().Add(timeout))
		n, err := conn.Read(respBuf)
		if err != nil {
			lastErr = err
			continue
		}
		if n < HeaderLen || !bytes.Equal(respBuf[0:4], protoMagic[:]) {
			lastErr = fmt.Errorf("short/invalid magic reply (%d bytes)", n)
			continue
		}
		if respBuf[4] != (cmd|0x80) || binary.LittleEndian.Uint16(respBuf[6:8]) != seq {
			// Stale packet from an earlier retry; keep listening once.
			lastErr = fmt.Errorf("unexpected cmd=0x%02x seq=%d (want 0x%02x/%d)",
				respBuf[4], binary.LittleEndian.Uint16(respBuf[6:8]), cmd|0x80, seq)
			continue
		}
		out := make([]byte, n-HeaderLen)
		copy(out, respBuf[HeaderLen:n])
		return respBuf[5], out, nil
	}
	return 0, nil, fmt.Errorf("udp exchange cmd=0x%02x failed after %d attempts: %w", cmd, retries, lastErr)
}

func (c *Client) dial() (net.Conn, error) {
	return net.DialTimeout("udp4", c.Addr, 2*time.Second)
}

func (c *Client) Status() (*StatusResp, []byte, error) {
	conn, err := c.dial()
	if err != nil {
		return nil, nil, err
	}
	defer conn.Close()

	st, body, err := c.exchange(conn, CmdStatus, nil)
	if err != nil {
		return nil, nil, err
	}
	if st != StatusOK {
		return nil, body, fmt.Errorf("status command failed (code=%d)", st)
	}
	var parsed StatusResp
	if err := json.Unmarshal(body, &parsed); err != nil {
		return nil, body, fmt.Errorf("decode status json: %w (raw=%q)", err, string(body))
	}
	return &parsed, body, nil
}

func (c *Client) Logs() (string, error) {
	conn, err := c.dial()
	if err != nil {
		return "", err
	}
	defer conn.Close()

	var out bytes.Buffer
	var offset uint32
	for {
		var req [4]byte
		binary.LittleEndian.PutUint32(req[:], offset)
		st, body, err := c.exchange(conn, CmdLogs, req[:])
		if err != nil {
			return "", err
		}
		if st != StatusOK || len(body) < 10 {
			return "", fmt.Errorf("logs command failed (code=%d, len=%d)", st, len(body))
		}
		avail := binary.LittleEndian.Uint32(body[4:8])
		chunkLen := int(binary.LittleEndian.Uint16(body[8:10]))
		if 10+chunkLen > len(body) {
			return "", fmt.Errorf("truncated logs packet: chunkLen=%d body=%d", chunkLen, len(body))
		}
		if chunkLen == 0 {
			break
		}
		out.Write(body[10 : 10+chunkLen])
		offset += uint32(chunkLen)
		if offset >= avail {
			break
		}
	}
	return out.String(), nil
}

func (c *Client) PutXBE(data []byte) error {
	if len(data) < 64 || string(data[0:4]) != "XBEH" {
		return fmt.Errorf("invalid XBE image (size=%d, missing XBEH magic)", len(data))
	}
	conn, err := c.dial()
	if err != nil {
		return err
	}
	defer conn.Close()

	sum := crc32.ChecksumIEEE(data)

	var beginReq [8]byte
	binary.LittleEndian.PutUint32(beginReq[0:4], uint32(len(data)))
	binary.LittleEndian.PutUint32(beginReq[4:8], sum)
	st, body, err := c.exchange(conn, CmdPutBegin, beginReq[:])
	if err != nil {
		return err
	}
	if st != StatusOK {
		nt := int32(0)
		if len(body) >= 4 {
			nt = int32(binary.LittleEndian.Uint32(body[0:4]))
		}
		return fmt.Errorf("put_begin failed (code=%d nt=0x%08x)", st, uint32(nt))
	}

	chunkBuf := make([]byte, 6+ChunkMax)
	for off := 0; off < len(data); off += ChunkMax {
		n := len(data) - off
		if n > ChunkMax {
			n = ChunkMax
		}
		binary.LittleEndian.PutUint32(chunkBuf[0:4], uint32(off))
		binary.LittleEndian.PutUint16(chunkBuf[4:6], uint16(n))
		copy(chunkBuf[6:6+n], data[off:off+n])

		st, _, err := c.exchange(conn, CmdPutChunk, chunkBuf[:6+n])
		if err != nil {
			return fmt.Errorf("put_chunk at offset %d: %w", off, err)
		}
		if st != StatusOK {
			return fmt.Errorf("put_chunk at offset %d failed (code=%d)", off, st)
		}
	}

	var endReq [8]byte
	binary.LittleEndian.PutUint32(endReq[0:4], uint32(len(data)))
	binary.LittleEndian.PutUint32(endReq[4:8], sum)
	st, body, err = c.exchange(conn, CmdPutEnd, endReq[:])
	if err != nil {
		return err
	}
	if st != StatusOK {
		var actSz, actCRC uint32
		if len(body) >= 8 {
			actSz = binary.LittleEndian.Uint32(body[0:4])
			actCRC = binary.LittleEndian.Uint32(body[4:8])
		}
		return fmt.Errorf("put_end failed (code=%d actual_size=%d actual_crc=0x%08x want_crc=0x%08x)",
			st, actSz, actCRC, sum)
	}
	return nil
}

func (c *Client) Relaunch(launchSpec string) error {
	conn, err := c.dial()
	if err != nil {
		return err
	}
	defer conn.Close()

	var payload []byte
	if launchSpec != "" {
		payload = []byte(launchSpec)
	}
	st, _, err := c.exchange(conn, CmdRelaunch, payload)
	if err != nil {
		return err
	}
	if st != StatusOK {
		return fmt.Errorf("relaunch failed (code=%d)", st)
	}
	return nil
}

func (c *Client) RunXBE(localPath string) error {
	data, err := os.ReadFile(localPath)
	if err != nil {
		return fmt.Errorf("read %s: %w", localPath, err)
	}
	if err := c.PutXBE(data); err != nil {
		return err
	}
	return c.Relaunch("")
}
