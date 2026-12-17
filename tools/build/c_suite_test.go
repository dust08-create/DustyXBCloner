package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func findHostCC() (string, error) {
	if envCC := os.Getenv("HOST_CC"); envCC != "" {
		return envCC, nil
	}
	if envCC := os.Getenv("CC"); envCC != "" {
		return envCC, nil
	}
	if p, err := exec.LookPath("gcc"); err == nil {
		return p, nil
	}
	return exec.LookPath("clang")
}

func runHostCTest(t *testing.T, binName string, extraFlags []string, relSources []string) {
	t.Helper()

	cc, err := findHostCC()
	if err != nil {
		t.Skip("no host C compiler (HOST_CC/CC/gcc/clang) found on PATH")
	}

	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatalf("resolve repo root: %v", err)
	}

	outBin := filepath.Join(t.TempDir(), binName)
	if runtime.GOOS == "windows" {
		outBin += ".exe"
	}

	args := []string{
		"-std=c11",
		"-Wall",
		"-Wextra",
		"-Werror",
	}
	args = append(args, extraFlags...)
	args = append(args, "-I"+filepath.Join(repoRoot, "src"))
	for _, rel := range relSources {
		args = append(args, filepath.Join(repoRoot, filepath.FromSlash(rel)))
	}
	args = append(args, "-o", outBin)

	cmd := exec.Command(cc, args...)
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("compile %s failed (%v):\n%s", binName, err, string(out))
	}

	run := exec.Command(outBin)
	out, err := run.CombinedOutput()
	if err != nil {
		t.Fatalf("%s failed (%v):\n%s", binName, err, string(out))
	}
	t.Logf("%s", string(out))
}

func TestHostCUnitSuite(t *testing.T) {
	runHostCTest(t, "host_test",
		[]string{"-DDXB_HOST_TEST=1", "-DCLONER_DEV=1"},
		[]string{
			"tests/host_test.c",
			"src/boot/oxos_switch.c",
			"src/util/mem.c",
			"src/util/dev_log.c",
			"src/storage/part_table.c",
			"src/dev/dev_ctl.c",
			"src/format/oxb_format.c",
			"src/format/oxb_sync.c",
			"src/net/tls_client.c",
			"src/net/tls_bearssl.c",
			"src/net/gdrive_client.c",
			"src/net/gdrive_store.c",
			"src/net/gdrive_service.c",
			"src/net/http_server.c",
		},
	)
}

func TestHostOxbSyncSuite(t *testing.T) {
	runHostCTest(t, "test_oxb_sync",
		[]string{"-O2"},
		[]string{
			"tests/host/test_oxb_sync.c",
			"src/format/oxb_sync.c",
			"src/format/oxb_format.c",
			"src/boot/oxos_switch.c",
			"src/util/mem.c",
		},
	)
}

func TestHostGDriveDirectSuite(t *testing.T) {
	runHostCTest(t, "test_gdrive_direct",
		[]string{"-O2"},
		[]string{
			"tests/test_gdrive_direct.c",
			"src/net/tls_client.c",
			"src/net/tls_bearssl.c",
			"src/net/gdrive_client.c",
			"src/net/gdrive_store.c",
			"src/net/gdrive_service.c",
			"src/net/http_server.c",
			"src/ui/qr.c",
			"src/ui/fb_ui.c",
			"src/format/oxb_format.c",
			"src/format/oxb_sync.c",
			"src/util/mem.c",
		},
	)
}

func findHostCXX() (string, error) {
	if envCXX := os.Getenv("HOST_CXX"); envCXX != "" {
		return envCXX, nil
	}
	if envCXX := os.Getenv("CXX"); envCXX != "" {
		return envCXX, nil
	}
	if p, err := exec.LookPath("g++"); err == nil {
		return p, nil
	}
	return exec.LookPath("clang++")
}

