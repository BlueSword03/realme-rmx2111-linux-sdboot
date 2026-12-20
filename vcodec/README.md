# RMX2111 (MT6853) 硬件视频编解码（V4L2 M2M + 隔离 Bionic `vpud`）

在 **零内核补丁、零 Android Framework / Binder 依赖、不碰 UFS** 的前提下，通过极简隔离的 32 位 Bionic `vpud` 守护进程 + 两个轻量 `LD_PRELOAD` 兼容层，在 Debian 12 上完整打通 MT6853 硬件视频编解码（`/dev/video1` `mtk-vcodec-dec` 与 `/dev/video2` `mtk-vcodec-enc`），可直接配合标准 Debian `ffmpeg` 与 `mpv` 使用。

---

## 架构概览

```text
标准 Debian 应用 (ffmpeg / mpv --vd=h264_v4l2m2m / hevc_v4l2m2m)
        │  LD_PRELOAD=/usr/local/lib/librmx_v4l2_ion.so  (rmx-vcodec-run)
        │    1. V4L2_MEMORY_MMAP <-> /dev/ion V4L2_MEMORY_DMABUF (ION_FLAG_CACHED + DMA_BUF_IOCTL_SYNC)
        │    2. 解码 CAPTURE QBUF 自动设 buf->reserved = 0xFFFFFFFF (规避 general_user_fd=0)
        │    3. 规避 4.14 内核 mtk_vcodec_dec.c:1541 G_SELECTION 4 字节偏移 bug (改走 COMPOSE_DEFAULT)
        │    4. MTK 'H265' <-> 标准 'HEVC' fourcc 互译
        │    5. DQBUF 将 M21S/MM21 16x32 块状帧解块为线性 NV12 写入独立 CPU 缓存区（保护硬件 DPB 参考帧）
        ▼
Linux 4.14.186 内核 mtk-vcodec (/dev/video1, /dev/video2) + mtk-vcu (/dev/vcu)
        │  VCU IPI + get_mapped_fd(ION dma-buf) + GCE CMDQ
        ▼
隔离 32 位 Bionic 守护进程 (/opt/rmx-vcu/vendor/bin/vpud -f, comm="vpud")
        │  LD_PRELOAD=/opt/rmx-vcu/lib/librmx_vpud_props.so
        │    • vendor.mtk.vdec.frame.layout.mode=0 & debug=0（1080p/4K 也强制关闭 UFO 压缩，直出未压缩 M21S）
        ▼
MT6853 硬件 VDEC (1602f000.vdec) / VENC (17020000.venc)
```

---

## 目录结构

```text
vcodec/
├── README.md                       本说明文档
├── extract-vcu.py                  从本地 Android 离线备份 (vendor.img + system.img) 提取极简 /opt/rmx-vcu 包
├── vpud_props_shim/
│   ├── rmx_vpud_props.c            32 位 ARM Bionic 属性覆盖 shim（关闭 UFO 压缩）
│   └── build.sh                    零 sysroot 交叉编译脚本
└── v4l2_ion_shim/
    ├── rmx_v4l2_ion.c              64 位 V4L2 MMAP->ION DMABUF 桥接 + MM21 解块 + H265/HEVC 映射 shim
    └── build.sh                    手机端本机 gcc -O3 编译脚本
```

> **版权与仓库规范**：本仓库仅存放开源脚本与 C shim 源码，**不入库任何原厂闭源二进制 / `.so`**。

---

## 构建与部署步骤

### 1. 宿主机：编译属性 shim 并从离线固件提取 `/opt/rmx-vcu`

```bash
# 编译 32 位 ARM Bionic 属性覆盖 shim
bash vcodec/vpud_props_shim/build.sh /tmp/librmx_vpud_props.so

# 从本地设备备份 (EROFS vendor.img + system.img) 提取极简 vpud 依赖包 (~6 MiB)
python3 vcodec/extract-vcu.py \
  --logical-dir ../backup/logical \
  --props-so /tmp/librmx_vpud_props.so \
  --out /tmp/rmx-vcu.tar.gz

# 传到手机并解压到 /opt/rmx-vcu
scp -O /tmp/rmx-vcu.tar.gz root@192.168.42.2:/tmp/
ssh root@192.168.42.2 'tar -xzf /tmp/rmx-vcu.tar.gz -C /opt && rm -f /tmp/rmx-vcu.tar.gz'
```

### 2. 手机端：编译安装 V4L2 ION 兼容层并启动 `rmx-vpud`

```bash
# 编译安装 librmx_v4l2_ion.so（在手机端执行）
bash build.sh /usr/local/lib/librmx_v4l2_ion.so

# 启动隔离 vpud 守护进程（开机由 /init 自动拉起）
/sbin/rmx-vpud start
/sbin/rmx-vpud status
```

### 3. 日常使用

```bash
# FFmpeg 硬件解码（H.264 / HEVC）
rmx-vcodec-run ffmpeg -c:v h264_v4l2m2m -i video_1080p.mp4 -f null -
rmx-vcodec-run ffmpeg -c:v hevc_v4l2m2m -i video_1080p_hevc.mp4 -f null -

# FFmpeg 硬件编码（H.264 / HEVC）
rmx-vcodec-run ffmpeg -i input.mp4 -pix_fmt nv12 -c:v h264_v4l2m2m -b:v 4M out_h264.mp4
rmx-vcodec-run ffmpeg -i input.mp4 -pix_fmt nv12 -c:v hevc_v4l2m2m -b:v 4M out_hevc.mp4

# mpv 硬件解码播放（搭配 wlshm 呈现）
rmx-vcodec-run mpv --vo=wlshm --vd=h264_v4l2m2m video_1080p.mp4
rmx-vcodec-run mpv --vo=wlshm --vd=hevc_v4l2m2m video_1080p_hevc.mp4
```

---

## 实机验收数据（2026-12-20，内核 `#13`）

| 场景 | 软件（CPU） | 硬件 V4L2 M2M（`vpud` + `librmx_v4l2_ion.so`） | 实测结论 |
|---|---|---|---|
| **1080p H.264 解码**（120 帧） | `user 1.627s` | **4.50× 实时（~135 FPS），`user 0.587s`** | **CPU 降 64%**，PNG 逐像素核验无失真，cached vs uncached SHA256 逐字节一致 |
| **1080p HEVC 解码**（60 帧） | 4.91× 实时，`user 2.627s` | **5.34× 实时（~160 FPS），`user 0.439s`** | **速度快 9%，CPU 暴降 83%**，PNG 逐像素核验无失真 |
| **720p H.264 编码**（90 帧, 4 Mbps） | — | **3.53× 实时（~106 FPS），`user 0.826s`** | GCE CMDQ 硬件编码，输出有效 MP4 |
| **720p HEVC 编码**（90 帧, 4 Mbps） | `libx265` 3.28 FPS | **5.83× 实时（~175 FPS），`user 0.662s`** | **速度提升 53×** |
| **`mpv` 1080p 硬解**（`--vd=h264/hevc_v4l2m2m`） | — | H.264 `0.567s` / HEVC `0.565s`（无丢帧报错） | 与标准 Debian `mpv` 直接协同工作 |
