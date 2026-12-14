# `container/kbuild-tools/` — 平板本地 ARM64 内核模块编译与审计工具（T26）

面向 Xiaomi Pad 7 Ultra（`jinghu` / GKI `6.18.21-android17-5-g284297031c53-abogki553682993-4k`）容器内本地编译树外/标准内核模块（如 `ch341.ko`、`cp210x.ko`、`pl2303.ko`），并通过严格的 `kCFI` / `BTI` / `PAC` / `SCS` / `MODVERSIONS` 静态审计。

> 仓库**不包含**任何 `.ko` 二进制或完整内核源码树；请按下方步骤准备 AOSP `common-android17-6.18` GPL-2.0 内核源码。
> 完整使用手册见 [`docs/guides/平板本地编译与外设直通指南.md`](../../docs/guides/平板本地编译与外设直通指南.md)。

## 文件清单

| 文件 | 容器部署路径 | 说明 |
|---|---|---|
| [`u2604-build-ko`](u2604-build-ko) | `/usr/local/bin/u2604-build-ko` | 一键编译与静态审计封装（强制启用 `CFI` / `CFI_ICALL_NORMALIZE_INTEGERS` / `SHADOW_CALL_STACK` / `ARM64_BTI_KERNEL` / `MODVERSIONS` + `clang-21` / `ld.lld-21`） |
| [`audit-ko.py`](audit-ko.py) | `/opt/kbuild-6.18-g284/audit-ko.py` | 静态 ELF64 审计器：校验 `vermagic`、`.note.gnu.property` BTI 位、`PACIASP`、`-4B kCFI` 函数前导哈希、`__versions` CRC 溯源及 `.gnu.linkonce.this_module` 大小（`0x680`）；支持 `--compare-stock` 与原厂 `.ko` 逐项比对 |
| [`gen-g284-symvers.py`](gen-g284-symvers.py) | `/opt/kbuild-6.18-g284/gen-g284-symvers.py` | 从设备原厂 `/system_dlkm/flatten/lib/modules/*.ko`（及可选参考符号表）提取导出/导入 CRC 生成 `g284.Module.symvers` 与溯源表 `g284.symvers.provenance.tsv` |

---

## 快速构建示例（针对 AOSP `common-android17-6.18`）

1. 在容器内准备 `/opt/kbuild-6.18-g284/`：
   - `/opt/kbuild-6.18-g284/src`：AOSP `common-android17-6.18` GPL-2.0 内核源码（对应 `6.18.21-android17-5-g284297031c53`）
   - `/opt/kbuild-6.18-g284/build`：已执行 `olddefconfig` + `modules_prepare` 的 out-of-tree 构建目录（内含真机 `.config`）
   - `/opt/kbuild-6.18-g284/g284.Module.symvers` 与 `g284.symvers.provenance.tsv`：通过 `gen-g284-symvers.py` 从设备原厂模块提取生成

2. 编译常见 USB 转串口驱动并自动审计：

```bash
# 自动补齐 CONFIG_USB_SERIAL_{CH341,CP210X,PL2303}=m 并输出到 /opt/kbuild-6.18-g284/out/
sudo u2604-build-ko drivers/usb/serial ch341 cp210x pl2303

# 编译其他模块（显式指定 CONFIG_*=m）
sudo u2604-build-ko --config CONFIG_USB_SERIAL_OPTION=m drivers/usb/serial usb_wwan option

# 与原厂 ftdi_sio.ko 对照 kCFI 与 __kcfi_typeid_* 哈希一致性
sudo u2604-build-ko --no-export \
  --compare-stock /opt/kbuild-6.18-g284/stock/ftdi_sio.ko \
  drivers/usb/serial ftdi_sio
```

> 安全提醒：目标 GKI 内核开启非宽容 kCFI 与 `panic_on_oops=1`，自编模块务必先通过 `audit-ko.py` 全部检查，再在宿主 root 终端手动 `insmod` 验证 `dmesg` 无异常。
