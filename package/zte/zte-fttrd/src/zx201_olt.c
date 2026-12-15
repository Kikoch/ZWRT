/* SPDX-License-Identifier: GPL-2.0-only */
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "zte_fttrd.h"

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
	return zx201_write_checked(ctx, ZX201_REG_PLOAMD_CTRL, 0x00000001U, expected_id, "dplm_ctl");
}

static int zx201_send_ploamd(struct fttr_ctx *ctx, uint8_t onu_id,
			     uint8_t msg_id, const uint8_t payload[10])
{
	uint32_t d0 = ((uint32_t)onu_id << 24) | ((uint32_t)msg_id << 16) |
		      ((uint32_t)payload[0] << 8) | payload[1];
	uint32_t d1 = ((uint32_t)payload[2] << 24) | ((uint32_t)payload[3] << 16) |
		      ((uint32_t)payload[4] << 8) | payload[5];
	uint32_t d2 = ((uint32_t)payload[6] << 24) | ((uint32_t)payload[7] << 16) |
		      ((uint32_t)payload[8] << 8) | payload[9];

	if (zx201_reg_write(ctx, ZX201_REG_PLOAMD_DATA0, d0) < 0 ||
	    zx201_reg_write(ctx, ZX201_REG_PLOAMD_DATA1, d1) < 0 ||
	    zx201_reg_write(ctx, ZX201_REG_PLOAMD_DATA2, d2) < 0)
		return -EIO;
	/* dplm_ctl @ 0x0304a0: BIT0=send_en */
	return zx201_reg_write(ctx, ZX201_REG_PLOAMD_CTRL, 0x00000001U);
}

