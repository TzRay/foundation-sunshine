# 01　Windows 维护任务与 MAT 部署

先让管理员能确认“这就是要安装的版本”，再用同一份安装包验证 MAT。此方案处理 B2 和 B5 的部署脚本部分。Windows 上负责安装的任务与负责运行采集的任务各有职责。

## 维护任务如何改

2026-11-26 核对时，`Sunshine MAT Deployment` 以 Ray 的最高权限运行，构建输入可由普通已认证用户修改，任务用同一输入现场生成预期哈希。任务的执行权限有账户限制。已经确认的缺口是高权限安装接受了来源未经独立确认的内容。旧注册和部署脚本被本机 Git 排除，单独合并仓库改动无法更新已注册任务。

1. **先处置已安装任务。** 执行本批时，记录部署任务的主体、动作、已安装脚本版本，并停用 `Sunshine MAT Deployment`。bed/native 使用另一个任务 `Sunshine MAT PCM`。objects 由主机拉起采集器，允许这台机器没有管理任务。在替代流程通过验收后，再用受保护目录中的新版入口恢复部署能力。[管理任务安装核对脚本](../../../tools/sonic-mat-live/verify-install.ps1)
2. **将批准版本与候选文件分开保管。** 首版沿用 SHA-256。管理员从独立核验过的发布清单登记批准版本，将清单和部署入口存入普通用户只读的目录。工作区可以提供候选文件。高权限任务按批准清单逐一核对实际要安装的主程序、MAT 组件、脚本和 Web 资源。注册和更新入口使用安装参数解析路径，声卡取本机已应用配置。[现有哈希和目录权限检查](../../../tools/sonic-mat-live/deployment.ps1)
3. **校验即将生效的那份副本。** 先把清单列出的文件复制到管理员保护的暂存目录，核对该目录的所有者、写权限和每个文件的摘要。Web 资源在同一卷用完整版本目录切换，保留整目录旧副本，回退也换回整目录。将最终文件清单与批准版本比对到相对路径，能发现新旧版本互相残留的带哈希 JS/CSS。完整主机包将服务外层的 `tools/sunshinesvc.exe`、子进程 `sunshine.exe`、MAT 组件与 Web 目录列入同一份批准清单，两进程退出后一起切换，逐步失败时撤销已经切换的项。中途失败保留上一份完整版本及原配置。重新执行同一版本时复查已安装内容。回退也使用已批准的上一版清单。仅更新 MAT 组件时，旧版三单元清单仍可使用，维护任务入口放在被切换的目录之外。[安装脚本](../../../tools/sonic-mat-live/install-bed.ps1)

## 把部署脚本和实际组件对齐

- **四件套。** 运行包包含 `sunshine-audio-route.exe`、`sunshine-plugin-mat-capture.exe`、`sunshine-plugin-object-tap.dll`、`sunshine-sonic-mat-worker.dll`。让运行包检查和夹具共用这份名单。打包测试独立断言归档里确实有四件。缺文件用例继续真实省去一件，各负例按文件名选对象，避免往数组首位加路由工具后测错文件。[运行包检查](../../../tools/sonic-mat-live/deployment.ps1) · [现有夹具](../../../tools/sonic-mat-live/test-manage-live.ps1) · [归档测试](../../../tests/mat-live/package_test.cmake)
- **让配置实际生效。** `verify-managed-bed.ps1` 的 `Set-Setting` 目前只替换已有键，改为存在则替换、缺失则追加。保存原始字节和服务状态。首版采用现有 Windows 服务重启路径应用每次测试改动，包括恢复配置。用新主机的 PID、创建时间和目标音源匹配 `manager.json`，需要 `ready` 的步骤发出管理器请求。启动期间允许状态文件暂缺，旧实例的 `ready` 或 `error` 都不能结束本轮等待。[验证脚本](../../../tools/sonic-mat-live/verify-managed-bed.ps1) · [运行配置发布](../../../src/spatial_audio/mat_applied_config.h) · [管理器请求](../../../src/spatial_audio/mat_manager_control.h)
- **按安装前的服务状态验证。** `install-bed.ps1` 无论是否传 `-HostPackage` 都使用同一规则。服务原在运行就重启或重新启动，等本代已应用。服务原先停止且只要求安装时，做离线包和配置检查，结果写“已安装，待首次启动验证”。显式要求运行验证时才临时启动并在结束或失败时恢复停止状态。当前脚本对停止的主机也等待最多 30 秒，干净状态通常超时，残留 `ready` 另有误报成功的可能。[安装与回滚](../../../tools/sonic-mat-live/install-bed.ps1) · [管理器等待主机的分支](../../../tools/sonic-mat-live/bed_manager.cpp)
- **按音源核对组件。** `verify-install.ps1` 目前直接查询 `Sunshine MAT PCM`。托管 bed/native 的检查要求任务存在并核对动作与运行镜像。objects 检查主机拉起的采集器路径和身份，缺少该任务本身是允许状态。[管理任务检查](../../../tools/sonic-mat-live/verify-install.ps1) · [objects 启动入口](../../../src/main.cpp)

## 验收与交付

| 场景 | 可观察结果 |
| --- | --- |
| 已批准的完整包，以及同一版本再次安装 | 暂存副本和最终安装内容均匹配受保护清单。主机和管理任务报告的实际路径、版本可追溯。 |
| 工作区文件与批准清单不符、组件缺失或暂存复制未完成 | 安装在切换前结束，原版本可启动。隔离夹具覆盖这些情况。 |
| 版本 A 升级为带不同 JS/CSS 文件名的版本 B，再回退到 A | 升级后的目录逐项匹配 B，回退后逐项匹配 A，各版本独有文件只在对应版本出现。 |
| 配置原本缺少 `mat_live` 或 `audio_sink`，磁盘写入后还有旧状态文件 | 新键生效，脚本只接受本次主机的配置与状态。失败能恢复原始配置字节和服务状态。 |
| 服务运行或停止，各测有无 `-HostPackage`，并覆盖 objects 无管理任务 | 运行时认新实例。离线安装给出待启动结果。显式运行验证结束后还原原启停状态，objects 按对应模式通过核对。 |

从 Sunshine 根目录运行 `./tools/sonic-mat-live/test-manage-live.ps1 -Output ./build/mat-operator-review`，输出目录使用一个新名称。随后跑组件的 `mat_package` 测试。实际切换安装和重启服务安排在串流结束后，记录回退版本。源码交付和本机任务处置分别记结果。[Windows CI](../../../.github/workflows/main.yml) · [组件测试入口](../../../tests/mat-live/README.md)

下一批可独立开发[主机音源与声卡恢复](02-host-audio.md)、[视频纠错](03-video-fec.md)和[安卓播放器](04-mat-playback-recovery.md)。候选包通过本批流程安装。[自动码率与性能方案](05-abr-and-performance.md)在视频计数和播放器生命周期稳定后做联调。文中跨仓源码链接按三个仓库在本机平级放置的目录解析。
