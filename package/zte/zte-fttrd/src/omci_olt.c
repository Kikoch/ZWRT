/* SPDX-License-Identifier: GPL-2.0-only */
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "zte_fttrd.h"

/* ZX279201 stock-format OMCI frame (112B), verified against G1612-C:
 * PDU starts at offset 64; the first 64B are a minimum Ethernet frame
 * (DA/SA/0x0701/gem/0x0800 + 46B pad). The 66B variant has PDU at
 * offset 18 and is NOT recognized by the slave OMCI layer.
 */
struct zx201_omci_frame {
	uint8_t da[6];
	uint8_t sa[6];
	uint16_t tpid_be;
	uint16_t gem_be;
	uint16_t f10_be;
	uint8_t pad[46];
	uint16_t tc_id_be;
	uint8_t msg_type;
	uint8_t dev_id;
	uint16_t me_class_be;
	uint16_t me_inst_be;
	uint8_t content[32];
	uint32_t trailer_len_be;
	uint32_t crc32_be;
} __attribute__((packed));

static uint32_t omci_crc32_mpeg2(const uint8_t *buf, size_t len)
{
	uint32_t crc = 0xffffffffU;

	for (size_t i = 0; i < len; i++) {
		crc ^= (uint32_t)buf[i] << 24;
		for (int b = 0; b < 8; b++)
			crc = (crc & 0x80000000U) ? ((crc << 1) ^ 0x04c11db7U) : (crc << 1);
	}
	return crc;
}

int omci_olt_open(struct fttr_ctx *ctx)
{
	struct ifreq ifr;

	omci_olt_close(ctx);
	ctx->omci_sock = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC,
				htons(ETH_P_ALL));
	if (ctx->omci_sock < 0)
		return -errno;

	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "mini-olt");
	if (ioctl(ctx->omci_sock, SIOCGIFINDEX, &ifr) < 0) {
		omci_olt_close(ctx);
		return -ENODEV;
	}
	ctx->omci_ifindex = ifr.ifr_ifindex;

	if (ioctl(ctx->omci_sock, SIOCGIFHWADDR, &ifr) == 0)
		memcpy(ctx->host_mac, ifr.ifr_hwaddr.sa_data, 6);
	else {
		const uint8_t def_mac[6] = { 0x02, 0x00, 0x5a, 0x54, 0x45, 0x00 };
		memcpy(ctx->host_mac, def_mac, 6);
	}

	/* Ensure mini-olt netdev is UP so 0x0701 packets arrive */
	if (ioctl(ctx->omci_sock, SIOCGIFFLAGS, &ifr) == 0 && !(ifr.ifr_flags & IFF_UP)) {
		ifr.ifr_flags |= IFF_UP;
		(void)ioctl(ctx->omci_sock, SIOCSIFFLAGS, &ifr);
	}

	struct sockaddr_ll sll = {
		.sll_family = AF_PACKET,
		.sll_protocol = htons(ETH_P_ALL),
		.sll_ifindex = ctx->omci_ifindex,
	};
	if (bind(ctx->omci_sock, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
		int err = -errno;
		omci_olt_close(ctx);
		return err;
	}
	return 0;
}

static int omci_send_pdu(struct fttr_ctx *ctx, uint16_t gem, uint8_t msg_type,
			 uint16_t me_class, uint16_t me_inst,
			 const uint8_t content[32])
{
	struct zx201_omci_frame f;
	static const uint8_t stock_da[6] = { 0x00, 0xd0, 0xd0, 0xff, 0xff, 0xff };
	static const uint8_t stock_sa[6] = { 0x00, 0xd0, 0xd0, 0xff, 0xff, 0xfe };

	if (ctx->omci_sock < 0)
		return -EBADF;

	memset(&f, 0, sizeof(f));
	memcpy(f.da, stock_da, 6);
	memcpy(f.sa, stock_sa, 6);
	f.tpid_be = htons(0x0701U);
	f.gem_be = htons(gem);
	f.f10_be = htons(0x0800U);
	memset(f.pad, 0, sizeof(f.pad));
	f.tc_id_be = htons(++ctx->omci_tid_seq | 0x8000U);
	f.msg_type = msg_type; /* AR=1 | action */
	f.dev_id = 0x0aU;      /* ITU-T G.988 Baseline OMCI */
	f.me_class_be = htons(me_class);
	f.me_inst_be = htons(me_inst);
	if (content)
		memcpy(f.content, content, 32);
	f.trailer_len_be = htonl(0x00000028U);
	f.crc32_be = htonl(omci_crc32_mpeg2((const uint8_t *)&f.tc_id_be, 44));

	return send(ctx->omci_sock, &f, sizeof(f), 0) < 0 ? -errno : 0;
}

