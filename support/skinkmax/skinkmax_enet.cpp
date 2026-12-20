// Skink Max Ethernet bridge: frames cross a DDR3 mailbox of 64-bit little-endian words.
//
// The core has no network chip. Its CPU reaches the mailbox itself, and the
// guest here is a Linux driver (skinkmax_eth). A start-up goes:
//   1. the driver clears MAGIC, sets its own words, with a new GEN, and MAGIC last;
//   2. we set ours, the frame counts at zero, and ANSWER last, with that GEN.
// Until the driver sees its GEN in ANSWER it leaves the rings alone, so on a
// Main without this bridge it finds no network and the core's PPP carries on.

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "../../user_io.h"
#include "../../hardware.h"
#include "../../shmem.h"
#include "skinkmax_enet.h"

// host network layer, from the A2065 module
extern int  ethernet_open(const char *iface, int promiscuous);
extern void ethernet_close(void);
extern void ethernet_send(const uint8_t *frame, int len);
extern int  ethernet_recv_nb(uint8_t *buf, int maxlen);
extern int  ethernet_set_mac_filter_mcast(const uint8_t *mac);
extern int  ethernet_macvlan_create(const char *parent, const char *name, const uint8_t *mac);
extern void ethernet_macvlan_delete(const char *name);
extern int  a2065_mode_available(int mode);
extern int  ethernet_iface_carrier(const char *iface);
extern int  ethernet_read_iface_mac(const char *iface, uint8_t *out);
extern void ethernet_offload_off(const char *iface);
extern void ethernet_offload_on(const char *iface);

#define MB_BASE       0x1FF00000UL   // shared with the other cores' bridges
#define MB_SIZE       0x10000UL

#define MB_MAGIC_OFF  0x0000   // guest, written last; 0 while its interface is down
#define MB_GEN_OFF    0x0008   // guest, new at every start-up
#define MB_TXW_OFF    0x0010   // guest: frames posted
#define MB_TXR_OFF    0x0018   // ours: frames taken
#define MB_RXW_OFF    0x0020   // ours: frames posted
#define MB_RXR_OFF    0x0028   // guest: frames taken
#define MB_MAC_OFF    0x0030   // guest: bit 63 valid, bits 47:40 the first byte
#define MB_ANSWER_OFF 0x0038   // ours: bits 31:0 = GEN, bit 32 = the cable is in
#define MB_HOSTMAC_OFF 0x0040  // ours: an address for the guest, as MAC
#define MB_TX_OFF     0x1000   // a slot: its header, two bytes of nothing, the frame
#define MB_RX_OFF     0x5000   // (so its IP header is aligned)
#define MB_SLOT       0x800
#define MB_TX_RING    8
#define MB_RX_RING    16

#define MB_MAGIC      0x534B4D4554483031ULL   // SKMETH01

// slot headers: bits 10:0 = length, without the FCS; received ones too:
#define RX_GROUP      (1ULL << 22)   // to a group address, or everyone
#define RX_HASH_SHIFT 16             // 21:16 = its CRC-32's top bits, for the guest's filter

#define ANSWER_LINK   (1ULL << 32)

#define MODE_OFF      0
#define MODE_ETH0     1
#define MODE_ETH1     2
#define MODE_MACVLAN  3
#define MODE_TAP      4

#define MACVLAN_NAME  "skinkmax0"
#define STATUS_OPT    "[23:21]"

#define PAD           2
#define MIN_FRAME     60
#define MAX_FRAME     1518           // with a VLAN tag
#define LOOK_MS       1000           // between looks at the setting and the cable

static volatile uint8_t *mb = 0;
static int      running = 0;
static int      up = 0;              // the guest's interface is
static uint32_t gen = 0;
static uint64_t txr = 0, rxw = 0;
static uint8_t  guest_mac[6];
static int      link_mode = MODE_OFF; // the one we have open
static unsigned long look_timer = 0;

static inline uint64_t rd64(uint32_t off) { return *(volatile uint64_t *)(mb + off); }
static inline void wr64(uint32_t off, uint64_t v) { *(volatile uint64_t *)(mb + off) = v; }

// The top 6 bits of the address's CRC-32, as a multicast filter wants them
static uint32_t group_hash(const uint8_t *mac)
{
	uint32_t c = 0xFFFFFFFF;
	for (int i = 0; i < 6; i++)
	{
		c ^= mac[i];
		for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
	}
	return c >> 26;
}

static void answer(void)
{
	__sync_synchronize();
	wr64(MB_ANSWER_OFF, gen | (link_mode != MODE_OFF ? ANSWER_LINK : 0));
}

static int mode_from_status(void)
{
	int v = (int)user_io_status_get(STATUS_OPT);
	int mode = (v == 0) ? MODE_ETH0 : (v == 1) ? MODE_OFF : v;
	if (mode < 0 || mode > MODE_TAP) mode = MODE_OFF;
	if (!a2065_mode_available(mode)) mode = MODE_OFF;
	return mode;
}

// The interface whose cable it is
static const char *port(int mode)
{
	return (mode == MODE_ETH1) ? "eth1" : (mode == MODE_TAP) ? "tap0" : "eth0";
}

static void close_port(int mode)
{
	if (mode == MODE_MACVLAN) ethernet_macvlan_delete(MACVLAN_NAME);
	if (mode != MODE_TAP) ethernet_offload_on(port(mode));
}

static void close_link(void)
{
	if (link_mode == MODE_OFF) return;
	ethernet_close();
	close_port(link_mode);
	printf("[skinkmax-enet] %s closed\n", port(link_mode));
	link_mode = MODE_OFF;
}

