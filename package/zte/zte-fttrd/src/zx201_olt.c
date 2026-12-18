/* SPDX-License-Identifier: GPL-2.0-only */
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "zte_fttrd.h"

/* r23 (fxfall/ZWRT#304): factory BWmap/DBA constants */
#define FTTR_BURST_GAP		0x90U	/* between two ONUs' bursts; must hold guard+preamble+delimiter (~42B) */
#define FTTR_QWIN_CYCLES	4U	/* quiet windows played per discovery, 250us each */

struct zx201_kreq {
	uint8_t bus;
	uint8_t mode;
	uint8_t address[4];
	uint8_t data[4];
	uint8_t reserved[2];
	uint32_t result_le;
};

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

void zx201_parse_gpon_sn(const char *sn_str, uint8_t raw[8])
{
	size_t len = sn_str ? strlen(sn_str) : 0;

	memset(raw, 0, 8);
	if (len == 12) {
		for (int i = 0; i < 4; i++)
			raw[i] = (uint8_t)sn_str[i];
		for (int i = 0; i < 4; i++) {
			int hi = hex_nibble(sn_str[4 + i * 2]);
			int lo = hex_nibble(sn_str[5 + i * 2]);

			raw[4 + i] = (hi >= 0 && lo >= 0) ?
				     (uint8_t)((hi << 4) | lo) : 0U;
		}
	} else if (len == 16) {
		for (int i = 0; i < 8; i++) {
			int hi = hex_nibble(sn_str[i * 2]);
			int lo = hex_nibble(sn_str[i * 2 + 1]);

			raw[i] = (hi >= 0 && lo >= 0) ?
				 (uint8_t)((hi << 4) | lo) : 0U;
		}
	}
}

int zx201_reg_read(struct fttr_ctx *ctx, uint32_t reg, uint32_t *val)
{
	struct zx201_kreq req;

	if (ctx->periph_fd < 0)
		return -EBADF;
	memset(&req, 0, sizeof(req));
	put_be32(req.address, (reg & 0x1ffffffU) << 7);
	if (ioctl(ctx->periph_fd, ZX201_IOC_READ, &req) < 0)
		return -errno;
	*val = le32toh(req.result_le);
	return 0;
}

int zx201_reg_write(struct fttr_ctx *ctx, uint32_t reg, uint32_t val)
{
	struct zx201_kreq req;

	if (reg == 0x3504U) /* OEM miniolt_reg_write no-op guard */
		return 0;
	if (ctx->periph_fd < 0)
		return -EBADF;
	memset(&req, 0, sizeof(req));
	put_be32(req.address, ((reg & 0x1ffffffU) << 7) | 0x40U);
	put_be32(req.data, val);
	return ioctl(ctx->periph_fd, ZX201_IOC_WRITE, &req) < 0 ? -errno : 0;
}

static int zx201_write_checked(struct fttr_ctx *ctx, uint32_t reg, uint32_t val,
			       uint32_t expected_id, const char *name)
{
	uint32_t before = 0, id_now = 0;
	int rc;

	(void)zx201_reg_read(ctx, reg, &before);
	rc = zx201_reg_write(ctx, reg, val);
	if (rc < 0) {
		fprintf(stderr, "zte-fttrd: write FAILED reg=0x%06x (%s) val=0x%08x rc=%d\n",
			reg, name, val, rc);
		return rc;
	}
	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id_now) < 0 ||
	    id_now != expected_id) {
		fprintf(stderr,
			"zte-fttrd: SPI WEDGE CAUSED BY reg=0x%06x (%s) before=0x%08x wrote=0x%08x chip_id=0x%08x->0x%08x\n",
			reg, name, before, val, expected_id, id_now);
		return -EIO;
	}
	return 0;
}

static int zx201_set_tcont_entry(struct fttr_ctx *ctx, uint16_t alloc_id,
				 uint8_t onu_id, bool enable);
static int zx201_dba_init_maps(struct fttr_ctx *ctx, uint32_t id);
static int zx201_dba_wait_reg(struct fttr_ctx *ctx, uint32_t reg, uint32_t mask,
			      uint32_t want);

static int zx201_send_ploamd_checked(struct fttr_ctx *ctx, uint8_t onu_id,
				     uint8_t msg_id, const uint8_t payload[10],
				     uint32_t expected_id)
{
	uint32_t d0 = ((uint32_t)onu_id << 24) | ((uint32_t)msg_id << 16) |
		      ((uint32_t)payload[0] << 8) | payload[1];
	uint32_t d1 = ((uint32_t)payload[2] << 24) | ((uint32_t)payload[3] << 16) |
		      ((uint32_t)payload[4] << 8) | payload[5];
	uint32_t d2 = ((uint32_t)payload[6] << 24) | ((uint32_t)payload[7] << 16) |
		      ((uint32_t)payload[8] << 8) | payload[9];

	if (zx201_write_checked(ctx, ZX201_REG_PLOAMD_DATA0, d0, expected_id, "dplm_data0") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_PLOAMD_DATA1, d1, expected_id, "dplm_data1") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_PLOAMD_DATA2, d2, expected_id, "dplm_data2") < 0)
		return -EIO;
	/* dplm_ctl @ 0x0304a0: [2:1]=dplm_times (3=send 3x), BIT0=dplm_sta (1=trigger) */
	return zx201_write_checked(ctx, ZX201_REG_PLOAMD_CTRL, 0x00000007U, expected_id, "dplm_ctl");
}

static int zx201_send_ploamd(struct fttr_ctx *ctx, uint8_t onu_id,
			     uint8_t msg_id, const uint8_t payload[10])
{
	uint32_t ctl = 0;
	uint32_t d0 = ((uint32_t)onu_id << 24) | ((uint32_t)msg_id << 16) |
		      ((uint32_t)payload[0] << 8) | payload[1];
	uint32_t d1 = ((uint32_t)payload[2] << 24) | ((uint32_t)payload[3] << 16) |
		      ((uint32_t)payload[4] << 8) | payload[5];
	uint32_t d2 = ((uint32_t)payload[6] << 24) | ((uint32_t)payload[7] << 16) |
		      ((uint32_t)payload[8] << 8) | payload[9];

	for (int i = 0; i < 50; i++) {
		if (zx201_reg_read(ctx, ZX201_REG_PLOAMD_CTRL, &ctl) == 0 && !(ctl & 1U))
			break;
		usleep(200);
	}
	if (zx201_reg_write(ctx, ZX201_REG_PLOAMD_DATA0, d0) < 0 ||
	    zx201_reg_write(ctx, ZX201_REG_PLOAMD_DATA1, d1) < 0 ||
	    zx201_reg_write(ctx, ZX201_REG_PLOAMD_DATA2, d2) < 0)
		return -EIO;
	/* dplm_ctl @ 0x0304a0: [2:1]=dplm_times (3=send 3x per G.984.3), BIT0=dplm_sta */
	return zx201_reg_write(ctx, ZX201_REG_PLOAMD_CTRL, 0x00000007U);
}

