# SPDX-License-Identifier: GPL-2.0-only
#
# ZTE ZXHN G100 (ZX279132 quad-core Cortex-A53, project-132SG, vid=75, HW V1.0):
#  - 1 GiB DDR (EL3 patch=bef80000; 32 MiB WOE carveout @ 0x93000000 +
#    32 MiB CMA @ 0x95000000..0x9ba00000)
#  - MT7976 + MT7916 AX3000 DBDC Wi-Fi on dual-HIF PCIe0 + PCIe1 with 0-CPU WOE
#  - 512 MiB SPI-NAND (256 KiB PEB, 4 KiB page) on &spifc @ 104 MHz:
#    u-boot (3M) | others (2M) | parameter tags (2M) | wlan (2M) |
#    usercfg (8M) | dbus (6M) kept read-only; 16 MiB kernel @ 0x01700000
#    (conf@132SG, 64-bit FIT) + 469 MiB shared UBI @ 0x02700000 + 4 MiB RO BBT.
#  - 4x 1GbE RJ45 (lan1..lan4 on internal GE PHYs 0xa..0xd, SMAC2/3/0/1 matching
#    silkscreen LAN1..LAN4) + 10G/2.5G/1G SFP WAN (XMAC1/XPCS1/Uni-SerDes1 via
#    HD3SS3212 mux SEL=HIGH; shared lane with RTL8221B MDIO0 C45 PHY 1).
#  - Upstream 10G XG-PON1 / Combo PON (Semtech GN28L96 on V1.0, GN28L95 on V1.1)
#    on hardware I2C0 (p0-7/p0-8) and dual USB 3.0 xHCI.
#  - 21-bit 74HC595 front-panel shift-register LEDs (vid=121 21-bit OEM map)
#    driven by board-agnostic kmod-leds-zx279133-sr via DT "panel-leds";
#    red:los / green:pon owned by zte-pond from hardware rx_los / ONU state.
#  - Flash persistence & hands-off cold boot verified on live G100 hardware
#    via zwrt-uboot (4K-page / 256K-PEB SPI-NAND).

define Device/zte_g100
  $(Device/zte-xgpon-onu-nand-ubi)
  BOARD_NAME := zte_g100
  DEVICE_VENDOR := ZTE
  DEVICE_MODEL := ZXHN G100
  DEVICE_VARIANT := 512M NAND
  DEVICE_DTS := zx279132-zte-g100
  DEVICE_DTS_CONFIG := conf@132SG
  BLOCKSIZE := 256k
  PAGESIZE := 4096
  KERNEL_SIZE := 16384k
  KERNEL_INITRAMFS = kernel-bin | gzip | fit-64bit gzip $$(KDIR)/image-$$(firstword $$(DEVICE_DTS)).dtb with-initrd
  KERNEL = kernel-bin | gzip | fit-64bit gzip $$(KDIR)/image-$$(firstword $$(DEVICE_DTS)).dtb
  DEVICE_PACKAGES += \
	kmod-leds-zx279133-sr \
	kmod-mt7915e \
	kmod-mt7916-firmware \
	wpad-openssl \
	zte-wlan-caldata \
	$(ZTE_WIFI_MESH_PACKAGES)
  SUPPORTED_DEVICES := zte,g100 zte,zxhn-g100
endef
TARGET_DEVICES += zte_g100
