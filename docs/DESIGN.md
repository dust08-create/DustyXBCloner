# `DustyXBCloner` — Standalone Original Xbox Drive Backup & Restore Design

> **Target:** Original Xbox (Pentium III 733 MHz, 64 MB / 128 MB RAM, 100 Mbps MCPX Ethernet, ATA/UDMA HDD up to 2 TB+ / 16 TB Cerbios)  
> **Format:** Single standalone `.xbe` embedding the OXOS kernel (`H7KRNL` + `H7BOOT`)  
> **Goals:** Full-disk & per-partition backup/restore over LAN (Windows/Linux with **zero bespoke PC server**) and directly to/from **Google Drive** over TLS 1.3.

---

## 1. Executive Summary & Key Architectural Decisions

| Area | Chosen Design | Why |
| :--- | :--- | :--- |
| **Runtime & Boot** | Embedded OXOS kernel (`H7KRNL`) + `H7BOOT` trampoline + `OXOS_HANDOFF_BLOCK` (`HaloCeHD` pattern) | Eliminates BIOS fragmentation (stock, Cerbios, Stellar, Evox M8+, X2), runs 100% from RAM after boot (safe to overwrite `C:`/`E:`/`F:`/`G:`), provides unified 48-bit LBA UDMA + NVNet + SMBus surface. |
| **Local LAN (Primary)** | **Xbox-hosted HTTP/1.1 server** (`http://<ip>:8080`, embedded Web UI + streaming `GET`/`PUT` API + mDNS) | True **zero-setup** on Windows/Linux/macOS — works in any browser or `curl`/`wget`/PowerShell with no SMB sharing rules, no Windows 11 24H2 signing friction, and saturates 100 Mbps (~10.5–11.5 MB/s). |
| **Local LAN (Secondary)** | **SMB2/SMB3 Client (`libsmb2`)** with NTLMv2 + SMB signing | Enables controller-only push/pull directly to a Windows share, Linux Samba share, or home NAS without touching a PC. |
| **Cloud Auth** | **Google OAuth 2.0 Device Flow** (`device/code`) + on-screen QR code + **`drive.file`** scope | Verified against Google's Limited-Input Device policy: `drive` and `drive.readonly` are blocked (`invalid_scope`), while `drive.file` is explicitly allowed, non-sensitive, visible in the user's Drive, and supports both backup and restore. |
| **TLS 1.3 Stack** | **mbedTLS 3.6 LTS** (`TLS_CHACHA20_POLY1305_SHA256` + `X25519`) + SNTP clock sync | BearSSL lacks TLS 1.3 (stalled project). mbedTLS 3.6 supports full TLS 1.3; `ChaCha20-Poly1305` runs at ~20–30 MB/s on 733 MHz P3 (no SSE2/AES-NI), comfortably exceeding the 11.5 MB/s NIC. SNTP fixes dead clock-capacitor dates before cert validation. |
| **Image Format** | **`oxb-v1`** bundle: `manifest.json` + `eeprom.bin` + 256 MiB split `.oxc` volumes made of **4 MiB SHA-256-verified segments**, block zero-skipping, optional FATX free-cluster skipping, and **LZ4** compression | Fits cleanly in 64 MB RAM, verifies every 4 MiB segment in RAM *before* writing a single sector to disk, resumes cleanly after network drops, and cuts backup time on partially full 2 TB drives by >80%. |

---

## 2. Boot & OXOS Runtime Architecture (`HaloCeHD` Pattern)

Running a disk imaging tool directly on top of arbitrary Xbox BIOSes is fragile: stock kernels, Evox M8+, Cerbios (extended 14-partition / 16 TB tables), Titan, and Stellar expose different LBA48 tables, different `IOCTL` behaviors, and cannot safely unmount/overwrite the partition from which the `.xbe` was launched.

`DustyXBCloner` solves this by embedding a stripped OXOS kernel inside `default.xbe` and performing a clean kernel switch on startup, mirroring the `HaloCeHD` architecture.

```mermaid
flowchart TD
    A["Host BIOS boots default.xbe<br/>(Stock / Cerbios / Stellar / Evox / X2)"] --> B["Stage 1: Host Pre-Boot Probe<br/>(Runs briefly under host kernel)"]
    B --> B1["Query Partition0..14 via<br/>IOCTL_DISK_GET_PARTITION_INFO"]
    B --> B2["Read EEPROM via SMBus 0xA8<br/>+ Detect 64 MB vs 128 MB RAM"]
    B1 --> C["Write OXOS_HANDOFF_BLOCK<br/>to fixed physical page"]
    B2 --> C
    C --> D["Stage 2: H7BOOT Trampoline<br/>Disable IRQs, quiesce NV2A/ATA/MCPX,<br/>relocate embedded H7KRNL"]
    D --> E["Stage 3: OXOS Kernel (H7KRNL)<br/>100% RAM-resident runtime"]
    E --> F["DustyXBCloner App<br/>ATA UDMA + FATX + lwIP + mbedTLS + UI"]
```

