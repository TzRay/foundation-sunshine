# 04　安卓 HDMI 播放器与 MAT 跨端恢复

先修 B17、B18、B16，让安卓能保留真正的音轨错误并可靠收尾。再修 B6、B7、B12、B13，使两端对“这一次恢复是成功、可重试还是必须停止”得出一致结果。播放器部分可与[Windows 音源](02-host-audio.md)同时开发。

## 安卓播放器

1. **让写线程能及时报告首错。** `offerMatCycle()` 目前持播放器锁，最长在满队列上等待 100 ms。让等待释放状态锁，在取得空位、写线程失败或停止时唤醒。入队前复核状态与输入序号。借出的缓冲槽在成功、超时、停止三条路径各只归还一次。写线程保存首错并唤醒生产者。结束通知与入队也要有先后次序。回归用门闩固定线程顺序，复现“音轨先失效，日志却写队列溢出”。[播放器](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/MatCarrierPlayer.java) · [现有 JVM 测试](../../../../moonlight-vplus/app/src/test/java/com/limelight/binding/audio/MatCarrierPlayerTest.java)
2. **关闭有明确结果。** 先记下媒体是否排空，再执行收尾，最后一次性发布终态。播放头查询失败后仍按音轨状态尝试暂停、清空、释放。只放弃本次取得的焦点，保存首个写入错误，并附上后续关闭错误。`cleanup()` 用 `finally` 清理已结束会话的引用。如果旧 writer 在 2 秒后仍存活，保留它的资源所有权。把“清理未完成”作为专用结果传进 `BridgeArInit`，显式设置 `MatAudioLifecycleFailed` 并调用 `LiBlockMatAudioRecovery()`，普通的建轨失败仍可按原因重试。Java 普通返回 `-1` 本身不会设置这两个状态。构造失败也要保留清理结果。[会话](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/MatPlaybackSession.java) · [JNI 生命周期](../../../../moonlight-vplus/app/src/main/jni/moonlight-core/callbacks.c)
3. **让建轨前的等待覆盖能力变化。** 收到 HDMI 连接通知后重新查询最小缓冲和直通能力。最小缓冲暂不可用、API 33+ 暂无 bitstream 支持、建轨时输出消失，均回到同一个等待循环。设备 ID 相同也要能重新查询能力。用设备变化唤醒，并在能力尚未就绪时做有间隔的复查，沿用现有 8 秒准备上限。永久不支持的输出到期报告最终查询结果。用户取消能立即结束等待。[设备变化与等待](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/MatHdmiDevices.java)
4. **让取消覆盖迟到的系统调用。** `requestAudioFocus()` 位于 `MatAudioTrackSink.prepare()` 内部。把可见的取消状态传给准备过程，建轨的阻塞调用返回后、申请焦点前检查。如果取消与取得焦点交错，在收尾时释放自己刚取得的资源。writer 在 `prepare()` 返回后、公布就绪和实际 `play()` 前也检查，避免已停止的旧音轨重新开始播放。[音轨准备和焦点](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/MatAudioTrackSink.java) · [writer 的就绪与播放](../../../../moonlight-vplus/app/src/main/java/com/limelight/binding/audio/MatCarrierPlayer.java)

## Sunshine 与公共库

| 问题 | 实现决定 |
| --- | --- |
| B6　新一代的 `PREPARE` 被 `FAIL(BLOCKED)` 覆盖 | 保留该代尚未发送的 `PREPARE`，随后再发终止原因。重复消息按同代同义合并，恢复线程和控制线程在同一锁下提交、取出消息。对端继续拒绝未知代次的消息。 |
| B6、B12　超时与失败回报 | 沿用从 `PREPARE` 开始的 **10 秒总预算**，覆盖换源、READY、新 UDP 身份和首次播放推进。`STABLE` 仍在持续播放 30 秒后报告。收到主机 FAIL 时记录来源，工作线程只做一次清理。本地清理新发现必须阻断的问题，才补发升级后的原因。 |
| B12　旧客户端缺少进度回调 | 在 RTSP 前通过 `AUDIO_RENDERER_CALLBACKS.capabilities` 声明支持播放进度，V+ JNI 在创建连接前填入。当前公共头的通用低位已用到 `0x100`，位 24–31 留给视频切片数。该渲染器能力选用高段空闲的 `0x00800000`（bit 23），合入公共库时复核占用，并按本地渲染器能力同步登记、公开头、JNI 和测试。该位只表示本地渲染能力。两端支持才选 v2，否则按现有能力选 v1。音频初始化时验证回调与声明相符，错误只上报一次。[公共 API 和位分配](../../../../moonlight-common-c/src/Limelight.h) |
| B7、B13　条件满足后仍在等待 | `MatSendProgress` 在同一锁下登记当前等待的完成包序号，发送方跨过该序号就通知。错误和关闭也唤醒等待者。保留取消检查。POSIX 的 `PltClearEvent` 用与 Set/Wait 相同的互斥量访问标志。v1 恢复循环处理事件时复查业务状态，覆盖“刚清除就收到新请求”的次序。 |
| B11、B12　回调生命周期与 ABI | 每代保存回调和上下文快照。`stop` 可中止播放，线程 join 后释放上下文。新注册入口显式传结构大小。提交顺序是公共库新增入口并迁移内部测试，然后让 V+ 的 JNI 注册与清理都使用新入口，再随锁定指针一起构建发布。旧符号只能安全地读取历史最小前缀 `cycle/end/context`。其余两项 `threadStart/progress` 由迁移后的调用方带大小传入。已编译的四或五字段调用方若依赖扩展功能，也需升级或匹配原库。 |

