// Uthernet II (W5100) chip model -- see iigs_uthernet2_model.h.
//
// W5100 facts used here (W5100 datasheet v1.2.8, Uthernet II manual 2018):
//   * registers are big-endian; Sn_TX_RD/WR and Sn_RX_RD are free-running
//     16-bit counters, masked by the buffer size to address the buffer;
//   * RMSR/TMSR give each socket 1/2/4/8 KB, packed from $6000 / $4000;
//   * OPEN zeroes the socket pointers; Sn_CR reads 0 when a command is done;
//   * Sn_IR ($0n02) is Write-1-to-Clear and drives IR ($0015) bits [3:0];
//   * Socket 0 MACRAW ($04) bridges raw L2 Ethernet frames via u2_net;
//   * Sockets 0-3 TCP ($01) and UDP ($02) offload via non-blocking POSIX
//     sockets (unlocking ADTPro Ethernet, Marina, Contiki, and IP65).

#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include "iigs_uthernet2_model.h"

#define COMMON_IR     0x0015u
#define SOCK_BASE(n)  (0x0400u + 0x100u * (n))
#define SN_MR      0x00
#define SN_CR      0x01
#define SN_IR      0x02
#define SN_SR      0x03
#define SN_PORT    0x04
#define SN_DHAR    0x06
#define SN_DIPR    0x0C
#define SN_DPORT   0x10
#define SN_TTL     0x16
#define SN_TX_FSR  0x20
#define SN_TX_RD   0x22
#define SN_TX_WR   0x24
#define SN_RX_RSR  0x26
#define SN_RX_RD   0x28

#define MR_TCP     0x01
#define MR_UDP     0x02
#define MR_MACRAW  0x04

#define CR_OPEN    0x01
#define CR_LISTEN  0x02
#define CR_CONNECT 0x04
#define CR_DISCON  0x08
#define CR_CLOSE   0x10
#define CR_SEND    0x20
#define CR_SENDMAC 0x21
#define CR_RECV    0x40

#define IR_CON     0x01
#define IR_DISCON  0x02
#define IR_RECV    0x04
#define IR_TIMEOUT 0x08
#define IR_SEND_OK 0x10

#define SR_CLOSED      0x00
#define SR_INIT        0x13
#define SR_LISTEN      0x14
#define SR_SYNSENT     0x15
#define SR_ESTABLISHED 0x17
#define SR_CLOSE_WAIT  0x1C
#define SR_UDP         0x22
#define SR_MACRAW      0x42

#define MAX_FRAME  1514

struct u2_sock_state {
	int      fd;
	int      listen_fd;
	uint8_t  proto;
	int      connecting;
	int      peer_eof;
	uint16_t rx_wr;
	uint16_t rx_rd;
};

static volatile uint8_t *w;
static uint64_t last_gen = ~0ULL;
static uint32_t ring_rd;
static int      macraw_open;
static int      mac_filter;
static uint8_t  open_mac[6];
static u2_sock_state sk[4] = {
	{ -1, -1, 0, 0, 0, 0, 0 },
	{ -1, -1, 0, 0, 0, 0, 0 },
	{ -1, -1, 0, 0, 0, 0, 0 },
	{ -1, -1, 0, 0, 0, 0, 0 }
};
static u2_stats st;

static inline uint8_t rd8(uint32_t a) { return w[a]; }
static inline void wr8(uint32_t a, uint8_t v) { w[a] = v; }
static inline uint16_t rd16(uint32_t a) { return (uint16_t)((w[a] << 8) | w[a + 1]); }
static inline void wr16(uint32_t a, uint16_t v)
{
	*(volatile uint16_t *)(w + a) = (uint16_t)((v >> 8) | (v << 8));
}
static inline uint64_t rd64(uint32_t a) { return *(volatile uint64_t *)(w + a); }
static inline void wr64(uint32_t a, uint64_t v) { *(volatile uint64_t *)(w + a) = v; }