// TestHostOxosNetClient builds the vendored stack's ip.cpp and tcp.cpp natively
// with the NVNet card stubbed, and plays the network's side: DHCP options 1/3/6,
// the ARP resolver and gateway routing, the DNS A codec and resolver (retries,
// cache, TTL), and client TCP (SYN_SENT -> ESTABLISHED, refusal, retries, the
// passive server's reserve). The card header is included with -isystem: its
// MMIO casts warn on 64-bit hosts and are not this test's subject.
func TestHostOxosNetClient(t *testing.T) {
	cxx, err := findHostCXX()
	if err != nil {
		t.Skip("no host C++ compiler (HOST_CXX/CXX/g++/clang++) found on PATH")
	}
	repoRoot, err := filepath.Abs(filepath.Join("..", ".."))
	if err != nil {
		t.Fatalf("resolve repo root: %v", err)
	}
	dir := t.TempDir()
	driver := filepath.Join(dir, "net_client_test.cpp")
	if err := os.WriteFile(driver, []byte(oxosNetClientDriver), 0o644); err != nil {
		t.Fatalf("write driver: %v", err)
	}
	outBin := filepath.Join(dir, "net_client_test")
	if runtime.GOOS == "windows" {
		outBin += ".exe"
	}
	net := filepath.Join(repoRoot, "third_party", "oxos_net")
	args := []string{
		"-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions",
		"-isystem", net,
		driver,
		filepath.Join(net, "network", "ip.cpp"),
		filepath.Join(net, "network", "tcp.cpp"),
		"-o", outBin,
	}
	if out, err := exec.Command(cxx, args...).CombinedOutput(); err != nil {
		t.Fatalf("compile net_client_test failed (%v):\n%s", err, string(out))
	}
	out, err := exec.Command(outBin).CombinedOutput()
	if err != nil || !strings.HasSuffix(strings.TrimSpace(string(out)), "ok") {
		t.Fatalf("net_client_test failed (%v):\n%s", err, string(out))
	}
	t.Logf("%s", string(out))
}