/* Upstream Heroicus ZWRT mini-OLT gates service GEM/TCONT creation on LOID
 * authentication. Probe the two credential MEs once at provision time:
 *   CTC 65530: LOID attr2  (mask 0x4000), status attr4  (mask 0x1000)
 *   ITU 256  : LOID attr10 (mask 0x0040), status attr12 (mask 0x0010)
 * We send both Get and status=1 Set fire-and-forget; unsupported/extra MEs
 * simply answer with an error and are ignored by the existing RX path.
 */
static void omci_send_loid_auth_probe(struct fttr_ctx *ctx, struct fttr_onu *onu)
{
	uint8_t c[32];

	/* Get LOID: CTC 65530 attr2 */
	memset(c, 0, sizeof(c));
	c[0] = 0x40U;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x49U, 65530U, 0U, c);

	/* Get LOID: ITU-T ONU-G 256 attr10 */
	memset(c, 0, sizeof(c));
	c[1] = 0x40U;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x49U, 256U, 0U, c);

	/* Set auth status=1: CTC 65530 attr4 */
	memset(c, 0, sizeof(c));
	c[0] = 0x10U;
	c[2] = 0x01U;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x48U, 65530U, 0U, c);

	/* Set auth status=1: ITU-T ONU-G 256 attr12 */
	memset(c, 0, sizeof(c));
	c[1] = 0x10U;
	c[2] = 0x01U;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x48U, 256U, 0U, c);
}

int omci_olt_provision_onu(struct fttr_ctx *ctx, struct fttr_onu *onu)
{
	uint8_t c[32];

	/* 0. Upstream-style LOID authentication probe (before MIB Reset) */
	omci_send_loid_auth_probe(ctx, onu);

	/* 1. MIB Reset (ME 2, action 15 = 0x4f with AR=1).
	 * 0x56 (action 22) is wrong; per fxfall/ZWRT#304 the slave ignores it. */
	memset(c, 0, sizeof(c));
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x4fU, 2U, 0U, c);

	/* 2. Set T-CONT (ME 262) alloc-ID. TCONT entities are pre-created by the
	 * ONU at 0x8000..0x800f (see pbs05/ponwrt OMCI stack); attr1 = Alloc-ID,
	 * attribute mask bit15 = 0x80 in the high byte (G.988 attribute_bit()).
	 * Old mask 0xc0 selected attr 10/9 -> RESULT_ATTRIBUTE_FAILED, so the
	 * alloc-ID was never programmed and no data path could be built. */
	memset(c, 0, sizeof(c));
	c[0] = 0x80U; /* attribute mask: bit15 -> attr1 Alloc-ID */
	c[2] = (uint8_t)(onu->alloc_id >> 8);
	c[3] = (uint8_t)onu->alloc_id;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x48U, 262U, 0x8001U, c);

	/* 3. Create GEM Port Network CTP (ME 268, Create = 0x44) -> data_gem */
	memset(c, 0, sizeof(c));
	c[0] = (uint8_t)(onu->data_gem >> 8);
	c[1] = (uint8_t)onu->data_gem;
	c[2] = 0x80U;
	c[3] = 0x01U; /* T-CONT ptr = 0x8001 (ONU pre-created TCONT entity) */
	c[4] = 0x03U; /* Bidirectional */
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x44U, 268U, onu->data_gem, c);

	/* 4. Create MAC Bridge Service Profile (ME 45) & GEM Interworking TP (ME 266) */
	memset(c, 0, sizeof(c));
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x44U, 45U, 1U, c);
	c[0] = (uint8_t)(onu->data_gem >> 8);
	c[1] = (uint8_t)onu->data_gem;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x44U, 266U, onu->data_gem, c);

	onu->uni_count = 4;
	for (int p = 0; p < FTTR_MAX_UNIS; p++) {
		onu->unis[p].link_up = (p == 0);
		onu->unis[p].speed_mbps = (p == 0) ? 2500U : 1000U;
		onu->unis[p].vlan_id = (p == 3 && ctx->cfg.iptv_vlan > 0) ?
				       ctx->cfg.iptv_vlan : 0U;
	}
	onu->state = ONU_STATE_OMCI_SYNCED;
	return 0;
}

int omci_olt_poll_onu_telemetry(struct fttr_ctx *ctx, struct fttr_onu *onu)
{
	uint8_t c[32] = {0};

	/* Get ONT2-G EquipmentID (ME 257, Get = 0x49, mask 0x4000) */
	c[0] = 0x40U;
	(void)omci_send_pdu(ctx, onu->omci_gem, 0x49U, 257U, 0U, c);

	/* Get ANI-G Optical Signal Level & Transmit Level (ME 263, mask 0x0280) */
	c[0] = 0x02U;
	c[1] = 0x80U;
	return omci_send_pdu(ctx, onu->omci_gem, 0x49U, 263U, 0x8001U, c);
}