static void sync_common_ir(void)
{
	uint8_t ir = 0;
	for (int n = 0; n < 4; n++)
		if (rd8(SOCK_BASE(n) + SN_IR) != 0) ir |= (uint8_t)(1u << n);
	wr8(COMMON_IR, ir);
}

static void set_sn_ir(int n, uint8_t bits)
{
	uint32_t s = SOCK_BASE(n);
	wr8(s + SN_IR, (uint8_t)((rd8(s + SN_IR) | bits) & 0x1Fu));
	sync_common_ir();
}

static void clear_sn_ir(int n, uint8_t mask)
{
	uint32_t s = SOCK_BASE(n);
	wr8(s + SN_IR, (uint8_t)(rd8(s + SN_IR) & ~mask & 0x1Fu));
	sync_common_ir();
}

static void close_sock_fds(int n)
{
	if (sk[n].fd >= 0) { close(sk[n].fd); sk[n].fd = -1; }
	if (sk[n].listen_fd >= 0) { close(sk[n].listen_fd); sk[n].listen_fd = -1; }
	sk[n].proto = 0;
	sk[n].connecting = 0;
	sk[n].peer_eof = 0;
}

static int make_nonblock_sock(int type)
{
	int fd = socket(AF_INET, type, 0);
	if (fd < 0) return -1;
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (type == SOCK_DGRAM)
		setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	else if (type == SOCK_STREAM)
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	return fd;
}

static void bind_local_port(int fd, uint16_t port)
{
	if (!port) return;
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_ANY);
	sa.sin_port = htons(port);
	(void)bind(fd, (struct sockaddr *)&sa, sizeof(sa));
}

static void buf_geom(int tx, int n, uint16_t *base, uint16_t *size)
{
	uint8_t v = rd8(tx ? 0x001B : 0x001A);
	uint32_t b = tx ? 0x4000 : 0x6000, end = b + 0x2000;
	for (int i = 0; i <= n; i++)
	{
		uint32_t sz = 1u << (10 + ((v >> (2 * i)) & 3));
		if (b + sz > end) sz = (b < end) ? end - b : 0;
		if (i == n) { *base = (uint16_t)b; *size = (uint16_t)sz; return; }
		b += sz;
	}
}

static void sock_reset_ptrs(int n)
{
	uint32_t s = SOCK_BASE(n);
	uint16_t base, size;
	buf_geom(1, n, &base, &size);
	wr16(s + SN_TX_RD, 0);
	wr16(s + SN_TX_WR, 0);
	wr16(s + SN_RX_RD, 0);
	wr16(s + SN_RX_RSR, 0);
	wr16(s + SN_TX_FSR, size);
	sk[n].rx_wr = sk[n].rx_rd = 0;
}

static void chip_reset(void)
{
	for (int n = 0; n < 4; n++) close_sock_fds(n);
	for (uint32_t a = 0x0001; a < 0x0030; a++) wr8(a, 0);
	wr8(0x0017, 0x07); wr8(0x0018, 0xD0);   // RTR = 2000 (200 ms)
	wr8(0x0019, 0x08);                       // RCR
	wr8(0x001A, 0x55);                       // RMSR: 2 KB each
	wr8(0x001B, 0x55);                       // TMSR
	wr8(0x0028, 0x28);                       // PTIMER
	for (int n = 0; n < 4; n++)
	{
		uint32_t s = SOCK_BASE(n);
		for (uint32_t a = 0; a < 0x30; a++) wr8(s + a, 0);
		for (int k = 0; k < 6; k++) wr8(s + SN_DHAR + k, 0xFF);
		wr8(s + SN_TTL, 0x80);
		sock_reset_ptrs(n);
	}
	macraw_open = 0;
	st.resets++;
}

