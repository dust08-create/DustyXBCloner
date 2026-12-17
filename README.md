# DustyXBCloner

Standalone Original Xbox Drive Backup & Restore `.xbe` (`64 MB` & `128 MB` consoles, stock/Cerbios/Stellar/EvoX/X2 compatible).

## Key Features
- **Zero-dependency PC / Linux / macOS UX:** Launch `DustyXBCloner.xbe` on the Xbox and open `http://dustyxbcloner.local/` (or `http://<xbox-ip>/`) in **any web browser** (no PC software required!) to back up or restore partitions at full 100 Mbps wire speed (`~11 MB/s`).
- **Direct Google Drive Backup & Restore:** Sign in directly from the Xbox via Google OAuth 2.0 Device Flow (`google.com/device` + on-screen QR code, `drive.file` scope) over static-RAM TLS 1.2 (**BearSSL 0.6**, `ChaCha20-Poly1305` / `AES-128-GCM`) with resumable uploads, per-console checkpoint manifests, and quota/free-space checks.
- **Safe & 64 MB friendly:** Zero-allocation freestanding C99/C++ core with LBA48 partition table support, LZ4 + sparse zero-skipping, and pre-write SHA-256 verification.

See [`docs/DESIGN.md`](docs/DESIGN.md) for the full architecture and 64 MB memory budget, and [`docs/OXB_V1_SYNC.md`](docs/OXB_V1_SYNC.md) for the block-hashed incremental sync protocol (64 KiB blocks, SHA-256 segment/block tables, LZ4 + sparse zero-skip; browser UI at `/sync`).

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

## License & Credits

`DustyXBCloner` is licensed under the **GNU General Public License v2.0** (see [`LICENSE`](LICENSE)).

Huge thanks to the open-source projects and authors whose work makes `DustyXBCloner` possible (full license texts and details in [`NOTICE.md`](NOTICE.md)):

- **OXOS** by **Koos du Preez (`kooscode`)** — [github.com/kooscode/oxos](https://github.com/kooscode/oxos) (**GPL-2.0**). `DustyXBCloner` uses OXOS's zero-allocation freestanding Original Xbox MCPX nForce Ethernet (`NVNet`) driver, ARP, IPv4, ICMP, DHCP, DNS, mDNS, and TCP stack in `third_party/oxos_net/`.
- **BearSSL 0.6** by **Thomas Pornin** — [bearssl.org](https://bearssl.org/) (**MIT License**). Static-RAM TLS 1.2 client (`ChaCha20-Poly1305`, `AES-128-GCM`, X.509 certificate verification) vendored in `third_party/bearssl/`.
- **XboxDev / Cromwell (`forcedeth`)** & **nxdk (`nvnetdrv`)** — Original Xbox MCPX Ethernet hardware bring-up sequences inherited via OXOS.

## Support

Appreciate any support to keep projects flowing! [Support on Ko-fi](https://ko-fi.com/dust08)
