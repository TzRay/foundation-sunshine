# 05　自动码率、后台音频与性能验证

本批先修用户能看见的两个问题。静止桌面偶丢一个视频包会让码率骤降，快速切到后台后部分音频仍会从 HDMI 播放。主要涉及 B19、B20。自动码率的丢包计数依赖[视频纠错方案](03-video-fec.md)，直通音频的挂起与收尾依赖[播放器与恢复方案](04-mat-playback-recovery.md)。翻译和性能实验可以分别提交。

## 自动码率先改采样，再改前后台交接

1. **每个前台采样周期都记录遥测。** `StatsSampler` 每秒推进时间、解码帧数与帧号缺口的基线，即使本秒预期原包为零。独立处理两个无符号 32 位原包计数器的回绕。首次采样、换连接、解码器重建和前台恢复时重新建基线。分别记录 FEC 前的原包丢失、纠错后成功交付和已确认的交帧缺口。尚无后续帧号或丢帧通知时，整帧全丢仍可能不可观测。[采样器和本地控制器](../../../../moonlight-vplus/app/src/main/java/com/limelight/nvstream/http/AdaptiveBitrateService.kt) · [视频丢失的观测边界](03-video-fec.md)
2. **把丢包样本的可信度与反馈发送分开。** 前台即使流量很低，仍按 tick 给支持新版反馈的 Sunshine 发 RTT、解码 FPS 和有效的帧号缺口。扩展已有 ABR 能力与反馈 JSON，携带本窗口已观测的预期/丢失原包数及丢包样本是否可用于调档。主机继续记录遥测并按现有 10 秒节流检测前台应用。样本不足时，挂起由这组包数驱动的降档和稳定升档。缺失字段在旧主机会被当作 0，新客户端按已协商能力向它只发有意义的旧格式反馈。新主机要继续按原语义处理旧客户端的数值反馈。[V+ 反馈序列化](../../../../moonlight-vplus/app/src/main/java/com/limelight/nvstream/http/NvHTTP.kt) · [主机能力和反馈入口](../../../src/nvhttp/abr_api.cpp)
3. **低流量也要识别真实画面损失。** 20 个原包里丢 1 个是 5%，服务端普通分支在冷却允许时会降 10%。把 20 包/4 秒保留为对照，不作为发送反馈或所有拥塞判断的门槛。小样本且只有孤立的已恢复丢包、画面连续时保持码率。反复出现已确认的交帧缺口，并伴随丢包或网络质量恶化时，本地和服务端都能触发受冷却限制的降档，即使原包精确分母未知。对仅有连续传输缺帧的场景保留独立判据，并在下一次观察到有效帧时结算。暂时无法确定原因的单个帧号缺口只记诊断。把正常前后台切换、解码器重建产生的跳号排除在外。对高流量真实丢包保留及时响应。在相同轨迹上比较误降次数与拥塞响应时间，再定样本量、重复次数和窗口。[服务端规则和应用检测](../../../src/streaming/abr.cpp) · [检测与调档间隔](../../../src/streaming/abr.h)
4. **极速恢复时挂起 ABR。** 保留串流连接进入后台时停止采样和反馈，保存当时码率。回前台先重建采样基线。由 UI 发布一次性的原子重置标记，由提交视频的线程在首个接受的帧消费标记并写 `lastFrameNumber`，覆盖常规与 PyroWave 的早返回分支。累计统计继续保留。现有 `stop()` 会恢复初始码率并关闭执行器，留给会话真正结束时使用。把手动调码率与 ABR 决策串行处理，同一次切换前已经发出的反馈即使晚到，也不能覆盖用户后来选定的值。[前后台入口](../../../../moonlight-vplus/app/src/main/java/com/limelight/Game.kt) · [解码器与缺帧统计](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/video/MediaCodecDecoderRenderer.kt)

