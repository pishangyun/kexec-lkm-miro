# kexec-lkm-miro

GitHub Actions 云端构建仓库，为 **Redmi K80 Pro（miro / 24122RKC7C / SM8750）** 生成：

- `kexec_lkm.ko`：AArch64 内核模块
- `kexec-lkm`：AArch64 静态 ELF 加载器
- `SHA256SUMS`、`BUILD-INFO.txt`：校验与构建来源信息

目标内核：

```text
6.6.118-android15-8-gf72a02f47f4b-abogki551678766-4k
android15-6.6 GKI, 4K pages, CFI_CLANG=y, SCS=y
```

> [!IMPORTANT]
> **DDK 镜像与目标内核并非完全一致。** 2026-12-16 实测，当前
> `ghcr.io/ylarod/ddk-min:android15-6.6` 内的 `kernel.release` 是
> `6.6.127-4k-g46a034eca005-dirty`，而目标内核是
> `6.6.118-android15-8-gf72a02f47f4b-abogki551678766-4k`。
> 因此，按本仓库指定 DDK 镜像编译出的模块，其 `vermagic` 为
> `6.6.127-4k-g46a034eca005-dirty ...`，**不是目标内核的精确 vermagic**。
> 镜像的 4K 页、`CFI_CLANG=y`、`SCS=y` 配置与目标特征一致；但目标内核的精确
> vermagic 及符号 CRC 需要目标内核源码/`Module.symvers` 才能生成，本镜像无法提供。
> 加载该模块可能需要强制/忽略 vermagic 的加载路径，不能将其视为无需处理的精确版本。

## 构建方式

在 GitHub Actions 的 `ubuntu-latest` runner 上完成，不在本地编译，也不下载本地工具链：

1. `kexec_lkm.ko` 使用 DDK 镜像 `ghcr.io/ylarod/ddk-min:android15-6.6`，
   按上游 `scripts/build-module.sh` 在容器内编译。
2. `kexec-lkm` 按上游 `scripts/build-user.sh` 用 `aarch64-linux-gnu-gcc -static` 编译，
   libfdt 取自 AuxiliaryOS 的 `libs/libfdt/upstream` 子模块。

## 固定源码版本

| 组件 | 仓库 | 提交 |
|---|---|---|
| kexec / kexec-lkm | `lateautumn233/kexec` | `1c11d06cb668cfe45adb095bb5600adc7da2a99e` |
| AuxiliaryOS | `lateautumn233/AuxiliaryOS`（`winufs/warsaw`） | `887339c40982f78aa3267ec2085c97b98c99a180` |
| libfdt / dtc 子模块 | `git.kernel.org/pub/scm/utils/dtc/dtc.git` | `039a99414e778332d8f9c04cbd3072e1dcc62798` |

Workflow 会校验三个固定提交、AArch64 ELF 类型、加载器无 `PT_INTERP`/`NEEDED`，
以及 DDK 内核确实启用了 4K 页、`CFI_CLANG`、SCS。模块 `vermagic` 会写入
`BUILD-INFO.txt` 并在不匹配目标时给出明确的告警；构建仍按指定的 DDK 镜像完成，
不会用其它内核替换它。

## 产物