static void do_send(int n, const u2_net *net)
{
	uint32_t s = SOCK_BASE(n);
	uint16_t base, size;
	buf_geom(1, n, &base, &size);
	if (!size) return;
	uint16_t mask = size - 1;
	uint16_t rd = rd16(s + SN_TX_RD), wrp = rd16(s + SN_TX_WR);
	uint16_t len = (uint16_t)(wrp - rd);

	if (len && len <= size)
	{
		static uint8_t payload[8192];
		for (uint16_t i = 0; i < len; i++)
			payload[i] = rd8(base + ((rd + i) & mask));

		if (n == 0 && macraw_open)
		{
			if (len <= MAX_FRAME && net && net->send)
				net->send(net->ctx, payload, len);
			st.tx++;
		}
		else if (sk[n].proto == MR_UDP && sk[n].fd >= 0)
		{
			struct sockaddr_in dst;
			memset(&dst, 0, sizeof(dst));
			dst.sin_family = AF_INET;
			uint8_t dip[4] = {
				rd8(s + SN_DIPR + 0), rd8(s + SN_DIPR + 1),
				rd8(s + SN_DIPR + 2), rd8(s + SN_DIPR + 3)
			};
			memcpy(&dst.sin_addr.s_addr, dip, 4);
			dst.sin_port = htons(rd16(s + SN_DPORT));
			if (dst.sin_port != 0)
				(void)sendto(sk[n].fd, payload, len, MSG_DONTWAIT | MSG_NOSIGNAL,
				             (struct sockaddr *)&dst, sizeof(dst));
			st.tx++;
		}
		else if (sk[n].proto == MR_TCP && sk[n].fd >= 0 && !sk[n].connecting)
		{
			(void)send(sk[n].fd, payload, len, MSG_DONTWAIT | MSG_NOSIGNAL);
			st.tx++;
		}
	}

	wr16(s + SN_TX_RD, wrp);
	wr16(s + SN_TX_FSR, size);
	set_sn_ir(n, IR_SEND_OK);
}