### 2.1 Stage 1: Host-Kernel Pre-Boot Probe & Partition Hand-Over
Before leaving the host BIOS kernel, a small loader stub collects everything that depends on the user's active BIOS configuration:

1. **Partition Table Hand-Over:** Iterates `\Device\Harddisk0\Partition0` through `Partition14` calling `NtDeviceIoControlFile(..., IOCTL_DISK_GET_PARTITION_INFO, ...)` to capture exact `{partition_index, starting_offset_bytes, length_bytes, hidden_sectors}` for every partition the host BIOS recognizes.
   - `Partition0` gives the total visible disk size; `Partition1` (`E:`), `Partition2` (`C:`), `Partition3` (`X:`), `Partition4` (`Y:`), `Partition5` (`Z:`), `Partition6` (`F:`), `Partition7` (`G:`), and `Partition8..14` (Cerbios/extended) are recorded verbatim.
   - If the host kernel fails to report extended partitions (e.g., booted from a minimal recovery environment), OXOS falls back to parsing raw sector 0 (`****PARTINFO****` LBA48 table + Cerbios/Titan extended table).
2. **Hardware & BIOS Fingerprint:** Records total physical RAM (64 MB vs 128 MB via `MmQueryStatistics` / PCI northbridge probe), host kernel version (`XboxKrnlVersion`), and launch path (so the UI knows whether it booted from `C:`, `E:`, `F:`, or `DVD`).
3. **Handoff Struct (`OXOS_HANDOFF_BLOCK`):** Packed with a magic header (`"OXBK"`), CRC32, and version into a reserved physical page below 64 MB that `H7BOOT` preserves across the kernel switch.

### 2.2 Stage 2 & 3: `H7BOOT` Switch & RAM-Resident OXOS Surface
- **XBE Sections:** `default.xbe` embeds `H7KRNL` (stripped OXOS kernel image) and `H7BOOT` (real/protected-mode trampoline) as raw XBE sections.
- **Clean Hardware Takeover:** `H7BOOT` halts host DMA engines, masks PIC/APIC interrupts, initializes OXOS page tables (identity/flat mapping for 64 MB or 128 MB), and jumps into `H7KRNL` with the physical address of `OXOS_HANDOFF_BLOCK`.
- **Unified Hardware Surface under OXOS:**
  - **Raw Block Device (`hd0`):** Direct PIO/UDMA ATA driver with 48-bit LBA support (up to 128 PiB theoretical; tested for 2 TB–16 TB drives), ATA `IDENTIFY DEVICE` capture (model, serial, firmware, security/lock status), and UDMA2/4/5 transfers (~33–66 MB/s).
  - **FATX Layer:** Lightweight read/write FATX16/FATX32 driver used to read cluster allocation maps (for sparse free-cluster skipping), inspect partition health, and optionally read/write `DustyXBCloner.ini` or resume checkpoints.
  - **SMBus / EEPROM:** Direct read of the 256-byte EEPROM at SMBus address `0xA8`, plus built-in Xbox v1.0 / v1.1–1.5 / v1.6 RC4/HMAC-SHA1 decryption to extract the 16-byte HDD key, MAC address, serial number, and region.
  - **Networking:** MCPX NVNet 100 Mbps Ethernet driver feeding **lwIP** (DHCP, DNS, SNTP, mDNS, BSD sockets).
  - **Display & Input:** Simple NV2A linear framebuffer (640×480 progressive/interlaced) with crisp bitmap font, QR code renderer, and OHCI USB gamepad driver.
- **100% RAM-Resident Benefit:** Once `H7KRNL` boots, `DustyXBCloner` has **zero runtime dependency on the hard drive**. It can safely image, format, or overwrite `C:`, `E:`, `F:`, `G:`, or the entire raw disk without ever crashing itself.

### 2.3 64 MB RAM Memory Budget
All core functionality is strictly engineered for a **64 MB retail Xbox**; 128 MB Xboxes simply expand the streaming ring buffers for smoother burst absorption.