int zx201_olt_diag(void)
{
	static const struct {
		uint32_t reg;
		const char *name;
	} probes[] = {
		{ ZX201_REG_CHIP_ID, "chip_id" },
		{ ZX201_REG_OPTICAL_STA, "optical_sta" },
		{ ZX201_REG_GPIO_OUT, "gpio_out" },
		{ ZX201_REG_TX_DIS, "tx_dis" },
		{ ZX201_REG_OPT_CTRL_CFG, "opt_ctrl_cfg" },
		{ ZX201_REG_DTX_TX_CFG, "dtx_tx_cfg" },
		{ ZX201_REG_DTX_SUPERCNT, "dtx_supercnt" },
		{ ZX201_REG_DTX_TX_STA, "dtx_tx_sta" },
		{ ZX201_REG_DTX_PSYNC_CFG, "psync_cfg" },
		{ ZX201_REG_DTX_PONDIS_HWSEL, "dtx_pondis_hwsel" },
		{ 0x030486U, "dgtc_bwm_cnt" },
		{ ZX201_REG_PLOAMD_CTRL, "dplm_ctl" },
		{ ZX201_REG_PLOAMD_STA, "cpu_sendplm_cnt" },
		{ ZX201_REG_INNER_LINK, "inner_link" },
		{ ZX201_REG_PON_SERDES_PLL, "pon_serdes_pll" },
		{ ZX201_REG_PON_SERDES_RX, "pon_serdes_rx" },
		{ ZX201_REG_URX_INIT_DONE, "urx_init_done" },
		{ ZX201_REG_GPON_INIT_DONE, "gpon_initial_done" },
		{ ZX201_REG_GIANT_FRAME_EN, "giant_frame_en" },
		{ 0x030220U, "trdis" },
		{ ZX201_REG_URX_RXCFG, "rxcfg" },
		{ ZX201_REG_URX_DEL_CFG0, "delcfg" },
		{ ZX201_REG_URX_WIN_CFG, "wincfg" },
		{ ZX201_REG_URX_PONRST, "ponrst" },
		{ 0x030240U, "rxsts" },
		{ ZX201_REG_PLOAMU_ERR, "plm_crc_err_cnt" },
		{ ZX201_REG_PLOAMU_OK, "plm_crc_ok_cnt" },
		{ 0x030235U, "no_message_cnt" },
		{ 0x0302a1U, "ugtc_alloc_cnt" },
		{ ZX201_REG_UGTC_PLOAM_CNT, "ugtc_ploam_cnt" },
		{ ZX201_REG_UPPPFDTS, "upppfdts" },
		{ ZX201_REG_DBA_CYCMAPA_G, "dba_cycmapa_g" },
		{ ZX201_REG_DBA_CYCMAPB_G, "dba_cycmapb_g" },
		{ ZX201_REG_DBA_CBAC, "dba_cbac" },
		{ ZX201_REG_DBA_TMCTRL, "dba_tmctrl" },
		{ ZX201_REG_DBA_CBAS, "dba_cbas" },
		{ 0x030a82U, "switch_req_ack_g" },
		{ ZX201_REG_DBA_CPU_CTRL, "dba_cpu_ctrl" },
		{ ZX201_REG_DBA_CHS, "dba_chs" },
		{ ZX201_REG_RSMCON_0, "rsmcon_0" },
		{ ZX201_REG_OMCI_CFG_DAH, "omci_cfg_dah" },
		{ ZX201_REG_OMCI_CFG_DAL_SAH, "omci_cfg_dal_sah" },
		{ ZX201_REG_OMCI_CFG_SAL, "omci_cfg_sal" },
		{ ZX201_REG_OMCI_CFG_TPID, "omci_cfg_tpid" },
		{ ZX201_REG_ETH_CFG_TPID, "eth_cfg_tpid" },
	};
	struct fttr_ctx tmp;

	memset(&tmp, 0, sizeof(tmp));
	tmp.periph_fd = open("/dev/peripheral", O_RDWR | O_CLOEXEC);
	if (tmp.periph_fd < 0) {
		fprintf(stderr, "zx201_diag: open /dev/peripheral failed: %s\n",
			strerror(errno));
		return -errno;
	}
	printf("=== ZX279201 Read-Only Register Dump ===\n");
	for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
		uint32_t v = 0;
		int rc = zx201_reg_read(&tmp, probes[i].reg, &v);

		if (rc == 0)
			printf("  0x%06x %-18s = 0x%08x\n",
			       probes[i].reg, probes[i].name, v);
		else
			printf("  0x%06x %-18s = ERR (%d)\n",
			       probes[i].reg, probes[i].name, rc);
	}
	close(tmp.periph_fd);
	return 0;
}

/*
 * Some ZX279201 companion revisions (non-A G7615V2 batch) return a stable
 * 0xffffffff chip ID even though the SPI/read path is fine. Mirror the
 * kernel 433 read-path verification with safe read-only probes.
 */
static bool zx201_verify_read_path(struct fttr_ctx *ctx, uint32_t first_id)
{
	static const uint32_t probe_regs[] = { 0x00000000U, 0x000038U, 0x0600d0U };
	uint32_t id1 = 0, id2 = 0;

	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id1) < 0 ||
	    zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id2) < 0)
		return false;
	if (first_id == id1 && id1 == id2 &&
	    ((first_id >> 16) == 0x201dU || (first_id & 0xffffU) == 0x201dU))
		return true;

	for (size_t i = 0; i < sizeof(probe_regs) / sizeof(probe_regs[0]); i++) {
		uint32_t v1 = 0, v2 = 0;

		if (zx201_reg_read(ctx, probe_regs[i], &v1) < 0 ||
		    zx201_reg_read(ctx, probe_regs[i], &v2) < 0)
			continue;
		if (v1 != 0U && v1 != 0xffffffffU && v1 == v2)
			return true;
	}
	return false;
}

