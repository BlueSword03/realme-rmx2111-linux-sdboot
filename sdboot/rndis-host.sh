#!/usr/bin/env bash
# ============================================================================
# USB RNDIS 宿主机配置脚本
#
# 让通过 USB 连接的 RMX2111（或类似设备）能上网。
#
# 架构：
#   宿主机 (192.168.42.1)  <--USB-->  设备 (192.168.42.2)
#        │
#        └─ NAT → 外网
#
# 用法:
#   sudo bash tools/sdboot/rndis-host.sh setup     # 配置（每次插线后运行）
#   sudo bash tools/sdboot/rndis-host.sh status    # 查看状态
#   sudo bash tools/sdboot/rndis-host.sh teardown  # 清理
# ============================================================================
set -uo pipefail

IFACE="${RNDIS_IFACE:-}"
HOST_IP="192.168.42.1"
DEV_IP="192.168.42.2"
SUBNET="192.168.42.0/24"

c_red=$'\033[31m'; c_grn=$'\033[32m'; c_blu=$'\033[34m'; c_bold=$'\033[1m'; c_off=$'\033[0m'
say() { printf '\n%s=== %s ===%s\n' "$c_blu$c_bold" "$*" "$c_off"; }
ok()  { printf '  %s✓%s %s\n' "$c_grn" "$c_off" "$*"; }
err() { printf '  %s✗%s %s\n' "$c_red" "$c_off" "$*" >&2; }

[[ $EUID -eq 0 ]] || { err "需要 root（sudo）"; exit 1; }

