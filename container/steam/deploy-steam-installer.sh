#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# deploy-steam-installer.sh — 把 Steam 一键安装器（正常脚本图标）部署到容器系统与桌面
#
# 用途：在制作公开 rootfs 镜像或全新部署容器时（容器内以 root 运行），把
#   1) /usr/local/bin/u2604-install-steam（在线拉取官方 ARM64 Steam 并复现完整环境）
#   2) /usr/local/bin/steam-panvk（桌面启动器）
#   3) /usr/local/share/u2604-steam/compat-hangover/（兼容层模板）
#   4) 桌面与菜单中的「一键安装 Steam」入口（Icon=text-x-script，点击即可一键安装）
# 部署到位，不包含任何 Valve 闭源二进制，也不包含任何个人账号或登录隐私。

set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "$0")" && pwd)
TARGET_USER="${TARGET_USER:-ubuntu}"

if [ "$(id -u)" -ne 0 ]; then
    echo "deploy-steam-installer.sh: 请在容器内以 root 身份运行" >&2
    exit 1
fi

install -d -m 0755 /usr/local/bin /usr/local/share/applications /usr/local/share/u2604-steam/compat-hangover
install -m 0755 "$SCRIPT_DIR/u2604-install-steam" /usr/local/bin/u2604-install-steam
install -m 0755 "$SCRIPT_DIR/steam-panvk" /usr/local/bin/steam-panvk
install -m 0644 "$SCRIPT_DIR/compat-hangover/compatibilitytool.vdf" /usr/local/share/u2604-steam/compat-hangover/
install -m 0644 "$SCRIPT_DIR/compat-hangover/toolmanifest.vdf" /usr/local/share/u2604-steam/compat-hangover/
install -m 0644 "$SCRIPT_DIR/compat-hangover/version" /usr/local/share/u2604-steam/compat-hangover/
install -m 0755 "$SCRIPT_DIR/compat-hangover/proton" /usr/local/share/u2604-steam/compat-hangover/proton
install -m 0644 "$SCRIPT_DIR/u2604-install-steam.desktop" /usr/local/share/applications/u2604-install-steam.desktop

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database /usr/local/share/applications >/dev/null 2>&1 || true
fi

if id -u "$TARGET_USER" >/dev/null 2>&1; then
    USER_HOME=$(getent passwd "$TARGET_USER" | cut -d: -f6)
    [ -n "$USER_HOME" ] || USER_HOME="/home/$TARGET_USER"
    placed=0
    for desk in "$USER_HOME/桌面" "$USER_HOME/Desktop"; do
        [ -d "$desk" ] || continue
        install -m 0755 -o "$TARGET_USER" -g "$TARGET_USER" \
            "$SCRIPT_DIR/u2604-install-steam.desktop" \
            "$desk/u2604-install-steam.desktop"
        if command -v gio >/dev/null 2>&1; then
            runuser -u "$TARGET_USER" -- env \
                DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$(id -u "$TARGET_USER")/bus" \
                gio set "$desk/u2604-install-steam.desktop" metadata::trusted true >/dev/null 2>&1 || true
        fi
        echo "[+] 已部署桌面一键安装入口: $desk/u2604-install-steam.desktop"
        placed=1
    done
    if [ "$placed" -eq 0 ]; then
        install -d -m 0755 -o "$TARGET_USER" -g "$TARGET_USER" "$USER_HOME/Desktop"
        install -m 0755 -o "$TARGET_USER" -g "$TARGET_USER" \
            "$SCRIPT_DIR/u2604-install-steam.desktop" \
            "$USER_HOME/Desktop/u2604-install-steam.desktop"
        echo "[+] 已部署桌面一键安装入口: $USER_HOME/Desktop/u2604-install-steam.desktop"
    fi
fi

echo "[+] Steam 一键安装器部署完成（零闭源二进制、零个人账号数据）"