int zx201_olt_hw_init(struct fttr_ctx *ctx)
{
	uint32_t id = 0, link = 0, urx_init = 0, pon_pll = 0;
	uint32_t id_after = 0, link_after = 0;

	ctx->hw_ready = false;
	if (ctx->periph_fd >= 0) {
		close(ctx->periph_fd);
		ctx->periph_fd = -1;
	}
	ctx->periph_fd = open("/dev/peripheral", O_RDWR | O_CLOEXEC);
	if (ctx->periph_fd < 0) {
		fprintf(stderr, "zte-fttrd: open /dev/peripheral failed: %s\n",
			strerror(errno));
		return -errno;
	}

	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id) < 0) {
		fprintf(stderr, "zte-fttrd: chip_id read failed\n");
		close(ctx->periph_fd);
		ctx->periph_fd = -1;
		return -EIO;
	}
	/* Non-A ZX279201 returns a stable 0xffffffff ID. Mirror the kernel's
	 * read-path verification instead of rejecting valid hardware outright. */
	if ((id == 0U || id == 0xffffffffU) && !zx201_verify_read_path(ctx, id)) {
		fprintf(stderr, "zte-fttrd: invalid chip_id=0x%08x (read path not verified)\n", id);
		close(ctx->periph_fd);
		ctx->periph_fd = -1;
		return -EIO;
	}
	if (id == 0U || id == 0xffffffffU)
		fprintf(stderr, "zte-fttrd: chip_id=0x%08x non-standard but read-path verified, proceeding (G7615V2 non-A batch)\n", id);
	if (zx201_reg_read(ctx, ZX201_REG_INNER_LINK, &link) < 0 || !(link & 1U)) {
		fprintf(stderr, "zte-fttrd: inner_link=0x%08x not ready (chip_id=0x%08x)\n",
			link, id);
		close(ctx->periph_fd);
		ctx->periph_fd = -1;
		return -ENOLINK;
	}
	(void)zx201_reg_read(ctx, ZX201_REG_PON_SERDES_PLL, &pon_pll);
	(void)zx201_reg_read(ctx, ZX201_REG_URX_INIT_DONE, &urx_init);
	fprintf(stderr, "zte-fttrd: zx201 chip_id=0x%08x inner_link=0x%x pon_pll=0x%x urx_init=0x%x\n",
		id, link, pon_pll, urx_init);

	/* Always start with downstream 1490nm laser safely disabled (RMW BIT0 only) */
	if (zx201_olt_set_laser(ctx, false) < 0)
		goto fail_wedge;
	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id_after) < 0 || id_after != id) {
		fprintf(stderr, "zte-fttrd: SPI WEDGE CAUSED BY set_laser(0x004400) chip_id=0x%08x->0x%08x\n",
			id, id_after);
		goto fail_wedge;
	}

	if (zx201_write_checked(ctx, ZX201_REG_GIANT_FRAME_EN, 1U, id, "giant_frame_en") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_OPT_CTRL_CFG, 0x0000000bU, id, "opt_ctrl_cfg") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_DTX_PSYNC_CFG, 0xb6ab31e0U, id, "psync_cfg") < 0)
		goto fail_wedge;

	/* Configure verified mod=1 (0x050002..0x050006) 4-TPID Bridge:
	 *  - 0x0701 + EtherType 0x88b5 -> zero-SPI OMCI frames over mini-olt
	 *  - 0x0702 -> FTTR subscriber Ethernet frames over UNI 56 (fttr0)
	 */
	uint32_t dah = ((uint32_t)ctx->host_mac[0] << 8) | ctx->host_mac[1];
	uint32_t dal_sah = ((uint32_t)ctx->host_mac[2] << 24) |
			   ((uint32_t)ctx->host_mac[3] << 16) |
			   ((uint32_t)ctx->host_mac[4] << 8) |
			   ctx->host_mac[5];
	if (zx201_write_checked(ctx, ZX201_REG_OMCI_CFG_DAH, dah, id, "omci_cfg_dah") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_OMCI_CFG_DAL_SAH, dal_sah, id, "omci_cfg_dal_sah") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_OMCI_CFG_SAL, 0x5a544501U, id, "omci_cfg_sal") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_OMCI_CFG_TPID, 0x070188b5U, id, "omci_cfg_tpid") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_ETH_CFG_TPID, 0x07020000U, id, "eth_cfg_tpid") < 0)
		goto fail_wedge;

	/* GPON upstream burst reception, aligned with the stock G7615V2 values:
	 *   delcfg 0x2fab5983 keeps dowcfg[28:30]=2 (upstream delimiter window);
	 *   trdis  0x00000002 avoids the experimental high-bit disable mask.
	 * With delcfg dowcfg=0 and trdis=0x1a000000 the GURX sees no delimiter:
	 * plm_crc_ok_cnt/no_message_cnt stay at zero and the ONU never leaves O2/O3.
	 * greg_rogue_cfg0=0 keeps sd_test_en (BIT31) from hijacking OPT_SD.
	 */
	if (zx201_write_checked(ctx, 0x030220U, 0x00000002U, id, "trdis") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_URX_RXCFG, 0x000010eeU, id, "rxcfg") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_URX_DEL_CFG0, 0x2fab5983U, id, "delcfg") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_URX_WIN_CFG, 0x2f29ffffU, id, "wincfg") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_URX_PONRST, 0x90228300U, id, "ponrst") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_ROGUE_CFG0, 0x00000000U, id, "rogue_cfg0") < 0)
		goto fail_wedge;

	/* Enable broadcast discovery Alloc-ID 0x00fe in GURX T-CONT table */
	(void)zx201_set_tcont_entry(ctx, 0x00feU, 0xfeU, true);

	/* Enable PUB/URSM reassembly & OMCI CRC (rsmcon_0 @ 0x040009: BIT4=omci_crc_en0, BIT0=rsm_en0) */
	if (zx201_write_checked(ctx, ZX201_REG_RSMCON_0, 0x00000011U, id, "rsmcon_0") < 0)
		goto fail_wedge;

	/* fxfall/ZWRT#304: mopc_en is off by default. While off, the chip counts
	 * upstream OMCI/Ethernet packets but sends none to the SoC (device readback
	 * 0x040313=0), which explains ugtc burst counts rising with mini-olt RX=0.
	 */
	if (zx201_write_checked(ctx, ZX201_REG_MOPC_EN, 1U, id, "mopc_en") < 0)
		goto fail_wedge;

	/* r23 (#304): this daemon writes the bandwidth map itself, so the factory
	 * DbaClockDisable() applies: while the hardware DBA clock runs the chip keeps
	 * replacing the steady map with its own empty one. Device readback before this
	 * change: dba_tmctrl=0x00020001, cyccon=16 in BOTH banks -> a stale quiet
	 * window replays for ever next to the steady map (burst CRC errors).
	 */
	if (zx201_dba_init_maps(ctx, id) < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_DBA_PLOAM_CTRL, 0x00000011U, id, "dba_ploam_ctrl") < 0 ||
	    zx201_write_checked(ctx, ZX201_REG_DBA_TMCTRL, 0x00020000U, id, "dba_tmctrl_off") < 0)
		goto fail_wedge;

	/* Broadcast ITU-T G.984.3 Upstream_Overhead (0x01) + Extended_Burst_Length (0x14):
	 * [0]=guard(0x20), [1]=type1(0), [2]=type2(0), [3]=type3_pat(0xaa),
	 * [4..6]=delimiter(0xab,0x59,0x83), [7]=flags(0), [8..9]=pre_eqd(0).
	 * Extended_Burst_Length MUST follow Upstream_Overhead so t3_sync=40B (256ns)
	 * and t3_oper=32B (205ns) give UX3326 TIA + ZX279201 BCDR clean lock margin.
	 */
	static const uint8_t overhead[10] = {
		0x20, 0x00, 0x00, 0xaa, 0xab, 0x59, 0x83, 0x00, 0x00, 0x00
	};
	static const uint8_t ext_burst[10] = {
		0x40, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	if (zx201_send_ploamd_checked(ctx, 0xffU, 0x01U, overhead, id) < 0 ||
	    zx201_send_ploamd_checked(ctx, 0xffU, 0x14U, ext_burst, id) < 0)
		goto fail_wedge;

	/* Post-init SPI readback health guard */
	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id_after) < 0 ||
	    zx201_reg_read(ctx, ZX201_REG_INNER_LINK, &link_after) < 0 ||
	    id_after != id || !(link_after & 1U)) {
		fprintf(stderr, "zte-fttrd: SPI health check FAILED after init (id=0x%08x->0x%08x link=0x%x->0x%x)\n",
			id, id_after, link, link_after);
		goto fail_wedge;
	}

	ctx->hw_ready = true;
	fprintf(stderr, "zte-fttrd: zx201 OLT init OK (chip_id=0x%08x link=0x%x)\n",
		id_after, link_after);
	return 0;

fail_wedge:
	close(ctx->periph_fd);
	ctx->periph_fd = -1;
	return -EIO;
}

int zx201_olt_set_laser(struct fttr_ctx *ctx, bool on)
{
	uint32_t cur = 0, next, dtx = 0, dtx_next;
	int rc;

	if (on) {
		/* Ensure UX3326 GPIO6 (RST_N / enable) is released HIGH */
		(void)zx201_reg_write(ctx, ZX201_REG_GPIO_OUT, ZX201_UX3326_RST_N_BIT);
	}

	/* Read-modify-write BIT(0) only, preserving bits 31..1 of 0x004400 */
	rc = zx201_reg_read(ctx, ZX201_REG_TX_DIS, &cur);
	if (rc < 0)
		return rc;
	next = on ? (cur & ~1U) : (cur | 1U);
	if (next != cur) {
		rc = zx201_reg_write(ctx, ZX201_REG_TX_DIS, next);
		if (rc < 0)
			return rc;
	}

	/* OEM Fpp_Fpga_Register_Add / Drv_G_LinkCfgSet (0x030400):
	 * BIT5=tx_bit_order_cfg(1), BIT4=aesen(1), BIT3=fecen(0),
	 * BIT2=scren(1), BIT1=txen(1), BIT0=pondis_soft(0=enable, 1=disable) -> 0x36
	 */
	if (zx201_reg_read(ctx, ZX201_REG_DTX_TX_CFG, &dtx) == 0) {
		dtx_next = on ? ((dtx | 0x36U) & ~0x09U) : ((dtx & ~0x02U) | 0x01U);
		if (dtx_next != dtx)
			(void)zx201_reg_write(ctx, ZX201_REG_DTX_TX_CFG, dtx_next);
	}

	ctx->laser_on = on;
	zx201_led_update(ctx);
	return 0;
}