| Subsystem | 64 MB Budget | 128 MB Scaling | Notes |
| :--- | :---: | :---: | :--- |
| OXOS Kernel + Drivers + lwIP pbufs | 6.0 MB | 6.0 MB | Static pools, no heap fragmentation |
| NV2A Double Framebuffer (640×480×32) | 2.4 MB | 2.4 MB | Clean 480p/480i UI + QR code |
| `DustyXBCloner` Code + Static Data + Stacks | 3.5 MB | 3.5 MB | Includes mbedTLS, libsmb2, LZ4, SHA-256 |
| TLS 1.3 + HTTP / SMB2 Session State | 0.5 MB | 0.5 MB | ~64 KB per active TLS 1.3 connection |
| Double-Buffered Segment Pipeline (2 × 4 MiB) | 8.0 MB | 16.0 MB | Overlap ATA DMA + LZ4 + Network I/O |
| ATA UDMA Bounce + LZ4 Work Buffers | 2.0 MB | 4.0 MB | 64 KiB LZ4 hash table + scratch |
| FATX Free-Cluster Bitmap (max 2 TB @ 64 KB) | 4.0 MB | 4.0 MB | 1 bit/cluster; streamed for >2 TB |
| **Total Active Footprint** | **~26.4 MB** | **~36.4 MB** | **>37 MB free headroom on 64 MB Xbox** |

---

## 3. Local Windows & Linux Transfer (Zero Bespoke PC Server)

### 3.1 Protocol Trade-Off Matrix

| Protocol | PC Setup Required (Win / Linux) | 100 Mbps LAN Throughput | Browser / CLI Support | Verdict |
| :--- | :--- | :---: | :--- | :--- |
| **Xbox-hosted HTTP/1.1 + Web UI** | **Zero** (just open URL or run `curl`) | **10.5–11.5 MB/s** | Chrome, Edge, Firefox, Safari, `curl`, `wget`, PowerShell, `rclone` | **PRIMARY** |
| **SMB2/3 Client (`libsmb2`)** | Share a folder (Win11 24H2 requires auth + signing) | **7.5–9.5 MB/s** (signed) | Native Windows Share, Samba, Synology/TrueNAS | **SECONDARY** (Controller-only) |
| **WebDAV (Xbox-hosted)** | Registry hacks on Windows (50 MB file cap + no HTTP Basic Auth) | 8–10 MB/s | Broken out-of-box on Windows Explorer | **Reject** |
| **FTP (Xbox-hosted)** | Needs FTP client (browsers dropped `ftp://`), passive port firewall pain | 9–11 MB/s | FileZilla / CLI only; poor streaming integrity | **Reject** |
| **NFS Client** | Needs NFS server on Linux; painful on Windows Home/Pro | 10–11 MB/s | Poor Windows ergonomics | **Reject** |

### 3.2 Primary Path: Xbox-Hosted HTTP/1.1 Server (Zero PC Setup)
`DustyXBCloner` runs a lightweight, non-blocking HTTP/1.1 server on port `8080` over lwIP and advertises `DustyXBCloner.local` via lwIP's built-in **mDNS** responder (supported natively on Windows 10/11, Linux Avahi, and macOS). The Xbox screen displays both the URL (`http://192.168.x.x:8080` / `http://DustyXBCloner.local:8080`) and a scannable QR code.

- **Embedded Single-Page Web UI (`GET /`):** A ~12 KB gzipped HTML/JS page served from RAM. Users on Windows or Linux open it in any browser to:
  - Inspect console hardware, EEPROM/HDD key, and partition table.
  - Click **Backup** on any partition (`C:`, `E:`, `F:`, `G:`, or Full Disk) — downloads directly to the PC's Downloads folder as a streaming `.oxb` archive (or per-chunk files via a tiny generated `.sh`/`.ps1` helper script for multi-chunk 2 TB backups).
  - Drag-and-drop a backup manifest/chunk to **Restore** — streams over `PUT` directly to the Xbox with live SHA-256 verification and progress bar.
- **Clean Streaming REST Endpoints (for `curl`, `wget`, PowerShell, `rclone`):**
  - `GET /api/v1/info` — JSON console & partition metadata.
  - `GET /api/v1/eeprom.bin` — Raw 256-byte EEPROM dump.
  - `GET /api/v1/backup/manifest?scope=C|E|F|G|full&sparse=1&lz4=1` — Generates/returns `manifest.json` + chunk map.
  - `GET /api/v1/backup/chunk/{id}` — Streams `.oxc` chunk with `Accept-Ranges: bytes` (full `curl -C -` resume support).
  - `PUT /api/v1/restore/manifest` — Uploads `manifest.json` to arm a restore session (requires physical Xbox controller confirmation before writes are unlocked!).
  - `PUT /api/v1/restore/chunk/{id}` — Streams `.oxc` chunk; Xbox verifies each 4 MiB segment's SHA-256 in RAM before committing to disk.