int zx201_olt_diag(void)
{
	static const struct {
		uint32_t reg;
		const char *name;
	} probes[] = {
		{ ZX201_REG_CHIP_ID, "chip_id" },
		{ ZX201_REG_GPIO_OUT, "gpio_out" },
		{ ZX201_REG_TX_DIS, "tx_dis" },
		{ ZX201_REG_INNER_LINK, "inner_link" },
		{ ZX201_REG_PON_SERDES_PLL, "pon_serdes_pll" },
		{ ZX201_REG_PON_SERDES_RX, "pon_serdes_rx" },
		{ ZX201_REG_URX_INIT_DONE, "urx_init_done" },
		{ ZX201_REG_GPON_INIT_DONE, "gpon_initial_done" },
		{ ZX201_REG_GIANT_FRAME_EN, "giant_frame_en" },
		{ ZX201_REG_URX_DEL_CFG0, "delcfg" },
		{ ZX201_REG_URX_WIN_CFG, "wincfg" },
		{ ZX201_REG_PLOAMU_OK, "plm_crc_ok_cnt" },
		{ ZX201_REG_UGTC_PLOAM_CNT, "ugtc_ploam_cnt" },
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
 * 0xffffffff from the chip-ID register even though the SPI/read path is fine.
 * The kernel 433-mfd-zx279201 patch accepts these after zx201_verify_read_path()
 * proves the bus is alive with repeated read-only probes ("read-path verified").
 *
 * Mirror that logic in user space so we do not reject valid hardware. Use only
 * registers in the kernel /dev/peripheral read whitelist that are safe to read
 * before the OLT is initialised (no GPON-SerDes-gated blocks):
 *   0x00000000 top status, 0x000038 gpio_out, 0x0600d0 pon_serdes_pll.
 * A register is considered a valid probe only when two reads agree and the
 * value is neither 0 nor all-ones.
 */
static bool zx201_verify_read_path(struct fttr_ctx *ctx, uint32_t first_id)
{
	static const uint32_t probe_regs[] = {
		0x00000000U, 0x000038U, 0x0600d0U,
	};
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
	if (id == 0U || id == 0xffffffffU) {
		if (!zx201_verify_read_path(ctx, id)) {
			fprintf(stderr, "zte-fttrd: invalid chip_id=0x%08x (read path not verified)\n", id);
			close(ctx->periph_fd);
			ctx->periph_fd = -1;
			return -EIO;
		}
		fprintf(stderr, "zte-fttrd: chip_id=0x%08x non-standard but read-path verified, proceeding (G7615V2 non-A batch)\n", id);
	}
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

	if (zx201_write_checked(ctx, ZX201_REG_GIANT_FRAME_EN, 1U, id, "giant_frame_en") < 0)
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

	/* Verified GPON upstream delimiter (0x030223 delcfg) & Rogue detector */
	if (zx201_write_checked(ctx, ZX201_REG_URX_DEL_CFG0, 0x00ab5983U, id, "delcfg") < 0)
		goto fail_wedge;
	if (ctx->cfg.rogue_detect &&
	    zx201_write_checked(ctx, ZX201_REG_ROGUE_CFG0, 0x800003e8U, id, "rogue_cfg0") < 0)
		goto fail_wedge;

	/* Broadcast ITU-T G.984 Upstream_Overhead PLOAMd (msg_id = 0x01) */
	static const uint8_t overhead[10] = {
		0x20, 0x0c, 0xab, 0x59, 0x83, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	if (zx201_send_ploamd_checked(ctx, 0xffU, 0x01U, overhead, id) < 0)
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
	uint32_t cur = 0, next;
	int rc;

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
	ctx->laser_on = on;
	zx201_led_update(ctx);
	return 0;
}

static void format_gpon_sn(const uint8_t raw[8], char out[17])
{
	bool ascii_vendor = true;

	for (int i = 0; i < 4; i++) {
		if (raw[i] < 'A' || raw[i] > 'Z')
			ascii_vendor = false;
	}
	if (ascii_vendor)
		snprintf(out, 17, "%c%c%c%c%02X%02X%02X%02X",
			 raw[0], raw[1], raw[2], raw[3],
			 raw[4], raw[5], raw[6], raw[7]);
	else
		snprintf(out, 17, "%02X%02X%02X%02X%02X%02X%02X%02X",
			 raw[0], raw[1], raw[2], raw[3],
			 raw[4], raw[5], raw[6], raw[7]);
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

/* ------------------------------------------------------------------------- *
 * GPON OLT discovery state machine
 *
 * Mirrors the stock `miniolt` scanning_subonu() behaviour: periodically
 * broadcast Serial_Number_Request (G.984.3 msg_id=0x02) so that any ONU in
 * O1/O2 responds with a Serial_Number_ONU PLOAMu, then bind it with
 * Assign_ONU-ID (0x03) + Ranging_Time (0x04).
 *
 * Hardware boundary: the ZX279201 /dev/peripheral ioctl ABI exposes only
 * PLOAM *counters* (CRC-OK/ERR, burst, upstream PLOAM) upstream — there is no
 * readable PLOAMu payload register. The stock daemon obtains the 8-byte SN
 * through a private CM API (MINIOLT_GET_ONU_TABLE_INFO_BY_SN), not this ABI.
 * Therefore we can trigger discovery and *detect* responses (PLOAMU_OK delta),
 * and bind ONUs whose SN is already present in UCI (`config onu`), but we
 * cannot decode an unknown responder's SN from this interface alone.
 * ------------------------------------------------------------------------- */

/* G.984.3 Table 9-1: broadcast Serial_Number_Request, 10 zero data bytes,
 * CRC-8 is generated by the PLOAMD engine in hardware. */
int zx201_olt_send_serial_number_request(struct fttr_ctx *ctx)
{
	uint8_t payload[10] = {0};
	uint32_t id = 0;

	if (!ctx->hw_ready || !ctx->laser_on)
		return -ENOLINK;
	/* Wedge guard: confirm chip_id is still readable after the broadcast. */
	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id) < 0)
		return -EIO;
	return zx201_send_ploamd_checked(ctx, 0xffU,
					 ZX201_PLOAMD_SERIAL_NUMBER_REQ,
					 payload, id);
}

/* Assign_ONU-ID (0x03): ONU-ID field is broadcast (0xff); the 10-byte
 * payload carries [target onu_id][8-byte raw SN][reserved 0]. */
int zx201_olt_assign_onu_id(struct fttr_ctx *ctx, uint8_t onu_id,
			    const uint8_t raw_sn[8])
{
	uint8_t payload[10] = {0};
	uint32_t id = 0;

	if (!ctx->hw_ready || !ctx->laser_on)
		return -ENOLINK;
	if (onu_id == 0 || onu_id == 0xff || !raw_sn)
		return -EINVAL;
	payload[0] = onu_id;
	memcpy(&payload[1], raw_sn, 8); /* payload[9] stays 0 (reserved) */
	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id) < 0)
		return -EIO;
	return zx201_send_ploamd_checked(ctx, 0xffU,
					 ZX201_PLOAMD_ASSIGN_ONU_ID,
					 payload, id);
}

/* Ranging_Time (0x04): addressed to the assigned ONU-ID. Payload is
 * [path=0][EqD 31:24 .. EqD 7:0][5 reserved bytes]. EqD is in bit units;
 * use the pre-assigned delay default (conservative for a short FTTR drop). */