/* GPON SN vendor ID (bytes 0-3) is a 4-char uppercase ASCII code per
 * ITU-T G.984.3. Raw PLOAMu noise misdecoded as SN has non-ASCII vendor
 * bytes; reject it here instead of registering a phantom ONU (#ghost-onu). */
static bool format_gpon_sn(const uint8_t raw[8], char out[17])
{
	for (int i = 0; i < 4; i++) {
		if (raw[i] < 'A' || raw[i] > 'Z')
			return false;
	}
	snprintf(out, 17, "%c%c%c%c%02X%02X%02X%02X",
		 raw[0], raw[1], raw[2], raw[3],
		 raw[4], raw[5], raw[6], raw[7]);
	return true;
}

static struct fttr_onu *alloc_or_find_onu(struct fttr_ctx *ctx, const char *sn,
					  const uint8_t raw_sn[8])
{
	int free_slot = -1;

	for (int i = 0; i < FTTR_MAX_ONUS; i++) {
		if (ctx->onus[i].present && strcmp(ctx->onus[i].sn, sn) == 0) {
			memcpy(ctx->onus[i].raw_sn, raw_sn, 8);
			return &ctx->onus[i];
		}
		if (!ctx->onus[i].present && free_slot < 0)
			free_slot = i;
	}
	if (free_slot < 0)
		return NULL;

	struct fttr_onu *o = &ctx->onus[free_slot];
	memset(o, 0, sizeof(*o));
	o->present = true;
	o->onu_id = (uint8_t)free_slot;
	o->omci_gem = (uint16_t)free_slot;
	o->data_gem = (uint16_t)(0x0100U + free_slot);
	o->alloc_id = (uint16_t)(0x0100U + free_slot);
	memcpy(o->raw_sn, raw_sn, 8);
	snprintf(o->sn, sizeof(o->sn), "%s", sn);
	snprintf(o->alias, sizeof(o->alias), "FTTR-ONU-%d", free_slot + 1);
	snprintf(o->model, sizeof(o->model), "ZTE-FTTR-ONU");
	return o;
}

/* Verified FPP indirect table helpers (live-verified on ZX279201):
 * 1. Write data words FIRST (data1 then data0)
 * 2. Write cmd = ((mem_id & 0x0f) << 20) | (addr & 0xfffff) with read_write=0 (WRITE)
 * 3. Poll sta BIT0 (indirect_access_done)
 * Note: g_fpp_reg_info raw encodes (word_count << 24) | (mem_id << 20);
 * hardware mem_id is the low nibble [23:20]: mapA=0x0, mapB=0x1, sn_mem=0x3, urx_tcont=0x3, rsm_des=0x1.
 */
static int zx201_ind_write1(struct fttr_ctx *ctx, uint32_t cmd_reg,
			    uint32_t sta_reg, uint32_t data0_reg,
			    uint32_t mem_id, uint32_t addr, uint32_t val)
{
	uint32_t cmd = ((mem_id & 0x0fU) << 20) | (addr & 0xfffffU);
	uint32_t sta = 0;

	if (zx201_reg_write(ctx, cmd_reg, cmd) < 0 ||
	    zx201_reg_write(ctx, data0_reg, val) < 0)
		return -EIO;
	for (int i = 0; i < 200; i++) {
		if (zx201_reg_read(ctx, sta_reg, &sta) == 0 && (sta & 1U))
			return 0;
		usleep(20);
	}
	return -ETIMEDOUT;
}

static int zx201_ind_write2(struct fttr_ctx *ctx, uint32_t cmd_reg,
			    uint32_t sta_reg, uint32_t data0_reg,
			    uint32_t data1_reg, uint32_t mem_id,
			    uint32_t addr, uint32_t hi, uint32_t lo)
{
	uint32_t cmd = ((mem_id & 0x0fU) << 20) | (addr & 0xfffffU);
	uint32_t sta = 0;

	if (zx201_reg_write(ctx, cmd_reg, cmd) < 0 ||
	    zx201_reg_write(ctx, data1_reg, hi) < 0 ||
	    zx201_reg_write(ctx, data0_reg, lo) < 0)
		return -EIO;
	for (int i = 0; i < 200; i++) {
		if (zx201_reg_read(ctx, sta_reg, &sta) == 0 && (sta & 1U))
			return 0;
		usleep(20);
	}
	return -ETIMEDOUT;
}

/* GURX urx_tcont_entry (mem_id=0x03 via 0x030205): BIT8=tconten, [7:0]=onuid */
static int zx201_set_tcont_entry(struct fttr_ctx *ctx, uint16_t alloc_id,
				 uint8_t onu_id, bool enable)
{
	uint32_t val = (enable ? (1U << 8) : 0U) | (uint32_t)onu_id;

	return zx201_ind_write1(ctx, ZX201_REG_URX_IND_CMD,
				ZX201_REG_URX_IND_STA, ZX201_REG_URX_IND_DATA0,
				0x03U, alloc_id, val);
}

/* PUB/URSM rsm_des_0 (mem_id=0x01 via 0x040005): 2=OMCI(0x0701), 1=ETH(0x0702), 0=drop */
static int zx201_set_gem_dest(struct fttr_ctx *ctx, uint16_t gem_port, uint8_t dest)
{
	return zx201_ind_write1(ctx, ZX201_REG_URSM_IND_CMD,
				ZX201_REG_URSM_IND_STA, ZX201_REG_URSM_IND_DATA0,
				0x01U, gem_port & 0x07ffU, dest & 0x7U);
}

/* 64-bit TDMDBA GPON BWmap entry (g_ponmac_gpon_tdmdba_indir_mapa_gpon_reg) */
#define ZX201_BWM_FIRST_OF_BURST	(1U << 31)
#define ZX201_BWM_LAST_OF_BURST		(1U << 30)
#define ZX201_BWM_EMPTY_ACCESS		(1U << 29)
#define ZX201_BWM_SN_ACCESS		(1U << 28)
#define ZX201_BWM_RANG_ACCESS		(1U << 27)
#define ZX201_BWM_RANG_WIN		(1U << 26)
#define ZX201_BWM_END_OF_MAP		(1U << 25)
#define ZX201_BWM_END_OF_FRM		(1U << 24)
#define ZX201_BWM_PLOAM_EN		(1U << 10)

struct zx201_bwm_entry {
	uint32_t hi;
	uint32_t lo;
};

static struct zx201_bwm_entry zx201_make_bwm(uint16_t alloc_id, uint16_t start,
					     uint16_t stop, uint32_t flags)
{
	struct zx201_bwm_entry e;

	e.hi = flags | (((uint32_t)alloc_id & 0xfffU) << 12);
	e.lo = ((uint32_t)start << 16) | (uint32_t)stop;
	return e;
}

/* r23 (#304): poll until (reg & mask) == want; -ETIMEDOUT on timeout */
static int zx201_dba_wait_reg(struct fttr_ctx *ctx, uint32_t reg, uint32_t mask,
			      uint32_t want)
{
	uint32_t v = 0;

	for (int i = 0; i < 200; i++) {
		if (zx201_reg_read(ctx, reg, &v) == 0 && (v & mask) == want)
			return 0;
		usleep(100);
	}
	return -ETIMEDOUT;
}

/*
 * r23 (#304) Factory BwMapInitToHW(): idle map in both banks, both played
 * without a count (cyccon=0). Two banks with a non-zero count alternate for
 * ever, which is how a stale quiet window survived next to the steady map.
 *
 * Best effort on purpose: some of these registers are banked/partly write-only
 * on this board, and a readback mismatch must not wedge the daemon (fail_wedge
 * would leave the laser off). Values are logged so a failed A/B stays readable.
 */
