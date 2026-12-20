# MT6853 GNSS（GPS / 北斗 / GLONASS / Galileo）用户态方案

零内核补丁，复用与 [vcodec/](../vcodec/README.md) 相同的极简隔离 Bionic 运行时思路：

- **驱动节点**：内核已就绪 `/dev/stpgps` + `/dev/gps_emi`（由 `wmt-init` 初始化的 CONSYS A-die `0x6631` 支撑）。
- **隔离运行时（`/opt/rmx-gnss`）**：由 [extract-gnss.py](extract-gnss.py) 从本地离线 Android 13 镜像（`vendor.img` + `system.img`）提取 64 位 `linker64`、`mnld`、`MNL_Config.xml` 及 31 个动态库（约 7.15 MiB 压缩包，**不入库任何闭源二进制**）。
- **属性垫片**：[mnld_props_shim/rmx_mnld_props.c](mnld_props_shim/rmx_mnld_props.c) 提供零 sysroot 64 位 `librmx_mnld_props.so`，向 `mnld` 返回 `vendor.connsys.driver.ready=yes`、`vendor.service.nvram_init=Ready`、`persist.vendor.connsys.chipid=0x6853`、`vendor.connsys.adie.chipid=0x6631`。
- **标准 Linux NMEA 桥接**：[rmx-gnss](../sdboot/debian_src/usr/local/bin/rmx-gnss) 通过抽象 UNIX DGRAM 套接字（`\0mtk_hal2mnl` ↔ `\0mtk_mnl2hal`）控制 `mnld` 启停，并将通过校验和验证的标准 NMEA 0183 语句（`$GNGGA`/`$GNGSA`/`$GNRMC`/`$GNVTG`/`$GPGSV`/`$BDGSV`）输出到 `/dev/rmx-gnss`（可直接喂给 `gpsd` / `geoclue`），停止时发送 `HAL2MNL_GPS_STOP` 彻底下电 GPS 射频/DSP（待机零功耗）。

## 构建与部署

```bash
# 1. 编译 64 位属性 shim
sh gnss/mnld_props_shim/build.sh

# 2. 从本地离线备份提取隔离运行时
python3 gnss/extract-gnss.py \
    --logical-dir ../backup/logical \
    --props-so gnss/mnld_props_shim/librmx_mnld_props.so \
    --out /tmp/rmx-gnss.tar.gz

# 3. 推送并解压至手机 /opt/rmx-gnss
scp /tmp/rmx-gnss.tar.gz root@192.168.42.2:/tmp/
ssh root@192.168.42.2 'tar -C /opt -xzf /tmp/rmx-gnss.tar.gz && rm /tmp/rmx-gnss.tar.gz'
```

## 手机端使用

```bash
# 启动后台 GNSS 桥接（暴露 /dev/rmx-gnss NMEA 串口）
sudo rmx-gnss start

# 查看状态、卫星与最近 NMEA
rmx-gnss status

# 实时前台抓 15 秒 NMEA（支持 GPS / 北斗 / GLONASS / Galileo / QZSS）
sudo rmx-gnss monitor 15

# 停止并彻底下电 GPS 硬件
sudo rmx-gnss stop
```