- **Security Guard:** All destructive `PUT /api/v1/restore/*` endpoints return `403 Forbidden` until the user physically holds `L+R+START` on the Xbox controller to unlock the restore session with a one-time 6-digit PIN shown on the TV.

### 3.3 Secondary Path: SMB2/SMB3 Client (`libsmb2`) for Controller-Only / NAS Backups
For users who want to back up directly to a Windows PC, Linux Samba box, or home NAS **using only the Xbox controller**:

- **Library:** `sahlberg/libsmb2` (LGPLv2.1, portable C, maps cleanly onto lwIP POSIX sockets via `LWIP_COMPAT_SOCKETS=1`).
- **Windows 11 24H2 Compatibility:** Windows 11 24H2 enforces **mandatory SMB signing** and disables guest auth by default. `libsmb2` natively supports **SMB 2.02–3.1.1**, built-in **NTLMSSP (NTLMv2)** authentication, and **SMB2/3 message signing** (HMAC-SHA256 / AES-CMAC via mbedTLS primitives).
- **Configuration:** Share path (`smb://192.168.1.50/XboxBackups`), username, and password can be entered via on-screen keyboard or pre-configured in `DustyXBCloner.ini` (with optional EEPROM-key-encrypted credential storage).
- **lwIP Tuning:** Cap `libsmb2` max read/write size to 64 KiB–256 KiB and limit multi-credit concurrency so lwIP pbuf pools stay bounded inside 64 MB RAM.

---

## 4. Direct Google Drive Backup & Restore from `.xbe`

### 4.1 Verified Google OAuth 2.0 Device Flow & Scope Restrictions
Google's **OAuth 2.0 for TV and Limited-Input Device Applications** (`https://oauth2.googleapis.com/device/code`) strictly restricts which Drive API scopes may be requested:

| Drive Scope | Allowed in Device Flow? | Notes |
| :--- | :---: | :--- |
| `https://www.googleapis.com/auth/drive` | **NO** (`invalid_scope`) | Full-drive access is explicitly blocked for limited-input devices. |
| `https://www.googleapis.com/auth/drive.readonly` | **NO** (`invalid_scope`) | Broad read-only access is also blocked. |
| `https://www.googleapis.com/auth/drive.appdata` | **YES** | Hidden app-data folder; user cannot see/download backups in Drive web UI. |
| `https://www.googleapis.com/auth/drive.file` | **YES (CHOSEN)** | Per-file/per-folder access to everything created by `DustyXBCloner`. |

**Why `drive.file` is the ideal fit:**
1. **Non-sensitive scope:** Avoids Google's expensive CASA Tier 2/3 third-party security audit while keeping user consent minimal and trustworthy (the Xbox cannot see or touch any unrelated personal files).
2. **Full Backup + Restore Lifecycle:** `DustyXBCloner` creates `My Drive/Xbox Backups/<Console-Serial>/`, uploads `manifest.json`, `eeprom.bin`, and `.oxc` chunks into it, and retains full read/list/download/delete access to all of them — allowing restore on the **same Xbox or a replacement Xbox** signed into the same Google account.
3. **User Visibility:** Unlike `drive.appdata`, backups appear visibly in the user's Google Drive so they can inspect storage usage or copy them to a PC.
4. **Known Caveat to Document:** Files *manually* uploaded to Google Drive via a PC browser are invisible to `drive.file` (since they were not created by the `DustyXBCloner` OAuth client ID). If a user wants to restore a PC-local backup, they use the **Local HTTP** path.

