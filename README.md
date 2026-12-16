# DustyXBCloner

Standalone Original Xbox Drive Backup & Restore `.xbe` powered by an embedded **OXOS** kernel (`64 MB` & `128 MB` consoles, stock/Cerbios/Stellar/EvoX/X2 compatible).

## Key Features (Planned)
- **Zero-dependency PC / Linux / macOS UX:** Launch `DustyXBCloner.xbe` on the Xbox and open `http://<xbox-ip>:8080` in **any web browser** (no PC software required!) to back up or restore partitions at full 100 Mbps wire speed (`~11 MB/s`).
- **Direct Google Drive Backup & Restore:** Sign in via Google OAuth 2.0 Device Flow (`google.com/device` + QR code, `drive.file` scope) with TLS 1.3 (`mbedTLS 3.6 LTS`, `ChaCha20-Poly1305`) and resumable 256 MiB `.oxc` volumes.
- **Controller-only SMB2/3 option:** Optional `libsmb2` client for pushing/pulling directly to Windows shares, Linux Samba, or home NAS.
- **Safe & 64 MB friendly:** Runs 100% from RAM (~26.4 MB active footprint) after switching to embedded OXOS + adopting the host kernel's partition table, with LZ4 + sparse zero-skipping and pre-write SHA-256 verification.

See [`docs/DESIGN.md`](docs/DESIGN.md) for the full architecture, 64 MB memory budget, and 4-slice MVP roadmap.