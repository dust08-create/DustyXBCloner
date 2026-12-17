# DustyXBCloner

Standalone Original Xbox Drive Backup & Restore `.xbe` powered by an embedded **OXOS** kernel (`64 MB` & `128 MB` consoles, stock/Cerbios/Stellar/EvoX/X2 compatible).

## Key Features (Planned)
- **Zero-dependency PC / Linux / macOS UX:** Launch `DustyXBCloner.xbe` on the Xbox and open `http://<xbox-ip>:8080` in **any web browser** (no PC software required!) to back up or restore partitions at full 100 Mbps wire speed (`~11 MB/s`).
- **Direct Google Drive Backup & Restore:** Sign in via Google OAuth 2.0 Device Flow (`google.com/device` + QR code, `drive.file` scope) with TLS 1.3 (`mbedTLS 3.6 LTS`, `ChaCha20-Poly1305`) and resumable 256 MiB `.oxc` volumes.
- **Controller-only SMB2/3 option:** Optional `libsmb2` client for pushing/pulling directly to Windows shares, Linux Samba, or home NAS.
- **Safe & 64 MB friendly:** Runs 100% from RAM (~26.4 MB active footprint) after switching to embedded OXOS + adopting the host kernel's partition table, with LZ4 + sparse zero-skipping and pre-write SHA-256 verification.

See [`docs/DESIGN.md`](docs/DESIGN.md) for the full architecture, 64 MB memory budget, and 4-slice MVP roadmap, and [`docs/OXB_V1_SYNC.md`](docs/OXB_V1_SYNC.md) for the Slice 2 block-hashed incremental sync protocol (64 KiB blocks, SHA-256 segment/block tables, LZ4 + sparse zero-skip; browser UI at `/sync`).

## Building & Testing

### Host Unit Tests (Go + C)
Requires Go 1.22+ and a host C compiler (`gcc` or `clang` on `PATH`, or via `HOST_CC`):

```sh
cd tools/build
go test -v ./...
```

### Building `DustyXBCloner.xbe`
Requires an `i686-elf` cross-toolchain (`i686-elf-gcc` and `i686-elf-ld` on `PATH`, or pointed to by `TOOLCHAIN_BIN`):

```sh
go -C tools/build run . -root ../.. -out build/DustyXBCloner.xbe
```

## Support

Appreciate any support to keep projects flowing! [Support on Ko-fi](https://ko-fi.com/dust08)
