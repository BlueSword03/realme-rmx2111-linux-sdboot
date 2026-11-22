# WiFi 固件

本目录存放 MTK gen4m 驱动需要的固件，由 `sdboot/mkalpine.sh` 装入镜像的
`/lib/firmware/`。

## 为什么这个目录基本是空的

固件是 MTK 的厂商二进制，**不入库**（见 `.gitignore`）。需要从设备的
Android 系统里自己取：

```sh
adb pull /vendor/firmware/WIFI_RAM_CODE_soc2_0_3c_1.bin
adb pull /vendor/firmware/WIFI_RAM_CODE_soc2_0_3d_1.bin
cp WIFI_RAM_CODE_soc2_0_3*.bin gfx/firmware/
```

## 别名（必须）

内核 `chips/soc2_2x2/soc2_2x2.c` 拼出的文件名依赖设备树 `flavor_bin` 属性，
而本机 DTB **没有这个属性**，所以 flavor 为空，内核会去找：

```
WIFI_RAM_CODE_soc2_0_3_1.bin        <-- Type 1，实际命中的就是它
```

而不是 `_3c_1` / `_3d_1`。因此需要补别名（硬链接即可，不占空间）：

```sh
cd gfx/firmware
ln WIFI_RAM_CODE_soc2_0_3c_1.bin WIFI_RAM_CODE_soc2_0_3_1.bin
ln WIFI_RAM_CODE_soc2_0_3c_1.bin WIFI_RAM_CODE_soc2_0.bin
ln WIFI_RAM_CODE_soc2_0_3c_1.bin WIFI_RAM_CODE_soc2_0
```

文件名规则完整解码：

```
WIFI_RAM_CODE_ soc2_0 _ 3 <flavor> _ 1 .bin
              ^base   ^IP_SET ^flavor  ^ECO
```

## 两个变体的区别

| 文件 | 大小 | 说明 |
|---|---|---|
| `_3c_1.bin` | 777,484 | flavor = c |
| `_3d_1.bin` | 770,716 | flavor = d |

两者共享 32 字节头（magic `0x1879dd0e`），正文完全不同。
目前默认使用 3c；若加载失败，把 3d 覆盖到别名上再试。

## 校验

```sh
md5sum WIFI_RAM_CODE_soc2_0_3*.bin
# 631f4e22835c93c4c9ce20aa3afc4e04  WIFI_RAM_CODE_soc2_0_3c_1.bin
# a94001e5490d592f5445368b827c719c  WIFI_RAM_CODE_soc2_0_3d_1.bin
```
