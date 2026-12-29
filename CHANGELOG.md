# 更新日志

## 0.3.6

### 稳定性

- **修复内存紧张时来宾系统崩溃**：虚拟磁盘默认不再使用直接 I/O。macOS 内存不足时，直接 I/O 可能将
  来宾内存页清零，导致 SteamOS 内核随机报错或重启；关闭后外置 USB 硬盘的读写也更快。如需恢复原有
  行为，可设置环境变量 `BRINEWELL_BLOCK_DIRECT_IO=1`。
- **修复慢速硬盘首次启动黑屏**：SteamOS 首次启动或修复 Steam 时需要解压约 2.5 GB 文件，在慢速外置
  硬盘上会超过 90 秒并反复重试。启动时限现延长至 15 分钟。

### 网络

- **代理模式下 DNS 自动切换**：某个 DNS 服务器经代理无响应时，自动改用备用服务器，并优先沿用上次
  正常响应的服务器，避免域名解析卡住。

### 图形与兼容性

- **改进 DX12 游戏内叠加层兼容性**：Neptune 的 D3D12 交换链现在关联到创建它的命令队列，便于叠加层
  找到正确的队列。
- **Venus 参数校验**：渲染进程会拒绝缺少布局的描述符集分配请求，不再将无效参数传给驱动。

## 0.3.5

### D3DMetal 原生支持 Apple Silicon

- **无需安装 Rosetta**：Neptune 的 D3DMetal 适配器和渲染进程现以 ARM64 原生运行。
  SteamOS 内的游戏仍可使用原有的 Proton 兼容工具。
- **旧版升级**：使用 D3DMetal 后端时，需要 Apple Game Porting Toolkit 4.0 beta 4 或更高版本中的
  ARM64 或通用版 `D3DMetal.framework`。如果检测到仅支持 Intel 的旧版框架，Brinewell 会引导你
  登录 Apple 账号下载，或导入本地 DMG 或框架。只需更新图形组件，无需重装 SteamOS，游戏和设置均保留。

## 0.3.4

### 宿主机电源与稳定性

- **防止 App Nap 节流与宿主机睡眠**：虚拟机运行期间持有 `ProcessInfo` 活动断言，避免 macOS App Nap
  将虚拟机进程节流数倍、宿主机空闲睡眠中断会话；全屏、连接实体手柄或游戏画面获得焦点时额外阻止
  显示器休眠。
- **锁屏 / 息屏（DarkWake）下保持唤醒**：同时持有 IOKit `PreventSystemSleep` 断言（电池供电时由
  系统忽略），修复接通电源的 Mac 在锁屏或息屏后反复进入 Maintenance Sleep、导致虚拟机降速与 SSH
  断连的问题。
- **修复关闭虚拟机时的 KosmicKrisp 死锁**：修正 Mesa 在 macOS 上 `util_barrier_wait` 对所有线程均
  返回 `true`、以及 `util_queue_finish` 与屏障销毁之间的竞态，避免 Venus 后端关机时宿主进程挂起。

### 图形与兼容性

- **Mullion DX12 稳定性修复**：防止大量曲面细分负载下命令录制 arena 耗尽，并修复异步提交中失败
  命令列表的释放后使用（UAF），修复 3DMark Time Spy 等 DX12 负载在 Mullion 后端下进程消失或崩溃
  的问题。
- **Mullion 原生 macOS 适配器 LUID 修正**：DXGI / NVAPI 改用未字节翻转的 Metal `registryID` 作为
  适配器 LUID，避免 LUID 超出 Java `Long` 范围导致 3DMark 在结果整合阶段永久卡住。
- **按游戏默认兼容工具**：`steam-title-defaults` 支持在 `game-rules.json` 中为特定游戏指定默认
  兼容工具；《黑神话：悟空 基准测试工具》自动使用 ARM64EC Proton，修复 x86-64 Proton/FEX 下启动
  即崩溃的问题。

### 构建

- 来宾集成组件打包时排除 `__pycache__` 与 `*.pyc` / `*.pyo` 文件。

## 0.3.3

### 图形与兼容性

- **Direct3D 12 Agility SDK 与 `d3d12core.dll` 支持**：Neptune 实现来宾侧 D3D12 Agility SDK
  COM 接口（`D3D12GetInterface`、`ID3D12SDKConfiguration{,1}`、`ID3D12DeviceFactory`、
  `ID3D12DeviceConfiguration{,1}`、DRED 设置及实验性着色器模型），并随载荷分发导出
  `D3D12GetInterface` 与 `D3D12SDKVersion`（619）的伴随 `d3d12core.dll`，由
  `brinewell-graphics-wrap` 原子绑定，修复《GTA V 增强版》等依赖 Agility SDK 游戏的启动失败
  问题。
