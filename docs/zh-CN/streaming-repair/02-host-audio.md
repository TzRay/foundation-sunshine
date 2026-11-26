# 02　Windows MAT 音源重连与默认声卡恢复

本批修 B1、B3，以及 B8 中影响 objects 启动和诊断的部分。用户应当能开着 Sunshine 等待连接，断开后继续同一个游戏，最后拿回串流前使用的各张声卡。采集进程和声卡路由分两次提交，可以分别验证。

## 第一项提交　让 objects 可以重新取得音源

11 月 25 日的现场在发送 19 个 MAT 周期后读管道失败，当时已发送 1,144 个包，主机发送队列已清空。采集器最后的内部错误缺失。工作树里能独立触发的两个问题是等待选卡时的无输出超时，以及消费端队列满后导致整个采集器退出。[现场时间线](../../MAT-SOURCE-RESUME-HDMI.md)

1. **只在编码器应当产出时启动两秒看门狗。** 先建立 `DesktopPcmCapture`，在 `desktop->next()` 给出首个有效块时创建 `NativeSession`，把这个块送一次。选卡前 `desktop->input()` 为空，早到的对象量子从采集环读出后忽略。输入对象建立后才使用现有配对逻辑。[采集循环](../../../tools/sonic-mat-live/plugin_capture.cpp) · [WASAPI 读卡](../../../tools/sonic-mat-live/desktop_pcm_capture.h)
   切卡或读取失败会清掉 `source_`，已启动的编码器也会再次等不到输入。把“等待选卡或新 PCM”与“已收到足以产出一个周期的输入但 worker 无进展”分开计时。恢复有效输入时重设计时起点，连续提交不能反复刷新同一个未完成输出的期限。输入每轮 480 帧，正常阶段两轮对应一个 MAT 周期，还要分别处理预热、半周期和排空。按同一单位比较进度，持续有完整输入而无输出时依旧报错。[无输出检查](../../../tools/sonic-mat-live/native_session.h) · [输入和输出计数关系](../../../tools/sonic-mat-live/bed_probe.cpp)
2. **只中止跟不上的这次读取。** objects 和 bed 的输出队列满时，复用 native 输出已有的 `fail_budget` 和租约结束通知。记录队列水位、最后周期、读取端和首错。下一次连接从新的传输世代开始交付有效 MAT。编码器自身出错、输入合同损坏仍结束这次采集。[已使用的租约失败处理](../../../tools/sonic-mat-live/native_output_relay.h) · [管道发布者](../../../tools/mat-live/publisher.h)
3. **区分新连接、旧管道重用和换源。** 在实际准备音源处先检查子进程处于启动、运行还是已退出，再由一个调用者认领启动。新连接用 `acquire` 选择端点。流内恢复时，`Pipe::reuse` 仅用于仍存活的同一发布者与同一选卡通道，保留其身份断言。若子进程退出，让可重新准备的旧管道完整关闭，再走现有 `Pipe::acquire` 换源分支。也要处理旧管道刚返回可重用、发布者随后退出的竞争。在本次剩余恢复预算内重新认领同一目标端点，等待新 PCM，再核验新发布者的 PID、创建时间及传输代次。用户取消授权后等下一次明确操作。[子进程状态](../../../src/spatial_audio/mat_capture_process.h) · [选卡世代](../../../src/spatial_audio/mat_source_control.h) · [管道恢复分支](../../../src/spatial_audio/mat_pipe_recovery.h) · [主机恢复入口](../../../src/stream.cpp)
4. **留下能解释下一次断音的证据。** 在清理、二次超时或进程退出覆盖原因前，保留第一个失败步骤、相关 Win32 错误、主机与发布者身份、端点选择代次和最后周期。通过现有状态页区分源读取、编码和租约投递。桌面端点映射和互斥量使用与实际主机和采集账户匹配的访问权限，并覆盖交互用户与提权账户不同的情况。[端点通道](../../../src/spatial_audio/mat_desktop_endpoint.h) · [诊断接口](../../../src/confighttp/diagnostics.cpp)

## 第二项提交　让声卡交接可以撤销

按 Windows 普通、多媒体、通讯三个角色分别保存。比如旧会话正用 Steam，新会话要切 USB，第二个角色切换失败时，旧会话需要继续使用 Steam。此时直接恢复到最早的扬声器，会使仍在运行的会话失声。