| 回归输入 | 应当看到的结果 |
| --- | --- |
| 静止时 10 个原包丢 1 个已恢复包，或每 4 秒 20 个原包丢 1 个且画面连续 | 保留原始观测。两种控制器都不因该模式反复降 10% 或 30%，也不因“未知”而升档。 |
| 活动画面一秒应收 100 包，丢 10 包 | 足量样本直接进入现有拥塞规则。分别在本地控制和服务端反馈模式检查实际码率与原因。 |
| 每秒只有 4 个原包，持续丢一半且出现帧缺口。另测已知部分零丢包、一个块完全缺失、下一帧出现跳号 | 已确认的视频损伤可以触发两端相同的拥塞政策，缺失块不捏造包数，采样器不会每 4 秒丢掉全部证据。 |
| 低流量桌面切到游戏，另测没有丢包可信度字段的旧端 | 新端每 tick 有遥测，服务端能在下一次既有的前台检查中发现切换。新旧协议都不会把一次未知窗口报告为“零丢包”。 |
| 长时间没有原包后恢复解码，或丢包计数器先于总包数回绕 | 恢复后 FPS 使用最近相邻两次采样的时间。分别回绕仍得到正确丢包率。现有测试中最后 500 ms 解出 25 帧，按新语义应为 50 fps。 |
| 极速恢复往返一次，期间手动调码率或有旧反馈尚未返回 | 后台没有 ABR 决策，前台第一帧建立新基线，后续丢帧照常计数。手动选择生效，退出串流仍按原有规则收尾。 |

在现有 JVM 测试中加入可控时钟、包计数器和可延迟返回的反馈接口，避免用实际等待制造竞态。同一组输入也送入 Sunshine 的 `abr_unit_tests` 检查冷却与码率结果，另在反馈 API 测试中检查新旧 JSON 以及实际反馈节奏。从 V+ 根目录运行 `.\gradlew.bat :app:testNonRootDebugUnitTest`。[采样与范围回归](../../../../moonlight-vplus/app/src/test/java/com/limelight/nvstream/http/AdaptiveBitrateRangeTest.kt)

## 后台音频按用户开关验收

`SmartAudioRenderer.pauseProcessing()` 目前只转发给 `AndroidAudioRenderer`。让每种实际输出都处理“后台音频”开关。开启时，极速恢复期间继续音频。关闭时，Opus 解码输出和直出 PCM 要能停止可听输出，前台从当前串流位置接上，不回放后台积存的声音。[渲染器分派](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/SmartAudioRenderer.kt)