static int zx201_dba_init_maps(struct fttr_ctx *ctx, uint32_t id)
{
	const struct zx201_bwm_entry idle =
		zx201_make_bwm(0x0fffU, 0, 0,
			       ZX201_BWM_EMPTY_ACCESS | ZX201_BWM_END_OF_FRM |
			       ZX201_BWM_END_OF_MAP);
	uint32_t rb = 0;

	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CPU_CTRL, 0x00000001U);	/* force_bwm */
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CBAC, 0x00000000U);		/* cbae=0 */
	for (uint32_t bank = 0; bank < 2; bank++) {
		if (zx201_ind_write2(ctx, ZX201_REG_DBA_BWMCMD, ZX201_REG_DBA_BWMST,
				     ZX201_REG_DBA_BWMDAT0, ZX201_REG_DBA_BWMDAT1,
				     bank, 0, idle.hi, idle.lo) < 0)
			fprintf(stderr, "zte-fttrd: dba init: bank %u write failed\n", bank);
	}
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CYCMAPA_G, 0U);
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CYCMAPB_G, 0U);
	(void)zx201_dba_wait_reg(ctx, ZX201_REG_DBA_CBAC, 1U << 16, 1U << 16);
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CBAC, 0x00010001U);		/* cbardy+cbae */
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CPU_CTRL, 0U);
	if (zx201_reg_read(ctx, ZX201_REG_DBA_CYCMAPA_G, &rb) < 0)
		rb = 0xdeadbeefU;
	fprintf(stderr, "zte-fttrd: dba init maps done (id=%u cycmapa_g=0x%08x)\n", id, rb);
	return 0;
}

/*
 * r23 (#304): commit a map into the passive bank.
 *   - cyccon=0 keeps the map until the CPU switches away (factory steady map);
 *     a count is only used by the discovery quiet window.
 *   - the previous switch must be done (swovr=0) and the active bank must not be
 *     in the middle of a counted run, otherwise the write races the engine.
 */
static int zx201_dba_commit_bwmap(struct fttr_ctx *ctx,
				  const struct zx201_bwm_entry *entries,
				  int count, uint16_t cycles)
{
	uint32_t cbas = 0;
	int rc = -EBUSY;

	if (count <= 0)
		return -EINVAL;

	/* Take CPU ownership of GPON TDMDBA BWmap (tdmdba_bwm_req: 0x030aca BIT1=req_bwm) */
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CPU_CTRL, 0x00000002U);
	if (zx201_dba_wait_reg(ctx, ZX201_REG_DBA_CHS, 1U, 1U) < 0) {
		fprintf(stderr, "zte-fttrd: BWmap commit: tbl_ack timeout\n");
		goto release;
	}

	/* Factory Sub_WriteBwMap: previous switch finished (dba_cbac BIT8 swovr=0) */
	if (zx201_dba_wait_reg(ctx, ZX201_REG_DBA_CBAC, 1U << 8, 0U) < 0)
		fprintf(stderr, "zte-fttrd: BWmap commit: swovr still set, writing anyway\n");

	/* Read active map (0=mapA active -> write mapB 0x01; 1=mapB active -> write mapA 0x00) */
	if (zx201_reg_read(ctx, ZX201_REG_DBA_CBAS, &cbas) < 0)
		goto release;
	bool act_b = (cbas & (1U << 16)) != 0;
	uint32_t target_mem = act_b ? 0x00U : 0x01U;
	uint32_t act_cyc = act_b ? ZX201_REG_DBA_CYCMAPB_G : ZX201_REG_DBA_CYCMAPA_G;
	uint32_t cyc_reg = act_b ? ZX201_REG_DBA_CYCMAPA_G : ZX201_REG_DBA_CYCMAPB_G;

	/* ... and the active bank must not be mid-run (cycctr=[27:16]) */
	if (zx201_dba_wait_reg(ctx, act_cyc, 0x0fff0000U, 0U) < 0)
		fprintf(stderr, "zte-fttrd: BWmap commit: active cyccon running, writing anyway\n");

	for (int i = 0; i < count; i++) {
		rc = zx201_ind_write2(ctx, ZX201_REG_DBA_BWMCMD,
				      ZX201_REG_DBA_BWMST,
				      ZX201_REG_DBA_BWMDAT0,
				      ZX201_REG_DBA_BWMDAT1,
				      target_mem, (uint32_t)i,
				      entries[i].hi, entries[i].lo);
		if (rc < 0)
			goto release;
	}

	(void)zx201_reg_write(ctx, cyc_reg, (uint32_t)cycles);
	/* dba_cbac (0x030a44): BIT8=swovr (atomic map switch), BIT0=cbae (enable) */
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CBAC, 0x00010101U);
	ctx->dba_active = true;
	rc = 0;

release:
	/* Release BWmap bus back to hardware DTX (tdmdba_bwm_opt_done: 0x030aca=0) */
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CPU_CTRL, 0x00000000U);
	if (rc < 0)
		fprintf(stderr, "zte-fttrd: BWmap commit failed (%d)\n", rc);
	return rc;
}

static void zx201_dba_rebuild_steady_map(struct fttr_ctx *ctx)
{
	struct zx201_bwm_entry map[FTTR_MAX_ONUS * 2 + 2];
	int online_slots[FTTR_MAX_ONUS];
	int n_on = 0;

	for (int i = 0; i < FTTR_MAX_ONUS; i++) {
		if (ctx->onus[i].present && ctx->onus[i].online && !ctx->onus[i].blocked)
			online_slots[n_on++] = i;
	}

	if (n_on == 0) {
		/* Idle empty map so no spurious upstream grants occur.
		 * cyccon=0: stays until the CPU switches away (r23).
		 */
		map[0] = zx201_make_bwm(0x0fffU, 0, 0,
					ZX201_BWM_EMPTY_ACCESS |
					ZX201_BWM_END_OF_FRM |
					ZX201_BWM_END_OF_MAP);
		(void)zx201_dba_commit_bwmap(ctx, map, 1, 0);
		return;
	}

	/* r23 (#304): split the 19440-byte upstream frame evenly; each ONU sends
	 * ONE burst holding two adjacent allocations - OMCI+PLOAM (alloc_id=onu_id)
	 * and data (alloc_id=0x100+onu_id). As two separate bursts the second one
	 * needs its own preamble+delimiter (~42B) ahead of its StartTime, which the
	 * old 24-byte guard did not provide: burst 2's preamble fell inside burst 1
	 * -> PLOAMu/burst CRC errors on every frame.
	 */
	const uint16_t omci_len = 256;
	const uint16_t share = (uint16_t)((19300U - 64U) / (uint32_t)n_on);
	int idx = 0;

	for (int k = 0; k < n_on; k++) {
		struct fttr_onu *o = &ctx->onus[online_slots[k]];
		uint16_t s1 = (uint16_t)(64U + (uint32_t)k * share);
		uint16_t s2 = (uint16_t)(s1 + omci_len);
		uint16_t e2 = (uint16_t)(s1 + share - FTTR_BURST_GAP - 1U);
		uint32_t f2 = ZX201_BWM_LAST_OF_BURST;

		if (k == n_on - 1)
			f2 |= ZX201_BWM_END_OF_FRM | ZX201_BWM_END_OF_MAP;
		map[idx++] = zx201_make_bwm(o->onu_id, s1, (uint16_t)(s2 - 1U),
					    ZX201_BWM_FIRST_OF_BURST |
					    ZX201_BWM_PLOAM_EN);
		map[idx++] = zx201_make_bwm(o->alloc_id, s2, e2, f2);
	}
	(void)zx201_dba_commit_bwmap(ctx, map, idx, 0);
}

