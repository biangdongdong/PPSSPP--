# PPSSPP 无障碍版

> 让看不见屏幕的人，也能自己玩完一部 PSP 文字冒险游戏。

本项目是 [PPSSPP](https://github.com/hrydgard/ppsspp) 的**非官方无障碍衍生版**：直接改 PPSSPP 源码，在模拟器内部取到对话文本并朗读，让全盲玩家不依赖读屏软件、不依赖 OCR 外挂、不依赖旁人，独立把一部文字 AVG 打穿。

**English**: An unofficial accessibility fork of PPSSPP that reads in-game dialogue aloud from inside the emulator, so blind players can finish text-heavy PSP games on their own.

---

## 为什么要改源码

外挂方案（截图 OCR + 进程读内存 + 外部 TTS）能跑原型，但天生有三个硬伤：多一层延迟、抓不准对话框位置、切场景就断。所以本项目直接改 PPSSPP：

- **取句在模拟器内部**：进程内拿到 guest 内存里的文本缓冲区，不跨进程、不靠截图。
- **阅读上下文在内部**：知道当前是对话页、剧本页还是选项页，判错的机会少。
- **TTS 复用系统能力**：Windows 走 SAPI，Android 走系统 TTS，macOS 走 AVSpeechSynthesizer。

## 现在做到哪一步

| 模块 | 状态 |
| --- | --- |
| 内存取句原理验证 | 已完成，真机出声 |
| 内置取句骨架（本仓库） | 已进 CMake、可编译，接管未完成 |
| 语音输出层（Speech / SpeechEngine） | 骨架就位，未接到实际文本流 |
| 剧本页 / 对话页 / 选项页判定 | 规划中 |
| OCR 兜底通道 | 原型可用，本仓库未接入 |
| Windows 便携版 + 安装版 | 未发布 |
| Android / macOS | 规划中 |

**当前这个仓库是开发中的源码，不是可下载使用的成品。** 能编译通过，但打开游戏不会自动朗读——那是接下来几个里程碑的事。

## 目录：无障碍相关代码在哪

```
Common/UI/Speech.cpp/.h             朗读总入口
Common/UI/SpeechEngine/             取句-判定-发声的分层实现
    Engine.cpp/.h                   调度
    Probe.cpp/.h                    内存取句探针
    PageModel.cpp/.h                页面模型（对话/剧本/选项）
    FeedBackend.cpp/.h              文本喂入
    VoiceOut.cpp/.h                 发声输出
    EnginePaths.cpp/.h              码表等资源路径
Common/TextJudge.cpp/.h             文本判定（有效句 / 噪声 / 标记）
GPU/Common/TextDrawProbe.cpp/.h     绘制阶段的文本探针
Windows/TextProbe.cpp/.h            进程内读 guest 内存采样
Windows/VirtualPad.cpp/.h           无障碍虚拟手柄
UI/AccessibilityScreen.cpp/.h       无障碍设置界面
UI/SpeechSettings.cpp/.h            朗读参数设置
```

## 构建（Windows）

需要 Visual Studio 2022（含 C++ 桌面开发工作负载，Build Tools 亦可）、CMake 3.20+、Python 3。

```powershell
cmake -B build-win64 -G "Visual Studio 17 2022" -A x64
cmake --build build-win64 --config Release
```

产物：`build-win64\Release\PPSSPPWindows.exe`。

注意两点：

- 需要 PPSSPP 的 `assets` 与预编译 `ffmpeg`，缺失时 CMake 会报错，这是上游的既有要求。
- 中文汉化游戏的码表（`JIS2UCS.BIN`）来自玩家自己的游戏镜像，本项目不分发。

## 三平台

| 平台 | 交付形态 | 状态 |
| --- | --- | --- |
| Windows | 便携版 zip + 安装版 setup | 开发中 |
| Android | APK | 规划中 |
| macOS | dmg | 规划中 |

三平台统一使用同一个名字：**PPSSPP 无障碍版**。iOS 不在计划内。

## 无障碍设计原则

- 只靠键盘能走完全部流程，不要求鼠标。
- 焦点落在哪，就读出哪；控件自带可访问名，不靠悬停提示。
- 信息不只靠颜色或图标传达。
- 朗读不做"逐字播报"，按句播报，可打断、可回溯。
- 正常视觉体验与无障碍体验同等对待：不为了朗读删掉画面信息。

## 与上游的关系

- 基线：PPSSPP **v1.20.4**，上游提交 `fa50bb1976065c4f8b1b47af227d367fe9771555`。
- 本仓库第一个提交就是该版本的原样快照，第二个提交是本项目的改动，可以直接 diff 出全部差异。
- 会持续跟随上游版本合并。
- 上游原有文档见 [README.PPSSPP.md](README.PPSSPP.md)。

## 许可证

GNU GPL v2，全文见 [LICENSE.txt](LICENSE.txt)。上游及第三方的版权与许可声明同样保留在该文件中，请一并阅读 [NOTICE.md](NOTICE.md)。

## 声明

本项目**不是** PPSSPP 官方项目，与 PPSSPP 作者及团队无隶属关系，不得以 PPSSPP 官方名义分发。项目不包含任何游戏 ROM、BIOS、商业字体或游戏资源。