int zx201_olt_send_ranging_time(struct fttr_ctx *ctx, uint8_t onu_id,
				uint16_t eqd_bits)
{
	uint8_t payload[10] = {0};
	uint32_t eqd = eqd_bits;
	uint32_t id = 0;

	if (!ctx->hw_ready || !ctx->laser_on)
		return -ENOLINK;
	if (onu_id == 0 || onu_id == 0xff)
		return -EINVAL;
	payload[0] = 0x00; /* main path */
	payload[1] = (uint8_t)(eqd >> 24);
	payload[2] = (uint8_t)(eqd >> 16);
	payload[3] = (uint8_t)(eqd >> 8);
	payload[4] = (uint8_t)eqd;
	if (zx201_reg_read(ctx, ZX201_REG_CHIP_ID, &id) < 0)
		return -EIO;
	return zx201_send_ploamd_checked(ctx, onu_id,
					 ZX201_PLOAMD_RANGING_TIME,
					 payload, id);
}

#define FTTR_DISCOVER_INTERVAL_S	2LL	/* stock scans on a ~seconds cadence */
#define FTTR_DISCOVER_DEFAULT_EQD	0x0400U	/* pre-assigned EqD (bit units) */

/* One discovery tick, called from the 1 Hz poll. Returns true when a PLOAMu
 * response was observed this tick (keeps the poll "active"). */
static bool zx201_olt_discover_tick(struct fttr_ctx *ctx, int64_t mono_now)
{
	uint32_t ploam_cnt = 0;
	bool responded = false;

	if (!ctx->hw_ready || !ctx->laser_on || !ctx->cfg.enabled)
		return false;

	/* Track upstream PLOAM responses: the CRC-OK counter is monotonic. */
	if (zx201_reg_read(ctx, ZX201_REG_PLOAMU_OK, &ploam_cnt) == 0) {
		if (ctx->discover_ploamu_baseline == 0 && ploam_cnt > 0)
			ctx->discover_ploamu_baseline = ploam_cnt;
		if (ploam_cnt > ctx->discover_ploamu_baseline) {
			responded = true;
			ctx->discover_responses++;
			ctx->discover_ploamu_baseline = ploam_cnt;
		}
	}

	/* Periodic broadcast Serial_Number_Request while no ONU is online —
	 * equivalent to the stock scanning_subonu() discovery sweep. */
	if (mono_now - ctx->discover_last_mono >= FTTR_DISCOVER_INTERVAL_S) {
		if (zx201_olt_send_serial_number_request(ctx) == 0) {
			ctx->discover_last_mono = mono_now;
		} else {
			fprintf(stderr, "zte-fttrd: discover: Serial_Number_Request failed\n");
		}
	}

	/* On a fresh response, bind the first UCI-declared but offline ONU. */
	if (responded && ctx->discover_pending_id == 0) {
		for (int i = 0; i < FTTR_MAX_ONUS; i++) {
			struct fttr_onu *o = &ctx->onus[i];
			if (!o->present || o->online || o->blocked)
				continue;
			if (zx201_olt_assign_onu_id(ctx, o->onu_id, o->raw_sn) == 0) {
				if (zx201_olt_send_ranging_time(ctx, o->onu_id,
								FTTR_DISCOVER_DEFAULT_EQD) == 0) {
					o->state = ONU_STATE_O4_RANGING;
					ctx->discover_pending_id = o->onu_id;
					fprintf(stderr,
						"zte-fttrd: discover: ONU-ID=%u assigned, ranging sent (SN=%s)\n",
						o->onu_id, o->sn);
				}
			}
			break;
		}
	}

	return responded;
}

bool zx201_olt_poll_ploam_and_ranging(struct fttr_ctx *ctx)
{
	uint32_t rogue = 0, ploam_cnt = 0;
	bool mask_changed = false;
	bool active = false;
	int64_t mono_now = fttr_mono_sec();

	if (!ctx->hw_ready || !ctx->laser_on)
		return false;

	(void)format_gpon_sn;
	(void)alloc_or_find_onu;

	/* 0. GPON discovery sweep: broadcast Serial_Number_Request on a
	 * periodic cadence, detect PLOAMu responses, bind configured ONUs. */
	if (zx201_olt_discover_tick(ctx, mono_now))
		active = true;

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

	/* 2. Monitor verified upstream PLOAM CRC-OK counter (0x030234) */
	if (zx201_reg_read(ctx, ZX201_REG_PLOAMU_OK, &ploam_cnt) == 0 &&
	    (ploam_cnt & 0xffffU) > 0)
		active = true;

	/* 3. Age out silent ONUs using monotonic clock & sample live burst RSSI */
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
			fttr_flush_onu_datapath(o->onu_id);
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
