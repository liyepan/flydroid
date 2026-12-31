# flydroid 设计说明

## 目标

在未 root 的 Honor Magic7 Pro（Android 16，arm64）上，用普通应用启动魅族 21 PRO 的 Flyme 12。访客程序在手机 CPU 上直接执行，不做整机虚拟化，也不做指令模拟。

## 看过的现有做法

- **Twoyi**（MPL-2.0，已归档）：应用内跑接近完整的 Android。公开部分主要是渲染壳，ROM 不能从源码编出。它依赖改过的系统和用户态 binder/ashmem，画面交给宿主 Surface。思路接近，但不能直接拿来启动这份 Flyme 固件。
- **iDroid**（GPL-3.0）和 **Droidmony**（AGPL-3.0）：每个访客进程都是应用沙箱里的普通 Linux 进程，用 seccomp 接住访客系统调用，路径和身份在运行时改写，binder 放在用户态。许可证与本仓库不兼容，只借鉴公开架构，不复制代码。
- **VirtualApp / VMOS**：前者主要是应用级双开，靠 hook 框架服务，跑不了另一套完整 ROM。后者走虚拟机，需要的能力和这台未 root 手机不符。
- **proot / Termux**：proot 用 ptrace 改路径，不需要 root，适合命令行根文件系统。完整 Android 还要 binder、ashmem、图形和大量 Android 专用调用，单靠 proot 不够。ptrace 也比进程内 seccomp 更慢。

## 采用的做法

1. 固件只解到应用 `filesDir`。打开该目录一次得到 dirfd，之后只用 `mkdirat`、`openat`、`symlinkat`。不解析、不替换 `filesDir` 及其以上的路径。`/data/user/0` 在这台机器上是符号链接，或要经过符号链接才能到达，应用不能改它。
2. 访客里的绝对符号链接按原样保存，不解引用。运行时在打开文件前，把 `/system`、`/apex` 这类路径解析到访客根目录内部，避免内核跟到宿主根目录。
3. 每个访客进程由 `fd_rt` 装入 ELF 和 linker，再用 seccomp 把路径、uid、mount、exec 等调用转到运行时。这是未 root 应用里能稳定做到的拦截方式。
4. binder 使用进程间的用户态代理，不打开宿主 `/dev/binder`。ashmem 用 `memfd` 承接，并处理 SET_SIZE / GET_SIZE。
5. 画面先画到按应用分辨率建立的软件帧缓冲。虚拟 composer 保住这块缓冲。开机动画帧由应用解码后写入同一缓冲。Adreno 830 不能直接使用固件里的 Adreno 750 驱动。

## 为什么不直接复用那些项目的代码

Twoyi 的可运行 ROM 没有完整开源。iDroid 和 Droidmony 的许可证要求衍生作品继续按 GPL 或 AGPL 发布。proot 是 GPL。当前仓库保持自有实现，只采用这些项目已经公开说明、并且在未 root 应用里可行的结构。

## 当前边界

这台构建机是 x86_64，只能用 qemu-aarch64 跑访客运行时。该 qemu 的 `PR_SET_SECCOMP` 返回 `EINVAL`，所以宿主上看不到路径改写后的链接结果。servicemanager 能被装入，但 linker 在宿主路径上找不到 `libbase.so`。真机上的下一步取决于 seccomp 是否生效，以及用户态 binder 能否让 servicemanager 注册服务。