const oxosNetClientDriver = `// Host driver for the oxos_net client side: ip.cpp + tcp.cpp with the card stubbed. Each frame the stack sends is captured; the test plays the peer.
#include <network/network_internal.h>

extern "C" int printf(const char *, ...);

using namespace oxos::network;

static int failures, checks;
#define CHECK(c)                                                         \
    do {                                                                 \
        checks++;                                                        \
        if (!(c)) {                                                      \
            failures++;                                                  \
            printf("FAIL line %d: %s\n", __LINE__, #c);                  \
        }                                                                \
    } while (0)

// --- The card, stubbed
static uint8_t TxBuffer[NIC_BUFFER], Sent[16][NIC_BUFFER];
static uint32_t SentLength[16], SentCount;
namespace oxos::network {
bool StartCard(uint32_t) { return true; }
void StopCard() {}
uint8_t *NextFrameBuffer(bool) { return TxBuffer; }
void SendFrame(uint32_t Length) {
    uint32_t i = SentCount++ % 16;
    memcpy(Sent[i], TxBuffer, Length);
    SentLength[i] = Length;
}
uint32_t ReceiveFrames() { return 0; }
bool IsCardOurs() { return true; }
void MdnsReceived(const uint8_t *, const uint8_t *, uint16_t, const uint8_t *, uint32_t) {}
} // namespace oxos::network
static const uint8_t *Last() { return Sent[(SentCount - 1) % 16]; }
static uint32_t LastLength() { return SentLength[(SentCount - 1) % 16]; }

static uint32_t Now = 1000;
static uint32_t Clock() { return Now; }

static const uint8_t OurMac[6] = {0x02, 0x44, 0x58, 0x42, 0x00, 0x01}, OurIp[4] = {192, 168, 12, 215};
static const uint8_t GwMac[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}, GwIp[4] = {192, 168, 12, 1};
static const uint8_t PcMac[6] = {0x00, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE}, PcIp[4] = {192, 168, 12, 50};
static const uint8_t RemoteIp[4] = {142, 250, 1, 95};

static uint8_t Descriptors[4096], Frames[4 * NIC_BUFFER], TcpState[3 * TCP_CONNECTION_SIZE], TcpBuffers[3 * (4096 + 4096)];

// --- Frames the peer sends
static uint8_t In[NIC_BUFFER];
static uint32_t IpFrame(const uint8_t *SrcMac, const uint8_t *SrcIp, const uint8_t *DstIp, uint8_t Protocol, uint32_t Length) {
    memcpy(In, OurMac, 6);
    memcpy(In + 6, SrcMac, 6);
    StoreBigEndian16(In + 12, 0x0800);
    uint8_t *h = In + 14;
    memset(h, 0, 20);
    h[0] = 0x45;
    StoreBigEndian16(h + 2, (uint16_t)(20 + Length));
    h[8] = 64;
    h[9] = Protocol;
    memcpy(h + 12, SrcIp, 4);
    memcpy(h + 16, DstIp, 4);
    StoreBigEndian16(h + 10, FoldChecksum(Checksum(h, 20, 0)));
    return 14 + 20 + Length;
}
static void Udp(const uint8_t *SrcMac, const uint8_t *SrcIp, const uint8_t *DstIp, uint16_t Sport, uint16_t Dport, const uint8_t *Data, uint32_t Length) {
    uint8_t *u = In + 34;
    StoreBigEndian16(u, Sport);
    StoreBigEndian16(u + 2, Dport);
    StoreBigEndian16(u + 4, (uint16_t)(8 + Length));
    StoreBigEndian16(u + 6, 0);
    memcpy(u + 8, Data, Length);
    FrameReceived(In, IpFrame(SrcMac, SrcIp, DstIp, 17, 8 + Length));
}
static void Tcp(const uint8_t *SrcMac, const uint8_t *SrcIp, uint16_t Sport, uint16_t Dport, uint32_t Seq, uint32_t Ack, uint8_t Flags, const char *Data) {
    uint8_t *t = In + 34;
    uint32_t n = Data ? (uint32_t)strlen(Data) : 0, header = (Flags & 2) ? 24 : 20;
    memset(t, 0, header);
    StoreBigEndian16(t, Sport);
    StoreBigEndian16(t + 2, Dport);
    StoreBigEndian32(t + 4, Seq);
    StoreBigEndian32(t + 8, Ack);
    t[12] = (uint8_t)(header / 4 << 4);
    t[13] = Flags;
    StoreBigEndian16(t + 14, 8192);
    if (Flags & 2) {
        t[20] = 2;
        t[21] = 4;
        StoreBigEndian16(t + 22, 1400);
    }
    memcpy(t + header, Data ? Data : "", n);
    uint8_t pseudo[12];
    memcpy(pseudo, SrcIp, 4);
    memcpy(pseudo + 4, OurIp, 4);
    pseudo[8] = 0;
    pseudo[9] = 6;
    StoreBigEndian16(pseudo + 10, (uint16_t)(header + n));
    StoreBigEndian16(t + 16, FoldChecksum(Checksum(t, header + n, Checksum(pseudo, 12, 0))));
    FrameReceived(In, IpFrame(SrcMac, SrcIp, OurIp, 6, header + n));
}
static void ArpReply(const uint8_t *Mac, const uint8_t *Ip) {
    memcpy(In, OurMac, 6);
    memcpy(In + 6, Mac, 6);
    StoreBigEndian16(In + 12, 0x0806);
    uint8_t *a = In + 14;
    StoreBigEndian16(a, 1);
    StoreBigEndian16(a + 2, 0x0800);
    a[4] = 6;
    a[5] = 4;
    StoreBigEndian16(a + 6, 2);
    memcpy(a + 8, Mac, 6);
    memcpy(a + 14, Ip, 4);
    memcpy(a + 18, OurMac, 6);
    memcpy(a + 24, OurIp, 4);
    FrameReceived(In, 42);
}

// A frame the stack sent: TCP to Ip:Port with Flags; Seq out.
static bool SentTcp(const uint8_t *Frame, const uint8_t *Mac, const uint8_t *Ip, uint16_t Port, uint8_t Flags, uint32_t *Seq, uint16_t *Local) {
    const uint8_t *h = Frame + 14, *t = h + 20;
    if (memcmp(Frame, Mac, 6) || LoadBigEndian16(Frame + 12) != 0x0800 || h[9] != 6 || memcmp(h + 16, Ip, 4) || LoadBigEndian16(t + 2) != Port ||
        t[13] != Flags)
        return false;
    if (Seq)
        *Seq = LoadBigEndian32(t + 4);
    if (Local)
        *Local = LoadBigEndian16(t);
    return true;
}

static NETWORK_SETTINGS Base() {
    NETWORK_SETTINGS s;
    memset(&s, 0, sizeof(s));
    memcpy(s.Mac, OurMac, 6);
    s.TcpPort = 80;
    s.HostName = "dustyxbcloner";
    s.Milliseconds = Clock;
    s.Descriptors = Descriptors;
    s.Frames = Frames;
    s.ReceiveCount = 2;
    s.TransmitCount = 2;
    s.Tcp = TcpState;
    s.TcpBuffers = TcpBuffers;
    s.TcpConnections = 3;
    s.TcpReceiveSize = 4096;
    s.TcpSendSize = 4096;
    s.TcpIdleMs = 30000;
    s.TcpClientSlots = 1;
    return s;
}

static void TestDnsCodec() {
    uint8_t q[128];
    uint32_t n = DnsBuildQuery(q, sizeof(q), 0x1234, "www.googleapis.com");
    static const uint8_t want[] = {0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0, 3, 'w', 'w', 'w', 10, 'g', 'o', 'o', 'g', 'l', 'e', 'a', 'p', 'i', 's',
                                   3, 'c', 'o', 'm', 0, 0, 1, 0, 1};
    CHECK(n == sizeof(want) && memcmp(q, want, n) == 0);
    CHECK(DnsBuildQuery(q, sizeof(q), 1, "oauth2.googleapis.com.") == 12 + 23 + 4);
    CHECK(DnsBuildQuery(q, sizeof(q), 1, "a..b") == 0);
    CHECK(DnsBuildQuery(q, sizeof(q), 1, ".a") == 0);
    CHECK(DnsBuildQuery(q, sizeof(q), 1, "") == 0);
    CHECK(DnsBuildQuery(q, 20, 1, "www.googleapis.com") == 0);
    char longLabel[70];
    memset(longLabel, 'a', 64);
    longLabel[64] = 0;
    CHECK(DnsBuildQuery(q, sizeof(q), 1, longLabel) == 0);

    // A response: the question, a CNAME (compressed), then the A record it points to.
    uint8_t r[200];
    memcpy(r, want, sizeof(want));
    r[2] = 0x81;
    r[3] = 0x80;
    r[7] = 2; // two answers
    uint32_t o = sizeof(want);
    static const uint8_t cname[] = {0xC0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 6, 3, 'g', 'g', 'l', 0xC0, 16};
    memcpy(r + o, cname, sizeof(cname));
    o += sizeof(cname);
    static const uint8_t a[] = {0xC0, (uint8_t)(sizeof(want) + 12), 0, 1, 0, 1, 0, 0, 1, 44, 0, 4, 142, 250, 1, 95};
    memcpy(r + o, a, sizeof(a));
    o += sizeof(a);
    uint8_t ip[4] = {};
    uint32_t ttl = 0;
    CHECK(DnsParseResponse(r, o, 0x1234, ip, &ttl) && memcmp(ip, RemoteIp, 4) == 0 && ttl == 300);
    CHECK(!DnsParseResponse(r, o, 0x1235, ip, &ttl)); // another query's
    CHECK(!DnsParseResponse(r, o - 1, 0x1234, ip, &ttl)); // cut short
    r[3] = 0x83; // NXDOMAIN
    CHECK(!DnsParseResponse(r, o, 0x1234, ip, &ttl));
    r[3] = 0x80;
    r[2] = 0x01; // a query, not a response
    CHECK(!DnsParseResponse(r, o, 0x1234, ip, &ttl));
    r[2] = 0x81;
    r[o - 16 + 1] = 0xFF; // a pointer past the end does not crash, and finds no record
    CHECK(!DnsParseResponse(r, 12, 0x1234, ip, &ttl));
}

static void TestDhcpRoute() {
    NETWORK_SETTINGS s = Base();
    s.FixedIp[0] = 192;
    s.FixedIp[1] = 168;
    s.FixedIp[2] = 1;
    s.FixedIp[3] = 99;
    SentCount = 0;
    CHECK(StartNetwork(s) && NetworkState() == NetAsking && SentCount == 1);
    const uint8_t *d = Last() + 42; // the DISCOVER's BOOTP part
    uint32_t xid = LoadBigEndian32(d + 4);
    uint8_t b[300];
    memset(b, 0, sizeof(b));
    b[0] = 2;
    StoreBigEndian32(b + 4, xid);
    memcpy(b + 16, OurIp, 4);
    StoreBigEndian32(b + 236, 0x63825363);
    uint8_t *o = b + 240;
    static const uint8_t offer[] = {53, 1, 2, 54, 4, 192, 168, 12, 1, 255};
    memcpy(o, offer, sizeof(offer));
    static const uint8_t none[4] = {};
    Udp(GwMac, GwIp, (const uint8_t *)"\xFF\xFF\xFF\xFF", 67, 68, b, sizeof(b));
    CHECK(NetworkState() == NetAsking && SentCount == 2); // the REQUEST
    static const uint8_t ack[] = {53, 1, 5, 54, 4, 192, 168, 12, 1, 1, 4, 255, 255, 255, 0, 3, 8, 192, 168, 12, 1, 192, 168, 12, 2,
                                  6, 8, 192, 168, 12, 53, 8, 8, 8, 8, 255};
    memcpy(o, ack, sizeof(ack));
    Udp(GwMac, GwIp, (const uint8_t *)"\xFF\xFF\xFF\xFF", 67, 68, b, sizeof(b));
    uint8_t mask[4], gw[4], dns[4], ip[4];
    CHECK(NetworkState() == NetLeased && GetIpAddress(ip) && memcmp(ip, OurIp, 4) == 0);
    static const uint8_t wantMask[4] = {255, 255, 255, 0}, wantDns[4] = {192, 168, 12, 53};
    CHECK(GetRoute(mask, gw, dns) && memcmp(mask, wantMask, 4) == 0 && memcmp(gw, GwIp, 4) == 0 && memcmp(dns, wantDns, 4) == 0);
    StopNetwork();
    // No DHCP answer: the fixed address and the fixed route.
    s.FixedMask[0] = s.FixedMask[1] = s.FixedMask[2] = 255;
    s.FixedGateway[0] = 192;
    s.FixedGateway[1] = 168;
    s.FixedGateway[2] = 1;
    s.FixedGateway[3] = 1;
    CHECK(StartNetwork(s));
    Now += 31000;
    PollNetwork();
    CHECK(NetworkState() == NetFixed && GetRoute(mask, gw, dns) && gw[3] == 1 && gw[2] == 1 && mask[3] == 0 && memcmp(dns, none, 4) == 0);
    StopNetwork();
}

static NETWORK_SETTINGS Leased() {
    NETWORK_SETTINGS s = Base();
    memcpy(s.KnownIp, OurIp, 4);
    s.FixedMask[0] = s.FixedMask[1] = s.FixedMask[2] = 255;
    memcpy(s.FixedGateway, GwIp, 4);
    memcpy(s.FixedDns, GwIp, 4);
    return s;
}

static void TestArpAndConnect() {
    NETWORK_SETTINGS s = Leased();
    memset(TcpState, 0, sizeof(TcpState));
    CHECK(StartNetwork(s) && NetworkState() == NetLeased);
    SentCount = 0;
    // Off-subnet: ARP for the gateway, not the destination.
    int32_t id = ConnectTcp(RemoteIp, 443);
    CHECK(id >= 0 && IsTcpOpen(id) && !IsTcpConnected(id));
    CHECK(SentCount == 1 && LoadBigEndian16(Last() + 12) == 0x0806 && LoadBigEndian16(Last() + 20) == 1 && memcmp(Last() + 38, GwIp, 4) == 0);
    PollNetwork(); // asked 0 ms ago: no second request yet
    CHECK(SentCount == 1);
    ArpReply(GwMac, GwIp);
    PollNetwork(); // the SYN goes to the gateway's MAC, for the remote address
    uint32_t iss = 0;
    uint16_t local = 0;
    CHECK(SentCount == 2 && SentTcp(Last(), GwMac, RemoteIp, 443, 0x02, &iss, &local) && local >= 49152 && LastLength() == 14 + 20 + 24);
    CHECK(Last()[34 + 20] == 2 && LoadBigEndian16(Last() + 34 + 22) == 1460); // our MSS
    CHECK(AcceptTcp() == -1);
    // Lost: sent again after a second.
    Now += 1000;
    PollNetwork();
    CHECK(SentCount == 3 && SentTcp(Last(), GwMac, RemoteIp, 443, 0x02, nullptr, nullptr));
    // A stray SYN|ACK for another sequence number is ignored; the right one establishes.
    Tcp(GwMac, RemoteIp, 443, local, 5000, iss + 7, 0x12, nullptr);
    CHECK(!IsTcpConnected(id) && IsTcpOpen(id));
    Tcp(GwMac, RemoteIp, 443, local, 5000, iss + 1, 0x12, nullptr);
    CHECK(IsTcpConnected(id) && SentTcp(Last(), GwMac, RemoteIp, 443, 0x10, nullptr, nullptr));
    CHECK(AcceptTcp() == -1); // a client connection is never AcceptTcp's
    // Data both ways.
    CHECK(SendTcp(id, "hello", 5) == 5 && SentTcp(Last(), GwMac, RemoteIp, 443, 0x18, nullptr, nullptr) && LastLength() == 54 + 5);
    Tcp(GwMac, RemoteIp, 443, local, 5001, iss + 6, 0x18, "world");
    char buf[16] = {};
    CHECK(ReceiveTcp(id, buf, sizeof(buf)) == 5 && memcmp(buf, "world", 5) == 0 && TcpAllSent(id));
    // The same remote port on the server port is another connection (matched by local port too): a SYN to :80 from the remote address.
    Tcp(GwMac, RemoteIp, 443, 80, 9000, 0, 0x02, nullptr);
    CHECK(SentTcp(Last(), GwMac, RemoteIp, 443, 0x12, nullptr, nullptr));
    // On-link: ARP for the address itself. A refused connection (RST|ACK) ends.
    SentCount = 0;
    int32_t id2 = ConnectTcp(PcIp, 8443);
    CHECK(id2 >= 0 && SentCount == 1 && memcmp(Last() + 38, PcIp, 4) == 0); // the reserve holds against SYNs only; on-link: ARP for the address itself
    CloseTcp(id);
}

static void TestRefusedAndReserve() {
    NETWORK_SETTINGS s = Leased();
    memset(TcpState, 0, sizeof(TcpState));
    CHECK(StartNetwork(s));
    SentCount = 0;
    int32_t id = ConnectTcp(PcIp, 8443);
    CHECK(id >= 0 && SentCount == 1 && memcmp(Last() + 38, PcIp, 4) == 0); // on-link: ARP for the address itself
    ArpReply(PcMac, PcIp);
    PollNetwork();
    uint32_t iss = 0;
    uint16_t local = 0;
    CHECK(SentTcp(Last(), PcMac, PcIp, 8443, 0x02, &iss, &local));
    Tcp(PcMac, PcIp, 8443, local, 0, iss + 1, 0x14, nullptr); // RST|ACK: refused
    CHECK(!IsTcpOpen(id) && !IsTcpConnected(id));
    // Three connections, one kept for clients: two server connections, then the third SYN is reset.
    Tcp(PcMac, PcIp, 40001, 80, 100, 0, 0x02, nullptr);
    CHECK(SentTcp(Last(), PcMac, PcIp, 40001, 0x12, nullptr, nullptr));
    Tcp(PcMac, PcIp, 40002, 80, 200, 0, 0x02, nullptr);
    CHECK(SentTcp(Last(), PcMac, PcIp, 40002, 0x12, nullptr, nullptr));
    Tcp(PcMac, PcIp, 40003, 80, 300, 0, 0x02, nullptr);
    CHECK(SentTcp(Last(), PcMac, PcIp, 40003, 0x14, nullptr, nullptr));
    int32_t c = ConnectTcp(PcIp, 8443); // the kept one
    CHECK(c >= 0 && SentTcp(Last(), PcMac, PcIp, 8443, 0x02, nullptr, nullptr));
    CHECK(ConnectTcp(PcIp, 8443) == -1); // none left
    // No answer at all: given up after 8 retries.
    for (int i = 0; i < 9; i++) {
        Now += 1000;
        PollNetwork();
    }
    CHECK(!IsTcpOpen(c));
    StopNetwork();
}

static void TestResolve() {
    NETWORK_SETTINGS s = Leased();
    memset(TcpState, 0, sizeof(TcpState));
    CHECK(StartNetwork(s));
    uint8_t ip[4];
    CHECK(ResolveHost("8.8.4.4", ip) == 1 && ip[0] == 8 && ip[2] == 4);
    CHECK(ResolveHost("", ip) == -1 && ResolveHost(nullptr, ip) == -1);
    SentCount = 0;
    ArpReply(GwMac, GwIp);
    CHECK(ResolveHost("www.googleapis.com", ip) == 0);
    // The query: UDP to the DNS server's :53 through its MAC.
    const uint8_t *f = Last(), *u = f + 34;
    CHECK(SentCount >= 1 && f[23] == 17 && memcmp(f, GwMac, 6) == 0 && memcmp(f + 30, GwIp, 4) == 0 && LoadBigEndian16(u + 2) == 53);
    uint16_t port = LoadBigEndian16(u), qid = LoadBigEndian16(u + 8);
    CHECK(port >= 0xC000);
    uint8_t r[128];
    uint32_t n = DnsBuildQuery(r, sizeof(r), qid, "www.googleapis.com");
    r[2] = 0x81;
    r[3] = 0x80;
    r[7] = 1;
    static const uint8_t a[] = {0xC0, 12, 0, 1, 0, 1, 0, 0, 0, 120, 0, 4, 142, 250, 1, 95};
    memcpy(r + n, a, sizeof(a));
    Udp(GwMac, GwIp, OurIp, 53, (uint16_t)(port + 1), r, n + sizeof(a)); // another port: ignored
    CHECK(ResolveHost("www.googleapis.com", ip) == 0);
    Udp(GwMac, PcIp, OurIp, 53, port, r, n + sizeof(a)); // not our DNS server: ignored
    CHECK(ResolveHost("www.googleapis.com", ip) == 0);
    Udp(GwMac, GwIp, OurIp, 53, port, r, n + sizeof(a));
    memset(ip, 0, 4);
    CHECK(ResolveHost("www.googleapis.com", ip) == 1 && memcmp(ip, RemoteIp, 4) == 0);
    uint32_t sent = SentCount;
    memset(ip, 0, 4);
    CHECK(ResolveHost("WWW.googleapis.com", ip) == 1 && memcmp(ip, RemoteIp, 4) == 0 && SentCount == sent); // cached, any case
    // No answer: sent again each second, then failed.
    CHECK(ResolveHost("nothing.invalid", ip) == 0);
    for (int i = 0; i < 6; i++) {
        Now += 1000;
        PollNetwork();
    }
    CHECK(SentCount - sent == 5 && ResolveHost("nothing.invalid", ip) == -1);
    // A cache entry expires (TTL 120 s).
    Now += 121000;
    CHECK(ResolveHost("www.googleapis.com", ip) == 0);
    StopNetwork();
}

int main() {
    TestDnsCodec();
    TestDhcpRoute();
    TestArpAndConnect();
    TestRefusedAndReserve();
    TestResolve();
    printf("%d checks\n", checks);
    if (failures)
        return 1;
    printf("ok\n");
    return 0;
}
`
