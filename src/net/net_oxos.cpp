#include "net_iface.h"
#include "http_server.h"
#include "tls_client.h"
#include "../boot/xbox_krnl.h"
#include "../storage/part_reader.h"
#include "../util/dev_log.h"
#include "../util/mem.h"
#if defined(CLONER_DEV) && CLONER_DEV
#include "../dev/dev_ctl.h"
#endif

#include <network/network_stack.h>
#include <network/network_card.h>

/*
 * Live MCPX NVNet + DHCP + mDNS (dustyxbcloner.local) + TCP :80 HTTP/1.1 Server Driver
 *
 * Uses the vendored OXOS shared network stack (GPL-2.0) with static/contiguous
 * memory pools totaling ~710 KiB (well within the 64 MB stock Xbox budget).
 */

namespace {

constexpr uint32_t RX_DESC_COUNT    = 64u;
constexpr uint32_t TX_DESC_COUNT    = 32u;
constexpr uint32_t HTTP_MAX_CONNS   = 4u; /* inbound :80 connections served at a time */
constexpr uint32_t TCP_CLIENT_CONNS = 2u; /* outbound (TLS) connections, kept free of the server */
constexpr uint32_t TCP_MAX_CONNS    = HTTP_MAX_CONNS + TCP_CLIENT_CONNS;
constexpr uint32_t TCP_RX_BUF_SIZE  = 16384u;
constexpr uint32_t TCP_TX_BUF_SIZE  = 65536u;
constexpr uint32_t REQ_HEAD_CAP     = 4096u;
constexpr uint32_t RESP_HDR_CAP     = 1024u;
constexpr uint32_t RESP_SCRATCH_CAP = 8192u;
constexpr uint32_t STREAM_BUF_CAP   = 32768u;

constexpr ULONG PAGE_READWRITE = 0x004u;
constexpr ULONG PAGE_NOCACHE   = 0x200u;

enum ConnPhase : uint8_t {
    CONN_IDLE = 0,
    CONN_READ_HEAD,
    CONN_SEND_HEAD,
    CONN_SEND_BODY,
    CONN_CLOSING
};

struct HttpConn {
    ConnPhase           phase;
    int32_t             tcp_id;
    char                req_buf[REQ_HEAD_CAP];
    size_t              req_len;
    bool                is_head_method;
    dxb_http_response_t resp;
    char                hdr_buf[RESP_HDR_CAP];
    size_t              hdr_len;
    size_t              hdr_sent;
    char                scratch[RESP_SCRATCH_CAP];
    size_t              static_sent;
    dxb_part_reader_t   part_reader;
    uint64_t            part_pos;
    uint64_t            part_remaining;
    uint8_t             stream_buf[STREAM_BUF_CAP];
    size_t              stream_len;
    size_t              stream_sent;
};

static const dxb_http_context_t *g_http_ctx = nullptr;
static bool     g_net_started = false;
static uint8_t *g_desc_mem    = nullptr;
static uint8_t *g_frame_mem   = nullptr;
static uint8_t  g_tcp_state[oxos::network::TcpMemorySize(TCP_MAX_CONNS)];
static uint8_t  g_tcp_buffers[TCP_MAX_CONNS * (TCP_RX_BUF_SIZE + TCP_TX_BUF_SIZE)];
static HttpConn g_conns[HTTP_MAX_CONNS];
static char     g_ip_text[24] = "0.0.0.0";
static oxos::network::NETWORK_STATE g_last_state = oxos::network::NetNoLink;

/* Monotonic millisecond clock from Xbox ACPI PM timer (0x8008 @ 3.375 MHz) */
static uint32_t g_pm_last = 0;
static uint32_t g_pm_rem  = 0;
static uint32_t g_ms_now  = 0;
static bool     g_pm_init = false;

static uint32_t pm_milliseconds() {
    uint32_t now = oxos::network::CardTicks() & 0x00FFFFFFu;
    if (!g_pm_init) {
        g_pm_last = now;
        g_pm_init = true;
        return 0u;
    }
    uint32_t delta = (now - g_pm_last) & 0x00FFFFFFu;
    g_pm_last = now;
    g_pm_rem += delta;
    while (g_pm_rem >= 3375u) {
        g_pm_rem -= 3375u;
        g_ms_now++;
    }
    return g_ms_now;
}

static void extract_mac_from_handoff(const oxos_handoff_block_t *h, uint8_t mac[6]) {
    if (h != nullptr && (h->flags & OXOS_HANDOFF_FLAG_EEPROM_OK) != 0u) {
        const uint8_t *e = &h->eeprom[0x40];
        bool all_zero = true, all_ff = true;
        for (int i = 0; i < 6; i++) {
            if (e[i] != 0x00u) all_zero = false;
            if (e[i] != 0xFFu) all_ff = false;
        }
        if (!all_zero && !all_ff && (e[0] & 1u) == 0u) {
            dxb_memcpy(mac, e, 6u);
            return;
        }
    }
    /* Locally-administered fallback MAC ("DXB\x01") */
    mac[0] = 0x02u;
    mac[1] = 0x44u;
    mac[2] = 0x58u;
    mac[3] = 0x42u;
    mac[4] = 0x00u;
    mac[5] = 0x01u;
}

static size_t find_header_end(const char *buf, size_t len) {
    if (len < 4u) {
        return 0u;
    }
    for (size_t i = 0; i + 3u < len; i++) {
        if (buf[i] == '\r' && buf[i + 1u] == '\n' &&
            buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
            return i + 4u;
        }
    }
    return 0u;
}

static void reset_conn(HttpConn *c) {
    dxb_part_reader_close(&c->part_reader);
    dxb_memset(c, 0, sizeof(*c));
    c->phase  = CONN_IDLE;
    c->tcp_id = -1;
}

static void finish_conn(HttpConn *c) {
    if (c->tcp_id >= 0) {
        oxos::network::CloseTcp(c->tcp_id);
    }
    dxb_part_reader_close(&c->part_reader);
    c->phase = CONN_CLOSING;
}

static void pump_conn(HttpConn *c) {
    if (c->phase == CONN_IDLE) {
        return;
    }
    if (!oxos::network::IsTcpOpen(c->tcp_id)) {
        reset_conn(c);
        return;
    }

    if (c->phase == CONN_READ_HEAD) {
        if (c->req_len + 1u < REQ_HEAD_CAP) {
            uint32_t got = oxos::network::ReceiveTcp(
                c->tcp_id,
                c->req_buf + c->req_len,
                (uint32_t)(REQ_HEAD_CAP - 1u - c->req_len));
            c->req_len += got;
            c->req_buf[c->req_len] = '\0';
        }

        size_t hdr_end = find_header_end(c->req_buf, c->req_len);
        bool req_ready = false;
        if (hdr_end > 0u) {
            dxb_http_request_t probe;
            if (!dxb_http_parse_request(c->req_buf, c->req_len, &probe) ||
                probe.content_length == 0u ||
                (c->req_len - hdr_end) >= probe.content_length) {
                req_ready = true;
            }
        }
        if (req_ready ||
            c->req_len + 1u >= REQ_HEAD_CAP ||
            oxos::network::TcpPeerClosed(c->tcp_id)) {
            dxb_http_request_t req;
            if (!dxb_http_parse_request(c->req_buf, c->req_len, &req)) {
                static const char bad[] = "{\"error\":\"bad_request\"}";
                c->resp.status_code  = 400;
                c->resp.status_text  = "Bad Request";
                c->resp.content_type = "application/json";
                c->resp.body_kind    = DXB_HTTP_BODY_STATIC;
                c->resp.body_ptr     = (const uint8_t *)bad;
                c->resp.body_len     = sizeof(bad) - 1u;
                c->is_head_method    = false;
            } else {
                dxb_http_context_t live_ctx = *g_http_ctx;
                live_ctx.ip_str = dxb_net_ip_str();
                c->is_head_method = (dxb_strcmp(req.method, "HEAD") == 0);
                dxb_http_route(&live_ctx, &req, &c->resp, c->scratch, sizeof(c->scratch));

                if (!c->is_head_method && c->resp.body_kind == DXB_HTTP_BODY_PARTITION) {
                    if (!dxb_part_reader_open(&c->part_reader, c->resp.partition_index)) {
                        static const char err[] = "{\"error\":\"partition_open_failed\"}";
                        c->resp.status_code  = 500;
                        c->resp.status_text  = "Internal Server Error";
                        c->resp.content_type = "application/json";
                        c->resp.body_kind    = DXB_HTTP_BODY_STATIC;
                        c->resp.body_ptr     = (const uint8_t *)err;
                        c->resp.body_len     = sizeof(err) - 1u;
                    } else {
                        c->part_pos       = c->resp.stream_offset;
                        c->part_remaining = c->resp.stream_length;
                    }
                }
            }

            c->hdr_len  = dxb_http_format_headers(&c->resp, c->hdr_buf, sizeof(c->hdr_buf));
            c->hdr_sent = 0u;
            c->phase    = CONN_SEND_HEAD;
        }
    }

    if (c->phase == CONN_SEND_HEAD) {
        if (c->hdr_sent < c->hdr_len) {
            uint32_t sent = oxos::network::SendTcp(
                c->tcp_id, c->hdr_buf + c->hdr_sent, (uint32_t)(c->hdr_len - c->hdr_sent));
            c->hdr_sent += sent;
        }
        if (c->hdr_sent >= c->hdr_len) {
            if (c->is_head_method || c->resp.body_kind == DXB_HTTP_BODY_NONE) {
                finish_conn(c);
            } else {
                c->phase = CONN_SEND_BODY;
            }
        }
    }

    if (c->phase == CONN_SEND_BODY) {
        if (c->resp.body_kind == DXB_HTTP_BODY_STATIC || c->resp.body_kind == DXB_HTTP_BODY_EEPROM) {
            if (c->static_sent < c->resp.body_len) {
                uint32_t sent = oxos::network::SendTcp(
                    c->tcp_id,
                    c->resp.body_ptr + c->static_sent,
                    (uint32_t)(c->resp.body_len - c->static_sent));
                c->static_sent += sent;
            }
            if (c->static_sent >= c->resp.body_len) {
                finish_conn(c);
            }
        } else if (c->resp.body_kind == DXB_HTTP_BODY_PARTITION) {
            if (c->stream_sent < c->stream_len) {
                uint32_t sent = oxos::network::SendTcp(
                    c->tcp_id,
                    c->stream_buf + c->stream_sent,
                    (uint32_t)(c->stream_len - c->stream_sent));
                c->stream_sent += sent;
            }
            if (c->stream_sent >= c->stream_len) {
                if (c->part_remaining == 0u) {
                    finish_conn(c);
                } else {
                    size_t want = (c->part_remaining > STREAM_BUF_CAP)
                                      ? STREAM_BUF_CAP
                                      : (size_t)c->part_remaining;
                    size_t got = dxb_part_reader_read(&c->part_reader, c->part_pos, c->stream_buf, want);
                    if (got == 0u) {
                        finish_conn(c);
                    } else {
                        c->part_pos       += got;
                        c->part_remaining -= got;
                        c->stream_len      = got;
                        c->stream_sent     = 0u;
                        uint32_t sent = oxos::network::SendTcp(c->tcp_id, c->stream_buf, (uint32_t)got);
                        c->stream_sent += sent;
                    }
                }
            }
        }
    }

    if (c->phase == CONN_CLOSING) {
        if (oxos::network::TcpAllSent(c->tcp_id)) {
            reset_conn(c);
        }
    }
}

/* --- Outbound TCP for the TLS client (dxb_tls_sock_ops_t). Cooperative: each call pumps PollNetwork()
 * (not dxb_net_poll(), so a backup driven from an HTTP handler cannot re-enter the server) until done or timed out. */

constexpr uint32_t SOCK_ADDR_WAIT_MS = 15000u; /* DHCP may still be asking */
constexpr uint32_t SOCK_DNS_MS       = 8000u;
constexpr uint32_t SOCK_CONNECT_MS   = 12000u;
constexpr uint32_t SOCK_IO_MS        = 20000u; /* no progress for this long: an error */
constexpr uint32_t SOCK_CLOSE_MS     = 2000u;

struct SockState {
    int32_t id;
};

static SockState g_sock = { -1 };

static SockState *sock_of(void *user) {
    return user != nullptr ? (SockState *)user : &g_sock;
}

static int sock_connect(void *user, const char *host, uint16_t port) {
    SockState *s = sock_of(user);
    s->id = -1;
    if (!g_net_started || host == nullptr || port == 0u) {
        return -1;
    }
    uint8_t ip[4];
    uint32_t start = pm_milliseconds();
    while (!oxos::network::GetIpAddress(ip)) {
        if (pm_milliseconds() - start >= SOCK_ADDR_WAIT_MS) {
            return -1;
        }
        oxos::network::PollNetwork();
    }
    start = pm_milliseconds();
    for (;;) {
        int32_t r = oxos::network::ResolveHost(host, ip);
        if (r > 0) {
            break;
        }
        if (r < 0 || pm_milliseconds() - start >= SOCK_DNS_MS) {
            dxb_log_line("net: dns failed");
            return -1;
        }
        oxos::network::PollNetwork();
    }
    int32_t id = oxos::network::ConnectTcp(ip, port);
    if (id < 0) {
        return -1;
    }
    start = pm_milliseconds();
    while (!oxos::network::IsTcpConnected(id)) {
        if (!oxos::network::IsTcpOpen(id) || pm_milliseconds() - start >= SOCK_CONNECT_MS) {
            oxos::network::CloseTcp(id);
            dxb_log_line("net: connect failed");
            return -1;
        }
        oxos::network::PollNetwork();
    }
    s->id = id;
    return 0;
}

static int sock_send(void *user, const uint8_t *buf, size_t len) {
    SockState *s = sock_of(user);
    size_t sent = 0u;
    uint32_t last = pm_milliseconds();
    while (sent < len) {
        if (!oxos::network::IsTcpConnected(s->id)) {
            dxb_log_line("net: send closed");
            return -1;
        }
        uint32_t n = oxos::network::SendTcp(s->id, buf + sent, (uint32_t)(len - sent));
        if (n != 0u) {
            sent += n;
            last = pm_milliseconds();
        } else if (pm_milliseconds() - last >= SOCK_IO_MS) {
            dxb_log_line("net: send timeout");
            return -1;
        }
        oxos::network::PollNetwork();
    }
    return (int)sent;
}

/* >0: bytes read; 0: the peer closed with nothing left; -1: error or time-out. */
static int sock_recv(void *user, uint8_t *buf, size_t len) {
    SockState *s = sock_of(user);
    if (len == 0u) {
        return 0;
    }
    uint32_t cap = len > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)len;
    uint32_t start = pm_milliseconds();
    for (;;) {
        uint32_t n = oxos::network::ReceiveTcp(s->id, buf, cap);
        if (n != 0u) {
            return (int)n;
        }
        if (oxos::network::TcpPeerClosed(s->id)) {
            dxb_log_line(oxos::network::IsTcpOpen(s->id) ? "net: recv eof" : "net: recv rst");
            return oxos::network::IsTcpOpen(s->id) ? 0 : -1;
        }
        if (pm_milliseconds() - start >= SOCK_IO_MS) {
            dxb_log_line("net: recv timeout");
            return -1;
        }
        oxos::network::PollNetwork();
    }
}