static void open_link(int mode)
{
	const char *iface = port(mode);
	int promisc = (mode == MODE_ETH0 || mode == MODE_ETH1);

	// GRO and friends would hand the guest frames larger than it takes
	if (mode != MODE_TAP) ethernet_offload_off(iface);
	if (mode == MODE_MACVLAN)
	{
		iface = MACVLAN_NAME;
		if (!ethernet_macvlan_create("eth0", MACVLAN_NAME, guest_mac)) iface = 0;
	}
	if (!iface || !ethernet_open(iface, promisc))
	{
		close_port(mode);
		return;
	}
	link_mode = mode;
	ethernet_set_mac_filter_mcast(guest_mac);

	// what came in before the filter
	uint8_t scratch[64];
	while (ethernet_recv_nb(scratch, sizeof(scratch)) > 0) ;
	printf("[skinkmax-enet] bridge up on %s (mode %d)\n", iface, mode);
}

static void look_at_link(void)
{
	int mode = mode_from_status();
	int cable = (mode != MODE_OFF) && ethernet_iface_carrier(port(mode));

	if (mode != link_mode || !cable) close_link();
	if (cable && link_mode == MODE_OFF) open_link(mode);
}

// The guest's address: ours with another prefix, so it stays the same from one
// boot to the next and is never the MiSTer's own
static uint64_t host_mac(void)
{
	uint8_t hw[6];
	if (!ethernet_read_iface_mac("eth0", hw) && !ethernet_read_iface_mac("wlan0", hw)) return 0;
	return (1ULL << 63) | (0x02534DULL << 24) | ((uint64_t)hw[3] << 16) | ((uint64_t)hw[4] << 8) | hw[5];
}

static void guest_up(uint32_t g)
{
	uint64_t v = rd64(MB_MAC_OFF);
	for (int i = 0; i < 6; i++) guest_mac[i] = v >> (40 - 8 * i);

	// Main may have been started again under a guest that's running
	int resume = (uint32_t)rd64(MB_ANSWER_OFF) == g;
	txr = resume ? rd64(MB_TXR_OFF) : 0;
	rxw = resume ? rd64(MB_RXW_OFF) : 0;
	wr64(MB_TXR_OFF, txr);
	wr64(MB_RXW_OFF, rxw);
	wr64(MB_HOSTMAC_OFF, host_mac());
	gen = g;
	up = 1;
	answer();
	printf("[skinkmax-enet] guest up, generation %08X, MAC %02X:%02X:%02X:%02X:%02X:%02X\n", gen,
	       guest_mac[0], guest_mac[1], guest_mac[2], guest_mac[3], guest_mac[4], guest_mac[5]);

	// the link next time round: the guest has its answer sooner
	look_timer = 0;
}

void skinkmax_enet_start(void)
{
	if (!mb) mb = (volatile uint8_t *)shmem_map(MB_BASE, MB_SIZE);
	if (!mb)
	{
		printf("[skinkmax-enet] shmem_map failed\n");
		return;
	}
	up = 0;
	running = 1;
	printf("[skinkmax-enet] armed, waiting for the guest\n");
}

void skinkmax_enet_stop(void)
{
	if (!running) return;
	running = 0;
	close_link();
	printf("[skinkmax-enet] stopped\n");
}

static void send_frames(void)
{
	static uint64_t buf[MB_SLOT / 8];

	uint64_t txw = rd64(MB_TXW_OFF);
	if (txw - txr > MB_TX_RING) txr = txw;           // out of step: resync
	__sync_synchronize();
	while (txr != txw)
	{
		uint32_t slot = MB_TX_OFF + MB_SLOT * (uint32_t)(txr % MB_TX_RING);
		int len = (int)(rd64(slot) & 0x7FF);
		if (link_mode != MODE_OFF && len >= 14 && len <= MAX_FRAME)
		{
			memcpy(buf, (const void *)(mb + slot + 8), (PAD + len + 7) & ~7);
			ethernet_send((const uint8_t *)buf + PAD, len);
		}
		txr++;
	}
	__sync_synchronize();
	wr64(MB_TXR_OFF, txr);
}

static void receive_frames(void)
{
	static uint64_t buf[MB_SLOT / 8];
	uint8_t *frame = (uint8_t *)buf + PAD;

	// With the ring full, frames wait in the socket
	while (rxw - rd64(MB_RXR_OFF) < MB_RX_RING)
	{
		int len = ethernet_recv_nb(frame, MAX_FRAME + 1);
		if (len <= 0) break;
		if (len < 14 || len > MAX_FRAME) continue;
		if (len < MIN_FRAME)
		{
			memset(frame + len, 0, MIN_FRAME - len);
			len = MIN_FRAME;
		}

		uint64_t head = len;
		if (frame[0] & 1) head |= RX_GROUP | ((uint64_t)group_hash(frame) << RX_HASH_SHIFT);

		uint32_t slot = MB_RX_OFF + MB_SLOT * (uint32_t)(rxw % MB_RX_RING);
		memcpy((void *)(mb + slot + 8), buf, (PAD + len + 7) & ~7);
		wr64(slot, head);
		__sync_synchronize();
		wr64(MB_RXW_OFF, ++rxw);
	}
}

void skinkmax_enet_poll(void)
{
	if (!running) return;

	if (rd64(MB_MAGIC_OFF) != MB_MAGIC)
	{
		if (up)
		{
			up = 0;
			close_link();
		}
		return;
	}

	uint32_t g = (uint32_t)rd64(MB_GEN_OFF);
	if (!up || g != gen)
	{
		close_link();
		guest_up(g);
		return;
	}

	if (!look_timer || CheckTimer(look_timer))
	{
		int was = link_mode;
		look_at_link();
		if (link_mode != was) answer();
		look_timer = GetTimer(LOOK_MS);
	}

	send_frames();
	if (link_mode != MODE_OFF) receive_frames();
}
