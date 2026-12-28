// Ethernet bridge for the Pentium-PC core (Realtek RTL8029AS PCI NIC).
//
// DDR3 mailbox at ARM physical 0x1FF00000 (64-bit little-endian words;
// frame payload starts at slot + 8):
//   +0x0000  MAGIC      0x3130485445435050 ("PPCETH01" LE), written last by FPGA
//   +0x0008  GEN        reset generation counter ([31:0])
//   +0x0010  TX_WPTR    FPGA TX write index ([2:0], 8 x 2048 B slots at +0x1000)
//   +0x0018  TX_RPTR    ARM TX read index ([2:0])
//   +0x0020  RX_WPTR    ARM RX write index ([3:0], 16 x 2048 B slots at +0x5000)
//   +0x0028  RX_RPTR    FPGA RX read index ([3:0])
//   +0x0030  GUEST_MAC  [63]=valid, [57:56]=rx_mode (0=norm,1=AM,2=PRO,3=MON), [47:0]=MAC LE
//   +0x0038  HOST_PMAC  [63]=valid, [62]=link_up, [47:0]=00:E0:4C:xx:xx:xx LE

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "../../user_io.h"
#include "../../shmem.h"
#include "../../hardware.h"
#include "pentium.h"
#include "pentium_enet.h"

extern int  ethernet_open(const char *iface, int promiscuous);
extern void ethernet_close(void);
extern void ethernet_send(const uint8_t *frame, int len);
extern int  ethernet_recv_nb(uint8_t *buf, int maxlen);
extern int  ethernet_set_mac_filter(const uint8_t *mac);
extern int  ethernet_set_mac_filter_mcast(const uint8_t *mac);
extern void ethernet_clear_filter(void);
extern int  ethernet_macvlan_create(const char *parent, const char *name, const uint8_t *mac);
extern void ethernet_macvlan_delete(const char *name);
extern int  a2065_mode_available(int mode);
extern void ethernet_offload_off(const char *iface);
extern void ethernet_offload_on(const char *iface);

#define PPC_BASE        0x1FF00000UL
#define PPC_SIZE        0x10000UL

#define PPC_MAGIC_OFF   0x0000
#define PPC_GEN_OFF     0x0008
#define PPC_TXW_OFF     0x0010
#define PPC_TXR_OFF     0x0018
#define PPC_RXW_OFF     0x0020
#define PPC_RXR_OFF     0x0028
#define PPC_MAC_OFF     0x0030
#define PPC_PMAC_OFF    0x0038
#define PPC_TX_OFF      0x1000
#define PPC_RX_OFF      0x5000
#define PPC_SLOT        0x0800
#define PPC_TX_RING     8
#define PPC_RX_RING     16

#define PPC_MAGIC       0x3130485445435050ULL

#define MODE_OFF        0
#define MODE_ETH0       1
#define MODE_ETH1       2
#define MODE_MACVLAN    3
#define MODE_TAP        4

#define RXM_NORMAL      0
#define RXM_MCAST       1
#define RXM_PROMISC     2
#define RXM_MONITOR     3

#define MACVLAN_NAME    "pentium0"
#define STATUS_OPT      "[12:10]"
#define MAX_SLOT_FRAME  (PPC_SLOT - 8)
#define MAX_WIRE_FRAME  1518

#define RXQ_LEN         64
#define RXQ_MAX_AGE_MS  100

static volatile uint8_t *mb = 0;
static int      running = 0;
static int      link_open = 0;
static int      link_told = -1;
static int      cur_mode = MODE_OFF;
static int      made_macvlan = 0;
static const char *offload_iface = 0;
static uint64_t gen = ~0ULL;
static uint8_t  guest_mac[6];
static int      mac_known = 0;
static int      guest_rx_mode = RXM_NORMAL;
static uint32_t crc_tab[256];

struct rxq_frame
{
	unsigned long t;
	int           len;
	uint8_t       data[MAX_SLOT_FRAME];
};

static rxq_frame rxq[RXQ_LEN];
static int       rxq_head = 0;
static int       rxq_count = 0;

