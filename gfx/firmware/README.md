# WiFi / CONSYS WMT 固件

本目录存放 MT6853 CONSYS（WMT MCU/RAM + `gen4m` Wi-Fi）驱动所需的固件与配置文件，由 `sdboot/mkalpine.sh` 自动装入镜像的 `/lib/firmware/`。

## 提取方式（不入库）

固件均为 MTK 厂商二进制/配置，**不入库**（见 `.gitignore`）。可从设备 Android 分区或本地 `backup/logical/vendor.img` 提取：

```bash
VIMG=/home/bluesword/Projects/Realme_V5/backup/logical/vendor.img
for f in \
  WMT_SOC.cfg \
  soc2_0_patch_mcu_3c_1_hdr.bin soc2_0_patch_mcu_3d_1_hdr.bin \
  soc2_0_ram_mcu_3c_1_hdr.bin   soc2_0_ram_mcu_3d_1_hdr.bin \
  soc2_0_ram_bt_3c_1_hdr.bin    soc2_0_ram_bt_3d_1_hdr.bin \
  soc2_0_ram_wifi_3c_1_hdr.bin  soc2_0_ram_wifi_3d_1_hdr.bin \
  WIFI_RAM_CODE_soc2_0_3c_1.bin WIFI_RAM_CODE_soc2_0_3d_1.bin \
  wifi_active_channel.cfg       wifi_passive_channel.cfg; do
  dump.erofs --cat --path="/firmware/$f" "$VIMG" > "gfx/firmware/$f"
done
```

## 固件分工与 A-die 自动选择

MT6853 存在两种 CONSYS A-die：
- **`0x6631`（realme V5 RMX2111 实测为 `0x6631`）** → flavor `c` / 模式 `3c_1`
- **`0x6635`** → flavor `d` / 模式 `3d_1`

1. **WMT 阶段**（由 `/sbin/wmt-init` 服务 `/dev/stpwmt`）：
   - `WMT_SOC.cfg`：WMT 天线/共存/时钟配置
   - `soc2_0_patch_mcu_3{c,d}_1_hdr.bin`：CONSYS MCU ROM patch（响应 `srh_patch`）
   - `soc2_0_ram_{mcu,bt,wifi}_3{c,d}_1_hdr.bin`：CONSYS EMI RAM patch（响应 `srh_rom_patch`）
2. **Wi-Fi `gen4m` 阶段**（写入 `1` 到 `/dev/wmtWifi` 后由 `wlanProbe()` 加载）：
   - 内核 `plat/mt6853/plat_priv.c` 会根据 `adie_chip_id` 自动填充 flavor（`0x6631 -> 'c'`，`0x6635 -> 'd'`），直接命中 `WIFI_RAM_CODE_soc2_0_3c_1.bin`（或 `_3d_1.bin`）。
   - `wifi_active_channel.cfg` / `wifi_passive_channel.cfg`：区域信道扫描配置。

## 校验

```bash
md5sum WIFI_RAM_CODE_soc2_0_3*.bin
# 631f4e22835c93c4c9ce20aa3afc4e04  WIFI_RAM_CODE_soc2_0_3c_1.bin
# a94001e5490d592f5445368b827c719c  WIFI_RAM_CODE_soc2_0_3d_1.bin
```