static void do_cr(int n, uint8_t cmd, const u2_net *net)
{
	uint32_t s = SOCK_BASE(n);
	uint8_t mode = rd8(s + SN_MR) & 0x0Fu;

	switch (cmd)
	{
	case CR_OPEN:
		close_sock_fds(n);
		if (n == 0) macraw_open = 0;
		wr8(s + SN_IR, 0);
		sync_common_ir();
		sock_reset_ptrs(n);
		if (n == 0 && mode == MR_MACRAW)
		{
			wr8(s + SN_SR, SR_MACRAW);
			mac_filter = (rd8(s + SN_MR) & 0x40) != 0;
			for (int k = 0; k < 6; k++) open_mac[k] = rd8(0x0009 + k);
			macraw_open = 1;
			sk[0].proto = MR_MACRAW;
			st.opens++;
		}
		else if (mode == MR_UDP)
		{
			int fd = make_nonblock_sock(SOCK_DGRAM);
			if (fd >= 0)
			{
				bind_local_port(fd, rd16(s + SN_PORT));
				sk[n].fd = fd;
				sk[n].proto = MR_UDP;
				wr8(s + SN_SR, SR_UDP);
				st.opens++;
			}
			else
				wr8(s + SN_SR, SR_CLOSED);
		}
		else if (mode == MR_TCP)
		{
			sk[n].proto = MR_TCP;
			wr8(s + SN_SR, SR_INIT);
			st.opens++;
		}
		else
			wr8(s + SN_SR, SR_CLOSED);
		break;

	case CR_LISTEN:
		if (sk[n].proto == MR_TCP && rd8(s + SN_SR) == SR_INIT)
		{
			int lfd = make_nonblock_sock(SOCK_STREAM);
			if (lfd >= 0)
			{
				bind_local_port(lfd, rd16(s + SN_PORT));
				if (listen(lfd, 2) == 0)
				{
					sk[n].listen_fd = lfd;
					wr8(s + SN_SR, SR_LISTEN);
				}
				else
				{
					close(lfd);
					wr8(s + SN_SR, SR_CLOSED);
				}
			}
			else
				wr8(s + SN_SR, SR_CLOSED);
		}
		break;

	case CR_CONNECT:
		if (sk[n].proto == MR_TCP && rd8(s + SN_SR) == SR_INIT)
		{
			int fd = make_nonblock_sock(SOCK_STREAM);
			if (fd >= 0)
			{
				bind_local_port(fd, rd16(s + SN_PORT));
				struct sockaddr_in dst;
				memset(&dst, 0, sizeof(dst));
				dst.sin_family = AF_INET;
				uint8_t dip[4] = {
					rd8(s + SN_DIPR + 0), rd8(s + SN_DIPR + 1),
					rd8(s + SN_DIPR + 2), rd8(s + SN_DIPR + 3)
				};
				memcpy(&dst.sin_addr.s_addr, dip, 4);
				dst.sin_port = htons(rd16(s + SN_DPORT));
				int rc = connect(fd, (struct sockaddr *)&dst, sizeof(dst));
				if (rc == 0)
				{
					sk[n].fd = fd;
					sk[n].connecting = 0;
					wr8(s + SN_SR, SR_ESTABLISHED);
					set_sn_ir(n, IR_CON);
				}
				else if (errno == EINPROGRESS || errno == EALREADY)
				{
					sk[n].fd = fd;
					sk[n].connecting = 1;
					wr8(s + SN_SR, SR_SYNSENT);
				}
				else
				{
					close(fd);
					wr8(s + SN_SR, SR_CLOSED);
					set_sn_ir(n, IR_TIMEOUT);
				}
			}
			else
				wr8(s + SN_SR, SR_CLOSED);
		}
		break;

	case CR_DISCON:
		close_sock_fds(n);
		if (n == 0) macraw_open = 0;
		wr8(s + SN_SR, SR_CLOSED);
		set_sn_ir(n, IR_DISCON);
		break;

	case CR_CLOSE:
		close_sock_fds(n);
		if (n == 0) macraw_open = 0;
		wr8(s + SN_SR, SR_CLOSED);
		break;

	case CR_SEND:
	case CR_SENDMAC:
		do_send(n, net);
		break;

	case CR_RECV:
		sk[n].rx_rd = rd16(s + SN_RX_RD);
		wr16(s + SN_RX_RSR, (uint16_t)(sk[n].rx_wr - sk[n].rx_rd));
		if (sk[n].rx_wr != sk[n].rx_rd)
			set_sn_ir(n, IR_RECV);
		break;

	default:
		break;
	}
	wr8(s + SN_CR, 0);
}

static void do_rx_macraw(const u2_net *net)
{
	if (!macraw_open || !net || !net->recv) return;
	uint16_t base, size;
	buf_geom(0, 0, &base, &size);
	if (!size) return;
	uint16_t mask = size - 1;
	uint8_t frame[2048];
	for (int budget = 16; budget; budget--)
	{
		int len = net->recv(net->ctx, frame, sizeof frame);
		if (len <= 0) break;
		if (len < 14 || len > MAX_FRAME) continue;
		if (mac_filter)
		{
			static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
			if (memcmp(frame, open_mac, 6) && memcmp(frame, bcast, 6)) { st.rx_drop_filter++; continue; }
		}
		uint16_t used = (uint16_t)(sk[0].rx_wr - sk[0].rx_rd);
		uint16_t need = (uint16_t)(len + 2);
		if ((uint32_t)used + need > size) { st.rx_drop_full++; continue; }
		uint16_t p = sk[0].rx_wr;
		wr8(base + (p & mask), (uint8_t)(need >> 8)); p++;
		wr8(base + (p & mask), (uint8_t)need); p++;
		for (int i = 0; i < len; i++, p++) wr8(base + (p & mask), frame[i]);
		sk[0].rx_wr = p;
		__sync_synchronize();
		wr16(SOCK_BASE(0) + SN_RX_RSR, (uint16_t)(sk[0].rx_wr - sk[0].rx_rd));
		set_sn_ir(0, IR_RECV);
		st.rx++;
	}
}