static void zx201_dba_open_quiet_window(struct fttr_ctx *ctx, uint16_t alloc_id,
					bool is_sn)
{
	/* Factory Sub_GponRangingWndBuild (xpondrvARM32.bin @ 0x20cb5c + 0x26f3c8) 4-entry QW:
	 * Entry 0 (Frame 0):   0x850ff000 (FIRST|RANG_WIN|END_OF_FRM, 30..19439)
	 * Entry 1 (Frame 1a):  0x040ff000 (RANG_WIN, 0..14200)
	 * Entry 2 (Frame 1b):  SN_Request / Ranging_Request (14201..14213)
	 * Entry 3 (Frame 1c):  0x470ff000 (LAST|RANG_WIN|END_OF_FRM|END_OF_MAP, 14214..19400)
	 */
	struct zx201_bwm_entry qwin[4];
	uint32_t f_grant = ZX201_BWM_FIRST_OF_BURST | ZX201_BWM_LAST_OF_BURST |
			   ZX201_BWM_PLOAM_EN |
			   (is_sn ? ZX201_BWM_SN_ACCESS : ZX201_BWM_RANG_ACCESS);

	qwin[0] = zx201_make_bwm(0x00ffU, 30, 19439,
				 ZX201_BWM_FIRST_OF_BURST | ZX201_BWM_RANG_WIN |
				 ZX201_BWM_END_OF_FRM);
	qwin[1] = zx201_make_bwm(0x00ffU, 0, 14200, ZX201_BWM_RANG_WIN);
	qwin[2] = zx201_make_bwm(alloc_id, 14201, 14213, f_grant);
	qwin[3] = zx201_make_bwm(0x00ffU, 14214, 19400,
				 ZX201_BWM_LAST_OF_BURST | ZX201_BWM_RANG_WIN |
				 ZX201_BWM_END_OF_FRM | ZX201_BWM_END_OF_MAP);
	/* r23: a counted map (4 x 250us) - the chip falls back to the steady
	 * bank (cyccon=0) by itself afterwards.
	 */
	(void)zx201_dba_commit_bwmap(ctx, qwin, 4, FTTR_QWIN_CYCLES);
	/* Allow ONU random delay (0..48us) + round-trip + PLOAMu FIFO latch */
	usleep(20000);
}

/* EXPERIMENTAL: arm the hardware SN-acquisition engine.
 * After open_quiet_window() has programmed the Alloc-ID=0xfe discovery grant
 * into the BWmap and released the BWmap bus, assert dba_cpu_ctrl BIT4=sn_start
 * so the companion SN-capture FSM actually opens its receiver. Poll dba_chs
 * BIT2=sn_end with a bounded timeout, then deassert. Without this, the BWmap
 * grant exists but hardware never captures the ONU's SN_ONU burst. */
static void zx201_dba_sn_start_acquire(struct fttr_ctx *ctx)
{
	uint32_t chs = 0;

	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CPU_CTRL, 0x00000010U); /* sn_start */
	for (int i = 0; i < 80; i++) {           /* <= ~20ms bounded wait */
		if (zx201_reg_read(ctx, ZX201_REG_DBA_CHS, &chs) == 0 &&
		    (chs & (1U << 2)))                /* sn_end */
			break;
		usleep(250);
	}
	(void)zx201_reg_write(ctx, ZX201_REG_DBA_CPU_CTRL, 0x00000000U); /* deassert */
}

static void zx201_send_ploamd_repeat(struct fttr_ctx *ctx, uint8_t onu_id,
				     uint8_t msg_id, const uint8_t payload[10],
				     int repeat)
{
	/* Hardware dplm_ctl=0x7 already transmits 3 copies per write */
	(void)repeat;
	(void)zx201_send_ploamd(ctx, onu_id, msg_id, payload);
	usleep(500);
}

/* Verified GPON EqD calculation matching Sub_Caculate_Eqd @ 0x3f35f4 */
static uint32_t zx201_calc_eqd(uint32_t info3, uint32_t info4)
{
	uint32_t exp_frm = info3 & 0x0fU;
	uint32_t act_frm = (info3 >> 4) & 0x0fU;
	uint32_t bit_shift = (info3 >> 13) & 0x07U;
	uint32_t exp_start = (info4 >> 16) & 0xffffU;
	uint32_t act_start = info4 & 0xffffU;
	/* r22: match receiver Teqd (trdis=2 frames) and fix frame-wrap direction.
	 * Old code added 16 to exp_frm on wrap (wrong sign) and omitted Teqd,
	 * so EqD wrapped to nearly a full frame and ONU bursts missed the RX slot
	 * (PLOAMu CRC errors / FEC uncorrectable / stuck in O3).
	 */
	#define FTTR_FRAME_BITS (19440U * 8U)  /* 125us at 1.24416G upstream */
	#define FTTR_TEQD_FRAMES 2U            /* must equal trdis (0x030220) */
	if (act_frm < exp_frm)
		act_frm += 16U;
	exp_frm += FTTR_TEQD_FRAMES;
	int64_t eqd = ((int64_t)exp_frm - act_frm) * FTTR_FRAME_BITS +
		      ((int64_t)exp_start - act_start) * 8 - bit_shift;
	return (eqd > 0) ? (uint32_t)eqd : 0U;
}

/* Returns: 1 = valid CRC-OK PLOAMu, 0 = FIFO empty, -1 = popped CRC-error entry */
static int zx201_pop_ploamu(struct fttr_ctx *ctx, uint8_t *onu_id,
			    uint8_t *msg_id, uint8_t data[10],
			    uint32_t *info3, uint32_t *info4)
{
	uint32_t sta = 0, d0 = 0, d1 = 0, d2 = 0, i3 = 0, i4 = 0;

	if (zx201_reg_read(ctx, ZX201_REG_UPPPFDTS, &sta) < 0 || !(sta & 1U))
		return 0;

	(void)zx201_reg_read(ctx, ZX201_REG_UPPPFDT0, &d0);
	(void)zx201_reg_read(ctx, ZX201_REG_UPPPFDT1, &d1);
	(void)zx201_reg_read(ctx, ZX201_REG_UPPPFDT2, &d2);
	(void)zx201_reg_read(ctx, ZX201_REG_UPPPFDT3, &i3);
	(void)zx201_reg_read(ctx, ZX201_REG_UPPPFDT4, &i4);
	/* Pop FIFO entry (set_gurx_ploamu_state: write 1 to 0x03022c) */
	(void)zx201_reg_write(ctx, ZX201_REG_UPPPFDTS, 1U);

	/* Skip if hardware CRC error bit (upppfdt3 BIT9) is set */
	if (i3 & (1U << 9))
		return -1;

	*onu_id = (uint8_t)((d0 >> 24) & 0xffU);
	*msg_id = (uint8_t)((d0 >> 16) & 0xffU);
	data[0] = (uint8_t)((d0 >> 8) & 0xffU);
	data[1] = (uint8_t)(d0 & 0xffU);
	data[2] = (uint8_t)((d1 >> 24) & 0xffU);
	data[3] = (uint8_t)((d1 >> 16) & 0xffU);
	data[4] = (uint8_t)((d1 >> 8) & 0xffU);
	data[5] = (uint8_t)(d1 & 0xffU);
	data[6] = (uint8_t)((d2 >> 24) & 0xffU);
	data[7] = (uint8_t)((d2 >> 16) & 0xffU);
	data[8] = (uint8_t)((d2 >> 8) & 0xffU);
	data[9] = (uint8_t)(d2 & 0xffU);
	*info3 = i3;
	*info4 = i4;
	return 1;
}