- **交接前落盘，成功后换属主。** 扩展现有用户路由记录，保留已生效属主、每个角色的原设备和本次待切换目标。持同一把用户路由锁读取、保存和切换。交接失败且旧属主仍在时，把本次已改的角色退回交接前设备，恢复旧属主记录。旧属主已结束时，才按记录还原串流前设备。每次写回前重读当前端点，保留用户另行改选的角色。旧格式记录仍可用于还原一次。[路由状态](../../../src/platform/windows/audio_route_state.h) · [持久记录](../../../src/platform/windows/audio_route_journal.h) · [路由助手](../../../tools/sonic-mat-live/bed_route.h)
- **普通音频优先复用当前用户的路由助手。** 本机服务使用 LocalSystem，`BedRouteJournal` 的 HKCU 租约和 LocalAppData 锁属于交互用户。有 `sunshine-audio-route.exe` 时，PCM/Opus 与 MAT 都由该用户的助手切换、记账和释放，按同一把锁交接。关闭 `SUNSHINE_BUILD_MAT_CAPTURE` 或安装包缺少助手时，普通音频在取得路由前选用 `audio.cpp` 原有的进程内路径。沿用“在主机播放”的规则，切虚拟声卡前先用 `set_format()` 配置一次格式。串流持有指定设备且 `keep_sink_default` 开启时，由当前路由所有者在默认设备变化后切回指定设备。关闭时尊重用户手选，释放时只还原仍由本会话占用的角色。[构建开关](../../../cmake/dependencies/mat_capture.cmake) · [普通音频计划](../../../src/audio_sink_switch.h) · [Windows 声卡切换](../../../src/platform/windows/audio.cpp) · [用户日志和锁](../../../src/platform/windows/audio_route_journal.h) · [路由助手](../../../tools/sonic-mat-live/bed_route.h)
- **在登录或解锁事件本身触发恢复。** 服务封装已经收到 WTS 会话通知，同一控制台会话中的登录或解锁可以不重启 Sunshine。由服务记录该事件的 session ID，在工作线程取得对应用户和 SID，确认其用户注册表中有 `Lease` 后启动该用户的恢复助手。快速重复通知合并一次。独立运行的 Sunshine 在启动与下一次取得路由前也检查。首次无用户的 objects 采集在下一次音源准备时重试。[服务会话事件](../../../tools/sunshinesvc.cpp) · [MAT 路由生命周期](../../../src/spatial_audio/mat_desktop_route.h)
- **属主身份由启动助手的服务复查一次。** 助手先用 `PROCESS_QUERY_LIMITED_INFORMATION` 核对 PID 的创建时间与退出状态。遇 `ERROR_ACCESS_DENIED` 就以“属主不可核实”的专用退出码结束。启动助手的 SYSTEM 进程从该用户租约取得属主身份，复查一次。确认属主已退出或 PID 已复用时，由父进程再次启动助手，助手持锁核对仍是同一笔租约后还原。仍无法核实时保留记录并显示原因。测试同用户提权、PID 复用和属主仍存活三种情况。[属主判断](../../../src/platform/windows/audio_route_journal.h)
- **管道断开时保留真实原因。** 单次使用的新命名管道中，助手可以在服务端调用 `ConnectNamedPipe` 之前连接。本机隔离测试在连接前读到 Win32 536，随后直接收到了确认字节，客户端关闭后再读返回 109。继续验证应答字节及助手 PID，区分等候连接、已连但无数据和确认前已断开。遇到 `ERROR_BROKEN_PIPE` 尽早返回具体错误，同时让助手完成还原。[助手握手](../../../src/spatial_audio/mat_desktop_route.h) · [Windows 命名管道契约](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-connectnamedpipe)

## 验收

| 测试场景 | 通过条件 |
| --- | --- |
| objects 启用后空闲至少 5 秒再连，另测全程无客户端直接关闭 | 首次连接收到有效 MAT，首块输入只提交一次。空闲关闭得到正常退出。5 秒用于跨过现有 2 秒看门狗。 |
| 已正常出声后切卡失败，空闲超过两秒再选回有效端点。另测持续送足完整周期而 worker 停止输出 | 等待输入时采集器存活，恢复选卡后从新 PCM 起播。真停滞仍在规定时间报错，只有半个周期的输入不会误报。 |
| 读取端积满四个周期后再投递第五个，随后重连。另测采集子进程意外退出 | 前者仅该租约失败，后者只创建一个新子进程。两者均可在同一 Sunshine 进程内恢复。旧端点确认或旧发布者不能冒充新实例。 |
| 流内恢复时旧管道仍活、旧发布者已死、或在判定后才退出。助手提前连接或确认前断开 | 旧管道只认原发布者，新进程必须重新取源并确认新代次。提前连接正常完成，断开保留具体错误。 |
| Steam 转 USB 时第二个角色失败，旧会话继续播放 | 三个角色回到交接前状态。旧会话结束时，各角色回到其原设备，用户手动改选的角色保持其选择。 |
| PCM 异常退出、无人登录时启动、旧 PID 被复用、MAT 紧接 PCM | 用户登录后即使未开始新串流，也能拿回原设备。新流不会把上一流临时选的 Steam 记成原声卡。另测 Steam 原本就是用户默认设备。 |
| 用 LocalSystem 服务和同一用户的 MAT 助手连续切换，再用另一用户登录 | 前两次写入相同用户的日志并竞争同一把锁。另一用户的记录和默认设备不受影响。同 session 解锁且没有新串流也能还原。 |

在现有 `mat_bed_route`、`mat_native_relay`、`mat_live_host_tests` 和 `audio_sink_switch_unit_tests`中固定上述次序。声卡测试用内存设备和可控制的进程身份，再用 Windows 测试账户验证实际角色、权限和登录重试。[路由回归](../../../tools/sonic-mat-live/bed_route_test.cpp) · [主机音源回归](../../../tests/mat-live/host_test.cpp) · [普通音频回归](../../../tests/unit/test_audio_sink_switch.cpp)

首版先用[已核验的部署包](01-deployment.md)验证同一 Sunshine 实例内重连。Windows 默认声卡三角色与实际运行的采集、管理组件版本一同记录。SHIELD 端到端五次重连在[播放与恢复方案](04-mat-playback-recovery.md)统一验收。