static void do_poll_sockets(void)
{
	for (int n = 0; n < 4; n++)
	{
		uint32_t s = SOCK_BASE(n);

		if (sk[n].proto == MR_TCP)
		{
			if (sk[n].listen_fd >= 0 && sk[n].fd < 0)
			{
				struct sockaddr_in peer;
				socklen_t plen = sizeof(peer);
				int afd = accept(sk[n].listen_fd, (struct sockaddr *)&peer, &plen);
				if (afd >= 0)
				{
					int fl = fcntl(afd, F_GETFL, 0);
					if (fl >= 0) fcntl(afd, F_SETFL, fl | O_NONBLOCK);
					int one = 1;
					setsockopt(afd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
					close(sk[n].listen_fd);
					sk[n].listen_fd = -1;
					sk[n].fd = afd;
					uint8_t pip[4];
					memcpy(pip, &peer.sin_addr.s_addr, 4);
					for (int k = 0; k < 4; k++) wr8(s + SN_DIPR + k, pip[k]);
					wr16(s + SN_DPORT, ntohs(peer.sin_port));
					wr8(s + SN_SR, SR_ESTABLISHED);
					set_sn_ir(n, IR_CON);
				}
			}

			if (sk[n].fd >= 0 && sk[n].connecting)
			{
				struct pollfd pfd;
				pfd.fd = sk[n].fd;
				pfd.events = POLLOUT | POLLERR | POLLHUP;
				pfd.revents = 0;
				if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLOUT | POLLERR | POLLHUP)))
				{
					int err = 0;
					socklen_t elen = sizeof(err);
					getsockopt(sk[n].fd, SOL_SOCKET, SO_ERROR, &err, &elen);
					sk[n].connecting = 0;
					if (err == 0)
					{
						wr8(s + SN_SR, SR_ESTABLISHED);
						set_sn_ir(n, IR_CON);
					}
					else
					{
						close_sock_fds(n);
						wr8(s + SN_SR, SR_CLOSED);
						set_sn_ir(n, IR_TIMEOUT);
					}
				}
			}

			if (sk[n].fd >= 0 && !sk[n].connecting && !sk[n].peer_eof)
			{
				uint16_t base, size;
				buf_geom(0, n, &base, &size);
				if (size)
				{
					uint16_t mask = size - 1;
					uint16_t used = (uint16_t)(sk[n].rx_wr - sk[n].rx_rd);
					uint16_t avail = (used < size) ? (uint16_t)(size - used) : 0;
					if (avail > 0)
					{
						uint8_t tmp[2048];
						uint16_t ask = (avail > sizeof(tmp)) ? (uint16_t)sizeof(tmp) : avail;
						ssize_t r = recv(sk[n].fd, tmp, ask, MSG_DONTWAIT);
						if (r > 0)
						{
							uint16_t p = sk[n].rx_wr;
							for (ssize_t i = 0; i < r; i++, p++)
								wr8(base + (p & mask), tmp[i]);
							sk[n].rx_wr = p;
							__sync_synchronize();
							wr16(s + SN_RX_RSR, (uint16_t)(sk[n].rx_wr - sk[n].rx_rd));
							set_sn_ir(n, IR_RECV);
							st.rx++;
						}
						else if (r == 0)
						{
							sk[n].peer_eof = 1;
							wr8(s + SN_SR, SR_CLOSE_WAIT);
							set_sn_ir(n, IR_DISCON);
						}
						else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
						{
							close_sock_fds(n);
							wr8(s + SN_SR, SR_CLOSED);
							set_sn_ir(n, IR_DISCON);
						}
					}
				}
			}
		}
		else if (sk[n].proto == MR_UDP && sk[n].fd >= 0)
		{
			uint16_t base, size;
			buf_geom(0, n, &base, &size);
			if (!size) continue;
			uint16_t mask = size - 1;
			uint8_t dgram[2048];
			for (int budget = 8; budget; budget--)
			{
				uint16_t used = (uint16_t)(sk[n].rx_wr - sk[n].rx_rd);
				if (used + 9 > size) break;
				struct sockaddr_in peer;
				socklen_t plen = sizeof(peer);
				ssize_t r = recvfrom(sk[n].fd, dgram, sizeof(dgram), MSG_DONTWAIT,
				                     (struct sockaddr *)&peer, &plen);
				if (r < 0) break;
				uint16_t pay_len = (uint16_t)r;
				if ((uint32_t)used + 8u + pay_len > size) { st.rx_drop_full++; break; }
				uint8_t pip[4];
				memcpy(pip, &peer.sin_addr.s_addr, 4);
				uint16_t pport = ntohs(peer.sin_port);
				uint16_t p = sk[n].rx_wr;
				for (int k = 0; k < 4; k++, p++) wr8(base + (p & mask), pip[k]);
				wr8(base + (p & mask), (uint8_t)(pport >> 8)); p++;
				wr8(base + (p & mask), (uint8_t)pport); p++;
				wr8(base + (p & mask), (uint8_t)(pay_len >> 8)); p++;
				wr8(base + (p & mask), (uint8_t)pay_len); p++;
				for (uint16_t i = 0; i < pay_len; i++, p++) wr8(base + (p & mask), dgram[i]);
				sk[n].rx_wr = p;
				__sync_synchronize();
				wr16(s + SN_RX_RSR, (uint16_t)(sk[n].rx_wr - sk[n].rx_rd));
				set_sn_ir(n, IR_RECV);
				st.rx++;
			}
		}
	}
}