static bool zx201_drain_ploamu(struct fttr_ctx *ctx, bool *mask_changed)
{
	uint8_t onu_id = 0, msg_id = 0, data[10];
	uint32_t info3 = 0, info4 = 0;
	bool got_any = false;
	int64_t mono_now = fttr_mono_sec();

	for (int n = 0; n < 16; n++) {
		int prc = zx201_pop_ploamu(ctx, &onu_id, &msg_id, data, &info3, &info4);
		if (prc == 0)
			break;
		if (prc < 0)
			continue;
		got_any = true;

		bool is_sn = (info3 & (1U << 10)) != 0;
		bool is_rg = (info3 & (1U << 8)) != 0;

		if (getenv("ZTE_PLOAMU_DEBUG")) {
			fprintf(stderr,
				"PLOAMU_TRACE mid=%02X id=%u i3=%08X i4=%08X "
				"d0=%02X%02X%02X%02X d1=%02X%02X%02X%02X "
				"d2=%02X%02X sn=%c is_sn=%d is_rg=%d\n",
				msg_id, onu_id, info3, info4,
				data[0], data[1], data[2], data[3],
				data[4], data[5], data[6], data[7],
				data[8], data[9],
				(data[0]>='A'&&data[0]<='Z')?data[0]:'.',
				(int)is_sn, (int)is_rg);
		}

		if (msg_id == 0x01U && is_sn) {
			/* O2/O3: Serial_Number_ONU received during SN_Request Quiet Window */
			char sn_str[17];
			if (!format_gpon_sn(data, sn_str)) {
				if (getenv("ZTE_PLOAMU_DEBUG"))
					fprintf(stderr, "PLOAMU_DROP bad-vendor SN raw=%02X%02X%02X%02X\n",
						data[0], data[1], data[2], data[3]);
				continue;
			}
			struct fttr_onu *o = alloc_or_find_onu(ctx, sn_str, data);
			if (!o || o->blocked || (!ctx->cfg.auto_auth && !o->whitelisted))
				continue;

			/* Ignore re-played Serial_Number_ONU from an ONU already in
			 * steady state; re-running O3->O4 re-sends MIB Reset and keeps
			 * the slave from ever committing its GEM port config. */
			if (o->online && (o->state == ONU_STATE_O5_OPERATION ||
			                  o->state == ONU_STATE_OMCI_SYNCED)) {
				o->last_seen_mono = mono_now;
				continue;
			}

			o->last_seen_mono = mono_now;
			o->state = ONU_STATE_O4_RANGING;
			/* Send ITU-T G.984.3 Assign_ONU-ID (msg_id=0x03) 3x */
			uint8_t assign_pl[10];
			assign_pl[0] = o->onu_id;
			memcpy(&assign_pl[1], o->raw_sn, 8);
			assign_pl[9] = 0x00;
			zx201_send_ploamd_repeat(ctx, 0xffU, 0x03U, assign_pl, 3);
			/* Enable default Alloc-ID (= onu_id) in GURX T-CONT table */
			(void)zx201_set_tcont_entry(ctx, o->onu_id, o->onu_id, true);
			fprintf(stderr, "zte-fttrd: O3->O4 discovered SN=%s -> Assign_ONU-ID=%u\n",
				o->sn, o->onu_id);
		} else if (msg_id == 0x01U && is_rg && onu_id < FTTR_MAX_ONUS) {
			/* O4->O5: Ranging response received -> compute EqD & activate ONU */
			struct fttr_onu *o = &ctx->onus[onu_id];
			if (!o->present || o->blocked)
				continue;

			/* Ignore re-played Ranging responses from an ONU already in
			 * steady state, for the same reason as the SN branch above. */
			if (o->online && (o->state == ONU_STATE_O5_OPERATION ||
			                  o->state == ONU_STATE_OMCI_SYNCED)) {
				o->last_seen_mono = mono_now;
				continue;
			}

			uint32_t eqd = zx201_calc_eqd(info3, info4);
			o->eqd_bits = eqd;
			o->distance_m = (eqd < 250000U) ?
					((double)(250000U - eqd) * 0.0804) : 0.0;
			o->last_seen_mono = mono_now;
			if (!o->online)
				o->online_since_mono = mono_now;
			o->online = true;
			o->state = ONU_STATE_O5_OPERATION;

			/* 1. Ranging_Time (msg_id=0x04): path=0, EqD[31:0] BE */
			uint8_t rt_pl[10] = { 0 };
			rt_pl[0] = 0x00;
			put_be32(&rt_pl[1], eqd);
			zx201_send_ploamd_repeat(ctx, o->onu_id, 0x04U, rt_pl, 3);

			/* 2. Configure_Port-ID (msg_id=0x0e): activate OMCC GEM = onu_id */
			uint8_t cp_pl[10] = { 0 };
			cp_pl[0] = 0x01; /* activate */
			cp_pl[1] = (uint8_t)((o->omci_gem >> 4) & 0xffU);
			cp_pl[2] = (uint8_t)((o->omci_gem & 0x0fU) << 4);
			zx201_send_ploamd_repeat(ctx, o->onu_id, 0x0eU, cp_pl, 3);

			/* 3. Assign_Alloc-ID (msg_id=0x0a): Data T-CONT = 0x100 + onu_id */
			uint8_t aa_pl[10] = { 0 };
			aa_pl[0] = (uint8_t)((o->alloc_id >> 4) & 0xffU);
			aa_pl[1] = (uint8_t)((o->alloc_id & 0x0fU) << 4);
			aa_pl[2] = 0x01; /* GPON GEM payload */
			zx201_send_ploamd_repeat(ctx, o->onu_id, 0x0aU, aa_pl, 3);

			/* 4. Configure ZX279201 GURX Alloc-ID & URSM GEM destinations */
			(void)zx201_set_tcont_entry(ctx, o->onu_id, o->onu_id, true);
			(void)zx201_set_tcont_entry(ctx, o->alloc_id, o->onu_id, true);
			(void)zx201_set_gem_dest(ctx, o->omci_gem, 2U); /* 2 = CPU OMCI 0x0701 */
			(void)zx201_set_gem_dest(ctx, o->data_gem, 1U); /* 1 = ETH DATA 0x0702 */
			(void)zx201_set_gem_dest(ctx, 0x0ffdU, 1U);     /* Multicast GEM */
			(void)zx201_set_gem_dest(ctx, 0x0ffeU, 1U);     /* Broadcast GEM */

			/* 5. Commit steady-state DBA BWmap & trigger OMCI provisioning */
			zx201_dba_rebuild_steady_map(ctx);
			(void)omci_olt_provision_onu(ctx, o);
			*mask_changed = true;
			fprintf(stderr, "zte-fttrd: O4->O5 ONLINE onu=%u SN=%s EqD=%u bits (~%.1fm) omci_gem=%u data_gem=0x%x\n",
				o->onu_id, o->sn, eqd, o->distance_m,
				o->omci_gem, o->data_gem);
		} else if (onu_id < FTTR_MAX_ONUS && ctx->onus[onu_id].present) {
			/* Keepalive PLOAMu from active ONU (e.g. Acknowledge 0x09, REI 0x08) */
			ctx->onus[onu_id].last_seen_mono = mono_now;
		}
	}
	return got_any;
}

