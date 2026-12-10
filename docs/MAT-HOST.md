# MAT 主机接入

Sunshine 可以串流 Windows 播放端点产生的原生 Dolby MAT。配套的 Moonlight V+ 在 Android 上使用 AudioTrack 输出 IEC 载波。[Moonlight V+](https://github.com/TzRay/moonlight-vplus)

1. 在 Windows 上构建并安装与主机配套的采集组件。安装程序为当前用户注册 `Sunshine MAT PCM` 管理任务。[构建与安装说明](../tools/sonic-mat-live/README.md)
2. 在 Sunshine「音频 → 音频输出」中启用「MAT 音频（实验）」。转发 Windows 原生输出时选择 `mat_source = native`，并将对应播放端点配置为 Dolby Atmos for home theater。采集 48 kHz PCM 声道床时选择 `mat_source = bed`。`audio_sink` 可以是端点名称或 ID，留空时跟随默认输出。
3. 在客户端选用实时 MAT 后建立串流。已有会话占用音源时，主机返回可重试的 `503`。冷启动使用 12 秒预算，客户端从首次 MAT `DESCRIBE` 开始共等待 15 秒。

升级后，管理员可以运行 `tools/mat-capture/verify-install.ps1` 核对本次主机已应用的音源。bed/native 会核对任务动作、工作 DLL 和管理器进程，objects 会核对本次主机启动的采集器。服务停止时可指定 `-Offline -Source bed|native|objects` 核对离线安装。

「空间音频对象」按本次连接的扬声器和「在主机播放」设置选择桌面声卡。自动虚拟扬声器可以选中 Steam，也可以指定实体耳机。桌面静音或只有普通声音时，所选设备的 WASAPI 回环维持 MAT 音轨。出现唯一可用的动态对象流时，这条音轨开始传对象。游戏退出或有多个对象流同时活动时，音轨继续传桌面声音。

串流中恢复 MAT 时，主机会保留本次连接的音源和声卡。如果采集器仍在运行但桌面声音读取失败，恢复时会在同一声卡上重新取声，收到新的声音样本后才继续。空间对象采集进程由 Sunshine 在主机启动时拉起。如果整个采集进程退出，客户端重连仍会收到音源错误。采集器已建立状态通道时，状态页会保留它上报的首个失败原因。

随附的对象来源只提供渲染器标识。即使游戏单独指定 HDMI，只要它是唯一的对象流，也会被采纳。带有端点标识的来源按所选设备筛选。状态页分别显示当前传输的内容和桌面播放设备。

确认 MAT 编码组件缺失或不兼容时，自动模式可在建立连接时选择 Opus，强制 MAT 显示对应原因。已建立的 MAT 串流首先尝试恢复原管道。保存只更新待应用的设置，应用后由新启动的 Sunshine 发布生效配置。

端点或混音格式变化时，主机和支持恢复的客户端可在同一视频会话中切换音频代。恢复先尝试原管道，重新唤醒管理器和取得替换源共用 10 秒预算。主动停止采集会发送 EOS，客户端排空已缓存的音频。

主机状态可在 Web UI 或 `GET /api/mat/status` 查看。客户端根据播放头的实际推进报告播放和稳定状态。功放或回音壁的 Atmos 格式显示与实际听感需要在 HDMI 链路上验收。[共享协议源码](https://github.com/TzRay/moonlight-common-c)

「MAT 发包超时」可选 60、70、80、100、120 ms，默认 80 ms。这个时限同时用于等待发包完成和发包调度迟到，保存并应用后在下一次串流中生效。

<details>
<summary>早期手动对象采集版本的使用流程与验证记录</summary>

主机沿用外置采集器和 Sunshine 的实时音频会话。采集器接收混音前对象，交给独立
原生 MAT 编码器；Sunshine 接完整周期，经认证加密的实时音频通道发送。客户端
当前用 mock 接收端验证契约，实际 HDMI/eARC 播放另行验收。

## 使用入口

1. 使用安装版 Sunshine，安装目录须位于受保护的 Program Files 下。
   安装包随附采集器、对象 tap 和独立 worker，不需要另行构建或运行脚本。
2. 在 Windows Web UI 的音频/视频页开启「MAT 音频（实验）」，保存并应用。
   Sunshine 自动启动采集器；独立运行且权限不足时弹出 Windows 授权。
   安装服务已有所需权限时不重复提权。Dolby Access 按当前会话用户查询。

3. 客户端建立会话时重新协商。一个采集器只提供一个活动 MAT 租约；重连取得新
   会话和密钥，PLAY 前旧周期被清空。客户端退出释放租约，采集器可继续等待连接。
4. 关闭开关并应用、退出或重启 Sunshine，均通知所属采集器协作停止。
   主机意外退出也触发停止；新进程等待旧采集器退出，不强制杀死或卸载原生 DLL。
   授权取消、组件不兼容或采集器退出在状态中显示；修正后重新应用开关重试。

自动选择只接受唯一可确认的系统 audiodg；多个候选、身份不明或没有音频引擎时
拒绝自动采集，不遍历注入、不切换端点、不启动测试信号。组件版本限制沿用下文。
高级开发诊断仍可使用[显式管理工具](../tools/sonic-mat-live/README.md)，不属于用户操作流程。

主机只需 `mat_live = true`（默认关闭）。旧 `mat_live_pipe` / `mat_live_producer`
不再用于接入，Web UI 读取和保存配置时会去除它们。
状态自动更新，`GET /api/mat/status` 只读主机最近观测，不连接采集管道或占用租约。
保存的开关仍需应用后生效；首次会话连接前显示「等待空间音频」，释放后等待重新连接。
源就绪不代表设备播放验收。

自动入口只接受受信任的提升权限进程，程序必须来自 Program Files 下的
安装目录的 `tools/mat-capture/sunshine-plugin-mat-capture.exe`，逐级检查所有者、写权限与
重解析点；DLL 使用内容哈希命名，由采集器内置的哈希校验。仍兼容开发工具受保护的
`SunshineSonicMatLive/<exe-SHA256>/sunshine-plugin-mat-capture.exe` 部署。
随后仍检查管道服务端 PID、发布器/引擎创建时间和原生描述符；只有客户端协商 MAT
时才尝试连接。入口被冒充、未就绪或被占用时仍走现有协商失败/回退逻辑。

采集器尚未就绪、未配置或已被占用时，主机不提供 live profile；兼容客户端可在
ANNOUNCE 前选择普通音频。严格 MAT 请求被拒绝。已经选择 MAT 后源失败会结束
该会话，重连时重新协商，不在运行中的会话里替换音频编码。

## 主机约束

- 只接经过原生进程身份核对的本地采集源；mock/test 描述符不能作为生产输入。
- 配对采集器使用固定 8 个 encoder 槽位，允许不同空域与对象域并发回调。
  同一 encoder 的重叠 pass、pass 内 reset/destroy、容量耗尽或无效输入仍终止采集；回调不等待、
  不分配内存、不静默丢事件。实际编码仍只选择一个有对象的域。
- 版本、格式和时钟在开始前检查；逐周期仍校验 48 kHz 载波时钟、960 ticks、
  61,440 字节、连续序号和载波头。
- 队列有界，源停滞、数据缺口、发送超时或连接失败终止，不补静音、丢帧追赶或
  重放旧数据。失败不发送成功 EOS。
- 准备失败、读取失败、正常 EOS 和停止都会释放管道与进程句柄；故障原因保留到
  日志，供定位采集、身份、数据或连接问题。

当前对象桥仍限于一个对象 renderer、48 kHz/480 帧、至多 20 个完整输入对象，
支持动态对象和 7.1.4 的 12 个静态声道类型（包含 LFE）。静态声道不转换成动态对象；
同一静态声道多个来源暂不混音，缺失声道不补静音。不支持的静态类型、分段对象、
其他采样率和多个同时工作的 renderer 会拒绝；这不等于已支持
所有游戏。原生 ABI 与组件版本固定，构建成功不能证明其他系统版本可用。

## 系统组件版本

采集钩子和原生 worker 依赖 `audioeng.dll` 与 Dolby Access（`DolbyMatEnc.dll`、
`DolbyMatEngine.dll`）的未公开实现细节，只在
[`mat_compat.h`](../src/spatial_audio/mat_compat.h) 列出的已验证文件哈希上运行。
Windows 累积更新或 Dolby Access 商店更新改变这些文件后，MAT 不可用，普通音频不受影响：

- 采集工具的 Preflight/Start 先输出每个组件的 `COMPONENT` 行（版本、哈希、是否支持），
  未验证时以退出码 3 结束，不挂钩也不提权；管理入口提示附上这些行反馈，
  Status 显示 `Unsupported`。自动采集遇到不支持的组件时同样以退出码 3 结束，
  主机状态页显示错误及不支持的原因。
- Dolby Access 按包族名查找当前安装目录，商店更新版本号或安装到其他盘不需要改代码；
  只要 DLL 内容仍在已验证列表即可继续使用。worker 在 audiodg 内仍校验目录形状和哈希。
- 新版本须重新完成原生验收后，在 `mat_compat.h` 增加对应哈希。

## 验证

常规 CI 运行轻量主机契约、对象回调、IPC、管道和管理入口回归；客户端使用 mock，
不启动原生捕获、现场信号或完整 RTSP/视频会话。
扩展软件集成按需执行：

```powershell
./tests/mat-live/verify.ps1 -Output <全新目录> -Python <Python路径>
```

测试中的 mock 客户端复用协议解析器，覆盖正常结束、连接中断后新会话、取消、
源启动/读取失败、空流、时钟/格式/序号错误、停滞看门狗和资源释放。客户端应用
及手机输出不参与本轮开发。软件生成的载波形状数据只在测试中使用。

实时共享协议已通过 [common-c #40](https://github.com/qiin2333/moonlight-common-c/pull/40)
合入 `mic`（`24f23691a1c303e49cab9334414d35e023ba7f97`），主机随 master 固定到包含它的
`733025a254e6e166a4afb577cbe056c10257f950`。本地 AUTO6
在 ANNOUNCE 前选择 live7 或 Opus0；旧 codec4/5 明确拒绝。生产主机没有录制文件
输入，客户端应用保持 mock，不更新历史 Android 应用或其 shared 指针。

[当前测试入口](../tests/mat-live/README.md) 覆盖协议、管道、对象回调、管理入口和
生成数据的 UDP/FEC 回归。软件构建及 mock 验证不等于原生实采或硬件播放验收。
可用 `spatial-probe --emit --objects 2 --seconds 2 --endpoint <渲染端点> --verify-input <采集端点>`
验证带端点标识的对象筛选。改用 `--verify-renderer-input <桌面端点>` 可验证随附来源使用的单路选择逻辑。探针逐个比对位置和采样，并在对象结束后检查普通声音恢复。
真实游戏采集、主机重启后的串流重连及接收器的 Atmos 格式识别需要分别实测。

## 历史资料

清理前的完整版本 `be20f80bb8622b16ac6d45bbb339b1e9e55919cf` 已保存到
[归档分支 codex/mat-history-20261023](https://github.com/AlkaidLab/foundation-sunshine/tree/codex/mat-history-20261023)。
旧手机实验、有限回放、离线落盘、一次性探针、打包脚本和阶段报告仅在那里保留；
当前构建与测试不依赖归档目录。历史原生 MAT/RTSP/H.264 短测结果仍只对应当时版本。

独立 Sonic HRTF 入口、tap 及其专用测试另外保存在
[codex/mat-sonic-archive-20261023](https://github.com/AlkaidLab/foundation-sunshine/tree/codex/mat-sonic-archive-20261023)
（`d006e4b`）。当前仅构建 plugin 捕获入口，保留共用对象桥、原生 worker 和回归。

</details>