- **D3D11 零拷贝外部动态缓冲区与 NVAPI 扩展**：`virglrenderer`、D3DMetal 适配层与 Mullion
  适配层新增零拷贝外部动态缓冲区支持，Neptune 将 `NO_OVERWRITE` 动态缓冲区提升至外部共享槽位以
  降低提交开销；Neptune / NGX 的 `nvapi64` 实现 D3D11 多重间接绘制（Multi-Draw Indirect）与
  UAV 重叠扩展。

### FEX 稳定性与预编译体验

- **FEX 静态代码缓存稳定性加固**：修复静态代码缓存探测在只写 MMIO 映射（如 `virtgpu-doorbell`）
  上触发 ARM64 Stage-2 数据中止的问题，并使静态代码缓存互斥锁与探测路径满足 MMIO 安全、信号延迟
  安全与 fork 安全；重构静态代码缓存出口链接的生命周期跟踪与失效去链逻辑，防止静态块错误直连到
  临时动态 `CodeBuffer`。
- **预编译扫描加速、实时进度与空间保护**：在扫描/校验阶段即提前显示预编译进度叠层，加速目录扫描
  并并发校验缓存，按模块体积优先编译并实时显示当前模块；在分层锁内清理异常遗留的 `.tmp.` 文件，
  并在剩余空间不足 2 GiB 时跳过新编译。

### 磁盘与存储改进

- **基于宿主机可用空间的虚拟磁盘容量上限与预警**：按宿主机所在卷的可用空间（计入现有镜像已用块
  并保留安全余量）动态约束新建和扩容容量上限；在设置中对已超出宿主机可用空间的虚拟磁盘显示警告。
- **来宾定期 `fstrim` 稀疏磁盘回收**：来宾侧新增低优先级定时服务（`brinewell-fstrim.timer`），
  定期对 `/home` 与 `/var` 执行块丢弃以自动回收宿主机稀疏镜像占用空间。

## 0.3.2

### 新功能

- **应用内自升级与 Ed25519 签名校验**：新增自动与手动检查更新支持（支持主界面横幅、设置页及
  应用菜单），从 GitHub Releases 下载更新包并支持断点续传，使用内置 Ed25519 公钥校验
  `update.json` 清单签名与 DMG SHA-256，并通过内置 `brinewell-updater` 助手安全替换应用并
  自动重启；当运行于只读磁盘镜像、App Translocation 或无写权限目录时自动引导手动替换。
- **单游戏图形后端指定与离线游戏库扫描**：设置中的图形选项新增“高级 → 单游戏图形后端”界面，
  支持为单个已安装 Steam 游戏指定自动、Neptune（D3DMetal）、Neptune（Mullion）或 Venus
  后端，单游戏配置始终优先于全局设置并在下次启动游戏时生效；支持在虚拟机运行时实时同步，以及在
  虚拟机关闭时直接离线扫描 SteamOS 系统盘（ext4 `home` 分区）与共享文件夹中的已安装游戏。
- **手动显存容量设置**：设置中新增“显存容量”选项，可在自动计算与手动配置之间切换，统一应用
  于 Neptune 与 Venus，并按当前 Mac 内存与虚拟机内存限制上限。

### 内存与稳定性改进

- **更精确的显存预算与内存回收**：Neptune 将显存预算按 DXGI 本地与非本地段分别上报并在超预算
  时主动触发回收；D3DMetal 适配层将 Metal 建议最大工作集限制在显存预算内，在启用显存预算时关闭
  D3DMetal 内部大块子分配堆以使释放的资源及时归还物理内存，并按预算缩放稀疏瓦片池。
- **虚拟机电源与设备重置稳定性**：来宾侧 systemd 禁用挂起、休眠与混合睡眠（宿主机睡眠由 macOS
  接管），避免内核睡眠失败触发 virtio 设备重置；`libkrun` 实现 virtio-net 重置并在 MMIO
  重置时安全停止活跃的 virtio 设备。

## 0.3.1

### 新功能

- **DLSS-G 帧生成**：Neptune / D3DMetal 新增原生 D3D12 NGX DLSS-G 帧生成支持，并提供 RTX 4060
  显卡身份伪装。
- **DirectX 光线追踪（DXR）**：在支持硬件光追的 Apple Silicon（Apple9 / M3 及更新机型）上启用
  D3D12 DXR 支持，并在主界面显示硬件光追支持状态；DXR 状态对象在后台管线工作池中异步编译，
  不阻塞渲染环。
- **ARM64EC Proton 支持 D3DMetal 与 NGX**：Neptune / D3DMetal 后端现同时支持 x86-64 与 ARM64EC
  Proton 兼容工具，支持在 ARM64EC 游戏中启用 NGX。