bool zx201_olt_poll_ploam_and_ranging(struct fttr_ctx *ctx)
{
	uint32_t rogue = 0, ploam_cnt = 0;
	bool mask_changed = false;
	bool active = false;
	int64_t mono_now = fttr_mono_sec();

	if (!ctx->hw_ready || !ctx->laser_on)
		return false;

	ctx->poll_tick++;

	/* 1. Check hardware rogue continuous-laser detector */
	if (ctx->cfg.rogue_detect &&
	    zx201_reg_read(ctx, ZX201_REG_ROGUE_RESULT, &rogue) == 0 &&
	    (rogue & 0x80000000U)) {
		uint8_t bad_id = (uint8_t)(rogue & 0x0fU);
		ctx->rogue_alarm = true;
		ctx->rogue_slot = bad_id;
		active = true;
		if (ctx->onus[bad_id].present && !ctx->onus[bad_id].blocked)
			(void)zx201_olt_isolate_onu(ctx, bad_id, true);
	}

	/* 2. Drain any pending upstream PLOAMu messages first */
	if (zx201_drain_ploamu(ctx, &mask_changed))
		active = true;

	/* 3. Process any ONUs waiting in O4 (Ranging) */
	bool has_ranging = false;
	for (int i = 0; i < FTTR_MAX_ONUS; i++) {
		struct fttr_onu *o = &ctx->onus[i];
		if (!o->present || o->blocked || o->state != ONU_STATE_O4_RANGING)
			continue;
		has_ranging = true;
		active = true;
		zx201_dba_open_quiet_window(ctx, o->onu_id, false);
		(void)zx201_drain_ploamu(ctx, &mask_changed);
		zx201_dba_rebuild_steady_map(ctx);
	}

	/* 4. Periodically broadcast Upstream_Overhead (0x01) + Extended_Burst_Length (0x14)
	 *    + SN_Request Quiet Window (O2->O3)
	 */
	if (!has_ranging && (ctx->poll_tick % 3U == 1U || !ctx->dba_active)) {
		static const uint8_t overhead[10] = {
			0x20, 0x00, 0x00, 0xaa, 0xab, 0x59, 0x83, 0x00, 0x00, 0x00
		};
		static const uint8_t ext_burst[10] = {
			0x40, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
		};
		zx201_send_ploamd_repeat(ctx, 0xffU, 0x01U, overhead, 3);
		zx201_send_ploamd_repeat(ctx, 0xffU, 0x14U, ext_burst, 3);
		/* ITU-T G.984.3 Table 9-1: the broadcast Serial_Number_Request is
		 * mandatory to drive an ONU from O2 to O3.  The BWmap Quiet Window
		 * alone only grants upstream time; with no request the ONU never
		 * replies and plm_crc_ok_cnt/ugtc_ploam_cnt stay at zero. */
		static const uint8_t sn_request[10] = { 0 };
		zx201_send_ploamd_repeat(ctx, 0xffU, 0x02U, sn_request, 3);
		zx201_dba_open_quiet_window(ctx, 0x00feU, true);
		zx201_dba_sn_start_acquire(ctx); /* EXPERIMENTAL sn_start */
		if (zx201_drain_ploamu(ctx, &mask_changed))
			active = true;
		/* GRANT-HOLD: keep the discovery QW programmed.  With onus=[] the
		 * old rebuild_steady_map() here overwrote the QW with an empty
		 * grant before the ONU's 0..48us backoff + round-trip could land.
		 * The steady map is restored by the O4/O5 paths after a response. */
	}

	/* 5. Monitor verified upstream PLOAM CRC-OK counter (0x030234).
	 * A rising counter means at least one ONU is still emitting upstream
	 * bursts. The FIFO onu_id field is unreliable for per-ONU keepalive, so
	 * treat any counter growth as global liveness and refresh the online ONUs
	 * here; the 30s stale timeout remains a real offline backstop. */
	if (zx201_reg_read(ctx, ZX201_REG_PLOAMU_OK, &ploam_cnt) == 0) {
		if ((ploam_cnt & 0xffffU) > 0)
			active = true;
		if (ploam_cnt != ctx->last_ploam_ok_cnt) {
			ctx->last_ploam_ok_cnt = ploam_cnt;
			for (int i = 0; i < FTTR_MAX_ONUS; i++)
				if (ctx->onus[i].present && ctx->onus[i].online)
					ctx->onus[i].last_seen_mono = mono_now;
		}
	}

	/* 6. Age out silent ONUs using monotonic clock & sample live burst RSSI */
	for (int i = 0; i < FTTR_MAX_ONUS; i++) {
		struct fttr_onu *o = &ctx->onus[i];
		if (!o->present || !o->online)
			continue;
		if (o->last_seen_mono > 0 &&
		    (mono_now - o->last_seen_mono) > FTTR_ONU_STALE_SEC) {
			/* Per-ONU ZCAM flush only; NEVER global flow_offload_flush (#136) */
			o->online = false;
			o->state = ONU_STATE_OFFLINE;
			o->online_since_mono = 0;
			(void)zx201_set_tcont_entry(ctx, o->alloc_id, o->onu_id, false);
			(void)zx201_set_gem_dest(ctx, o->omci_gem, 0U);
			(void)zx201_set_gem_dest(ctx, o->data_gem, 0U);
			fttr_flush_onu_datapath(o->onu_id);
			zx201_dba_rebuild_steady_map(ctx);
			mask_changed = true;
			continue;
		}
		active = true;
		(void)zx201_reg_write(ctx, ZX201_REG_RSSI_TRIG,
				      0xc100002bU | ((uint32_t)o->onu_id << 8));
		usleep(1000);
		o->olt_rx_dbm = ux3326_sample_burst_rssi_dbm(ctx);
		(void)omci_olt_poll_onu_telemetry(ctx, o);
	}

	if (mask_changed)
		fttr_sync_datapath_sysfs(ctx, false);
	zx201_led_update(ctx);
	return active;
}

int zx201_olt_isolate_onu(struct fttr_ctx *ctx, uint8_t onu_id, bool isolate)
{
	if (onu_id >= FTTR_MAX_ONUS || !ctx->onus[onu_id].present)
		return -ENOENT;
	struct fttr_onu *o = &ctx->onus[onu_id];
	/* ITU-T G.984.3 Table 9.2 Disable_Serial_Number (msg_id = 0x06):
	 * byte 3 = 0xFF (disable matching SN) / 0x00 (re-enable matching SN),
	 * bytes 4..11 = 8-byte raw ONU Serial_Number.
	 */
	uint8_t msg[10] = { isolate ? 0xffU : 0x00U };

	if (!o->raw_sn[0] && !o->raw_sn[1] && o->sn[0])
		zx201_parse_gpon_sn(o->sn, o->raw_sn);
	memcpy(msg + 1, o->raw_sn, 8);

	o->blocked = isolate;
	if (isolate) {
		o->online = false;
		o->online_since_mono = 0;
		o->state = ONU_STATE_ROGUE_ISOLATED;
		fttr_flush_onu_datapath(onu_id);
	} else {
		o->state = ONU_STATE_OFFLINE;
	}
	fttr_sync_datapath_sysfs(ctx, false);
	return zx201_send_ploamd(ctx, 0xffU, 0x06U, msg);
}

int zx201_olt_reboot_onu(struct fttr_ctx *ctx, uint8_t onu_id)
{
	if (onu_id >= FTTR_MAX_ONUS || !ctx->onus[onu_id].present)
		return -ENOENT;
	/* Deactivate_ONU-ID PLOAMd (msg_id = 0x05) triggers clean ONU re-ranging */
	uint8_t msg[10] = {0};

	ctx->onus[onu_id].online = false;
	ctx->onus[onu_id].online_since_mono = 0;
	ctx->onus[onu_id].state = ONU_STATE_OFFLINE;
	fttr_flush_onu_datapath(onu_id);
	fttr_sync_datapath_sysfs(ctx, false);
	return zx201_send_ploamd(ctx, onu_id, 0x05U, msg);
}

void zx201_led_update(struct fttr_ctx *ctx)
{
	static int last_val = -1;
	bool muted = (access("/var/run/zte-leds-muted", F_OK) == 0);
	bool any_online = false;

	for (int i = 0; i < FTTR_MAX_ONUS; i++) {
		if (ctx->onus[i].present && ctx->onus[i].online) {
			any_online = true;
			break;
		}
	}
	int want = (!muted && ctx->laser_on && any_online) ? 1 : 0;
	if (want == last_val)
		return;
	int fd = open("/sys/class/leds/green:fttr/brightness", O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	const char *val = want ? "1" : "0";
	if (write(fd, val, 1) == 1)
		last_val = want;
	close(fd);
}