**Sign-In Flow on Xbox:**
1. Xbox `POST`s `client_id` + `scope=https://www.googleapis.com/auth/drive.file` to `https://oauth2.googleapis.com/device/code`.
2. TV displays the short `user_code` (e.g., `WDJB-MJHT`), URL (`google.com/device`), and a **QR code**.
3. User approves on phone/PC; Xbox polls `https://oauth2.googleapis.com/token` every `interval` seconds (5 s) until `access_token` + `refresh_token` arrive.
4. `refresh_token` is stored encrypted (AES-128-GCM / ChaCha20-Poly1305 keyed from the Xbox's EEPROM HDD key) so the user never has to re-authenticate.
5. **BYO OAuth Credentials:** `DustyXBCloner` can ship with a community OAuth TV client ID/secret *and* support an `DustyXBCloner.ini` override (`gdrive_client_id`, `gdrive_client_secret`) for users who prefer their own Google Cloud project.

### 4.2 TLS 1.3 on Pentium III (733 MHz, No SSE2 / No AES-NI)

#### BearSSL vs. mbedTLS 3.6 LTS
- **BearSSL — Rejected:** BearSSL **does not support TLS 1.3** (upstream development stalled; major projects like `curl` dropped BearSSL support). It is unsuitable for a new long-lived cloud client.
- **mbedTLS 3.6 LTS — Selected:** Actively maintained LTS release with production-ready **TLS 1.3** (`MBEDTLS_SSL_PROTO_TLS1_3`), PSA Crypto API, clean zero-OS / lwIP socket callbacks, and first-class `TLS_CHACHA20_POLY1305_SHA256` support.

#### Cipher Suite & Pentium III Performance Analysis
The Original Xbox CPU is a 733 MHz Pentium III (Coppermine: 32-bit x86, MMX, SSE1 — **no SSE2, no AES-NI, no PCLMULQDQ**).
- Software AES-GCM is penalized by constant-time GHASH (~8–15 MB/s).
- **`TLS_CHACHA20_POLY1305_SHA256`** uses pure 32-bit add-rotate-XOR (ARX) operations, which map directly to Pentium III ALU pipelines:
  - ChaCha20: ~15–20 cycles/byte (~35–48 MB/s @ 733 MHz).
  - Poly1305: ~8–12 cycles/byte.
  - **Combined AEAD throughput: ~20–30 MB/s** — roughly **2×–2.5× faster than the 100 Mbps Ethernet wire limit (~11.5 MB/s)**. TLS 1.3 encryption will **not** bottleneck transfers.
- **Handshake:** Prefer `X25519` key exchange (~2–4 ms on 733 MHz P3) and `ECDSA-P256` / `RSA-PSS` server cert verification.
- **Footprint (trimmed `mbedtls_config.h`):**
  - Disable DTLS, TLS 1.0/1.1, server mode, Camellia/ARIA/DES/3DES, and unused curves.
  - Code size: **~240–300 KB** `.text`.
  - RAM per connection: **~48–64 KB** (two 16 KiB TLS record buffers + handshake context).

#### Minimal CA Root Bundle & Clock-Capacitor SNTP Fix
- **Pinned Root Bundle (~10 KB DER embedded in `.xbe`):**
  - **Google Trust Services:** `GTS Root R1`, `GTS Root R2` (RSA-4096), `GTS Root R3`, `GTS Root R4` (ECC P-384) — covers `oauth2.googleapis.com` and `www.googleapis.com`.
  - **GlobalSign Root CA** — cross-sign fallback for GTS.
  - **ISRG Root X1 & X2** (Let's Encrypt) — future-proofs optional custom HTTPS endpoints.
- **SNTP Clock Sync (Critical Xbox Requirement):** Many Original Xboxes have removed/dead clock capacitors and boot with dates in 2001/2002, causing X.509 `notBefore` validation to reject Google's certificates. Immediately upon DHCP lease, OXOS runs a minimal **SNTP client** (UDP port 123 against `time.google.com` / `pool.ntp.org`, ~80 lines of C) to set the system wall clock before opening any TLS socket.

### 4.3 Google Drive Resumable Upload API & Multi-Part Split Images
Google Drive supports individual files up to 5 TB, requires every intermediate `uploadType=resumable` chunk to be an exact multiple of **256 KiB**, and keeps resumable session URIs valid for **1 week**.

- **Why Split Volumes (256 MiB `.oxc` files) Instead of One 2 TB Blob?**
  - A 2 TB drive at 100 Mbps takes many hours even with sparse skipping; splitting into **256 MiB logical volume files** (`part6_F.0000.oxc`, `part6_F.0001.oxc`, …) makes progress atomic, lets users resume across days/reboots cleanly, and allows selective per-partition restore.
- **Upload Chunk Size:** **4 MiB** (16 × 256 KiB) per HTTP `PUT` request.
  - Fits twice in RAM (8 MiB double-buffered) inside our 64 MB budget.
  - Minimizes HTTP round-trip overhead while keeping retransmission cost tiny on flaky Wi-Fi bridges.
- **Disconnect & Resume Protocol:**
  1. Initiate session: `POST https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable` with JSON metadata (`name`, `parents: [backupFolderId]`) → capture `Location` session URI.
  2. Stream 4 MiB chunks with `Content-Range: bytes <start>-<end>/<total>`. Expect `308 Resume Incomplete` until the final chunk returns `200 OK` + Drive `fileId`.
  3. On TCP drop / `5xx`: exponential backoff, then query `PUT <session_uri>` with `Content-Range: bytes */<total>` → parse returned `Range: bytes=0-<last>` and resume from `<last> + 1`.
  4. **Checkpoint Persistence:** When a writable local scratch path is available (e.g., `E:` or `X:`/`Y:`/`Z:` when not imaging that partition), persist `{backupFolderId, completed_chunks[], active_session_uri}` so even a power outage resumes without re-uploading finished `.oxc` volumes.
- **Drive Restore:** Fetch `manifest.json` via `files.list` (`q="'<folderId>' in parents and trashed=false"`), then stream each `.oxc` file via `GET https://www.googleapis.com/drive/v3/files/{fileId}?alt=media` using HTTP `Range` headers for disconnect recovery.

### 4.4 Device-Flow TV UX, Quota Pre-Flight & Multi-Console Checkpoints

- **On-screen sign-in (640x480 framebuffer):** the OAuth 2.0 Device Flow
  screen shows both a scannable QR code encoding
  `https://www.google.com/device?user_code=XXXX-XXXX` and the same
  `user_code` in large type, so sign-in works from a phone camera or by
  typing the code on any browser. The QR encoder (`src/ui/qr.{h,c}`) is
  freestanding, zero-allocation, byte mode / ECC level L / versions 1-4
  (the device-flow URL is version 3, 29x29 modules), rendered with a
  4-module quiet zone and integer module scaling.
- **Pre-backup quota check:** before any upload starts, query
  `GET https://www.googleapis.com/drive/v3/about?fields=storageQuota`
  and require `remaining >= needed_bytes + margin` (overflow-safe;
  `limit`/`usage` may arrive as JSON strings or bare integers, and a
  missing/zero `limit` means unlimited). Failing this check aborts the
  backup before a single byte is uploaded.
- **Pre-restore space check:** the checkpoint `manifest.json` lists
  per-partition `{index/label, length_bytes}` plus `total_bytes`; every
  listed partition must exist on the target console with
  `target.length_bytes >= required_bytes`, verified against the handoff
  partition table before anything is written.
- **Multi-console deduplicated Drive layout:**

  ```text
  DustyXBCloner/
  ├── consoles/
  │   └── <console_id>/
  │       ├── console.json                  # non-secret metadata only
  │       └── checkpoints/
  │           └── <timestamp>/
  │               └── manifest.json         # written LAST: atomic commit point
  └── blobs/
      └── <sha256>.oxc                      # shared, content-addressed
  ```

  `<console_id>` is a non-reversible SHA-256 hex prefix (128 bits) of a
  domain-separated EEPROM identity input. Raw EEPROM bytes, HDD keys and
  serials never appear in folder names, `console.json`, or any other
  unencrypted Drive metadata, and Drive checkpoints must not carry an
  unencrypted `eeprom.bin`. A blob whose `<sha256>.oxc` already exists
  (non-trashed) in `blobs/` is not re-uploaded, so identical partition
  content across consoles or checkpoints is stored once. Consoles and
  checkpoints list newest-first. A checkpoint is only visible as
  complete once its `manifest.json` lands, so an interrupted backup
  never masquerades as a restorable checkpoint.

---

## 5. Backup Image Format (`oxb-v1`), Compression & Safe Restore

### 5.1 Bundle Structure
Every backup (Local HTTP, SMB, or Google Drive) produces an identical, self-contained directory bundle:

```text
XboxBackup_20261216-210000_12345678/
├── manifest.json          # Master index, hardware/BIOS metadata, partition map, chunk hashes
├── eeprom.bin             # Raw 256-byte EEPROM
├── eeprom_decoded.json    # Decrypted HDD key, MAC, serial, region, video mode
├── ata_identify.bin       # Raw 512-byte ATA IDENTIFY DEVICE response
├── partition_table.bin    # Raw sector 0 (LBA48/Cerbios table) + host handoff table
├── part2_C.0000.oxc       # 256 MiB (max) split volume containing 4 MiB verified segments
├── part1_E.0000.oxc
└── part6_F.0000.oxc ...   # Continues as .0001.oxc, .0002.oxc, ...
```

### 5.2 `.oxc` Volume & 4 MiB Verified Segment Format
A key constraint on a 64 MB Xbox is **verify-before-write**: we cannot buffer a 256 MiB file in RAM to check its SHA-256 before writing to disk. Therefore, each `.oxc` volume is composed of sequential **4 MiB Verified Segments**:

```text
+-------------------------------------------------------------------+
| OXC Volume Header (64 bytes): magic "OXC1", part_id, vol_index,   |
|   start_lba, segment_count, flags (LZ4 / FATX_SPARSE)             |
+-------------------------------------------------------------------+
| Segment 0 (covers up to 4 MiB raw = 8,192 sectors):               |
|   Segment Header: raw_lba, raw_len, stored_len, block_mask[64],   |
|                   sha256_raw[32], sha256_stored[32]               |
|   Payload: up to 64 × 64 KiB blocks (omitted if zero/sparse;      |
|            stored LZ4-compressed or raw if incompressible)        |
+-------------------------------------------------------------------+
| Segment 1 ... Segment 63                                          |
+-------------------------------------------------------------------+
```

- **Streaming Verify-Before-Write:** During restore, each 4 MiB segment is downloaded into the 4 MiB RAM buffer, its `sha256_stored` is verified, it is decompressed (LZ4) and expanded (sparse zeros) into the 4 MiB raw output buffer, its `sha256_raw` is verified, and **only after both hashes pass** are those 8,192 sectors written via ATA UDMA. A corrupt download can never silently corrupt the Xbox hard drive.

### 5.3 Sparse Zero-Skipping & Streaming LZ4 on Pentium III
1. **Block-Level Zero Skipping (Always On):** Every 64 KiB block is scanned with a 32-bit/MMX zero check (>400 MB/s). All-zero blocks set a bit in `block_mask` and emit **0 payload bytes**.
2. **FATX Free-Cluster Skipping (Default ON for partition backups; OFF for forensic raw):** Before backing up a FATX partition, OXOS reads its FAT allocation table into the 4 MB cluster bitmap. Unallocated clusters are skipped at the ATA layer (never even read from disk) and marked zero in `block_mask`. On a 2 TB drive holding 300 GB of games, this cuts backup size and time by **~80–85%**.
3. **LZ4 Compression (`LZ4_compress_fast`, 64 KiB blocks):**
   - Runs at **~60–120 MB/s compress / ~250–400 MB/s decompress** on a 733 MHz Pentium III — completely invisible behind the 11.5 MB/s Ethernet link.
   - If a 64 KiB block compresses to ≥98% of its raw size (e.g., already-compressed Xbox audio/video/XISO), it is stored raw with its per-block raw flag set (zero inflation).

### 5.4 Safe Restore Flow & Brick-Prevention Guards
1. **Pre-Flight Checks:**
   - Validate `manifest.json` schema and confirm `target_disk_sectors >= required_sectors`.
   - Compare backup `eeprom_decoded.json` HDD key against the current console's EEPROM: if mismatched, display a loud warning (important for softmodded/locked stock drives; easily acknowledged on TSOP/modchipped dev Xboxes).
   - Compare partition table layout: warn if restoring a Cerbios extended backup onto a BIOS that doesn't recognize extended partitions.
2. **Explicit `C:` & Full-Disk Overwrite Guards:**
   - Restoring `C:`, the partition table, or Full Disk requires a deliberate physical **two-hand hold** (`Hold L + R + Press START` for 2 seconds) plus PIN entry if initiated from the Web UI.
   - **EEPROM is NEVER overwritten** during disk restore (kept strictly read-only in normal backup/restore flows to prevent permanent lockouts).
3. **Dev Xbox Recovery from Corrupted `E:` / `F:` / `G:`:**
   - Because `DustyXBCloner` runs 100% in RAM under OXOS and can boot from `C:`, `E:`, DVD-R, or PrometheOS/network boot, a corrupted `E:`, `F:`, or `G:` partition never prevents launching the tool.
   - Includes a **Bare-Metal / Corrupted Partition Recovery** mode that writes the saved `partition_table.bin` (or formats clean FATX headers) and streams verified segments directly onto the raw LBA range.

---

## 6. Repository Structure & Phased MVP Roadmap

### 6.1 Proposed Repository Layout
```text
DustyXBCloner/
├── CMakeLists.txt / Makefile     # Cross-compile (i686-pc-mingw32 / nxdk-compatible) + XBE packer
├── boot/
│   ├── host_probe.c              # Stage 1: IOCTL_DISK_GET_PARTITION_INFO + handoff struct
│   └── h7boot_glue.c             # Stage 2: H7BOOT trampoline + H7KRNL embedding
├── kernel/                       # Git submodule or vendored stripped OXOS (H7KRNL)
├── src/
│   ├── main.c                    # App state machine & 64 MB memory pool init
│   ├── storage/
│   │   ├── disk_ata.c            # 48-bit LBA raw disk wrapper + ATA IDENTIFY
│   │   ├── part_table.c          # Handoff + LBA48/Cerbios partition parser
│   │   ├── fatx_sparse.c         # FATX allocation bitmap builder for free-cluster skip
│   │   └── eeprom.c              # SMBus 0xA8 reader + v1.0–1.6 HDD key decryptor
│   ├── format/
│   │   ├── oxb_manifest.c        # manifest.json serializer/parser
│   │   ├── oxc_writer.c          # 4 MiB verified segment + zero-skip + LZ4 + SHA-256
│   │   └── oxc_reader.c          # Verify-before-write restore pipeline
│   ├── net/
│   │   ├── net_init.c            # DHCP + mDNS (DustyXBCloner.local) + SNTP clock sync
│   │   ├── http_server.c         # Primary LAN: embedded Web UI + streaming REST API
│   │   ├── smb_client.c          # Secondary LAN: libsmb2 wrapper (NTLMv2 + signing)
│   │   ├── tls_client.c          # mbedTLS 3.6 TLS 1.3 + ChaCha20-Poly1305 + root CAs
│   │   └── gdrive_client.c       # OAuth Device Flow (drive.file) + resumable upload/download
│   └── ui/
│       ├── fb_ui.c               # 640×480 NV2A UI, progress bars, confirmation guards
│       └── qr_render.c           # On-screen QR code for Web UI & Google Device Flow
└── third_party/                  # lwip, mbedtls (3.6 LTS), libsmb2, lz4, qrcodegen
```

### 6.2 Phased MVP Roadmap (Fast Dev-Xbox Iteration)

| Phase | Milestone | Deliverable & Dev-Xbox Test Criteria |
| :--- | :--- | :--- |
| **MVP Slice 1** | **Boot + Probe + Local HTTP Backup** | Embed `H7KRNL`/`H7BOOT`, hand over partitions via `IOCTL_DISK_GET_PARTITION_INFO`, read EEPROM/HDD key, bring up DHCP + HTTP/1.1 server on `:8080`. **Test:** Boot `.xbe` on dev Xbox, run `curl http://<xbox-ip>:8080/api/v1/eeprom.bin` and stream raw `C:` partition at ~10+ MB/s to Windows/Linux. |
| **MVP Slice 2** | **`oxb-v1` Format + LZ4/Sparse + Safe HTTP Restore** | Implement 4 MiB SHA-256-verified `.oxc` segments, block zero-skipping, FATX free-cluster skipping, LZ4 compression, embedded browser Web UI, and `PUT` restore with verify-before-write + `L+R+START` guard. **Test:** Back up `C:` and `E:`, intentionally corrupt a test file on `E:`, restore from browser, verify bit-exact recovery. |
| **MVP Slice 3** | **Direct Google Drive Backup & Restore** | Add SNTP clock sync, mbedTLS 3.6 TLS 1.3 (`ChaCha20-Poly1305`), OAuth Device Flow (`drive.file`) with on-screen QR code, 4 MiB `uploadType=resumable` streaming into 256 MiB `.oxc` volumes, disconnect resume, and Drive restore. **Test:** Unplug Ethernet mid-upload, plug back in, confirm `308 Resume Incomplete` resumes cleanly and restores `C:` from Drive. |
| **MVP Slice 4** | **SMB2/3 Client + 2 TB+ Bare-Metal Polish** | Integrate `libsmb2` (NTLMv2 + Windows 11 24H2 signing) for controller-only NAS/PC backups, mDNS (`DustyXBCloner.local`), 128 MB RAM ring-buffer scaling, local resume checkpointing, and blank-HDD / corrupted `F:`/`G:` bare-metal recovery wizard. |

### 5.5 Slice 2 Incremental Sync (Implemented Core)

The block-hashed incremental sync protocol built on the format above —
64 KiB blocks, SHA-256 two-level segment/block hash tables, LZ4/sparse
segment payload framing, single-block `OBK1` transfer records, the
`/sync` browser UI, and the Drive/local commit rules — is specified in
[`OXB_V1_SYNC.md`](OXB_V1_SYNC.md) and implemented in
`src/format/oxb_sync.{h,c}` with host tests in
`tests/host/test_oxb_sync.c`. Remaining Slice 2 integration is wiring
the specified segment/block data endpoints to the socket/ATA transport.