void u2m_attach(volatile uint8_t *win)
{
	if (w != win) { w = win; last_gen = ~0ULL; }
}

int u2m_poll(const u2_net *net)
{
	if (!w || rd64(U2_CTL_MAGIC) != U2_MAGIC) return 0;

	uint64_t g = rd64(U2_CTL_GEN);
	if (g != last_gen)
	{
		last_gen = g;
		ring_rd = 0;
		chip_reset();
		wr64(U2_CTL_ACK, 0);
	}

	uint32_t wptr = (uint32_t)rd64(U2_CTL_WPTR);
	if (wptr - ring_rd > U2_RING_SIZE) ring_rd = wptr;
	int did = 0;
	while (ring_rd != wptr)
	{
		uint64_t e = rd64(U2_CTL_RING + 8 * (ring_rd % U2_RING_SIZE));
		if ((uint32_t)(e >> 32) != ring_rd) break;
		uint8_t  val  = (uint8_t)e;
		uint16_t addr = (uint16_t)(e >> 8);
		uint8_t  kind = (uint8_t)(e >> 24);
		if (kind == 1)
			chip_reset();
		else if (addr >= 0x0400 && addr < 0x0800)
		{
			int sn = (addr >> 8) - 4;
			if ((addr & 0xFF) == SN_CR)
				do_cr(sn, val, net);
			else if ((addr & 0xFF) == SN_IR)
				clear_sn_ir(sn, val);
		}
		ring_rd++;
		did = 1;
	}
	if (did)
	{
		__sync_synchronize();
		wr64(U2_CTL_ACK, ring_rd);
	}

	do_rx_macraw(net);
	do_poll_sockets();
	return 1;
}

int u2m_macraw(uint8_t mac[6])
{
	if (!w || !macraw_open) return 0;
	memcpy(mac, open_mac, 6);
	return 1;
}

void u2m_stats(u2_stats *out) { *out = st; }