static void sock_close(void *user) {
    SockState *s = sock_of(user);
    if (s->id < 0) {
        return;
    }
    oxos::network::CloseTcp(s->id);
    uint32_t start = pm_milliseconds();
    while (oxos::network::IsTcpOpen(s->id) && pm_milliseconds() - start < SOCK_CLOSE_MS) {
        oxos::network::PollNetwork();
    }
    s->id = -1;
}

static const dxb_tls_sock_ops_t g_sock_ops = { sock_connect, sock_send, sock_recv, sock_close };

} // namespace

extern "C" {

const dxb_tls_sock_ops_t *dxb_net_tls_sock_ops(void) {
    return &g_sock_ops;
}

uint32_t dxb_net_now_ms(void) {
    return pm_milliseconds();
}


bool dxb_net_init(const dxb_http_context_t *http_ctx) {
    g_http_ctx = http_ctx;
    for (uint32_t i = 0; i < HTTP_MAX_CONNS; i++) {
        reset_conn(&g_conns[i]);
    }

    if (dxb_kernel_thunks.MmAllocateContiguousMemoryEx == nullptr ||
        dxb_kernel_thunks.MmGetPhysicalAddress == nullptr) {
        return false;
    }

    /* Allocate 4 KiB uncached NVNet descriptor ring + 192 KiB contiguous frame buffers below 64 MB */
    constexpr ULONG max_dma_phys = 0x03FFFFFFu;
    g_desc_mem = (uint8_t *)dxb_kernel_thunks.MmAllocateContiguousMemoryEx(
        4096u, 0u, max_dma_phys, 4096u, PAGE_READWRITE | PAGE_NOCACHE);
    if (g_desc_mem == nullptr) {
        return false;
    }

    const ULONG frames_bytes = (RX_DESC_COUNT + TX_DESC_COUNT) * NIC_BUFFER;
    g_frame_mem = (uint8_t *)dxb_kernel_thunks.MmAllocateContiguousMemoryEx(
        frames_bytes, 0u, max_dma_phys, 4096u, PAGE_READWRITE);
    if (g_frame_mem == nullptr) {
        return false;
    }

    oxos::network::NETWORK_SETTINGS cfg;
    dxb_memset(&cfg, 0, sizeof(cfg));
    extract_mac_from_handoff(http_ctx != nullptr ? http_ctx->handoff : nullptr, cfg.Mac);
    cfg.FixedIp[0]          = 192u;
    cfg.FixedIp[1]          = 168u;
    cfg.FixedIp[2]          = 1u;
    cfg.FixedIp[3]          = 99u;
    cfg.TcpPort             = DXB_HTTP_PORT;
    cfg.HostName            = DXB_MDNS_HOSTNAME;
    cfg.Milliseconds        = pm_milliseconds;
    cfg.Descriptors         = g_desc_mem;
    cfg.DescriptorsPhysical = dxb_kernel_thunks.MmGetPhysicalAddress(g_desc_mem);
    cfg.Frames              = g_frame_mem;
    cfg.FramesPhysical      = dxb_kernel_thunks.MmGetPhysicalAddress(g_frame_mem);
    cfg.ReceiveCount        = RX_DESC_COUNT;
    cfg.TransmitCount       = TX_DESC_COUNT;
    cfg.Tcp                 = g_tcp_state;
    cfg.TcpBuffers          = g_tcp_buffers;
    cfg.TcpConnections      = TCP_MAX_CONNS;
    cfg.TcpReceiveSize      = TCP_RX_BUF_SIZE;
    cfg.TcpSendSize         = TCP_TX_BUF_SIZE;
    cfg.TcpIdleMs           = 30000u;
    cfg.TcpClientSlots      = TCP_CLIENT_CONNS;
    /* Fallback route for the fixed address (192.168.1.99/24): DHCP's options 1, 3 and 6 replace it on a lease. */
    cfg.FixedMask[0] = 255u; cfg.FixedMask[1] = 255u; cfg.FixedMask[2] = 255u; cfg.FixedMask[3] = 0u;
    cfg.FixedGateway[0] = 192u; cfg.FixedGateway[1] = 168u; cfg.FixedGateway[2] = 1u; cfg.FixedGateway[3] = 1u;
    cfg.FixedDns[0] = 192u; cfg.FixedDns[1] = 168u; cfg.FixedDns[2] = 1u; cfg.FixedDns[3] = 1u;
#if defined(CLONER_DEV) && CLONER_DEV
    dxb_dev_init(http_ctx != nullptr ? http_ctx->handoff : nullptr,
                 dxb_net_ip_str, pm_milliseconds, nullptr);
    cfg.QueryPort           = DXB_DEV_UDP_PORT;
    cfg.AnswerQuery         = dxb_dev_handle_udp;
#endif

    /* Ensure NVNet PCI BAR0 & memory decode are active before quiescing host NIC DMA */
    uint32_t pci_ids = oxos::network::ReadCardPci(0x00u);
    if (pci_ids != 0xFFFFFFFFu && pci_ids != 0u) {
        oxos::network::WriteCardPci(0x10u, NIC_REGISTERS);
        oxos::network::WriteCardPci(0x14u, 0xE001u);
        oxos::network::WriteCardPci(0x04u, oxos::network::ReadCardPci(0x04u) | 7u);
        oxos::network::ResetCard();
    }

    g_net_started = oxos::network::StartNetwork(cfg);
    g_last_state  = oxos::network::NetworkState();
    return g_net_started;
}

bool dxb_net_poll(void) {
    if (!g_net_started) {
        return false;
    }

    oxos::network::PollNetwork();

#if defined(CLONER_DEV) && CLONER_DEV
    dxb_dev_poll(pm_milliseconds(), oxos::network::StopNetwork);
#endif

    /* Accept any newly established TCP connection on :80 */
    for (;;) {
        int32_t id = oxos::network::AcceptTcp();
        if (id < 0) {
            break;
        }
        bool placed = false;
        for (uint32_t i = 0; i < HTTP_MAX_CONNS; i++) {
            if (g_conns[i].phase == CONN_IDLE) {
                reset_conn(&g_conns[i]);
                g_conns[i].phase  = CONN_READ_HEAD;
                g_conns[i].tcp_id = id;
                placed = true;
                break;
            }
        }
        if (!placed) {
            oxos::network::CloseTcp(id);
        }
    }

    for (uint32_t i = 0; i < HTTP_MAX_CONNS; i++) {
        pump_conn(&g_conns[i]);
    }

    /* Notify caller when network state or IP changes so UI can redraw */
    oxos::network::NETWORK_STATE st = oxos::network::NetworkState();
    char cur_ip[24];
    cur_ip[0] = '\0';
    oxos::network::IpAddressText(cur_ip, sizeof(cur_ip));
    if (cur_ip[0] == '\0') {
        dxb_memcpy(cur_ip, "0.0.0.0", 8u);
    }

    bool changed = (st != g_last_state) || (dxb_strcmp(cur_ip, g_ip_text) != 0);
    if (changed) {
        g_last_state = st;
        dxb_memcpy(g_ip_text, cur_ip, sizeof(g_ip_text));
        char msg[64];
        dxb_strbuf_t sb;
        dxb_sb_init(&sb, msg, sizeof(msg));
        dxb_sb_puts(&sb, "net: state=");
        dxb_sb_puts(&sb, dxb_net_status_str());
        dxb_sb_puts(&sb, " ip=");
        dxb_sb_puts(&sb, g_ip_text);
        dxb_log_line(msg);
    }
    return changed;
}

const char *dxb_net_status_str(void) {
    if (!g_net_started) {
        return "NIC INIT FAILED";
    }
    switch (oxos::network::NetworkState()) {
        case oxos::network::NetNoLink: return "NO LINK";
        case oxos::network::NetAsking: return "DHCP...";
        case oxos::network::NetLeased: return "DHCP READY";
        case oxos::network::NetFixed:  return "STATIC READY";
        case oxos::network::NetTaken:  return "NIC TAKEN";
        default:                       return "UNKNOWN";
    }
}

const char *dxb_net_ip_str(void) {
    return g_ip_text;
}

} // extern "C"
