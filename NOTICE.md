# Third-Party Notices & Attributions

`DustyXBCloner` is licensed under the **GNU General Public License v2.0** (`LICENSE`).

## OXOS Shared Network Stack (`third_party/oxos_net/`)
- **Project:** OXOS — https://github.com/kooscode/oxos
- **Author:** Koos du Preez (`kooscode`) and OXOS contributors
- **Source:** OXOS (`shared/network/`: `network_stack.h`, `network_card.h`, `network_internal.h`, `card.cpp`, `ip.cpp`, `mdns.cpp`, `tcp.cpp`)
- **License:** GPL-2.0
- **Purpose:** Zero-allocation, freestanding Original Xbox MCPX nForce Ethernet (NVNet) polled NIC driver, ARP, IPv4, ICMP, DHCP, DNS, mDNS (`dustyxbcloner.local`), and TCP server/client stack.
- **Changes made (GPL-2.0 §2a):** Extended with outbound TCP client connections (`ConnectTcp`), DNS A-record resolution (`ResolveHost`), DHCP gateway/subnet/DNS routing, and UDP dev-control query dispatch.
- The MCPX nForce Ethernet register bring-up and ring descriptor sequences follow XboxDev/cromwell's `forcedeth` order and nxdk's `nvnetdrv` (MIT) as documented in `network_card.h`.

## BearSSL 0.6 (`third_party/bearssl/`)
- **Project:** BearSSL — https://bearssl.org/
- **Author:** Thomas Pornin (`Copyright (c) 2016 Thomas Pornin <pornin@bolet.org>`)
- **License:** MIT License (full license text in `third_party/bearssl/LICENSE.txt`)
- **Purpose:** Static-RAM, zero-`malloc` TLS 1.2 client (`ECDHE-ECDSA/RSA` with `ChaCha20-Poly1305` and `AES-128-GCM`, SHA-256/SHA-384, X.509 minimal certificate chain verification) used for direct Xbox-to-Google-Drive HTTPS connections.

## Trust Anchor Certificates (`src/net/tls_trust_anchors.h`)
- **Roots:** Google Trust Services Root R1 / R4 (`GTS Root R1`, `GTS Root R4`) and GlobalSign Root CA (`R1`) public root certificates (public key material only, for verifying `oauth2.googleapis.com` and `www.googleapis.com`).
