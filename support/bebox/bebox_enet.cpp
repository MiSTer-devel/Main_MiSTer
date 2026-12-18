// Ethernet bridge for the BeBox core (DEC 21040 PCI NIC).
//
// DDR3 mailbox at ARM physical 0x1FF00000 (64-bit little-endian words;
// frame payload starts at slot + 8):
//   +0x0000  MAGIC      0x4242584554483031 ("BBXETH01"), written last by FPGA
//   +0x0008  GEN        reset generation counter
//   +0x0010  TX_WPTR    FPGA TX write index (8 x 2048 B slots at +0x1000)
//   +0x0018  TX_RPTR    ARM TX read index
//   +0x0020  RX_WPTR    ARM RX write index (16 x 2048 B slots at +0x5000)
//   +0x0028  RX_RPTR    FPGA RX read index
//   +0x0030  GUEST_MAC  [63]=valid, [57:56]=rx_mode, [47:0]=station MAC
//   +0x0038  HOST_PMAC  [63]=valid, [62]=link_up, [47:0]=08:00:2B:xx:xx:xx

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "../../user_io.h"
#include "../../shmem.h"
#include "../../hardware.h"
#include "bebox.h"
#include "bebox_enet.h"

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

#define BB_BASE         0x1FF00000UL
#define BB_SIZE         0x10000UL

#define BB_MAGIC_OFF    0x0000
#define BB_GEN_OFF      0x0008
#define BB_TXW_OFF      0x0010
#define BB_TXR_OFF      0x0018
#define BB_RXW_OFF      0x0020
#define BB_RXR_OFF      0x0028
#define BB_MAC_OFF      0x0030
#define BB_PMAC_OFF     0x0038
#define BB_TX_OFF       0x1000
#define BB_RX_OFF       0x5000
#define BB_SLOT         0x0800
#define BB_TX_RING      8
#define BB_RX_RING      16

#define BB_MAGIC        0x4242584554483031ULL

#define MODE_OFF        0
#define MODE_ETH0       1
#define MODE_ETH1       2
#define MODE_MACVLAN    3
#define MODE_TAP        4

#define MACVLAN_NAME    "bebox0"
#define STATUS_OPT      "[23:21]"
#define MAX_SLOT_FRAME  (BB_SLOT - 8)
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
static int      guest_rx_mode = 0;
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

