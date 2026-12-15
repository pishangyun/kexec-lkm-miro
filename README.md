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

Workflow 会校验三个提交、AArch64 ELF 类型、加载器无 `PT_INTERP`/`NEEDED`
以及模块 `vermagic` 是否与目标内核一致，全部通过后才上传产物。

## 产物

请从本仓库的 [Releases](../../releases) 页面下载。GitHub Actions 每次运行也会上传名为
`kexec-lkm-miro-android15-6.6` 的 artifact（保留 90 天）。

重新构建：在本仓库 Actions 页面运行 **Build kexec-lkm for miro (android15-6.6, 4K)**，
或执行 `gh workflow run build.yml`。

## 范围

本仓库只做云端编译和产物发布，不连接手机，不执行 `adb`/`fastboot`，不刷写或修改任何分区。
源码遵循各自上游许可证。
