# flydroid

flydroid 是一个普通 Android 应用。它在应用自己的进程空间里启动魅族 21 PRO 的 Flyme 12，不需要 root，不使用虚拟机，也不做 CPU 指令模拟。

访客系统的程序按 arm64 原生执行。运行时负责：

- 从应用私有目录加载访客 ELF，避开应用数据目录不可执行的限制
- 用 seccomp 拦截路径、uid、挂载和 Binder 相关系统调用
- 把 `/system`、`/vendor`、`/data` 等路径改写到应用目录
- 提供与宿主 `/dev/binder` 隔离的用户态 Binder
- 把画面画到软件帧缓冲，并把触摸写回访客

目标手机是 Honor Magic7 Pro（PTP-N49，骁龙 8 Elite，Adreno 830，Android 16，仅 arm64-v8a）。

## 固件

访客固件是魅族 21 PRO 公开包 Flyme 12.7.0.0A，大约 7 GB，MD5 `4be13d55326dca317d5979a67d8a9829`。

- 官方入口：<https://www.flyme.com/firmwarelist-199.html>
- 下载页：<https://www.flyme.com/zh/download?key=RcLggkTz>

应用会打开官方固件列表，也可以通过系统文件选择器导入本地 `update.zip`。展开结果写在应用私有目录，失败后可以再次导入。仓库和 APK 都不包含魅族固件，也不包含任何签名密钥。

这台固件的 OTA 是 A/B `payload.bin`，没有单独的 `super.img`。启动需要的分区是 `system`、`system_ext`、`product`、`vendor`、`odm`。当前样本里 `odm` 是 EROFS。

访客原来的 Adreno 750 图形驱动不能直接用在 Adreno 830 上。这一版用软件帧缓冲显示 Flyme 开机动画，分辨率跟应用窗口一致。Turnip/Mesa 硬件路径还没有接进合成器。

## 构建

需要 JDK 17、Android SDK 36、NDK 27.2、CMake 3.22 和 Gradle 8.11。

```bash
export ANDROID_HOME=/opt/android-sdk
gradle :app:assembleRelease
```

生成的未签名包在 `app/build/outputs/apk/release/`。本机调试可以用 debug 签名：

```bash
gradle :app:assembleDebug
```

主机上检查解包：

```bash
make
./fd_host unpack /path/to/update.zip /path/to/out
```

## GitHub Releases

`.github/workflows/release.yml` 会构建 APK 并发布到 GitHub Releases：

- 推送到 `main`：预发布，标签形如 `main-<提交号>`
- 推送 `v*` 标签：正式发布

签名是可选的。四个 secret 都存在时使用正式密钥：

- `ANDROID_KEYSTORE_BASE64`
- `ANDROID_KEYSTORE_PASSWORD`
- `ANDROID_KEY_ALIAS`
- `ANDROID_KEY_PASSWORD`

缺少其中任意一个时，工作流会生成临时 debug 密钥签名。不要把 keystore、密钥或固件提交进仓库。

代码随后会放到 Gitea 仓库 `https://git.linuxacme.com/liyepan/flydroid.git`。GitHub 上的发布依赖该仓库的镜像。

## 当前进度

已经能做的：

- 解析 Flyme A/B `payload.bin`，写出启动分区
- 展开 EROFS（含 LZ4、0 填充和超过 4 GB 的元数据偏移）
- 展开 APEX 里的 ext4 payload，包括带空洞和多层 extent 的文件
- 运行时加载动态程序，伪装 uid 0，改写访客路径，并在沙箱内解析绝对符号链接
- 启动隔离 Binder 代理、属性服务和最小启动链
- 展开 APEX/CAPEX，生成 linker 命名空间，让 i18n、ART 和 VNDK 库可被解析
- 应用界面：下载或导入固件、展开、启动、显示开机动画、按服务显示运行或退出原因、记录触摸

构建机上已经用这份固件核对过：`system` 展开结果与参考解包的文件集合一致，抽查文件内容一致。`qemu-aarch64` 能进入访客 linker，但这个 qemu 版本安装 seccomp 会返回 `Invalid argument`，因此主机上的路径改写没有生效，`servicemanager` 停在找不到 `libc.so`。

还没有在真机上验证 Flyme 桌面。构建机是 x86_64，没有 KVM，也不能代替 Honor 手机上的 Android 16 环境。桌面、触摸和图形合成要以真机结果为准。

## 许可

flydroid 自己的代码使用 Apache-2.0。

- `third_party/xz-embedded`：0BSD，见该目录 `COPYING`
- `third_party/bzip2`：bzip2 许可证，见该目录 `LICENSE`

实现时参考了公开的 Android 容器思路，没有复制 Droidmony 或 iDroid 的源码。
