# Sunshine 开发指南

Sunshine 是串流主机，负责采集电脑上的画面和声音、编码并发送给客户端，再把客户端的输入交给电脑。程序入口是 `src/main.cpp`。本机配套的 Android 客户端在同级目录 `../moonlight-vplus/`，Windows 主机服务从 `C:\Program Files\Sunshine` 运行。

## 代码入口

| 要改的功能 | 从哪里看 |
| --- | --- |
| 配对、连接和传输 | `src/nvhttp.cpp` 及 `src/nvhttp/` 处理配对和会话启动，`src/rtsp.cpp` 协商串流参数，`src/stream.cpp` 处理串流收发。 |
| 音视频采集与编码 | `src/audio.cpp`、`src/video.cpp` 是主流程，Windows 声卡和显示捕获实现在 `src/platform/windows/`。 |
| 配置与管理界面 | 配置定义和解析在 `src/config.h`、`src/config.cpp`，管理 API 在 `src/confighttp.cpp` 和 `src/confighttp/`。浏览器 WebUI 在 `src_assets/common/assets/web/`，Windows 桌面控制面板是独立子模块 `src_assets/common/sunshine-control-panel/`。 |
| Dolby MAT | Windows 采集工具在 `tools/sonic-mat-live/`，主机接入音源看 `src/spatial_audio/`，封包、发送与恢复看 `src/spatial_transport/`。 |

## Windows 构建与测试

新检出仓库时，在根目录运行 `git submodule update --init --recursive`。主机使用 MSYS2 UCRT64、CMake 3.25 或更高版本和 Ninja。本机可从 `.codex-tools/msys64/ucrt64.exe` 打开对应终端。Windows x64 默认还会构建 MAT 采集组件，需要 Visual Studio C++ x64 工具和 Windows SDK。[平台依赖清单](docs/building.md)

完整构建包含 WebUI。先按开发文档将 `foundation-ui` 放在同级目录 `../ds5-ui-m3e/`。在 UCRT64 终端用 `node -v` 核对 `.node-version`，用 `npm -v` 核对 `package.json` 的 `packageManager`，然后从仓库根目录构建。[中文开发文档](docs/zh-CN/development.md) · [CMake 预设](CMakePresets.json)

```bash
# 构建主机和 WebUI，输出到 build/
cmake --preset dev-win
cmake --build --preset dev

# 构建并运行 C++ 测试，输出到单独的 build-tests/
cmake --preset test-win
cmake --build --preset test-win
ctest --preset test-win
```

本机的 `build/` 里也有为其他工作树生成的构建目录。复用已有构建时，先看其 `CMakeCache.txt` 中的 `CMAKE_HOME_DIRECTORY` 指向哪份源码。

- **WebUI** 在根目录用 `npm ci` 安装依赖，`npm run dev-server` 启动开发服务器，`npm run build` 单独构建页面。改动后运行 `npm run lint:webui` 和 `npm run test:webui`。改了翻译再运行 `npm run i18n:validate`。
- **MAT** 构建测试后，用 `ctest --preset test-win -R '^mat_'` 跑主机、加密和模拟输出回归。采集工具有独立的软件测试，命令见 [MAT 测试说明](tests/mat-live/README.md)。

## 两端联调

`moonlight-common-c` 是两端共用的独立 Git 仓库。本机在平级目录 `../moonlight-common-c/` 修改和提交公共代码。`third-party/moonlight-common-c/` 是指向它的 Windows 目录联接，Moonlight V+ 的本地构建也读取同一批文件。[公共库开发指南](../moonlight-common-c/AGENTS.md)

- 在主仓库运行 `git -C ../moonlight-common-c status` 查看公共库改动。这两个本地工作树已跳过公共库的子模块更新，并对其 Git 索引项设置了 `skip-worktree`。CI 和普通检出仍使用各自锁定的提交，Sunshine 的锁定值用 `git rev-parse HEAD:third-party/moonlight-common-c` 查看。升级 CI 依赖时，在普通检出中更新该指针。[主机编译清单](cmake/sources/host.cmake)
- Sunshine 直接编译公共库的 `RtspParser.c`、`EndpointRefreshProtocol.c` 等文件，MAT 包格式也取自公共库的 `src/MatWire.h`。改协商或发包时，在 Sunshine 核对主机逻辑，在公共库核对客户端如何收包和重组，再到 Moonlight V+ 验证 Android 解码或播放。[客户端开发指南](../moonlight-vplus/AGENTS.md)
- 排查音频路由时，核对实际播放端点以及这次会话的 `audio_sink`、`virtual_sink` 和 `mat_source`。切换应用输出或重启服务会影响正在进行的串流，和用户协调操作时间。[MAT 主机说明](docs/MAT-HOST.md)
- 验证 Atmos 时，分别记录主机是否发出 MAT、客户端是否通过 HDMI 输出、回音壁显示的格式和实际听感。

## 协作习惯

优先用简单直接的方案。新增校验、兜底或兼容分支时，说清它在实际调用中防止哪个错误。向用户先用白话给出结论，必要时再展开。