已发布、会无条件请求 v2 且缺进度回调的旧二进制，发出的版本号与正常 v2 对端相同。这种组合先按升级客户端公共库或连接仅提供 v1 的主机安排验收。若还要求仅更新主机就兼容它，需在 DESCRIBE 阶段取得显式进度能力，再决定是否提供 v2，同时验证现有 v2 客户端退回 v1 的影响。

协议能力和消息语义同步到公共库扩展登记表。JNI 建桥失败后即使已清掉异常，也要处理实际返回值和资源是否释放。用旧头文件编译的三字段调用方覆盖 ABI，再用新 JNI 和测试确认线程启动及播放进度回调真的被调用。[主机状态机](../../../src/spatial_transport/mat_audio_recovery.h) · [发送完成等待](../../../src/spatial_transport/mat_send_progress.h) · [客户端恢复](../../../../moonlight-common-c/src/AudioStream.c) · [RTSP 协商](../../../../moonlight-common-c/src/RtspConnection.c) · [扩展登记表](../../../../moonlight-common-c/docs/protocol-extension-registry.md)

**10 秒与 8 秒如何验收。** 主机先发布 `PREPARE`，再准备本地音源，客户端收到消息后即可准备 HDMI，两段耗时可以重叠。8 秒是本地建轨上限，代码注释记录了 SHIELD 冷开接近 5 秒的先例。可重试失败的冷却从 250 ms 逐步增至 5 秒。一次旧实录从首次写入到观察到播放头推进约 170 ms，只覆盖该段。联调按同一代次对齐两端事件，分别记换源、建轨、READY、START、UDP 确认、首次写入和 PLAYING。在 9.5 秒 READY 的夹具分别让 PLAYING 在总期限内外到达。主机现由 `poll()` 检查 confirming 超时，客户端同轮可能先标记 PLAYING，再检查超时。收消息和定时检查须按同一代次、同一单调时钟裁决，覆盖两种调度顺序。只有端到端数据表明预算造成误杀时，再共同修订主机、客户端和协议的上限。“确认至少再给 3 秒”会改变现有 10 秒约定，单改主机仍会被客户端超时。[10 秒契约及冷却阶梯](../../MAT-RECOVERY-C-20261108.md) · [换源与 READY 顺序](../../../src/stream.cpp) · [SHIELD 播放头实录](../../../build/mat-three-repair/shield-live-cold.log)

## 回归与实机验收

| 场景 | 通过条件 |
| --- | --- |
| 满队列时写线程先报错、播放头查询或关闭失败、首次建轨失败、旧线程延迟退出 | 保存首个具体错误。资源释放一次。已排空和关闭失败可分别查看。旧资源仍在时，新音轨创建次数为零。 |
| 旧 writer 在取消后才从建轨返回，Java 只返回数值错误，或 JNI 建桥返回空且无待处理异常 | 旧 writer 收尾并释放焦点，阻断类错误进入 JNI 屏障，既无第二条音轨也无错误重试。可以安全重试的失败保留其分类。 |
| 同 ID 的 HDMI 能力从不可用变可用、从未恢复、等待中取消 | 前者在 8 秒窗口内建轨一次。后两者分别得到有原因的超时或取消。低于 API 33 的分支也能处理最小缓冲暂不可用。 |
| 控制消息交错，另测第 9.5 秒才 READY，PLAYING 在第 9.9 秒或第 10.1 秒到达 | 客户端依次看到准备与终止，没有失败回声循环。用可控时钟验证 9.9 秒可成功，10.1 秒按当前契约超时。稳定播放的 30 秒独立计时。 |
| v1/v2 新旧端互连、协商前未声明进度、发送完成数不是 4 的倍数、并发 Set/Clear/Wait | 协商落在双方能力交集。无进度能力不会反复重建。等待者在真正达到目标时醒来。全局停止可退出。另测端点刷新与 MAT v2 同时发生，旧 UDP 身份无法推进新一代。 |

先跑 V+ 的 `:app:testNonRootDebugUnitTest`、公共库的 `mat-audio-recovery-tests`、`mat-recovery-negotiation-tests`、`endpoint-refresh-client-tests`，以及 Sunshine 的 `mat_live_host_tests`。公共库提交可检出后，再更新用到它的主仓库指针，用普通检出构建候选主机和 APK。[公共库恢复回归](../../../../moonlight-common-c/tests/MatAudioRecoveryTest.c) · [协商回归](../../../../moonlight-common-c/tests/MatRecoveryNegotiationTest.c)

用同一套候选版本跑 **Windows Sunshine → 家庭局域网 → SHIELD → Q900A**。保留同一个游戏，连续重连五次，每次确认主机收到本代新音源、SHIELD 播放头推进、测试音可听。再做一次 HDMI 冷唤醒和 30 分钟真实 4K60 串流，记录意外重建次数、首错、Q900A 面板格式和听感。正常链路目标为五次均成功、半小时零意外重建。此前半小时成功记录覆盖 SHIELD 本机 RTP 回环与真实 HDMI。本次实机验收补足 Windows 采集和局域网。有已知 MAT 测试片段时，按同一传输代次和区间核对主机载荷与客户端提交的摘要。验证 Atmos 时另记实际游戏是否产生对象、回音壁显示的格式及可听结果。[已有证据与验收边界](../../MAT-SOURCE-RESUME-HDMI.md)

播放器、协商能力、恢复消息分别提交。回退时使用成套的 APK 或主机安装包。兼容矩阵中通过的旧版对端可单独保留，便于定位一次回归来自哪一端。