static inline uint64_t rd64(uint32_t off)
{
	return *(volatile uint64_t *)(mb + off);
}

static inline void wr64(uint32_t off, uint64_t v)
{
	*(volatile uint64_t *)(mb + off) = v;
}

static uint32_t crc32_le(const uint8_t *p, int n)
{
	uint32_t c = 0xFFFFFFFF;
	while (n--) c = crc_tab[(c ^ *p++) & 0xFF] ^ (c >> 8);
	return c;
}

static int valid_unicast_mac(const uint8_t *m)
{
	if (m[0] & 1) return 0;
	return (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) != 0;
}

static void mix_file_crc(const char *path, uint32_t *crc, int *seeded)
{
	FILE *f = fopen(path, "r");
	if (!f) return;
	char buf[128];
	size_t n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) n--;
	if (!n) return;
	for (size_t i = 0; i < n; i++)
		*crc = crc_tab[(*crc ^ (uint8_t)buf[i]) & 0xFF] ^ (*crc >> 8);
	*seeded = 1;
}

static uint64_t prom_mac(void)
{
	static uint64_t cached = 0;
	if (cached) return cached;

	uint32_t h = 0xFFFFFFFF;
	int seeded = 0;
	mix_file_crc("/sys/class/net/eth0/address", &h, &seeded);
	mix_file_crc("/sys/class/net/eth1/address", &h, &seeded);
	mix_file_crc("/sys/block/mmcblk0/device/cid", &h, &seeded);
	if (!seeded)
	{
		FILE *f = fopen("/dev/urandom", "rb");
		if (f)
		{
			uint8_t r[4];
			if (fread(r, 1, sizeof(r), f) == sizeof(r))
			{
				for (size_t i = 0; i < sizeof(r); i++)
					h = crc_tab[(h ^ r[i]) & 0xFF] ^ (h >> 8);
				seeded = 1;
			}
			fclose(f);
		}
	}

	uint8_t m[6] = {0x00, 0xE0, 0x4C, 0x50, 0x35, 0x43};
	if (seeded)
	{
		h = ~h;
		m[3] = (uint8_t)((h ^ (h >> 24)) & 0xFF);
		m[4] = (uint8_t)((h >> 8) & 0xFF);
		m[5] = (uint8_t)((h >> 16) & 0xFF);
		if (!(m[3] | m[4] | m[5]) || (m[3] == 0xFF && m[4] == 0xFF && m[5] == 0xFF))
			m[3] ^= 0x50;
	}

	uint64_t v = (1ULL << 63);
	for (int i = 0; i < 6; i++) v |= ((uint64_t)m[i] << (8 * i));
	cached = v;
	return v;
}

static void tell_link(void)
{
	if (link_told == link_open) return;
	link_told = link_open;
	wr64(PPC_PMAC_OFF, prom_mac() | ((uint64_t)link_open << 62));
}

static int read_guest_mac(uint8_t *out, int *rxm)
{
	uint64_t v = rd64(PPC_MAC_OFF);
	if (!(v >> 63)) return 0;
	for (int i = 0; i < 6; i++) out[i] = (uint8_t)((v >> (8 * i)) & 0xFF);
	*rxm = (int)((v >> 56) & 3);
	return 1;
}

static void apply_eth_filter(int mode)
{
	if (mode != MODE_ETH0 && mode != MODE_ETH1) return;
	if (guest_rx_mode == RXM_PROMISC)
		ethernet_clear_filter();
	else if (mac_known && guest_rx_mode == RXM_MCAST)
		ethernet_set_mac_filter_mcast(guest_mac);
	else if (mac_known)
		ethernet_set_mac_filter(guest_mac);
}

static void rxq_flush(void)
{
	rxq_head = 0;
	rxq_count = 0;
}

static void close_link(void)
{
	rxq_flush();
	if (link_open)
	{
		ethernet_close();
		link_open = 0;
	}
	if (made_macvlan)
	{
		ethernet_macvlan_delete(MACVLAN_NAME);
		made_macvlan = 0;
	}
	if (offload_iface)
	{
		ethernet_offload_on(offload_iface);
		offload_iface = 0;
	}
}