- **FEX 首次启动静态预编译与进度叠层**：首次启动游戏前自动对 Proton（PE/ELF）、Neptune 及游戏
  x86-64 模块进行静态预编译，并在虚拟机窗口中实时展示预编译进度。
- **统一按游戏着色器缓存与设置管理**：D3DMetal、Mullion（含 D3D11 二进制归档）与 KosmicKrisp
  （含 Metal 4 二进制归档）统一按游戏隔离并持久化着色器缓存；设置中新增“着色器缓存”管理界面，
  支持查看占用并清理旧版/临时缓存或清空全部缓存。

### 内存与性能优化

- **统一内存与显存预算治理**：使用 `hv_vm_allocate` 分配客体内存并启用 macOS 气球页面替换回收；
  消除宿主与来宾间的 virtio-fs 及磁盘 I/O 双重缓存；统一计算 Neptune 与 Venus 的 GPU 显存预算并
  接入来宾预算变化通知，在 macOS 内存压力下动态缩放显存预算、清理 DXIL 着色器转换缓存、收缩
  共享内存/D3D12 暂存池与解码临时池，并限制 KosmicKrisp Metal 命令分配器内存增长。
- **FEX 与来宾内存占用优化**：重构 FEX 的 DiskCache、StaticCodeCache 与 CodeBuffer 为按需懒加载、
  紧凑索引及代际迁移以大幅降低内存膨胀；来宾侧优化 zram/回收 sysctl 参数，并新增游戏运行期间的
  Steam CEF 内存守护服务（`brinewell-memory-guard`）。

### 其他改进

- 独立 3DMark 启动器不再覆写 `STEAM_COMPAT_FEX_CONFIG`，保留 FEX 默认 `Multiblock` 与
  `TSOEnabled` 优化。
- 离线 Steam 图形索引刷新脚本支持增量更新。

## 0.3.0

### 新功能

- **DLSS 转 MetalFX 超分辨率**：默认启用 D3D12 和 D3D11 NGX 支持，NGX 核心经过签名。
- **原生 HDR / EDR 输出**：支持 10 位 PQ/HLG 扫描输出、HDR EDID、Gamescope 与 Venus WSI HDR，
  并实时同步 Mac 显示器峰值亮度。
- **自动选择图形后端**：默认按游戏选择，使用随附的离线 Steam 图形索引并在需要时回退到探测；
  为《荒野大镖客：救赎 2》默认启用 DX12 配置，在 Venus 下跳过《毁灭战士：永恒》启动器。
- **两步引导**：自动设置 Apple D3DMetal；设置中可管理来宾 SSH 和 sudo 密码。
- **共享文件夹与 Steam 存储集成**：缩短挂载路径，将 shadercache 绑定到本地 ext4，并加速、并行化
  virtio-fs I/O。
- **进程内虚拟机冷重启**：重启时保留窗口和磁盘锁；来宾虚拟手柄按需创建。

### 图形与兼容性

- 默认启用 32 位 x86 Venus ICD 和 FEX GL thunk；Neptune 载荷包含 `d3d10core.dll`；
  Proton 11 和 Proton Experimental 重定向到 x86-64 版本。
- KosmicKrisp、Venus 和 Zink 统一使用官方 Mesa 26.3.1 源码，Neptune 源码由 Brinewell 管理；
  KosmicKrisp 支持非实体多边形模式、几何着色器和静态 wideLines driconf，Venus 在 macOS
  虚拟机进程中原生渲染。
- 最低系统要求更新为 macOS 26.0。

## 0.2.0

### 新名称与图标

- 项目使用新名称 **Brinewell** 和新应用图标（青色舷窗、海上落日与海浪）。Bundle ID 为
  `org.brinewell.Brinewell`，GitHub 仓库为 `Coulin9/Brinewell`。
- **自动迁移旧版本安装**：首次启动时把旧版本的应用数据目录迁移到
  `~/Library/Application Support/Brinewell`，同步更新配置中位于该目录内的路径并导入一次语言设置；
  迁移失败或配置无法使用时给出提示，且本次不自动启动、不自动缩盘、不进入新装引导。
- **SteamOS 盘保持兼容**：沿用旧盘 ESP 上的启动状态与部署标记（拒绝重新格式化的规则与此前
  一致）；首次启动时迁移每个槽位的 `/etc` 设置与用户目录（键盘、时钟、游戏配置、FEX EAC
  状态等）；受管游戏启动选项改写为新路径，旧绝对路径（自定义启动选项、已安装的 UU 服务）
  继续可用；旧版本推送的开发版 Neptune 载荷不会被启用。
