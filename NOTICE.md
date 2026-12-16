# Third-Party Notices & Attributions

`DustyXBCloner` is licensed under the **GNU General Public License v2.0** (`LICENSE`).

## OXOS Shared Network Stack (`third_party/oxos_net/`)
- **Source:** OXOS (`shared/network/`: `network_stack.h`, `network_card.h`, `network_internal.h`, `card.cpp`, `ip.cpp`, `mdns.cpp`, `tcp.cpp`)
- **License:** GPL-2.0
- **Purpose:** Zero-allocation, freestanding Original Xbox MCPX nForce Ethernet (NVNet) polled NIC driver, ARP, IPv4, ICMP, DHCP, mDNS (`DustyXBCloner.local`), and TCP server stack.
- The MCPX nForce Ethernet register bring-up and ring descriptor sequences follow XboxDev/cromwell's `forcedeth` order and nxdk's `nvnetdrv` (MIT) as documented in `network_card.h`.