static void open_link(int mode)
{
	const char *iface;
	int promisc = 0;

	close_link();
	switch (mode)
	{
	case MODE_ETH0:
		iface = "eth0";
		promisc = 1;
		break;
	case MODE_ETH1:
		iface = "eth1";
		promisc = 1;
		break;
	case MODE_MACVLAN:
		if (!mac_known || !valid_unicast_mac(guest_mac)) return;
		if (!ethernet_macvlan_create("eth0", MACVLAN_NAME, guest_mac)) return;
		made_macvlan = 1;
		iface = MACVLAN_NAME;
		break;
	case MODE_TAP:
		iface = "tap0";
		break;
	default:
		return;
	}

	if (mode != MODE_TAP)
	{
		offload_iface = (mode == MODE_ETH1) ? "eth1" : "eth0";
		ethernet_offload_off(offload_iface);
	}

	if (!ethernet_open(iface, promisc)) return;
	link_open = 1;

	uint8_t scratch[MAX_SLOT_FRAME];
	while (ethernet_recv_nb(scratch, MAX_SLOT_FRAME) > 0) ;
	apply_eth_filter(mode);
	printf("[pentium-enet] bridge up on %s (mode %d)\n", iface, mode);
}

void pentium_enet_start(void)
{
	if (!is_pentium_pc()) return;

	if (!mb)
	{
		mb = (volatile uint8_t *)shmem_map(PPC_BASE, PPC_SIZE);
		if (!mb)
		{
			printf("[pentium-enet] shmem_map failed\n");
			return;
		}
		wr64(PPC_MAGIC_OFF, 0);
	}
	for (uint32_t i = 0; i < 256; i++)
	{
		uint32_t c = i;
		for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
		crc_tab[i] = c;
	}
	running = 1;
	gen = ~0ULL;
	mac_known = 0;
	guest_rx_mode = RXM_NORMAL;
	link_told = -1;
	cur_mode = MODE_OFF;
	rxq_flush();
	wr64(PPC_PMAC_OFF, prom_mac());
	printf("[pentium-enet] armed, waiting for core mailbox\n");
}

void pentium_enet_stop(void)
{
	if (!running) return;
	running = 0;
	close_link();
	printf("[pentium-enet] stopped\n");
}

static int mode_from_status(void)
{
	if (!is_pentium_pc()) return MODE_OFF;
	int v = (int)user_io_status_get(STATUS_OPT);
	int mode = (v == 0) ? MODE_ETH0 : (v == 1) ? MODE_OFF : v;
	if (mode < 0 || mode > MODE_TAP) mode = MODE_OFF;
	if (!a2065_mode_available(mode)) mode = MODE_OFF;
	return mode;
}

