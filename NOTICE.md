# NOTICE

## 项目性质

「PPSSPP 无障碍版」是 PPSSPP 的**非官方**衍生版本，由个人开发者独立维护，与 PPSSPP 原作者 Henrik Rydgård 及 PPSSPP 团队没有隶属、赞助或背书关系。

本项目的名称、代码与发布物均不得被表述为「PPSSPP 官方版本」。

## 上游基线

- 项目：PPSSPP — https://github.com/hrydgard/ppsspp
- 版本：v1.20.4
- 上游提交：`fa50bb1976065c4f8b1b47af227d367fe9771555`
- 本仓库的第一个提交即该版本源码原样快照，未作任何修改。

## 本项目的改动范围

在基线上新增或修改 48 个文件，集中在以下三块：

1. **取句**：`Windows/TextProbe.cpp/.h`（进程内读 guest 内存）、`GPU/Common/TextDrawProbe.cpp/.h`（绘制阶段文本探针）、`Common/UI/SpeechEngine/Probe.cpp/.h`。
2. **判定与调度**：`Common/TextJudge.cpp/.h`、`Common/UI/SpeechEngine/Engine.cpp/.h`、`PageModel.cpp/.h`、`FeedBackend.cpp/.h`。
3. **发声与界面**：`Common/UI/Speech.cpp/.h`、`VoiceOut.cpp/.h`、`EnginePaths.cpp/.h`、`UI/AccessibilityScreen.cpp/.h`、`UI/SpeechSettings.cpp/.h`、`Windows/VirtualPad.cpp/.h`。

其余为接入改动：`CMakeLists.txt`、`Windows/main.cpp`、`Windows/MainWindow.cpp`、`Common/UI/Root.cpp`、`Common/UI/View.cpp/.h`、`UI/MainScreen.cpp`、`Core/Config.cpp/.h` 等。

## 许可证

本项目整体遵循 GNU General Public License version 2，全文见 [LICENSE.txt](LICENSE.txt)。

该文件同时包含以下第三方声明，均原样保留：

- PSPSDK 的 BSD 兼容版权声明
- 上游引用的其他第三方组件声明

按 GPLv2 要求，分发本项目的二进制时须同时提供对应源码；修改后的版本须以同一许可证发布。

## 不包含的内容

- 不包含任何 PSP 游戏 ROM 或镜像
- 不包含 PSP BIOS / 固件
- 不包含商业字体与游戏素材
- 不包含用于解码汉化游戏文本的码表文件（`JIS2UCS.BIN` 等，源自玩家自己的游戏镜像）

使用者需自备合法的游戏与固件。

## 商标

「PPSSPP」为其权利人的商标/名称，本项目仅在描述兼容关系时使用。「PlayStation Portable」「PSP」为 Sony Interactive Entertainment 的商标。