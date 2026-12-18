// Ethernet bridge daemon for the NeXT core -- see next_enet.h.
//
// DDR3 mailbox layout (ARM physical 0x1FF00000, the same window the
// A2065 uses; the cores are mutually exclusive).  All slots are 64-bit
// little-endian words; frame byte i sits at slot byte 8+i:
//   +0x0000  MAGIC     0x4E58544554483031 ("NXTETH01") or ...32 ("NXTETH02"), FPGA-written last
//   +0x0008  TX_WPTR   FPGA increments per transmitted frame
//   +0x0010  RX_WPTR   this daemon increments per delivered frame
//   +0x0018  RX_RPTR   FPGA increments per consumed frame
//   +0x0020  GUEST_MAC bit63 valid, bits[57:56] rx_mode (3 = promisc), bits[47:0] station address
//   +0x0028  NET_MODE  NXTETH02 only: bit63 valid, bits[2:0] the NB_MODE_, latched at core reset
//   +0x0800  TX slots: 4 x 2048 bytes (u64 len header, then frame)
//   +0x2800  RX slots: 4 x 2048 bytes

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "../../user_io.h"
#include "../../shmem.h"
#include "../../menu.h"
#include "../../hardware.h"
#include "next_enet.h"

// shared host-network layer from the A2065 module
extern int  ethernet_open(const char *iface, int promiscuous);
extern void ethernet_close(void);
extern void ethernet_send(const uint8_t *frame, int len);
extern int  ethernet_recv_nb(uint8_t *buf, int maxlen);
extern int  ethernet_set_mac_filter(const uint8_t *mac);
extern void ethernet_clear_filter(void);
extern int  ethernet_macvlan_create(const char *parent, const char *name, const uint8_t *mac);
extern void ethernet_macvlan_delete(const char *name);
extern int  a2065_mode_available(int mode);
extern void ethernet_offload_off(const char *iface);
extern void ethernet_offload_on(const char *iface);

#define NB_BASE        0x1FF00000UL
#define NB_SIZE        0x10000UL

#define NB_MAGIC_OFF   0x0000
#define NB_TXWPTR_OFF  0x0008
#define NB_RXWPTR_OFF  0x0010
#define NB_RXRPTR_OFF  0x0018
#define NB_MAC_OFF     0x0020
#define NB_NETMODE_OFF 0x0028
#define NB_TXSLOT_OFF  0x0800
#define NB_RXSLOT_OFF  0x2800
#define NB_SLOT_SIZE   0x800
#define NB_RING        4

#define NB_MAGIC       0x4E58544554483031ULL   // "NXTETH01" (NeXT): the mode in status[54:52]
#define NB_MAGIC2      0x4E58544554483032ULL   // "NXTETH02" (NeXT-Color): the mode in NET_MODE

#define NB_MODE_OFF     0
#define NB_MODE_ETH0    1
#define NB_MODE_ETH1    2
#define NB_MODE_MACVLAN 3
#define NB_MODE_TAP     4

#define MACVLAN_NAME   "next0"
#define MAX_FRAME      1600
#define MAX_WIRE_FRAME 1518

#define RXQ_LEN        64      // in front of the 4-slot FPGA ring, which a TCP burst overruns
#define RXQ_MAX_AGE_MS 50      // a guest that arms late sees no stale traffic

static volatile uint8_t *mb = 0;
static int      running = 0;      // start() called for this core
static int      link_open = 0;    // host interface open
static int      cur_mode = NB_MODE_OFF;
static int      made_macvlan = 0;
static uint64_t tx_rd = 0;        // local TX ring read index
static uint8_t  guest_mac[6];
static int      mac_known = 0;
static int      guest_rx_mode = 0;
static const char *offload_iface = 0;

struct rxq_frame
{
	unsigned long t;              // GetTimer(0) when received
	int           len;
	uint8_t       data[MAX_FRAME];
};
static rxq_frame rxq[RXQ_LEN];
static int      rxq_head = 0;     // oldest queued frame
static int      rxq_count = 0;