直出 PCM 和 AC3 都有阻塞写及短写重试。先发布写线程可见的暂停状态，让写入入口与每次续写都检查它。再使在途写入可以退出，确认写线程停下后清理允许清理的缓冲，回前台从完整 PCM 帧或压缩帧边界开始。用可控 sink 分别返回部分长度、零和错误，检查没有续写旧数据，也没有把停止操作卡住。Android 允许跨线程 pause/stop 中断正在进行的写入并返回短写，因此也要测试暂停恰逢半帧写出的情况。[PCM 写入](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/PcmPassthroughRenderer.kt) · [AC3 写入](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/Ac3PassthroughRenderer.kt) · [Android AudioTrack 文档](https://developer.android.com/reference/android/media/AudioTrack#write%28byte%5B%5D,int,int,int%29)

AC3/IEC 和 MAT 直通需要单独验证。MAT 恢复协议以播放头前进判断成功，单独停止 `AudioTrack` 或随意丢载波可能引发持续重建。先在 SHIELD 验证所选渲染器能否**同时保持连接、确实静音、回前台从新边界接续**。若不能，这里有一项产品取舍。建议保留极速恢复的连接语义，将直通挂起设计成两端都能识别的暂停与恢复。若更看重尽快交付静音，可单独批准只在“关闭后台音频且使用该直通输出”时走现有 `BACKGROUND_RESUME` 重连，主机保留游戏，前台多一次握手。ABR 修复可以先合入。[游戏会话入口](../../../../moonlight-vplus/app/src/main/java/com/limelight/Game.kt) · [MAT 恢复协议](../../MAT-RECOVERY-C-20261108.md)

验收用同一个有连续测试音的游戏，逐一组合后台开关与各条音频路径，包括 Opus、直出 PCM、AC3/EAC3、AC3 的 IEC61937 模式和 MAT。记录后台是否听得见、前后音轨及恢复代次、回前台首个有声音的位置和重建次数。持续静音、恢复后没有补播、没有由后台暂停引起的恢复循环，三项同时通过才算该模式完成。

## 配置界面和安卓诊断

- **B5 翻译和搜索。** 分别运行版本自带的校验器，工作树、HEAD 和合并 `b514de6b` 都有 19/19 个待验语言失败，合并前第一父提交已有 16/19 失败。先补工作树新增的 7 个 MAT 键，再清累计缺项、中文 `index.startup_errors` 标记数量和 `input_activity_boost` 系列路径。当前 `labels.js` 的 20 种语言中，`config.mat_send_timeout_ms` 只有 en、zh、zh_TW 有独立条目，其余 17 种按键回退英文。将缺失的本地译文补入源语言文件后生成。实测德语界面取回英文标签，正常搜索索引已指向音频页。`matKeys` 未包含超时键，按其实际承担的首页位置与旧 display 深链分别测试，不应直接生成所有诊断用标签。运行 `npm run gen:config-index`、`npm run lint:webui`、`npm run test:webui` 和 `npm run i18n:validate`。本批先做到相对基准零新增错误，历史清理后全量通过。[校验器](../../../scripts/validate-i18n.js) · [生成标签](../../../src_assets/common/assets/web/config/settingsData/labels.js) · [设置位置与旧链接](../../../src_assets/common/assets/web/config/settingsData/index.js)
- **B20 安卓诊断。** 分块验证完整文件和选定范围的 SHA-256，再用固定长度的周期缓冲回放。保留循环回放、跳过开头和实际提交数据的摘要校验。60 秒载波文件约 184 MB，完整数组和范围副本在跳过零个周期时合计约 369 MB。用最大样本及截断文件检查结果与峰值内存。为仅支持 API 24 起的诊断路径加入口判断，补俄语的两条 MAT 资源。核实 32 位设备上 `decodedStreamFramePosition` 的读写线程，用同一所有者或同步后的快照传递完整的播放位置。JNI 建桥错误在方案 04 中随恢复处理。[诊断入口](../../../../moonlight-vplus/app/src/debug/java/com/limelight/binding/audio/MatCarrierDiagnosticActivity.java) · [安卓播放时钟](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/AndroidAudioRenderer.kt) · [俄语资源](../../../../moonlight-vplus/app/src/main/res/values-ru/mat_audio.xml)

## 性能改动逐项测量

先固定主机与 APK 版本、输入文件、串流参数和测量时长。每次只换一个候选改动，用相同输入比较处理时间的中位数与第 99 百分位、队列峰值、CPU 及输出完整性。性能改动各自保留回退点。

| 次序 | 改动和决定是否合入的证据 |
| --- | --- |
| O2　复用主机 MAT 周期缓冲 | 复用 61,440 字节的缓冲，把每 5 秒的同步诊断移到现有异步日志路径。记录稳定播放期间每周期的分配次数和最长读耗时，逐周期校验输出字节。[管道读入](../../../src/spatial_audio/mat_capture_reader.h) · [环形缓冲音源](../../../src/spatial_audio/stream_ring_source.h) · [管道诊断](../../../src/spatial_audio/native_mat_pipe_source.h) |
| O6　降低播放稳定后的 JNI 轮询 | 先完成方案 04。等待首次播放和 30 秒稳定确认时保留必要检查，收到稳定确认后改用状态变化唤醒。接入实际音轨死亡、焦点丢失和停止的通知，再减少轮询。记录稳定期每秒 JNI 次数，以及出错至上报的延迟。[公共库恢复线程](../../../../moonlight-common-c/src/AudioStream.c) |
| O9　缩短安卓载波转换和入队时间 | 在 SHIELD 用相同载波比较现有逐样本拼装与批量小端复制。记录输出摘要、CPU、GC、入队尾延迟、队列高水位及长期漂移。单独测试满缓冲时的等待策略，保留现有容量作对照。[JNI 桥接](../../../../moonlight-vplus/app/src/main/jni/moonlight-core/mat_carrier_bridge.c) · [载波播放器](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/MatCarrierPlayer.java) |
| O1、O3、O5　主机锁、空闲采集与设备探测 | 分别量实际锁等待、首个订阅者的就绪时间、RTSP 枚举声卡耗时。O3 的管道批量写入、空闲休眠是两个实验，后一项在方案 02 的等待输入和在途工作都能正确区分后再测，单独覆盖无租约、首连和重连时发布者的就绪条件。 |
| O4、O7、O8　视频路径、缓存池和加密 | 按分辨率核对 HDR 着色器的索引边界和输出，用跨缓冲边界的起始码检查 SSE 扫描结果，测 FEC 流水线的首包与整帧延迟。按实际队列占用、直方图和唤醒次数评估内存。无损交织的校验包快路径要保留 Debug 纠错验证。比较启停内核时间戳诊断的收包成本，只在实际走 PSA 的构建上测密钥缓存。 |

## 余项与跨仓交付

以下边界项按影响它的调用路径复核，通过小用例确定实际改动范围。

| 条目 | 先验证的情境 |
| --- | --- |
| B8　Windows 采集和管理器 | 未选用的非 48 kHz 设备是否影响正在采集的端点，中文系统错误能否正确写入诊断 JSON，管理器在清理失败后能否处理下一次请求。端点互斥量已接受 `WAIT_ABANDONED`。若持锁写入中途退出，重点检查共享区字符串的长度边界与记录完整性。 |
| B9　显示和配置 | 让显示采集在滤镜阶段提早退出，检查捕获和计时对象是否都释放。核对 objects/bed 选卡可见性、超时值从 API 到运行配置的处理、旧设置链接和离线虚拟设备的既有策略。 |
| B11、B14　音频计时 | 用可控时钟验证异常时间差、跨 5 秒统计窗口及更换音频代次时的计数。分别测试内核时间戳缺失和系统时间回拨，明确每个间隔归哪个窗口。[音频统计](../../../../moonlight-common-c/src/AudioStream.c) · [收包时间戳](../../../../moonlight-common-c/src/PlatformSockets.c) |
| B15　音频重排与协商 | 重放缺块、一个更旧的块迟到、最终确认跳块的次序，检查等待期限和 FEC 失败计数。另测异常 RTSP 字段与启动失败后的资源回收。连接入口已有 `VideoFecInterleavingEnabled` 复位。[音频重排](../../../../moonlight-common-c/src/RtpAudioQueue.c) |

- D1、D5 跟随协议和行为变更。扩展登记表写清协商字段、线格式、旧端行为。公共库先发布可检出的提交，再更新实际依赖它的主仓库锁定指针，最后从普通检出构建。路由、FEC、播放器和 ABR 测试随各自方案合入。[公共库扩展登记表](../../../../moonlight-common-c/docs/protocol-extension-registry.md) · [本机与 CI 的依赖约定](../../../AGENTS.md)
- D2 在 Sunshine 优先梳理 v1/v2 恢复状态中同名成员的所有权。拆大头文件前后对比典型文件的增量构建时间。D3 在公共库先按会话和恢复代次收拢状态，用重连测试证明旧状态没有带入下一次。
- D4 逐份更新采集、部署和测试说明中的过期步骤，按仓库核对行尾差异及本地诊断产物的归属。文档和整理工作独立提交。每个性能实验也单独提交，出现回归时可以保留已经验收的修复。