# ---------------------------------------------------------------- 找 RNDIS 接口
find_iface() {
    if [[ -n "$IFACE" ]]; then echo "$IFACE"; return; fi

    # 方法1：driver 是 rndis_host / cdc_ether（最可靠）
    for d in /sys/class/net/*/; do
        n=$(basename "$d")
        drv=$(basename "$(readlink -f "${d}device/driver" 2>/dev/null)" 2>/dev/null || true)
        if [[ "$drv" == "rndis_host" || "$drv" == "cdc_ether" || "$drv" == "rndis_wlan" ]]; then
            echo "$n"; return
        fi
    done

    # 方法2：USB 网卡通常有 device 或 device/../idVendor
    for d in /sys/class/net/*/; do
        n=$(basename "$d")
        [[ "$n" == "lo" ]] && continue
        if [[ -e "${d}device" ]] && [[ -e "${d}device/../idVendor" ]]; then
            echo "$n"; return
        fi
    done

    # 方法3：名字前缀（usb/enx = 可预测名称）
    for n in $(ls /sys/class/net/ 2>/dev/null); do
        case "$n" in
            usb*|enx*|rndis*) echo "$n"; return ;;
        esac
    done

    # 方法4：MAC 前缀 02:11:22（我们自己设的）
    for d in /sys/class/net/*/; do
        n=$(basename "$d")
        mac=$(cat "${d}address" 2>/dev/null)
        if [[ "$mac" == 02:11:22:* ]]; then
            echo "$n"; return
        fi
    done

    echo ""
}

# ---------------------------------------------------------------- setup
do_setup() {
    say "配置 USB RNDIS 网络"

    local out=$(find_iface)
    if [[ -z "$out" ]]; then
        err "找不到 RNDIS 接口"
        echo "  已存在的接口:"
        ls /sys/class/net/ | sed 's/^/    /'
        echo
        echo "  排查建议:"
        echo "    1. 设备侧 rndis0 是否 up？（ip link set rndis0 up）"
        echo "    2. dmesg | tail -30  看看有没有 USB 设备插入"
        echo "    3. 手动指定: RNDIS_IFACE=enx021122334466 sudo bash $0 setup"
        exit 1
    fi
    ok "接口: $out"

    # 0. 让 NetworkManager 放行（否则会抢接口、卡在"获取 IP 地址"）
    if command -v nmcli >/dev/null 2>&1; then
        say "处理 NetworkManager"
        if nmcli device show "$out" >/dev/null 2>&1; then
            nmcli device set "$out" managed no 2>/dev/null && \
                ok "已将 $out 设为 unmanaged" || \
                printf '  (提示) nmcli 设置失败，可能已断开
'
            # 断掉已有连接，避免它继续抢
            nmcli device disconnect "$out" 2>/dev/null && ok "已断开旧连接" || true
        else
            ok "NetworkManager 未管理此接口"
        fi
    fi

    # 1. 配置 IP
    # 注意：不要用 "ip addr flush" —— 当接口只有 IPv6 link-local 时可能挂起
    say "配置 IP"
    if ip -4 addr show dev "$out" 2>/dev/null | grep -q "inet "; then
        ok "$out 已有 IPv4，跳过添加"
    else
        ip addr add "${HOST_IP}/24" dev "$out" 2>/dev/null && ok "$out -> $HOST_IP/24" \
            || err "添加 IP 失败（可能已存在）"
    fi
    ip link set "$out" up && ok "$out up"

    # 2. 启用转发
    say "启用 IP 转发"
    sysctl -w net.ipv4.ip_forward=1 >/dev/null && ok "ip_forward=1"

    # 3. 找上游接口
    local up
    up=$(ip route show default 2>/dev/null | awk '/^default/ {print $5; exit}')
    if [[ -z "$up" ]]; then
        err "找不到上游网络接口（无默认路由）"
        exit 1
    fi
    ok "上游接口: $up"

    # 4. 配置 NAT
    say "配置 NAT"
    iptables -t nat -C POSTROUTING -s "$SUBNET" -o "$up" -j MASQUERADE 2>/dev/null || \
        iptables -t nat -A POSTROUTING -s "$SUBNET" -o "$up" -j MASQUERADE && \
        ok "NAT: $SUBNET -> $up"

    iptables -C FORWARD -i "$out" -o "$up" -j ACCEPT 2>/dev/null || \
        iptables -A FORWARD -i "$out" -o "$up" -j ACCEPT
    iptables -C FORWARD -i "$up" -o "$out" -m state --state RELATED,ESTABLISHED -j ACCEPT 2>/dev/null || \
        iptables -A FORWARD -i "$up" -o "$out" -m state --state RELATED,ESTABLISHED -j ACCEPT
    ok "FORWARD 规则已添加"

    say "完成"
    cat <<EOF

  ${c_bold}设备侧应该已自动配置${c_off}
    设备 IP   : ${DEV_IP}
    网关      : ${HOST_IP}
    DNS       : ${HOST_IP}

  ${c_bold}在设备串口里验证${c_off}
    ping -c 3 192.168.42.1      # 通宿主机
    ping -c 3 223.5.5.5          # 通外网
    apk update                   # 测试包管理

  ${c_bold}如果设备侧未自动配置，手动执行${c_off}
    ${c_bold}注意：接口名是 rndis0（不是 usb0）${c_off}
    ip link set lo up
    ip link set rndis0 up
    ip addr add ${DEV_IP}/24 dev rndis0
    ip route add default via ${HOST_IP} dev rndis0
    printf 'nameserver 223.5.5.5\nnameserver 8.8.8.8\n' > /etc/resolv.conf

EOF
}

# ---------------------------------------------------------------- teardown
do_teardown() {
    say "清理 RNDIS 配置"
    local out=$(find_iface)
    if [[ -n "$out" ]]; then
        ip addr del "${HOST_IP}/24" dev "$out" 2>/dev/null && ok "已删除 $HOST_IP/24" || true
    fi

    local up
    up=$(ip route show default 2>/dev/null | awk '/^default/ {print $5; exit}')
    if [[ -n "$up" && -n "$out" ]]; then
        iptables -t nat -D POSTROUTING -s "$SUBNET" -o "$up" -j MASQUERADE 2>/dev/null
        iptables -D FORWARD -i "$out" -o "$up" -j ACCEPT 2>/dev/null
        iptables -D FORWARD -i "$up" -o "$out" -m state --state RELATED,ESTABLISHED -j ACCEPT 2>/dev/null
        ok "NAT/FORWARD 规则已删除"
    fi
    ok "完成"
}

# ---------------------------------------------------------------- status
do_status() {
    say "RNDIS 状态"

    local out=$(find_iface)
    if [[ -z "$out" ]]; then
        err "未找到 RNDIS 接口"
    else
        ok "接口: $out"
        ip addr show "$out" | sed 's/^/    /'
    fi

    echo
    echo "  IP 转发: $(sysctl -n net.ipv4.ip_forward)"
    echo "  上游接口: $(ip route show default 2>/dev/null | awk '/^default/ {print $5; exit}')"
    echo
    echo "  NAT 规则:"
    iptables -t nat -L POSTROUTING -n -v 2>/dev/null | grep -E "MASQUERADE|Chain" | sed 's/^/    /'
    echo
    echo "  USB 设备:"
    lsusb 2>/dev/null | grep -iE "1d6b:0104|RNDIS|Linux" | sed 's/^/    /' || echo "    （未找到）"
}

case "${1:-}" in
    setup)    do_setup ;;
    teardown) do_teardown ;;
    status)   do_status ;;
    *)
        cat <<'EOF'
USB RNDIS 宿主机配置

用法:
  sudo bash tools/sdboot/rndis-host.sh setup     配置网络（插线后运行）
  sudo bash tools/sdboot/rndis-host.sh status    查看状态
  sudo bash tools/sdboot/rndis-host.sh teardown  清理

环境变量:
  RNDIS_IFACE=<接口名>   手动指定宿主机接口（通常自动检测）
EOF
        exit 1
        ;;
esac