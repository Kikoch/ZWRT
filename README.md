<img src="https://avatars.githubusercontent.com/u/53193414?s=200&v=4" alt="ImmortalWrt logo" width="140" height="140" align="right">

# ZWRT — ImmortalWrt for ZTE ZX279133 / ZX279132

基于 [ImmortalWrt](https://github.com/immortalwrt/immortalwrt) `openwrt-25.12` 与 **Linux 7.3.8** 内核，面向中兴 **ZX279133 / ZX279132 (ARM64 Cortex-A53)** 路由与光猫家族的开源统一适配项目。

所有机型均遵循标准 ImmortalWrt 目录与构建规范，无需额外脚本或自定义 `defconfig`，直接通过 `make menuconfig` 选择机型即可编译产出可刷写固件。

> [!IMPORTANT]
> **主线架构说明（ZWRT v4.0 — `ZFP V4.0` 三层全栈硬件加速与双 SoC 微码平权基线）**
> - 当前 **`next`** 分支已正式升级为 **ZWRT v4.0（`ZFP V4.0`）** 架构（`master` 保留旧版基线）：在四分区 `ZFP` 基本块微码闭环、7 包独立原生 ELF 解耦用户态与去品牌化通用驱动基线上，全面落地 **`nf_flow_table → fnoffload → npu` 三层无锁/保序硬件加速体系** 与 **`ZX279133` / `ZX279132` 双 SoC 微码能力平权**。
> - **提交 Issue 必看**：请按本文下方 **[《测试接口、故障诊断与 Issue 提交规范》](#测试接口故障诊断与-issue-提交规范)** 先在实机运行 `zwrt-ppu-selftest --all` / `--all --json` 并附上对应模块调试输出。
> - **提交 PR 与二次开发必看**：向本仓库提交任何新机型适配、驱动修复或插件 PR 前，**请务必先完整阅读 [`docs/new-device-and-pr-guide.md`](docs/new-device-and-pr-guide.md)**；凡涉及 NPU/PPU 微码必须严格遵守指令槽 **「登记 → 注册 → 销毁」** 全生命周期闭环。

---

## ZWRT v4.0 与 ZFP V4.0 核心架构特性

ZWRT v4.0（`ZFP V4.0`）围绕 L1 `nf_flow_table`、L2 `fnoffload.ko`、L3 `npu.ko` 及九大外围加速域完成了全链路正确性加固与多核无锁/保序性能升级：

1. **`ZFP V4.0` 四分区微码架构、双 SoC 平权与「登记 · 注册 · 销毁」100% 闭环**：全部 `zfp-*` / `ZFP_*` 硬件加速器按 **Zone G / Zone E1 / Zone E2A / Zone E2B + `2,444` 槽黄金冻结预留区** 紧凑排布；消除跨代异常计数器依赖，**解锁 `ZX279132`（四核 A53，如 `G7615`）在 `zfp-esp`、`zfp-tnl-rss`、`zfp-frag` 与 `zfp-tun` 上与 `ZX279133` 的微码能力平权**；严格执行前置台账**登记**、`static_assert` 与 `-ESTALE` 原子**注册**、以及包含 `zfp-tun`（`56` 槽）在内的未启用/运行期停用逆序摘钩排空并 `100%` 刷回 `IDLE`（`0x0018000000000040ULL`）**销毁**回收。
2. **L1 `nf_flow_table` 四分片保序卸载与零分配无锁快径**：将无序建拆流工作队列升级为 **4 分片方向对称五元组保序队列（`nf_ft_hw_0..3`）** + **`NF_FLOW_WANT_DEL` 拆流锁存状态机**（配合同轮反向流 `-EAGAIN` 即时二次提交，根除 WAN→LAN 首包 `1000ms` 卸载空窗与端口快速复用陈旧流残留）；引入 `nf_flow_clients` 锁外邻居解析与 RCU 无锁终端绑定、Per-CPU `nf_flow_rule` 零堆抖动暂存池、以及内联 `struct nf_conn` 填充区的**零 ABI 漂移无锁 SQM 标签**；完整支持 **`802.1ad + 802.1Q` 双层 QinQ**、VLAN `egress-qos-map` **`802.1p PCP` 软硬件无损透传**、`GREv0` 纯 L3 NAT 与叠加 `PPPoE + 4in6` 预封装 GSO 分片卸载。
3. **L2 `fnoffload.ko` 万兆光口 VLAN 翻译卸载与硬件表一致性屏障**：解锁 **10Gbps PON OMCI `VLAN Translation` 与 `Untagged → PUSH_ANI` 全硬件卸载**（`pon_wire_vid` / `pon_host_vid` 双域配对并支持无损原地 SQM QoS 重绑）；默认归一化 `4in6 / DS-Lite` 动态 IPv6 Flow Label 防 `16` 槽 `WANID` 耗尽；采用 `64B` 单缓存行 16 项半字节无分支 CRC-32 查表（`8x~16x` 提速 IPv6 流键与 `SDT14` DDR 溢出桶哈希）；落实 RCU 安全 `NETEVENT_NEIGH_UPDATE` 陈旧 `FAST_IKEY` 目的 MAC 精准淘汰、IPv6-PD `/64` 前缀级老化清理（保留 `fe80::/128`）、`SE-DDR` 先发布后挂 `IKEY` + 拆流 `2μs` 排空屏障，以及超 `8` 槽 `SPA_ONU_MAC` 的 WAN `macvlan` PPPoE 双栈对称软件回退。
4. **L3 `npu.ko`、`kmod-npu-tun`、BTTL SEC `Half-ZC` 与 0-CPU WOE 在线自愈**：
   - **TUN XDP 直通与路由微缓存**：`tun_xdp_xmit` 实现栈上零分配 8 路 L3/L4 流哈希记忆化同流归并、多队列对称分发与单次 `ptr_ring` 锁合并，配合 `zx279133-idm` Per-NAPI 无锁 `rt_genid_ipv6` 路由微缓存与 DSA VLAN 过滤网桥 `PVID` 隔离校验；
   - **BTTL SEC `64B` 安全 DMA 与批门铃回收**：所有写内存零拷贝入口强制 `64B` Cacheline 双端对齐（根除非一致性 ARM64 `DC CIVAC` 越界踩踏），新增原地加解密 `Half-ZC`（`ZX_BPOOL_DST_ONLY`，拷贝 `2 → 1` 且零 `kmalloc`）、单锁位图批量归还 PD0 弹跳槽与统计批聚合；
   - **O(1) 硬件表索引、低开销遥测与无线自愈**：`zx279133-host` 256 桶 `O(1)` MAC 哈希、`PLCR-4K` `O(1)` 共享限速桶哈希与 `7-bit cap_gen`（`128` 代）、仅按活跃端口单字读取 `SE-DDR` RED 队列深度（削减 `66.7%~85%` 间接寄存器轮询）、`ZX279201` `lan1`（SSCH Port 4）硬件整形与 `0x0703` 伴随帧硬件 `RXHASH` 保留、`wifi_wcid_valid` 位图加速与下行 WMM 优先级恢复，以及 `QCN9224`（`ath12k`）WOE 发送池故障 **SER 在线排空重武装自愈状态机**。
5. **`zte-core` 7 包域解耦、去品牌化驱动抽象与一站式自检**：保持 7 个独立原生 ELF/APK 软件包边界、通用 `zx279133-ge` 与 12 组声明式 PON SerDes HAL（`zx279133-pon-serdes.c`）、DebugFS 控制节点交互式 TTY 行缓冲分片幂等写入兼容，以及 `zwrt-ppu-selftest` 9 大加速域一键自检。
6. **FTTR / Mesh 通路预留、二层防环与发行版标识统一**：预留 FTTR `UNI56`（`zfp-mesh`）快转通路，隔离 802.11s `MESH_POINT` 与 WLTBL，豁免 4-addr WDS 回程客户端隔离，为 `zfp-l2b` 增加 STP `BR_STATE_FORWARDING` 防环守卫；默认系统标识、主机名与无线 SSID 统一为 `ZWRT 25.12-SNAPSHOT` 与 `ZWRT-2G` / `ZWRT-5G`。

---

## ZFP V4.0（ZWRT Fast-Path V4.0）硬件加速器介绍

`ZFP V4.0` 将 NPU PPU 指令 SRAM（`ZX279133` `12,288` 槽 / `ZX279132` `16,384` 槽）划分为原厂基线区（`Zone B: PC 0..5271`）、`< 8192` 黄金区与三大 `>= 8192` 开放扩展区，在不新增额外微码槽占用的前提下实现 **`ZX279133` / `ZX279132` 双 SoC 核心微码平权与动态模块 100% `IDLE` 擦除闭环**。所有加速模块统一以 `zfp-*` 命名，可在实机执行 `zwrt-ppu-selftest`（支持 `--toggle-test` 无损动态切换测试）核验加载状态：

- **Zone G（`PC 5272..8191`，2,920 槽）**：`< 8192` 13-bit 条件分支黄金核心区（已用 `5272..5747`；**`PC 5748..8191` 共 `2,444+` 槽黄金预留池严格冻结**，仅限 `<= 16` 槽 `13-bit CBR/BREG` 直接跳转极小桩申请）。
- **Zone E1（`PC 8192..10799`，2,608 槽）**：通用 `>= 8192` 扩展主池（已用 `8192..9063` 承载 RSS、ONU/PPPoE、OMCI 及 `ZX279132` 序言；**`PC 9064..10799` 共 `1,736` 槽开放申请**）。
- **Zone E2A（`PC 10800..11799`，1,000 槽）**：流控/无线/伴侣/隧道扩展池（已用 `10800..11315`；**`PC 11316..11799` 共 `484` 槽开放申请**）。
- **Zone E2B（`PC 11800..12207`，408 槽）**：代理/TUN/分片/加密扩展池（已用 `11800..11867`；**`PC 11868..12207` 共 `340` 槽开放申请**，`12208+` 为原厂静态尾表禁区）。

| ZFP 模块 | 所在区域 / PC 范围 | 核心功能说明 | 加载与硬件门控策略 |
| :--- | :--- | :--- | :--- |
| **`zfp-rss`** | Zone E1 (`8192..8907`) | 硬件接收流哈希分发（RX RSS），双核反对称队列隔离并协同 `zfp-tun` 分流队列 | `ZX279133` / `ZX279132` 全机型默认启用 |
| **`zfp-esp`** | Zone G (`5272..5303`) | IPsec ESP 硬件接收分流与 GRO 卸载（Sub1/Sub2 入口补设 `L3` 偏移基址并联动下游 `zfp-tnl-rss`），配合 BTTL SEC `64B` 安全零拷贝 / `Half-ZC` 硬件加解密 | `ZX279133` / `ZX279132` 全机型默认启用 |
| **`zfp-pppoe`** / **`zfp-onu`** | Zone G (`5304..5315`)<br>Zone E1 (`8908..8943`) | PPPoE 与直连 ONU 光口硬件封解包、OMCI VLAN 翻译卸载及 `8` 槽 `SPA_ONU_MAC` 准入协同 | 全机型 / 直连光猫按需启用 |
| **`zfp-omci`** | Zone E1 (`8944..8955`) | 原生光猫 OMCI 管理通道 IDM 硬件收发加速 | 仅 PON 机型启用；非 PON 机型 0 槽 IDLE |
| **`zfp-l2b`** / **`zfp-l2b-epon`** / **`zfp-l2b-wifi`** | Zone G (`5356..5639`)<br>Zone E2A (`11100..11123`) | 纯二层透明桥、LAN↔LAN、EPON 裸桥及有线↔无线二层单播硬件快转，带 STP 转发态守卫 | 按桥接模式动态加载；纯 L3 模式下自动擦除回 IDLE |
| **`zfp-tnl`** | Zone G (`5716..5723`)<br>Zone E2A (`11196..11199`) | 单通 / 双通 4in6、PPPoE+4in6（默认动态 Flow Label 归一化收敛 WANID）与 NAT66 的 ZCAM 硬件内联封装 | 全机型支持，默认启用 PPPoE+4in6 加速 |
| **`zfp-tnl-rss`** | Zone G (`5724..5747`)<br>Zone E2A (`11200..11315`) | 隧道封装流量（4in6 / 6in4 / GRE 等）按内层五元组对称哈希 RSS 分发 | `ZX279133` / `ZX279132` 全机型默认启用 |
| **`zfp-sqm`** | Zone E2A (`10800..10807`) | NPU Smart SQM v5 硬件队列调度、`2,028` 桶 `PLCR-4K` `O(1)` 共享限速桶、DPI 与活跃端口单字 RED/USCH 遥测 | 支持无损动态开关（关闭即摘钩透传且与 `4in6` 零冲突） |
| **`zfp-acl`** | Zone E2A (`10808..10823`) | 本地转发 ACL 与客户端级硬件限速控制（联动 `zx279133-host` `O(1)` MAC 哈希表） | 随 `zte-client-limits` / NPU 策略联动 |
| **`zfp-wifi`** / **`zfp-wmm`** | Zone E2A (`10824..10875`) | 无线硬件快转、`wifi_wcid_valid` 位图加速、Fake-IP 旁路、每 VAP 隔离/回环及 VLAN PCP / DSCP→WMM 优先级恢复 | 通用无线快转常驻；WMM 仅带硬件 WOE 机型启用 |
| **`zfp-woe-mtk`** / **`zfp-woe-qca`** | Zone G (`5640..5715`)<br>Zone E2A (`10896..11099`) | 0-CPU WOE 无线硬件卸载互斥覆盖区：MT7916（`mt76`）与 QCN9224（`ath12k`，含 TX 池故障 SER 在线排空重武装自愈）独立适配 | 按无线芯片互斥加载；无 Wi-Fi 机型 0 槽 IDLE |
| **`zfp-x2g5`** | Zone G (`5324..5355`)<br>Zone E2A (`11124..11179`) | `ZX279201` 伴随桥 10GBASE-R `UNI57` 2.5G 网口硬件卸载（保留硬件四元组 `RXHASH` 并支持 SSCH Port 4 硬件整形） | 仅配备 `ZX279201` 伴随桥机型启用 |
| **`zfp-mesh`** | Zone E2A (`11180..11195`) | FTTR `UNI56` 及 802.11s / 4-addr WDS Mesh 回程与漫游硬件快转预留 | 伴随桥 / FTTR & Mesh 场景按需启用 |
| **`zfp-usb`** | Zone E2A (`11136..11163`) | USB 网卡 / 外设 NPU 硬件回环快转（独立 vport 47 / SSCH Port 0） | 按设备树活跃 xHCI 节点动态门控加载 |
| **`zfp-tun`** | Zone E2B (`11800..11855`) | 多 TUN 零 `sk_buff` XDP 直通（8 路流哈希记忆化归并 + `ptr_ring` 锁合并 + Per-NAPI IPv6 路由微缓存）与双栈 Fake-IP Bit-Trie 硬件分流 | `ZX279133` / `ZX279132` 随 `kmod-npu-tun` 动态启用（停用即 100% 刷回 IDLE） |
| **`zfp-frag`** | Zone E2B (`11856..11867`) | L3 MTU 检查与分片硬件协同处理 | `ZX279133` / `ZX279132` 全机型默认启用 |

### ZFP 指令槽「登记 · 注册 · 销毁」全生命周期开发铁律

任何涉及 PPU 微码新增、扩容或热切换的开发与 PR，**每次必须完整执行以下三步生命周期闭环**（严禁跳过任一环节）：

1. **登记（前置申请与台账同步）**：动代码前先核对四分区空闲池并填写 `ZFP` 指令槽申请表（严禁无账硬编码 `PC` 或新增旧式 `D-23+` 编号；非 `13-bit CBR/BREG` 直跳块严禁占入 `< 8192` 黄金预留区 `5748..8191`），变更合入时同步更新本表与 [`docs/new-device-and-pr-guide.md`](docs/new-device-and-pr-guide.md)。
2. **注册（编译期静态断言与原子挂载）**：在 `zx279133.h` / `zx279133-np.c` 中统一使用 `ZFP_<MOD>_PC` / `ZFP_<MOD>_WORDS` 宏注册，强制 **4 指令基本块对齐（`PC % 4 == 0`）** 并补齐防重叠、防越界 `static_assert`；运行期在 `np_ind_lock` 与 `PPU_CORE_AGCLK` 时钟门控下按硬件/DT 能力按需装载，严格遵循 **“先写入高地址跳板体并 `BIT(12)` 读回校验 → 再经 `-ESTALE` 原厂基线指令比对后原子覆写低地址 Hook `PC`”**。
3. **销毁（逆序摘钩排空与 `100% IDLE` 回收）**：当机型无对应外设（如 `0-WOE`、无 USB 显式禁 `&usb2/&usb3`、非 PON 路由、无 `ZX279201`）或运行期功能停用 / 模块卸载 / 互斥热切换（如 `zfp-l2b`、`zfp-sqm`、`zfp-tun`、`mtk ⊕ qca` WOE）时，必须严格按逆序安全销毁：**先将 Hook `PC` 原子还原为原厂指令 → `usleep_range(10, 20)` 排空在途微线程 → 将所属全部槽位 100% 擦写刷回确定性 `IDLE`（`0x0018000000000040ULL`）**，杜绝悬空跳转与死槽泄漏，并通过全拓扑离线仿真及实机 `zwrt-ppu-selftest --all` 核验。

---

> [!IMPORTANT]
> **Wi-Fi 驱动架构与机型实测状态说明**
> - **ZTE ZXHN G7615AV5 已完成实机测试验收**：默认内置原生开源 `mac80211/mt76`（`kmod-mt7915e` + `kmod-mt7916-firmware` + `wpad-openssl` + 只读 `zte-wlan-caldata`）与 0-CPU WOE / `zfp-l2b-wifi` 二层硬件桥接卸载，实机 `LAN ↔ 5GHz HE160` 连续 `1000s` 压测不断流（平均 `913 Mbits/sec`）；`2.5G lan1`（`ZX279201A` `UNI57` + `RTL8226B`）与 Combo PON（XG-PON / GPON / 10G-EPON）均已实测通过（下行 FTTR mini-OLT 暂未适配，已屏蔽未支持端口）。
> - **其余带 Wi-Fi 硬件的 PON 机型仍处于【测试 / 实机验证中】阶段**（**ZTE ZXHN G7615**、**Skyworth SK-D849N CU**、**ZTE ZXHN F7615UV3b**、**ZTE ZXHN F7615MV3**、**ZTE ZXHN F7615MV30**、**ZTE ZXHN G7615V2**、**ZTE ZXHN G7715V5**；其中 `F7615MV30` 已实机跑通 `sysupgrade` 落盘冷启、MT7916 WOE、2.5G/1G、双 USB 与 `zwrt-ppu-selftest 9/9 PASS`，仅待带纤验证 O5 注册），欢迎有真机的开发者提交 Issue 反馈（建议附 `zwrt-ppu-selftest --all`、`lspci`、`dmesg | grep -E 'pcie|woe|wifi|mt79|ath12k'`、`/sys/kernel/debug/zx279133-wifi/status` 与校准提取日志）。
> - **ZTE ZXHN G7715V5 已完成持久化 NAND、PON 与 USB 实机验证**：`16 MiB kernel @0x1700000` + `217 MiB UBI @0x2700000`，断电冷启动稳定；XG-PON O5 / LOID 认证 / PPPoE 与双路 USB xHCI 存储枚举已验证；`QCN9224` Wi-Fi 7 仍待修复。
> - **MT7916 Wi-Fi 6 架构统一为原生 `mac80211/mt76`**：仓库已全线退役树外闭源 `mtwifi`（`kmod-zte-mt7916-mtwifi`、`zte-mtwifi-support`、`luci-app-zte-mtwifi`），统一采用上游 `kmod-mt7915e` + 32 MiB `woe-ddr` 0-CPU WOE / `zfp-l2b-wifi` 硬件快转 + 只读 `zte-wlan-caldata`（`11-mt7916-caldata` 按需提取 `"wlan"` 分区校准）+ 标准 LuCI 无线管理（`09-zte-mt76-mac` 自动清理跨版本残留的旧 `mtwifi` 配置并派生出厂 BSSID）。
>   - **默认内置原生 `mt76`**：`G7615AV5`、`F7615UV3b`、`F7615MV3`、`F7615MV30`、`G7615V2`、`G7615` 机型配置已默认装配 `kmod-mt7915e` + `kmod-mt7916-firmware` + `wpad-openssl` + `zte-wlan-caldata`，无需额外勾选（注：`G7615` 因 `ZX279132` 冷启动避让暂在 DTS 禁用 PCIe/WOE）。
>   - **按需启用（`SK-D849N CU`）**：底层已预留 PCIe RC、32 MiB `woe-ddr` 与 `"wlan"` 分区，可在 `.config` 追加 `CONFIG_PACKAGE_kmod-mt7915e=y`、`CONFIG_PACKAGE_kmod-mt7916-firmware=y`、`CONFIG_PACKAGE_wpad-openssl=y`、`CONFIG_PACKAGE_zte-wlan-caldata=y`（或在 `make menuconfig` 勾选）后执行 `make defconfig && make -j$(nproc)`。
> - **ZTE ZXHN G7615** 与 **ZTE ZXHN F7615MV3** 当前**暂仅产出 `initramfs.itb` 内存引导镜像**（`F7615MV3` 首阶段全闪存分区只读保护，待实机核验 `HYF2GQ4UTACAE` SPI-NAND 与 `133s` `bootm` 后再开放 `squashfs-sysupgrade.bin`）；**ZTE ZXHN G7715V5** 已产出 `squashfs-sysupgrade.bin`（`16 MiB kernel @0x1700000` + `217 MiB UBI @0x2700000`，全 UBI 布局、无原厂双系统后路；默认内置高通 `QCN9224` Wi-Fi 7 `kmod-ath12k` + `zfp-woe-qca` 与只读 `wlan` JFFS2 `caldata` 自动提取）。

---

## 核心特性

- **ZFP V4.0 三层全栈硬件转发架构**：标准 `nf_flow_table`（4 分片对称五元组保序队列 + `NF_FLOW_WANT_DEL` 零漏拆 + RCU 无锁终端绑定）→ `fnoffload.ko`（半字节无分支 CRC-32 + 邻居 MAC 变更精准淘汰 + `SE-DDR` 硬件发布屏障）→ `npu.ko` 三层架构，完整支持 IPv4/IPv6、`802.1ad+802.1Q` 双层 QinQ、`802.1p PCP` 优先级透传、PPPoE、NAT44/NAT66 及 DS-Lite / 4in6 / 6in4 / 6rd / IPIP / GREv0 / VXLAN / WireGuard / IPsec 硬件加速，并实现 `ZX279133` 与 `ZX279132` 双 SoC 微码能力平权。
- **NPU Smart SQM v5 与 L7 应用流控**：全机型启用 32 MiB `se-ddr`、内联 `struct nf_conn` 无锁零驱逐 SQM 标签、1000 槽 PPU 纯 SRAM 硬件 DPI、`2,028` 桶 `PLCR-4K` `O(1)` 共享桶硬件限速、活跃端口单字 RED 遥测、内置 `ZOAF v2` 应用特征库、按应用/终端时长与流量配额管控及独立内存隔离守护 `sqm-npu-autorate`（默认 `experimental_sqm=0` 保持线速透传，开启时与 `4in6` 硬件隧道零冲突共存）。
- **TUN 零 `sk_buff` XDP 直通与同流归并加速**：`kmod-npu-tun` 替代标准 `kmod-tun`，提供 64 帧批量 XDP 直灌、8 路流哈希记忆化同流归并、`ptr_ring` 单锁合并、Per-NAPI 无锁 IPv6 路由微缓存与硬件 L4 校验和卸载，支持 Mihomo / Sing-box / Prism / Tailscale / EasyTier / ZeroTier / OpenVPN。
- **BTTL SEC / TRNG `64B` 安全零拷贝与 `Half-ZC` 硬件加解密**：支持 AES-GCM / CBC / CTR / CCM、SM4 / SM3、SHA1–512 等 26 项算法，严格守护 ARM64 `64B` Cacheline DMA 边界安全，提供非对齐原地加解密 `Half-ZC` 单拷贝快径与 PD0 位图批量回收，配套 `/dev/crypto`、OpenSSL 硬件引擎、kTLS 与 IPsec ESP GRO 卸载。
- **原生光猫 PON、10Gbps OMCI VLAN 翻译卸载与纯二层桥加速**：支持 10G XG-PON / 10G-EPON（G7615AV5 确认支持 GPON），实现 10Gbps OMCI `VLAN Translation` / `Untagged → PUSH_ANI` 全硬件卸载、原生 PLOAM/OMCI（含华为 OLT 兼容、16 位 Hex SN、自定义 PON MAC）、独立 `zte-pon-calibrate` 多芯片 BOSA 光校准及 `zfp-l2b` / `zfp-l2b-epon` 纯二层光猫桥硬件加速。
- **原生 `mac80211/mt76` Wi-Fi 6 与 Wi-Fi 7 0-CPU WOE 自愈硬件卸载**：全线采用上游开源 `kmod-mt7915e` + `wpad-openssl` + 只读 `zte-wlan-caldata` + 原生 LuCI 无线管理，联动 32 MiB `woe-ddr`、`zfp-woe-mtk`、`zfp-l2b-wifi`、`wifi_wcid_valid` 位图与下行 WMM 优先级恢复；同时在 G7715V5 上实验性适配 `QCN9224` Wi-Fi 7（`kmod-ath12k` + `zfp-woe-qca` + TX 池故障 SER 在线自愈状态机）。

---

## 支持机型

> 📘 **各机型 TTL 刷机教程、分区红线与新机型适配规范**：请参阅 [`docs/README.md`](docs/README.md)

在 `make menuconfig` 中依次选择：`Target System (ZTE SoCs)` → `Subtarget (ZX279133 based boards)` → `Target Profile`。

| 机型名称 | Target Profile | SoC / 内存 | 网口与光口硬件 | 闪存与分区方案 | 生成固件产物 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **ZTE ZXSLC SR1010** | `zte_zxslc-sr1010` | ZX279133 (双核 A53)<br>512 MiB | 1× 2.5G WAN + 4× 2.5G LAN (`RTL8372N` DSA 经 10GBase-R) + USB | 128 MiB SPI-NAND，保留原厂双槽 (`firmware-slot1/2` 各 41 MiB) + `Plugin/.owrt` 共享叠加层，可与原厂系统互切 | `squashfs-sysupgrade.bin`（原厂包格式）<br>`initramfs.itb` |
| **ZTE ZXSLC SR1010 Max** | `zte_zxslc-sr1010-max` | ZX279133 (双核 A53)<br>512 MiB | 同 SR1010 | 合并大空间单槽：`16 MiB` 纯 FIT `kernel` + `106 MiB` 共享动态 UBI（`ubi0:rootfs` + `ubi0:rootfs_data`） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **STAR SG350H**<br>*(兼容 SG351 / SG350 v1.1)* | `star_sg350h` | ZX279133 (双核 A53)<br>512 MiB | 10G XG-PON/10G-EPON 光口（`UX3361`/`UX3360`/`GN28L95`/`GN28L97` + EEPROM 校准，10G-EPON 需匹配兼容波长/速率光头）+ 1× 2.5G (`GPY211C`) + 3× 1G + USB | 兼容并行 NAND 与 SPI-NAND；`32 MiB` `zxboot` `kernel1` 纯 FIT 槽 + `211 MiB` 共享动态 UBI | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **CMDC HX5-9saLite**<br>*(OEM F627 V6.0)* | `cmdc_hx5-9salite` | ZX279133 (双核 A53)<br>512 MiB | 10G XG-PON/10G-EPON 光口（`UX3361` 校准，10G-EPON 需匹配兼容波长/速率光头）+ 1× 2.5G (`RTL8226`/`RTL8221B` @ MDIO1 PHY5) + 3× 1G + 双 USB | 兼容并行 NAND 与 SPI-NAND（256 MiB）：`32 MiB` `zxboot` `kernel1` 纯 FIT 槽（按本机 SOFT VID 匹配 `conf@00180491` / `conf@00180191` 及回退节点）+ `211 MiB` 共享动态 UBI | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN F7005MV3** | `zte_f7005mv3` | ZX279133 (双核 A53)<br>512 MiB | 10G XG-PON/10G-EPON 光口（`GN28L96`/`GN28L97` 校准）+ 1× 2.5G (`RTL8221B`) + 3× 1G | 256 MiB SPI-NAND：`16 MiB` `kernel` + `233 MiB` 共享动态 UBI | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN F7005TV3**<br>*(中国电信无 Wi-Fi 光猫，vid=4)* | `zte_f7005tv3` | ZX279133 (双核 A53)<br>512 MiB | 10G-EPON/XG-PON 光口（`GN28L97` @ I2C1，自动读取 `bob_GN28L96_{epon,gpon}.bin` 校准）+ 1× 2.5G (`RTL8221B-VB-CG` @ MDIO0 PHY1) + 3× 1G | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `216 MiB` 共享动态 UBI（前 23 MiB 原厂分区与尾部 1 MiB BBT 只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN G7615**<br>*([测试 / 未实机验证]，兼容 CU / CT)* | `zte_g7615` | ZX279132 (四核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 10G XG-PON/10G-EPON 光口（自动读取 CU/CT `bob_GN28L95_{gpon,epon}.bin` 双制式校准）+ 1× 2.5G (`RTL8221B`) + 3× 1G + USB + MT7916 Wi-Fi 6（默认装配原生 `mt76`，DTS 因 `ZX279132` 冷启动避让暂禁 PCIe/WOE） | SPI-NAND：`8 MiB` `kernel` + 共享动态 UBI（64-bit FIT `conf@132SG`；分区待 webuboot 方案定型） | `initramfs.itb`（`sysupgrade.bin` 暂缓生成） |
| **ZTE ZXHN G7615AV5**<br>*(vid=104，FTTR 主网关，已实测)* | `zte_g7615av5` | ZX279133 (双核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 上行 Combo PON 光口（`GN28L95` BOSA @ I2C0，默认 10G XG-PON，支持 GPON / 10G-EPON）+ `ZX279201A` 伴随桥 10GBASE-R `UNI57` 硬件卸载 1× 2.5G (`RTL8226B` @ MDIO0 PHY1) + 3× 1G + 双 USB + 16-bit 面板移位 LED + 默认内置原生 `MT7916` Wi-Fi 6（`mac80211/mt76` + `zfp-woe-mtk` / `zfp-l2b-wifi` + 只读 `zte-wlan-caldata` + 原生 LuCI 管理；下行 FTTR mini-OLT 暂未适配） | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `217 MiB` 共享动态 UBI（前 23 MiB 原厂分区只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **Skyworth SK-D849N CU**<br>*([测试 / 未实机验证]，中国联通 ONU，vid=2/TDY09)* | `skyworth_sk-d849n-cu` | ZX279133 (双核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 10G XG-PON/10G-EPON 光口（`GN28L95`/`UX3361` BOSA，自动读取 `wlan` / `parameter tags` 校准）+ 1× 2.5G (`RTL8221B-VB-CG` @ MDIO1 PHY5) + 3× 1G + 双 USB + MT7916 Wi-Fi 6（可选原生 `mt76` + `zte-wlan-caldata`） | 256 MiB SPI-NAND，保留原厂分区序与偏移：`22 MiB` `kernel` + `224 MiB` 共享动态 UBI（`u-boot`/`parameter tags`/`others`/`wlan` 只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **Skyworth SK-D840N**<br>*(中国移动无 Wi-Fi ONU，vid=5/TDY0A)* | `skyworth_sk-d840n` | ZX279133 (双核 A53)<br>512 MiB | 10G XG-PON/GPON/10G-EPON 自适应光口（`UX3361` 等多 BOSA 自适应，自动读取 `wlan` / `usercfg` / `parameter tags` 校准）+ 1× 2.5G (`RTL8226`/`RTL8221B` @ MDIO1 PHY5) + 3× 1G + 双 USB | 256 MiB SPI-NAND（`GD5F2GM7UExxG` / `Unim` / `Winbond` 等多批次）：`32 MiB` `zxboot` `kernel1` 纯 FIT 槽（`conf@133`）+ `196 MiB` 拼接共享动态 UBI（`boot`/`others`/`parameter tags`/`usercfg`/`middleware`/`wlan` 只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN F7615UV3b**<br>*([测试 / 实机验证中]，中国联通 FTTR 主网关，vid=63)* | `zte_f7615uv3b` | ZX279133 (双核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 10G XG-PON/GPON/10G-EPON 自适应光口（`GN28L97` 等多 BOSA 自适应，I2C1 自动读取 `parameter tags` / `usercfg` 校准）+ 1× 2.5G (`RTL8221B`/`RTL8226B`/`ZX279051` @ MDIO0 PHY1 自动探测) + 3× 1G + 前面板 LAN1–4 LED + 双 USB + 默认内置原生 `MT7916` Wi-Fi 6（`mac80211/mt76` + `zfp-woe-mtk` + 只读 `zte-wlan-caldata`；下行 FTTR mini-OLT 暂未适配） | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `216 MiB` 共享动态 UBI（前 23 MiB 原厂校准分区与尾部 1 MiB BBT 只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN F7615MV3**<br>*([测试机型 / 未实机验证]，中国移动 Wi-Fi 6 光猫，vid=29)* | `zte_f7615mv3` | ZX279133 (双核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 10G XG-PON/GPON/10G-EPON 自适应光口（`GN28L96`/`GN28L97` 等多 BOSA 自适应，I2C1 自动读取 `parameter tags` / `usercfg` 校准）+ 1× 2.5G (`RTL8226B`/`RTL8221B`/`ZX279051` @ MDIO0 PHY1 自动探测) + 3× 1G + 候选 LAN1–4 LED + 双 USB + 默认内置原生 `MT7916` Wi-Fi 6（`mac80211/mt76` + `zfp-woe-mtk` + 只读 `zte-wlan-caldata`） | 256 MiB SPI-NAND：规划前 23 MiB 原厂分区（含 `middle`）与尾部 1 MiB BBT 只读保留 + `16 MiB` `kernel`（`@ 0x1700000`）+ `216 MiB` `ubi`（首阶段全分区只读保护） | `initramfs.itb`（首阶段仅内存引导） |
| **ZTE ZXHN F7615MV30**<br>*(中国移动 Wi-Fi 6 光猫，vid=83，已实机验刷机/Wi-Fi/USB；O5 待带纤实测)* | `zte_f7615mv30` | ZX279133 (双核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 10G XG-PON/GPON/10G-EPON 自适应光口（`GN28L97` 多 BOSA 自适应，I2C1 自动读取 `parameter tags` / `usercfg` 校准）+ 1× 2.5G (`RTL8221B-VB-CG` @ MDIO0 PHY1) + 3× 1G + Reset/WPS 按键与前面板 LED + 双 USB（USB3 5Gbps / USB2 480Mbps 实测）+ 默认内置原生 `MT7916` Wi-Fi 6（`mac80211/mt76` + `zfp-woe-mtk` + 只读 `zte-wlan-caldata`） | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `217 MiB` 共享动态 UBI（前 23 MiB 含 `middle` 原厂分区只读保留；已实机验 `sysupgrade` 与冷启） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN G7615V2**<br>*([测试 / 未实机验证]，中国联通 FTTR 主网关，vid=77)* | `zte_g7615v2` | ZX279133 (双核 A53)<br>512 MiB（含 32 MiB WOE 预留） | 10G XG-PON/GPON/10G-EPON 自适应光口（`GN28L97` 等多 BOSA 自适应，I2C0 自动读取 `parameter tags` / `usercfg` 校准）+ 1× 2.5G (`RTL8226B`/`RTL8221B` @ MDIO0 PHY1) + 3× 1G + 双 USB + 默认内置原生 `MT7916` Wi-Fi 6（`mac80211/mt76` + `zfp-woe-mtk` + 只读 `zte-wlan-caldata`；下行 FTTR mini-OLT 暂未适配） | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `216 MiB` 共享动态 UBI（前 23 MiB 原厂校准分区与尾部 1 MiB BBT 只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN F7015UV3b**<br>*([测试 / 未实机验证]，中国联通无 Wi-Fi 光猫，vid=80)* | `zte_f7015uv3b` | ZX279133 (双核 A53)<br>512 MiB | 10G XG-PON/GPON/10G-EPON 自适应光口（`GN28L97` 等多 BOSA 自适应，I2C1 自动读取 `parameter tags` / `usercfg` 校准）+ 1× 2.5G (`RTL8221B`/`RTL8226B` @ MDIO0 PHY1) + 3× 1G + 双 USB | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `216 MiB` 共享动态 UBI（前 23 MiB 原厂校准分区与尾部 1 MiB BBT 只读保留） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |
| **ZTE ZXHN G7715V5**<br>*([持久化已实机验证]，中国移动 FTTR Wi-Fi 7 主网关)* | `zte_g7715v5` | ZX279133 (双核 A53)<br>512 MiB（含 96 MiB CMA + 32 MiB WOE 预留） | 10G XG-PON/GPON/10G-EPON 自适应光口（`GN28L97` BOSA @ I2C0）+ `ZX279201` 伴随桥（10GBASE-R 承载 1× 2.5G `RTL8221B` `lan1` 及可选 FTTR `mini-olt`）+ 3× 1G + 双 USB（xHCI `&usb2`/`&usb3`）+ `QCN9224` Wi-Fi 7（默认 `kmod-ath12k` + `zfp-woe-qca`） | 256 MiB SPI-NAND：`16 MiB` `kernel`（`@ 0x1700000`）+ `217 MiB` 共享动态 UBI（`@ 0x2700000`；前 23 MiB 原厂分区只读，原厂双系统槽已并入 UBI） | `squashfs-sysupgrade.bin`<br>`initramfs.itb` |

---

## 插件与软件包支持情况

### 1. 默认随机型自动选装

通过标准 `target.mk`、`DEVICE_PACKAGES` 与 `target/linux/zte/image/Config.in` 自动按板型装配，无需手动维护包列表：

| 类别 | 软件包 / 插件 | 适用机型 | 说明 |
| :--- | :--- | :--- | :--- |
| **NPU 核心驱动** | `kmod-zte-npu`、`kmod-zte-fnoffload`、`kmod-npu-tun` | 全部机型 | NPU 硬件转发、flowtable 卸载与 XDP 加速 TUN 驱动（替代 `kmod-tun`） |
| **板级网络驱动** | `kmod-zte-rtl8372n` | SR1010 / SR1010 Max | RTL8372N DSA 交换机与 10G Conduit 驱动 |
| **板级光口驱动** | `kmod-zte-direct-ge`、`kmod-zte-npu-pon` | SG350H / HX5-9saLite / F7005MV3 / F7005TV3 / G7615 / G7615AV5 / SK-D849N CU / SK-D840N / F7615UV3b / F7615MV3 / F7615MV30 / G7615V2 / F7015UV3b / G7715V5 | 直连千兆口（`zx279133-ge.ko`）与原生 PON 光口驱动 |
| **核心控制与加密** | `zte-core`、`zte-client-limits`、`zte-wan-ports`、`zx-sec-ctl`、`libopenssl-devcrypto`、`kmod-tls` | 全部机型 | 解耦后的域独立控制工具（`/dev/zx279133-ctl` 二进制 `ioctl`）、`zwrt-ppu-selftest` ZFP 自检、BTTL SEC/kTLS 硬件加速 |
| **NPU SQM / DPI** | `npu-qos`、`sqm-npu-policy`、`luci-app-zte-sqm` | 全部机型 | NPU Smart SQM v5、ZOAF v2 应用识别/限速/配额、客户端行为统计与 `sqm-npu-autorate` |
| **原生 PON 管理** | `zte-pon-tools`、`luci-app-zte-pon` | SG350H / HX5-9saLite / F7005MV3 / F7005TV3 / G7615 / G7615AV5 / SK-D849N CU / SK-D840N / F7615UV3b / F7615MV3 / F7615MV30 / G7615V2 / F7015UV3b / G7715V5 | PON O1–O5 状态、光功率 DDM、独立 `zte-pon-calibrate` BOSA 校准、OMCI、SN/MAC 修改与脱敏诊断导出 |
| **原生 Wi-Fi 驱动** | `kmod-mt7915e`、`kmod-mt7916-firmware`、`wpad-openssl`、`zte-wlan-caldata`（MT7916）；`kmod-ath12k`、`ath12k-firmware-qcn9274`、`wpad-openssl`（QCN9224） | G7615AV5 / F7615UV3b / F7615MV3 / F7615MV30 / G7615V2 / G7615；G7715V5 | 上游开源 `mac80211/mt76`（`zfp-woe-mtk` + `zfp-l2b-wifi`）与 `ath12k` Wi-Fi 7 驱动、只读 `"wlan"` 校准提取及原生 LuCI 无线管理 |
| **双槽切换管理** | `zte-fwslot`、`zte-sr1010-shared-overlay`、`luci-app-zte-fwslot` | SR1010（双槽） | SR1010 原厂/ZWRT 双槽切换与 `Plugin/.owrt` 共享叠加层（`SR1010 Max` 仅保留 `zte-fwslot`） |
| **基础 LuCI 与系统** | `luci-base`、`luci-mod-admin-full`、`luci-app-firewall`、`luci-theme-design`、`luci-theme-bootstrap`、`luci-app-cpufreq`、`autocore`、`firewall4` | 全部机型 | 完整 LuCI Web 管理（默认 Design 主题与中文界面）、防火墙、CPU 调频与硬件流表状态 |

### 2. 仓库内置可选插件（`make menuconfig` 按需勾选）

| 插件 / 软件包 | 目录位置 | 功能说明 |
| :--- | :--- | :--- |
| **`luci-app-zte-iptv`**<br>*(含 `zte-iptv-omcproxy`、`zte-iptv-msd`)* | `package/zte/` | ZTE 专用 IPTV 管理：支持纯二层桥接（联动 `zfp-l2b` 硬件加速）、纯 `fw4` IGMPv2/v3 & MLDv2 组播代理、以及组播/FCC/RTSP 转 HTTP 单播（MSD Hub） |
| **`luci-app-prism`** | `package/fxfall/luci-app-prism` | 轻量级透明代理路由与 NPU TUN 直通控制器，支持大陆 CIDR 分流（保活硬件流表）、预留内存 Fake-IP 持久化及 NPU/SEC 状态监控 |
| **`luci-app-flowproxy`** | `package/fxfall/luci-app-flowproxy` | FlowProxy 流量分流管理界面 |
| **`dae`** | `package/network/services/dae` | eBPF 高性能透明代理服务（v2.1.1） |
| **`mcfast`** | `package/network/services/mcfast` | 基于 eBPF 的组播入口快速转发服务 |
| **`luci-app-fwupdate`** / `fwupdate` | `package/utils/` | GitHub Releases 固件版本检测与在线升级插件 |
| **`luci-app-lxc`** | `package/utils/luci-app-lxc` | LXC 容器 Web 管理界面 |
| **`luci-theme-aerowrt`** | `package/utils/luci-theme-aerowrt` | AeroWRT 主题 |

---

## 编译指南（标准 ImmortalWrt 流程）

### 1. 环境准备（Debian / Ubuntu Linux）

```bash
sudo apt update -y
sudo apt install -y ack antlr3 asciidoc autoconf automake autopoint binutils bison build-essential \
  bzip2 ccache clang cmake cpio curl device-tree-compiler ecj fastjar flex gawk gettext gcc-multilib \
  g++-multilib git gnutls-dev gperf haveged help2man intltool lib32gcc-s1 libc6-dev-i386 libelf-dev \
  libglib2.0-dev libgmp3-dev libltdl-dev libmpc-dev libmpfr-dev libncurses-dev libpython3-dev \
  libreadline-dev libssl-dev libtool libyaml-dev libz-dev lld llvm lrzsz mkisofs msmtp nano \
  ninja-build p7zip p7zip-full patch pkgconf python3 python3-pip python3-ply python3-docutils \
  python3-pyelftools qemu-utils re2c rsync scons squashfs-tools subversion swig texinfo uglifyjs \
  upx-ucl unzip vim wget xmlto xxd zlib1g-dev zstd
```

> ARM64 Linux 主机（如 Debian Trixie arm64）可省略 `gcc-multilib`、`g++-multilib`、`lib32gcc-s1`、`libc6-dev-i386`。

### 2. 拉取与安装 Feeds

```bash
./scripts/feeds update -a
./scripts/feeds install -a
```

### 3. 配置目标机型并编译

方式一：交互式 `menuconfig`（推荐）

```bash
make menuconfig
# Target System -> ZTE SoCs
# Subtarget     -> ZX279133 based boards
# Target Profile -> 选择 SR1010 / SR1010 Max / SG350H / HX5-9saLite / F7005MV3 / F7005TV3 / G7615 / G7615AV5 / SK-D849N CU / SK-D840N / F7615UV3b / F7615MV3 / F7615MV30 / G7615V2 / F7015UV3b / G7715V5
# （可选）Target Images -> ramdisk 以同时生成 initramfs.itb

make download -j$(nproc)
make -j$(nproc)
```

方式二：命令行快速生成单板 `.config`

```bash
cat > .config <<'EOF'
CONFIG_TARGET_zte=y
CONFIG_TARGET_zte_zx279133=y
CONFIG_TARGET_zte_zx279133_DEVICE_star_sg350h=y
EOF
# 可替换为: zte_zxslc-sr1010 | zte_zxslc-sr1010-max | star_sg350h | cmdc_hx5-9salite | zte_f7005mv3 | zte_f7005tv3 | zte_g7615 | zte_g7615av5 | skyworth_sk-d849n-cu | skyworth_sk-d840n | zte_f7615uv3b | zte_f7615mv3 | zte_f7615mv30 | zte_g7615v2 | zte_f7015uv3b | zte_g7715v5

make defconfig
make -j$(nproc)
```

编译完成后，固件镜像位于 `bin/targets/zte/zx279133/`。

---

## 测试接口、故障诊断与 Issue 提交规范

ZWRT v4.0（`ZFP V4.0`）随固件内置了一整套一站式自检与分域原生测试工具，**提交任何 Issue 前请务必先在设备 SSH 终端运行下述测试接口并粘贴输出**（仅凭截图或“上不了网 / 跑不满速 / 掉线”一句话描述无法定位硬件加速层根因）。

### 1. 核心必跑一键自检接口：`zwrt-ppu-selftest`（ZFP V4.0 内置）

所有固件默认在 `/usr/sbin/zwrt-ppu-selftest` 内置四分区 `ZFP V4.0` 全自动硬件自检命令，会自动识别当前设备画像（`ZX279133/ZX279132`、`DSA / 直连 ONU / ZX279201 伴随桥`、`0-WOE / mt76 / ath12k`、`PON`、`USB`、`BTTL SEC`）并逐域输出 `PASS / FAIL / SKIP` 矩阵：

```bash
# 默认全量自检（推荐提 Issue 时首先执行：覆盖全部 9 大加速域 + 网关流量探测 + zfp-sqm 无损热切换测试）
zwrt-ppu-selftest --all

# 导出单行结构化 JSON 汇总报告（提 Issue 必贴！与 --all 组合可拿到全量探测结果）
zwrt-ppu-selftest --all --json

# 其他可选参数：
zwrt-ppu-selftest --quick         # 纯只读毫秒级快速巡检（不发探测包、不触发动态热切换，适合业务高峰期采样）
zwrt-ppu-selftest --json          # 单独执行时等同 --quick（只读，不触发探测/热切换），仅改变输出格式
zwrt-ppu-selftest --live-traffic  # 单独执行 ZCAM 硬件流表命中与 BMU 缓冲池（bppe_cnt + bppi_cnt）零泄漏审计
zwrt-ppu-selftest --toggle-test   # 单独执行 NPU-SQM (zfp-sqm) 运行期动态挂载/卸载与无损恢复测试
```

`zwrt-ppu-selftest` 覆盖的 9 大测试域说明：
1. **`1.zfp-rss-esp-tnlrss`**：`npu.ko` 微码版本、Zone E1 `zfp-rss`、Zone G `zfp-esp`、隧道内层对称散列 `zfp-tnl-rss`、Zone E2 `zfp-frag`（`ZX279132` 同步校验 `PC 8972..9063` 冷启动 SPR 清零序言与双 SoC 平权模块装载状态）；
2. **`2.zfp-wifi-woe-overlay`**：`zx279133_wifi` 状态核验——`zfp-wifi` 无线快转槽位为全机型常驻；`0-WOE` 机型要求导出字段 `d16/d17/d21` 为 0 且 `woe_present=0`，`mt76` / `ath12k` 机型校验各自 WOE 覆盖区；
3. **`3.zfp-pppoe-tnl-acl`**：WAN 双栈 PPPoE/IPoE、`zfp-tnl` 单/双趟 `4in6` & `PPPoE+4in6`（`tun_4in6_pppoe`）及 `zfp-acl` 源 MAC 限速门控（读取 `zx279133-wanid` 记录并统计 `pppoe`/`4in6` 条数）；
4. **`4.fnoffload-ZCAM-BMU`**：`fnoffload.ko` ZCAM 硬件流表、IPv6 地址/前缀变更与邻居 MAC 更新流表驱逐，以及 `zx279133-tm` BMU 页池（`bppe_cnt + bppi_cnt`，漂移 `<= 128`）零泄漏审计；
5. **`5.zfp-omci-PON-SerDes`**：PON SerDes 声明式 HAL、Zone E1 `PC 8944` `zfp-omci` IDM 队列零阻塞及光模块健康检查（读取 `zx279133_pon/status` 的 `mode/init_stage/onu_state/pll_locked/rx_los` 等）；
6. **`6.zfp-l2b-x2g5-mesh`**：去型号化 `zx279133-ge`、`zfp-l2b` / `zfp-l2b-epon` / `zfp-l2b-wifi` 二层桥接状态（读取 `zx279133-l2br` 的 `ppu_armed` 等）与 `ZX279201` `zfp-x2g5` / `zfp-mesh` 通路；
7. **`7.zfp-sqm-split-ELFs`**：`zfp-sqm`（`PC 10800`）无损热重载、USCH 硬件队列遥测与 7 包解耦套件核心 ELF（`sqm-npu-ctl`/`sqm-npu-autorate`/`npu-qos`/`zte-client-limits`/`zte-wan-ports`/`zte-core`）完整性核验；
8. **`8.zfp-tun-Prism`**：Zone E2 `PC 11800` `zfp-tun` 双栈 Fake-IP 位树钩子与 Prism / Mihomo / Sing-box XDP 直通协同状态；
9. **`9.zfp-usb-BTTL-SEC`**：DT `xHCI` 门控 `zfp-usb`（`PC 11136..11163`）与 `/dev/zx279133-sec`、`/proc/crypto` 硬件加解密引擎健康检查。

### 2. 分模块专项测试接口速查表（按故障类别选跑）

| 故障类别 | 专用 CLI 测试命令（7 包解耦独立工具） | 内核 DebugFS / 状态节点 |
| :--- | :--- | :--- |
| **PON 光口注册 / O5 状态 / 光衰校准** | `zte-ponctl status`、`zte-ponctl status --json`<br>`zte-ponctl ddm`（光功率/温度/偏置电流）<br>`zte-ponctl datapath`、`zte-ponctl omci-dump`<br>`zte-pon-calibrate`（独立 BOSA 校准器）<br>**`zte-onu-diag snapshot`**（打印现场文本快照，公开前需自行脱敏） | `/sys/kernel/debug/zx279133_pon/status`、`/sys/kernel/debug/zx279133_pon/hw_regs`<br>`/tmp/run/zte-pon-calib.state` |
| **纯二层光猫桥 / IPTV 桥 / 2.5G 伴随口** | `zte-ponctl l2br --json`<br>`zte-onu-bridge-test`<br>`zte-miniolt-ctl`（`ZX279201` 伴随桥状态） | `/sys/kernel/debug/zx279133-l2br`（单文件，含 `ppu_armed` 等）<br>`/sys/bus/spi/drivers/zx279201/*` |
| **WAN/LAN 端口映射 / 硬件流表 / 4in6 隧道** | `/usr/libexec/zx279133-wan-ports` | `/sys/kernel/debug/zx279133-wanid`（单文件，每行一个 WANID）<br>`/sys/kernel/debug/zx279133-flows*`<br>`/sys/kernel/debug/zx279133-tm`（单文件，含 `bppe_cnt/bppi_cnt`）<br>`/sys/module/fnoffload/parameters/tun_4in6_pppoe`<br>`cat /proc/net/nf_flowtable_summary`、`cat /proc/net/nf_flowtable_clients` |
| **Wi-Fi 6 (`mt76`) / Wi-Fi 7 (`ath12k`) 硬件卸载** | `iw dev`、`lspci` | `/sys/kernel/debug/zx279133_wifi`（单文件，含 `d15/d16/d17/d21/woe_present`）<br>`/sys/kernel/debug/zx279133-woe`（MT7916 机型）<br>`/sys/kernel/debug/zx279133-qca-woe`（QCN9224 机型） |
| **NPU Smart SQM v5 / USCH 整形 / 单机限速** | `sqm-npu-ctl status`<br>`npu-qos status`<br>`zte-client-limits list` | `sqm-npu-ctl status` JSON（队列/计数器/`policy_gen`）；`zx279133-tm` 中的排队/BMU 计数 |
| **TUN 透明代理直通（Prism / Mihomo / Sing-box）** | `zwrt-ppu-selftest --quick`、`zx-sec-ctl` | `/sys/module/tun`（`kmod-npu-tun` 加载状态） |
| **USB WAN 硬件卸载 & BTTL SEC 硬件加密** | `zx-sec-ctl`（如已安装） | `/sys/kernel/debug/zx279133_usb`（USB 机型单文件）<br>`grep zx279133 /proc/crypto` |
| **SR1010 双分区槽位查询与切换** | `zte-fwslot status` | `/proc/mtd` |

### 3. 提交 Issue 必填信息与一键采集命令

提交 Issue 时请明确说明 **机型名称、固件版本、网络拓扑（如 XG-PON/10G-EPON 路由拨号或桥接、是否开启 SQM / Prism / Wi-Fi）与稳定复现步骤**，并在故障发生时复制执行以下一键采集命令将输出贴入代码块：

```bash
echo "=== 1. Release & Board ==="
cat /etc/os-release
echo "model=$(cat /tmp/sysinfo/model 2>/dev/null) board=$(cat /tmp/sysinfo/board_name 2>/dev/null)"
uname -a

echo "=== 2. ZFP 4-Zone Self-Test ==="
zwrt-ppu-selftest --all
zwrt-ppu-selftest --all --json

echo "=== 3. Kernel Alerts ==="
dmesg | grep -Ei 'zx27913|npu|ppu|pon|woe|fnoffload|warn|bug|oops|panic' | tail -n 80
```

> [!CAUTION]
> **隐私脱敏提醒**：公开发帖前请务必检查并打码您的 **光猫 SN、LOID / Password、PPPoE 宽带账号密码、公网 IPv4/IPv6 地址及设备真实 MAC 后三段**。`zte-onu-diag snapshot` 只打印现场文本快照（**不自动脱敏、不生成压缩包**），请先自行脱敏再粘贴；切勿在公开 Issue 中直接上传未脱敏的 `parameter tags` 或整机编程器固件备份。

---

## 新机型适配与 Pull Request 提交规范

欢迎社区开发者提交新机型适配、驱动修复与功能增强 PR！**在动手编写代码或发起 PR 前，请务必先完整阅读仓库内置标准规范文档：**

👉 **[`docs/new-device-and-pr-guide.md` — ZWRT（v4.0 / ZFP V4.0）新机型适配与 Pull Request 提交标准规范](docs/new-device-and-pr-guide.md)**

提交 PR 的核心要求摘要：
1. **对准 `next` 主线分支并采用通配准入与通用解耦范式**：构建系统已支持自动通配加载，新增社区机型允许直接增加纯源码设备树 `target/linux/zte/files/arch/arm64/boot/dts/zte/<soc>-<vendor>-<model>.dts` 与独立镜像文件 `target/linux/zte/image/boards/community/<vendor>_<model>.mk`；若同时需补充新外设支持或通用功能（如新 BOSA 校准、PHY / SerDes 参数、通用驱动或工具特性等），允许按通用抽象原则一并新增或扩展公共模块并建议分拆为独立 commit（**严禁把 `.dts` 写入内核补丁，严禁在 `02_network` / `01_leds` / C 驱动中硬编码单板特判，严禁继续使用已废弃的 `sg351-ge` 共用命名**）。
2. **严守原厂只读分区与首版安全引导红线**：必须基于真机 `cat /proc/mtd` 逐一核对并保护全部原厂引导与光/无线校准只读分区；尚未在真机完成闪存持久化与回退验证的机型，首版 PR 必须设置 `IMAGES :=` 仅生成 `initramfs.itb` 内存引导包。
3. **补丁 `100% 0-offset` 归口折叠、7 包解耦边界与 `ZFP` 指令槽「登记 · 注册 · 销毁」门禁**：修改 `patches-7.3/` 必须保证 `make target/linux/{clean,prepare} QUILT=` 零 offset / 零 fuzz，且既有驱动修复须归口折叠回宿主补丁（严禁无序堆叠 `7xx-fix-*` 碎片补丁）；用户态修改严守 7 个独立包职责分离；PPU 微码改动必须严格执行四分区 `ZFP` 指令槽 **前置登记、编译期断言与 `-ESTALE` 原子注册、失活逆序摘钩排空并刷回 `IDLE` 销毁** 闭环（非 13-bit `CBR` 直接目标严禁占用 `< 8192` 黄金槽）。
4. **随 PR 附上编译验证与实机 `zwrt-ppu-selftest` 报告**：按 [`docs/new-device-and-pr-guide.md`](docs/new-device-and-pr-guide.md) 第六节模板勾选核对清单并粘贴实机 `zwrt-ppu-selftest --all` / `--all --json` 输出。

---

## 致谢与许可

- 基于 [OpenWrt](https://openwrt.org/) 与 [ImmortalWrt](https://github.com/immortalwrt/immortalwrt) 构建。
- 遵循 GPL-2.0-only 及各软件包对应开源许可证。