static inline uint64_t rd64(uint32_t off)
{
	return *(volatile uint64_t *)(mb + off);
}

static inline void wr64(uint32_t off, uint64_t v)
{
	*(volatile uint64_t *)(mb + off) = v;
}

static int valid_unicast_mac(const uint8_t *m)
{
	if (m[0] & 1) return 0;
	return (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) != 0;
}

static int read_guest_mac(uint8_t *out, int *rxm)
{
	uint64_t v = rd64(NB_MAC_OFF);
	if (!(v >> 63)) return 0;
	for (int i = 0; i < 6; i++) out[i] = (v >> (40 - 8 * i)) & 0xFF;
	*rxm = (int)((v >> 56) & 3);
	return 1;
}

static void apply_eth_filter(int mode)
{
	if (mode != NB_MODE_ETH0 && mode != NB_MODE_ETH1) return;
	// detach BPF in RX_PROMISCUOUS (3); otherwise keep unicast+broadcast filter
	if (guest_rx_mode == 3)
		ethernet_clear_filter();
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
	const char *iface = "eth0";
	int promisc = 0;

	close_link();

	switch (mode)
	{
	case NB_MODE_ETH0:
		iface = "eth0";
		promisc = 1;   // shared NIC: promiscuous plus the BPF MAC filter
		break;
	case NB_MODE_ETH1:
		iface = "eth1";
		promisc = 1;   // guest MAC differs from eth1's MAC: promiscuous plus BPF
		break;
	case NB_MODE_MACVLAN:
		if (!mac_known || !valid_unicast_mac(guest_mac)) return;
		if (!ethernet_macvlan_create("eth0", MACVLAN_NAME, guest_mac)) return;
		made_macvlan = 1;
		iface = MACVLAN_NAME;
		break;
	case NB_MODE_TAP:
		iface = "tap0";
		break;
	default:
		return;
	}

	// GRO and friends would hand the guest frames larger than its NIC takes
	if (mode != NB_MODE_TAP)
	{
		offload_iface = (mode == NB_MODE_ETH1) ? "eth1" : "eth0";
		ethernet_offload_off(offload_iface);
	}

	if (!ethernet_open(iface, promisc)) return;
	link_open = 1;

	// flush anything the kernel queued before the link came up
	{
		uint8_t scratch[MAX_FRAME];
		while (ethernet_recv_nb(scratch, MAX_FRAME) > 0) ;
	}

	apply_eth_filter(mode);

	printf("[next-enet] bridge up on %s (mode %d)\n", iface, mode);
}

void next_enet_start(void)
{
	if (!mb)
	{
		mb = (volatile uint8_t *)shmem_map(NB_BASE, NB_SIZE);
		if (!mb)
		{
			printf("[next-enet] shmem_map failed\n");
			return;
		}
	}
	running = 1;
	tx_rd = 0;
	rxq_flush();
	mac_known = 0;
	guest_rx_mode = 0;
	cur_mode = NB_MODE_OFF;
	printf("[next-enet] armed, waiting for the core mailbox\n");
}

void next_enet_stop(void)
{
	if (!running) return;
	running = 0;
	close_link();
	printf("[next-enet] stopped\n");
}

static int mode_now(uint64_t magic)
{
	int mode;
	if (magic == NB_MAGIC2)
	{
		uint64_t v = rd64(NB_NETMODE_OFF);
		mode = (v >> 63) ? (int)(v & 7) : NB_MODE_OFF;
	}
	else
	{
		mode = (int)user_io_status_get(NEXT_ENET_STATUS_OPT);
	}
	if (mode < 0 || mode > NB_MODE_TAP) mode = NB_MODE_OFF;
	if (!a2065_mode_available(mode)) mode = NB_MODE_OFF;
	return mode;
}