void pentium_enet_poll(void)
{
	static uint8_t frame[MAX_SLOT_FRAME];

	if (!running || !mb) return;
	if (rd64(PPC_MAGIC_OFF) != PPC_MAGIC) return;

	uint64_t g = rd64(PPC_GEN_OFF);
	if (g != gen)
	{
		gen = g;
		mac_known = 0;
		guest_rx_mode = RXM_NORMAL;
		link_told = -1;
		rxq_flush();
		if (link_open)
		{
			if (cur_mode == MODE_MACVLAN) close_link();
			else while (ethernet_recv_nb(frame, MAX_SLOT_FRAME) > 0) ;
		}
		printf("[pentium-enet] core mailbox up (generation %08llX)\n", (unsigned long long)g);
	}

	uint8_t m[6];
	int rxm = RXM_NORMAL;
	if (read_guest_mac(m, &rxm))
	{
		int mac_chg = (!mac_known || memcmp(m, guest_mac, 6) != 0);
		int rxm_chg = (rxm != guest_rx_mode);
		if (mac_chg || rxm_chg)
		{
			memcpy(guest_mac, m, 6);
			mac_known = 1;
			guest_rx_mode = rxm;
			if (mac_chg)
				printf("[pentium-enet] guest MAC %02X:%02X:%02X:%02X:%02X:%02X\n",
				       m[0], m[1], m[2], m[3], m[4], m[5]);
			if (link_open)
			{
				if (cur_mode == MODE_MACVLAN && mac_chg && valid_unicast_mac(guest_mac))
					open_link(cur_mode);
				else
					apply_eth_filter(cur_mode);
			}
		}
	}

	int mode = mode_from_status();
	if (mode != cur_mode)
	{
		cur_mode = mode;
		if (mode == MODE_OFF) close_link();
		else open_link(mode);
	}
	else if (mode != MODE_OFF && !link_open)
	{
		open_link(mode);
	}
	tell_link();

	uint32_t txw = (uint32_t)(rd64(PPC_TXW_OFF) & (PPC_TX_RING - 1));
	uint32_t txr_orig = (uint32_t)(rd64(PPC_TXR_OFF) & (PPC_TX_RING - 1));
	uint32_t txr = txr_orig;
	if (txr != txw) __sync_synchronize();
	while (txr != txw)
	{
		uint32_t slot = PPC_TX_OFF + PPC_SLOT * txr;
		int len = (int)(rd64(slot) & 0x7FF);
		if (link_open && len >= 14 && len <= MAX_WIRE_FRAME)
		{
			memcpy(frame, (const void *)(mb + slot + 8), len);
			if (len < 60)
			{
				memset(frame + len, 0, 60 - len);
				len = 60;
			}
			ethernet_send(frame, len);
		}
		txr = (txr + 1) & (PPC_TX_RING - 1);
	}
	if (txr != txr_orig)
	{
		__sync_synchronize();
		wr64(PPC_TXR_OFF, (uint64_t)txr);
	}

	if (!link_open) return;

	for (;;)
	{
		int len = ethernet_recv_nb(frame, MAX_SLOT_FRAME);
		if (len <= 0) break;
		if (len < 14 || len > MAX_WIRE_FRAME) continue;
		if (guest_rx_mode == RXM_PROMISC && mac_known && valid_unicast_mac(guest_mac) &&
		    !memcmp(frame + 6, guest_mac, 6))
			continue;
		if (len < 60)
		{
			memset(frame + len, 0, 60 - len);
			len = 60;
		}
		if (rxq_count == RXQ_LEN) continue;

		// DP8390 drivers expect 4-byte IEEE 802.3 FCS trailing the frame in the RX ring.
		uint32_t fcs = ~crc32_le(frame, len);
		for (int k = 0; k < 4; k++) frame[len++] = (uint8_t)(fcs >> (8 * k));

		rxq_frame *q = &rxq[(rxq_head + rxq_count) % RXQ_LEN];
		q->t = GetTimer(0);
		q->len = len;
		memcpy(q->data, frame, len);
		rxq_count++;
	}

	uint32_t rxw = (uint32_t)(rd64(PPC_RXW_OFF) & (PPC_RX_RING - 1));
	uint32_t rxr = (uint32_t)(rd64(PPC_RXR_OFF) & (PPC_RX_RING - 1));
	unsigned long now = GetTimer(0);
	while (rxq_count)
	{
		rxq_frame *q = &rxq[rxq_head];
		if (now - q->t > RXQ_MAX_AGE_MS)
		{
			rxq_head = (rxq_head + 1) % RXQ_LEN;
			rxq_count--;
			continue;
		}
		uint32_t rxw_next = (rxw + 1) & (PPC_RX_RING - 1);
		if (rxw_next == rxr)
		{
			rxr = (uint32_t)(rd64(PPC_RXR_OFF) & (PPC_RX_RING - 1));
			if (rxw_next == rxr) break;
		}

		uint32_t slot = PPC_RX_OFF + PPC_SLOT * rxw;
		memcpy((void *)(mb + slot + 8), q->data, q->len);
		__sync_synchronize();
		wr64(slot, (uint64_t)q->len);
		__sync_synchronize();
		rxw = rxw_next;
		wr64(PPC_RXW_OFF, (uint64_t)rxw);
		rxq_head = (rxq_head + 1) % RXQ_LEN;
		rxq_count--;
	}
}