void omci_olt_handle_rx(struct fttr_ctx *ctx)
{
	struct zx201_omci_frame f;
	int64_t mono_now = fttr_mono_sec();

	while (ctx->omci_sock >= 0) {
		ssize_t n = recv(ctx->omci_sock, &f, sizeof(f), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		/* Discard short non-OMCI frames (e.g. IPv6 RS/DAD on mini-olt)
		 * without prematurely breaking the socket drain loop.
		 */
		if ((size_t)n < sizeof(f))
			continue;

		uint16_t gem = ntohs(f.gem_be);
		uint16_t tpid = ntohs(f.tpid_be);
		uint16_t f10 = ntohs(f.f10_be);
		uint32_t trailer = ntohl(f.trailer_len_be);
		uint32_t crc_calc = omci_crc32_mpeg2((const uint8_t *)&f.tc_id_be, 44);
		uint32_t crc_rx = ntohl(f.crc32_be);
		uint8_t action = f.msg_type & 0x1fU;
		uint16_t me_class = ntohs(f.me_class_be);

		int dbg = (getenv("ZTE_OMCI_DEBUG") != NULL);
		if (dbg)
			fprintf(stderr,
				"OMCI_RX n=%zd tpid=%04x gem=%04x f10=%04x dev=%02x "
				"trailer=%08x msg=%02x act=%u class=%u inst=%04x "
				"crc_calc=%08x crc_rx=%08x crc_ok=%d\n",
				n, tpid, gem, f10, f.dev_id, trailer, f.msg_type, action,
				me_class, ntohs(f.me_inst_be), crc_calc, crc_rx,
				crc_calc == crc_rx);
		if (dbg && (me_class == 65530U || me_class == 256U))
			fprintf(stderr,
				"OMCI_RX LOID class=%u msg=%02x content=%02x%02x%02x%02x "
				"%02x%02x%02x%02x\n",
				me_class, f.msg_type,
				f.content[0], f.content[1], f.content[2], f.content[3],
				f.content[4], f.content[5], f.content[6], f.content[7]);

		if (tpid != 0x0701U || f10 != 0x0800U ||
		    f.dev_id != 0x0aU || trailer != 0x00000028U)
			continue;
		if (crc_calc != crc_rx)
			continue;

		/* Resolve ONU by OMCI/data GEM port, not by treating gem as onu_id.
		 * Upstream ONC responses use the OMCC GEM port (0x3ff/0xfff/vendor),
		 * which is unrelated to onu_id; the old index check dropped all of them.
		 */
		struct fttr_onu *o = NULL;
		for (int i = 0; i < FTTR_MAX_ONUS; i++) {
			if (ctx->onus[i].present &&
			    (ctx->onus[i].omci_gem == gem || ctx->onus[i].data_gem == gem)) {
				o = &ctx->onus[i];
				break;
			}
		}
		if (!o && gem < FTTR_MAX_ONUS && ctx->onus[gem].present)
			o = &ctx->onus[gem];   /* legacy: gem==onu_id */
		if (!o) {
			if (dbg)
				fprintf(stderr, "OMCI_RX DROP no-onu-for-gem=%u\n", gem);
			continue;
		}
		o->last_seen_mono = mono_now;
		ctx->idle_ticks = 0;
		if (dbg)
			fprintf(stderr, "OMCI_RX ACCEPT onu=%u gem=%u act=%u class=%u\n",
				o->onu_id, gem, action, me_class);

		if (action == 9U && me_class == 257U && f.content[0] == 0) {
			/* Parse clean ASCII EquipmentID (zero XSS / control chars) */
			char eq[21] = {0};
			for (int i = 0; i < 20; i++) {
				uint8_t ch = f.content[3 + i];
				eq[i] = (ch >= 0x20 && ch <= 0x7e) ? (char)ch : '\0';
			}
			if (eq[0])
				snprintf(o->model, sizeof(o->model), "%s", eq);
		} else if (action == 9U && me_class == 263U && f.content[0] == 0) {
			/* ITU-T G.988 9.2.1 ANI-G: 2s complement in 0.002 dBm units */
			int16_t rx_raw = (int16_t)(((uint16_t)f.content[3] << 8) | f.content[4]);
			int16_t tx_raw = (int16_t)(((uint16_t)f.content[5] << 8) | f.content[6]);
			o->onu_rx_dbm = (double)rx_raw * 0.002;
			o->onu_tx_dbm = (double)tx_raw * 0.002;
			o->state = ONU_STATE_OMCI_SYNCED;
		}
	}
}

void omci_olt_close(struct fttr_ctx *ctx)
{
	if (ctx->omci_sock >= 0) {
		close(ctx->omci_sock);
		ctx->omci_sock = -1;
	}
}