- 升级时请先关闭虚拟机并退出旧版本应用，安装 Brinewell 后删除旧版本应用。
  用 Brinewell 启动过的系统盘不要再用旧版本启动。

### 构建

- 未找到 `brinewell-builder` 时沿用旧版本创建的 podman 连接。
- 检出目录移动后，自动重建 Python venv、Meson 与 SwiftPM 构建目录。

## 0.1.3

### 新功能

- **运行时切换图形后端**：Venus、Neptune（D3DMetal）和 Neptune（Mullion）可在虚拟机运行时切换，
  下次启动游戏即生效，无需重启 Steam 或虚拟机。不再生成 Neptune 兼容性工具，Steam 中选择的
  兼容性工具（官方 Proton、GE-Proton 等）保持不变；Venus 模式下 FEX 启用 Vulkan thunk。
- **调整系统磁盘大小**：设置中的客体磁盘可直接输入容量（GB）。扩容在下次启动时扩展 `/home`；
  缩容在下次启动时由 initramfs 执行 e2fsck/resize2fs，确认文件系统可容纳后才截断磁盘镜像。

### 图形与兼容性

- D3D11 设备上下文命令改为在来宾暂存后批量提交。
- DX11 flip 模型交换链的后缓冲区支持 sRGB 视图。
- 带初始数据的 `IMMUTABLE` 资源在宿主侧按 `DEFAULT` 创建。
- 只狼：与艾尔登法环 黑夜君临相同，游戏线程避开处理来宾中断的 CPU 0。
- Mullion 合并上游 v0.5-alpha.4。

### 修复

- 修复窗口跨越不同缩放比例的屏幕时，虚拟机窗口适配反复递归导致崩溃的问题。

## 0.1.2

### 新功能

- **Easy Anti-Cheat 支持**：客体镜像随附 StonkGuy/FEX `eac-2610.5`（FEX-2610 加 EAC
  兼容补丁），每次启动 Steam 前自动安装到 Steam 的 FEX-Emu 工具中，替换前先备份 Valve 的版本；
  Steam 更新该工具后会在下次启动时重新安装。艾尔登法环 黑夜君临等部分 EAC 游戏可以在启用反作弊的
  情况下运行。客体中可用 `/usr/lib/brinewell/steam-fex-eac status|restore|enable` 查看、恢复或重新启用。

## 0.1.1

### 新功能

- **共享剪贴板**：SteamOS 桌面模式和 Gamescope 游戏模式支持与 macOS 双向同步纯文本，
  单条最多 64 KiB。在 Mac 上复制后切回 VM 窗口即可在来宾内粘贴；在 SteamOS 内复制后
  切回 Mac 即可用 `⌘V` 粘贴。

### 图形性能

- 重构宿主与来宾间的图形 IPC：提交和 fence 改走共享内存环，渲染代理直接拉起各上下文
  worker，并用 Mach 信号量唤醒，去掉 render server 中转。
- 来宾通过映射的 virtio-gpu MMIO doorbell 页通知宿主（Neptune 与 Venus），不再每次
  走 execbuffer；内核新增 doorbell 页映射和计数器等待 ioctl。
- D3D12 fence：完成值由宿主写入共享槽位，`GetCompletedValue`、`SetEventOnCompletion`
  等在来宾本地完成；Win32 完成事件改由上下文状态页的完成队列统一投递，宿主侧 fence
  反馈由完成事件驱动，不再以 100 µs 周期轮询。
- D3D11 `FinishCommandList` 改为异步创建，不再等待宿主回复；资源类型、视图描述等不可变
  查询在来宾本地应答。
- 批量处理 `CopyDescriptorsSimple` 和 `CreateConstantBufferView`（例如 Nightreign
  每秒约百万次调用），并避免重叠的描述符拷贝合并到同一批次。

### 问题修复

- 修复《只狼》中多个延迟上下文以 `NO_OVERWRITE` 映射同一缓冲区时几何体闪烁的问题。
- 修复《只狼》转动视角时远景闪烁：延迟上下文中的查询结果只在命令列表执行后发布，
  不再返回过期的遮挡查询结果。
- 渲染 worker 退出或 VM 断开时立即将上下文标记为丢失，来宾可及时报告设备移除，
  不再等待心跳超时。
- 修复普通冷路径请求与主消费者竞争时 worker 被误判为协议违规并终止的问题。
- 修复内核 doorbell 对象被当作 GEM 对象使用时可能越界读取的问题。

### 构建

- Neptune 构建校验 `d3d12.dll` 的 `D3D12CreateDevice`（序号 101）和
  `D3D12GetDebugInterface`（序号 102）导出序号。