void next_enet_poll(void)
{
	static unsigned long next_rtc_timer = 0;

	if (!next_rtc_timer || CheckTimer(next_rtc_timer))
	{
		next_rtc_timer = GetTimer(60000);
		user_io_send_rtc(1);
	}

	static uint8_t frame[MAX_FRAME];

	if (!running || !mb) return;
	uint64_t magic = rd64(NB_MAGIC_OFF);
	if (magic != NB_MAGIC && magic != NB_MAGIC2) return;   // core not up yet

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
				printf("[next-enet] guest MAC %02X:%02X:%02X:%02X:%02X:%02X\n",
				       m[0], m[1], m[2], m[3], m[4], m[5]);
			if (link_open)
			{
				if (cur_mode == NB_MODE_MACVLAN && mac_chg && valid_unicast_mac(guest_mac))
					open_link(cur_mode);
				else
					apply_eth_filter(cur_mode);
			}
		}
	}

	// follow the OSD selection
	int mode = mode_now(magic);
	if (mode != cur_mode)
	{
		cur_mode = mode;
		if (mode == NB_MODE_OFF) close_link();
		else open_link(mode);
	}
	else if (mode != NB_MODE_OFF && !link_open)
	{
		// retry (macvlan waits for the MAC to become known)
		open_link(mode);
	}

	if (!link_open)
	{
		// with no wire, still consume the guest's TX frames
		tx_rd = rd64(NB_TXWPTR_OFF);
		return;
	}

	// drain guest transmissions
	uint64_t wptr = rd64(NB_TXWPTR_OFF);
	// core reset zeroed TX_WPTR: resync read index and drop pre-reset RX queue
	if (wptr < tx_rd)
	{
		tx_rd = wptr;
		rxq_flush();
	}
	if (wptr - tx_rd > NB_RING) tx_rd = wptr - NB_RING;
	while (tx_rd != wptr)
	{
		uint32_t slot = NB_TXSLOT_OFF + NB_SLOT_SIZE * (uint32_t)(tx_rd & (NB_RING - 1));
		int len = (int)(rd64(slot) & 0x7FF);
		if (len > 0 && len <= MAX_FRAME)
		{
			memcpy(frame, (const void *)(mb + slot + 8), len);
			if (len < 60)
			{
				memset(frame + len, 0, 60 - len);
				len = 60;
			}
			ethernet_send(frame, len);
		}
		tx_rd++;
	}

	// drain the socket every pass, so no stale traffic waits in the kernel; a full queue drops the frame
	for (;;)
	{
		int len = ethernet_recv_nb(frame, sizeof(frame));
		if (len <= 0) break;
		if (len < 14 || len > MAX_WIRE_FRAME) continue;
		// without BPF attached in promiscuous mode, drop our own TX echo
		if (guest_rx_mode == 3 && mac_known && valid_unicast_mac(guest_mac) &&
		    !memcmp(frame + 6, guest_mac, 6))
			continue;
		// pad short host/tap frames to the 60-byte Ethernet minimum (excl. FCS)
		if (len < 60)
		{
			memset(frame + len, 0, 60 - len);
			len = 60;
		}
		if (rxq_count == RXQ_LEN) continue;

		rxq_frame *q = &rxq[(rxq_head + rxq_count) % RXQ_LEN];
		q->t = GetTimer(0);
		q->len = len;
		memcpy(q->data, frame, len);
		rxq_count++;
	}

	// deliver queued frames while the FPGA ring has room
	uint64_t rxw = rd64(NB_RXWPTR_OFF);
	uint64_t rxr = rd64(NB_RXRPTR_OFF);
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
		if (rxw - rxr >= NB_RING)
		{
			rxr = rd64(NB_RXRPTR_OFF);
			if (rxw - rxr >= NB_RING) break;   // ring full: keep the rest queued
		}

		uint32_t slot = NB_RXSLOT_OFF + NB_SLOT_SIZE * (uint32_t)(rxw & (NB_RING - 1));
		memcpy((void *)(mb + slot + 8), q->data, q->len);
		__sync_synchronize();
		wr64(slot, (uint64_t)q->len);
		__sync_synchronize();
		wr64(NB_RXWPTR_OFF, ++rxw);
		rxq_head = (rxq_head + 1) % RXQ_LEN;
		rxq_count--;
	}
}