当前构建发布：[miro-android15-6.6-ddk-20261216](https://github.com/pishangyun/kexec-lkm-miro/releases/tag/miro-android15-6.6-ddk-20261216)。

- [kexec_lkm.ko](https://github.com/pishangyun/kexec-lkm-miro/releases/download/miro-android15-6.6-ddk-20261216/kexec_lkm.ko)
- [kexec-lkm](https://github.com/pishangyun/kexec-lkm-miro/releases/download/miro-android15-6.6-ddk-20261216/kexec-lkm)
- [SHA256SUMS](https://github.com/pishangyun/kexec-lkm-miro/releases/download/miro-android15-6.6-ddk-20261216/SHA256SUMS)
- [BUILD-INFO.txt](https://github.com/pishangyun/kexec-lkm-miro/releases/download/miro-android15-6.6-ddk-20261216/BUILD-INFO.txt)

GitHub Actions 每次运行也会上传名为 `kexec-lkm-miro-android15-6.6` 的 artifact（保留 90 天）。

重新构建：在本仓库 Actions 页面运行 **Build kexec-lkm for miro (android15-6.6, 4K)**，
或执行 `gh workflow run build.yml`。

## AuxiliaryOS（miro / kexec_lkm 跳转）

[`build-auxos-miro.yml`](.github/workflows/build-auxos-miro.yml) 在云端构建用于 kexec 跳转的
AuxiliaryOS `kernel.kern` 与 `initramfs.cpio`：

- 源码：`lateautumn233/AuxiliaryOS` @ `887339c40982f78aa3267ec2085c97b98c99a180`
  （`winufs/warsaw`），用 `git clone --recurse-submodules` 拉全子模块；逐项校验
  `libs/VERSIONS` 的 31 个 pin（共 33 个子模块，另含 2 个 EFI fixture 仓库）。
  `git.savannah.gnu.org` 在 runner 上不可达，grub/gnulib 两个 fixture 子模块改从 GitHub
  镜像（`rhboot/grub2`、`coreutils/gnulib`）拉取相同 pin 提交。
- vhdmap 还需要 `winf2fs` 的 `boot/bootdisk.h` 与 `core/`；workflow 会拉取
  `lateautumn233/winf2fs` @ `910a8e94edb16728fec7734368500f60c1951a4d` 并设置 `WINF2FS`。
- 配置：按 `lateautumn233/kexec` @ `1c11d06cb668cfe45adb095bb5600adc7da2a99e` 的
  `scripts/build-auxos.sh`，先 `sm8750_defconfig`，再用
  `configs/warsaw-kexec_defconfig` 覆盖；关闭
  MMC/CHARGER_SC96231/BATTERY_BQ27XXX/QCOM_FASTRPC，保留 UFS/QCOM_SOC 等。
  该参考脚本原本把 `O` 放在源码树内（`src/AuxiliaryOS/build-warsaw`），而固定在
  `887339c` 的 AuxiliaryOS 会拒绝源码树内的 build 目录；因此用同样的 kconfig 与
  `make` 命令改为源码树外的 `O`。此外该 Makefile 的首个目标是 toolchain 检查，
  裸 `make` 只会检查编译器，所以最终显式构建 `kernel.kern initramfs.cpio`。
  `O` 还必须导出到 shell 环境：对象规则用 `print-folder` 按 `O` 选择 target flags，
  而 GNU make 4.3 的 `$(shell ...)` 不会继承仅对 recipe 生效的导出变量。
- 工具链：`aarch64-linux-gnu-gcc-14`（支持 C23），LTO=0，
  `CFLAGS=-Wno-error=format-security`。
- 补丁：尝试 `lateautumn233/kexec-win` @ `7f94f0907c36242433f180ffa5fb6a6c74f21140`
  的 `patches/generic/*.patch`；只有能干净应用的才应用，已存在/冲突的逐条写入
  `BUILD-INFO.txt`。关键补丁 0005（kexec arm64 默认 VBAR）在该分支已存在。
- 产物：`kernel.kern`、`initramfs.cpio`、`SHA256SUMS`、`BUILD-INFO.txt`；同时上传为
  workflow artifact 并创建 Release（tag: `auxos-miro-887339c-<run>-<attempt>`）。

> [!NOTE]
> AuxiliaryOS 上游没有 miro 专用 defconfig；本构建按指定使用 kexec 项目的
> `warsaw-kexec_defconfig`（SM8750 平台配置）。AuxiliaryOS 由 DTB 驱动，设备 DT 由
> 跳转加载器提供，产物本身不绑定某个机型的 DTB。

重新构建：在 Actions 页面运行 **Build AuxiliaryOS for miro (SM8750, 4K)**，或执行
`gh workflow run build-auxos-miro.yml`。

## 范围

本仓库只做云端编译和产物发布，不连接手机，不执行 `adb`/`fastboot`，不刷写或修改任何分区。
源码遵循各自上游许可证。