static uint64_t prom_mac(void)
{
	uint8_t m[6] = {0x08, 0x00, 0x2B, 0xBE, 0xB0, 0x01};
	FILE *f = fopen("/sys/class/net/eth0/address", "r");
	if (f)
	{
		unsigned b[6];
		if (fscanf(f, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6)
			for (int i = 0; i < 6; i++) m[i] = (uint8_t)b[i];
		fclose(f);
	}
	return (1ULL << 63) | (0x08002BULL << 24) | ((uint64_t)m[3] << 16) | ((uint64_t)m[4] << 8) | m[5];
}

static void tell_link(void)
{
	if (link_told == link_open) return;
	link_told = link_open;
	wr64(BB_PMAC_OFF, prom_mac() | ((uint64_t)link_open << 62));
}

static int read_guest_mac(uint8_t *out, int *rxm)
{
	uint64_t v = rd64(BB_MAC_OFF);
	if (!(v >> 63)) return 0;
	for (int i = 0; i < 6; i++) out[i] = (v >> (40 - 8 * i)) & 0xFF;
	*rxm = (int)((v >> 56) & 3);
	return 1;
}

static void apply_eth_filter(int mode)
{
	if (mode != MODE_ETH0 && mode != MODE_ETH1) return;
	if (guest_rx_mode == 3)
		ethernet_clear_filter();
	else if (mac_known && guest_rx_mode == 1)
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
	printf("[bebox-enet] bridge up on %s (mode %d)\n", iface, mode);
}

void bebox_enet_start(void)
{
	if (!is_bebox()) return;

	if (!mb)
	{
		mb = (volatile uint8_t *)shmem_map(BB_BASE, BB_SIZE);
		if (!mb)
		{
			printf("[bebox-enet] shmem_map failed\n");
			return;
		}
		wr64(BB_MAGIC_OFF, 0);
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
	guest_rx_mode = 0;
	link_told = -1;
	cur_mode = MODE_OFF;
	rxq_flush();
	wr64(BB_PMAC_OFF, prom_mac());
	printf("[bebox-enet] armed, waiting for core mailbox\n");
}

void bebox_enet_stop(void)
{
	if (!running) return;
	running = 0;
	close_link();
	printf("[bebox-enet] stopped\n");
}

static int mode_from_status(void)
{
	if (!is_bebox()) return MODE_OFF;
	int v = (int)user_io_status_get(STATUS_OPT);
	int mode = (v == 0) ? MODE_ETH0 : (v == 1) ? MODE_OFF : v;
	if (mode < 0 || mode > MODE_TAP) mode = MODE_OFF;
	if (!a2065_mode_available(mode)) mode = MODE_OFF;
	return mode;
}

void bebox_enet_poll(void)
{
	static uint8_t frame[MAX_SLOT_FRAME];

	if (!running || !mb) return;
	if (rd64(BB_MAGIC_OFF) != BB_MAGIC) return;

	uint64_t g = rd64(BB_GEN_OFF);
	if (g != gen)
	{
		gen = g;
		mac_known = 0;
		guest_rx_mode = 0;
		link_told = -1;
		rxq_flush();
		if (link_open)
		{
			if (cur_mode == MODE_MACVLAN) close_link();
			else while (ethernet_recv_nb(frame, MAX_SLOT_FRAME) > 0) ;
		}
		printf("[bebox-enet] core mailbox up (generation %08llX)\n", (unsigned long long)g);
	}

	uint8_t m[6];
	int rxm = 0;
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
				printf("[bebox-enet] guest MAC %02X:%02X:%02X:%02X:%02X:%02X\n",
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

	uint64_t txw = rd64(BB_TXW_OFF);
	uint64_t txr_orig = rd64(BB_TXR_OFF);
	uint64_t txr = txr_orig;
	if (txw - txr > BB_TX_RING) txr = txw - BB_TX_RING;
	while (txr != txw)
	{
		uint32_t slot = BB_TX_OFF + BB_SLOT * (uint32_t)(txr % BB_TX_RING);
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
		txr++;
	}
	if (txr != txr_orig)
	{
		__sync_synchronize();
		wr64(BB_TXR_OFF, txr);
	}

	if (!link_open) return;

	for (;;)
	{
		int len = ethernet_recv_nb(frame, MAX_SLOT_FRAME);
		if (len <= 0) break;
		if (len < 14 || len > MAX_WIRE_FRAME) continue;
		if (guest_rx_mode == 3 && mac_known && valid_unicast_mac(guest_mac) &&
		    !memcmp(frame + 6, guest_mac, 6))
			continue;
		if (len < 60)
		{
			memset(frame + len, 0, 60 - len);
			len = 60;
		}
		if (rxq_count == RXQ_LEN) continue;

		uint32_t fcs = ~crc32_le(frame, len);
		for (int k = 0; k < 4; k++) frame[len++] = (uint8_t)(fcs >> (8 * k));

		rxq_frame *q = &rxq[(rxq_head + rxq_count) % RXQ_LEN];
		q->t = GetTimer(0);
		q->len = len;
		memcpy(q->data, frame, len);
		rxq_count++;
	}

	uint64_t rxw = rd64(BB_RXW_OFF);
	uint64_t rxr = rd64(BB_RXR_OFF);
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
		if (rxw - rxr >= BB_RX_RING)
		{
			rxr = rd64(BB_RXR_OFF);
			if (rxw - rxr >= BB_RX_RING) break;
		}

		uint32_t slot = BB_RX_OFF + BB_SLOT * (uint32_t)(rxw % BB_RX_RING);
		memcpy((void *)(mb + slot + 8), q->data, q->len);
		__sync_synchronize();
		wr64(slot, (uint64_t)q->len);
		__sync_synchronize();
		wr64(BB_RXW_OFF, ++rxw);
		rxq_head = (rxq_head + 1) % RXQ_LEN;
		rxq_count--;
	}
}
