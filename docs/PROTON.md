# Linux / Proton 适配说明

本 fork 在原版 Windows 实现之外，增加了一个原生 Linux 辅助程序，用于在 Steam Play（Proton/Wine）下把正在游玩的曲名同步到 Steam 好友状态。

## 原理

- 原版 `PresenceController.exe` 通过 Windows 版 `steamclient64.dll` 的私有接口发送状态。Proton 下游戏在 Wine 中运行，但没有 Windows 版 Steam 客户端进程，因此在 Wine 下加载该 DLL 会失败（`Steam interface unavailable` / `Presence locator audit failed`）。
- 新增 `PresenceController.bin`（`src/Linux/PresenceController.cpp`）：
  - 由 MelonLoader 插件通过 `C:\windows\system32\start.exe /unix` 启动为原生 Linux 进程；
  - 直接 `dlopen` Steam 原生的 `$STEAM_COMPAT_CLIENT_INSTALL_PATH/linux64/steamclient.so`；
  - 使用与 Windows 版相同的 `SteamClient020` / `CLIENTENGINE_INTERFACE_VERSION005` 私有接口和 `CMsgClientGamesPlayed` 协议发送游戏状态文本；
  - 通过游戏目录下的 `UserData/MuseDashSteamPresence/state/*` 文件与插件 IPC，协议与原版一致；
  - 自己从 `/proc` 定位 `MuseDash.exe` 的 Linux PID，保证发送的 game PID 是原生 Steam 认可的进程。
- 插件端（`src/Shared/SessionFiles.cs`、`PayloadRuntime.cs`）在检测到 `STEAM_COMPAT_INSTALL_PATH` / `STEAM_COMPAT_CLIENT_INSTALL_PATH` 且存在 `PresenceController.bin` 时走 Linux 分支；Windows 下仍回退到原 `.exe`。

## 构建（Linux）

需要 `g++`、`python3`、.NET 6 运行时、Roslyn `csc.dll`（可通过 `ROSLYN_CSC` 指定，脚本也会自动查找常见 SDK/Unity 路径），以及可用的 Wine 前缀来编译两个 Windows `.exe`（也可直接复用游戏目录里已安装的版本）。`MUSEDASH_GAME` 可指定游戏目录。

```bash
MUSEDASH_GAME="/path/to/Muse Dash" \
ROSLYN_CSC="/path/to/DotNetSdkRoslyn/csc.dll" \
bash scripts/build-linux.sh
```

产物在 `artifacts/bin/`：

- `MuseDashSteamPresence.dll`
- `MuseDashSteamPresence.Bootstrap.dll`
- `PresenceController.bin`
- `PresenceController.exe`
- `MuseDashPresenceSettings.exe`

## 部署

将新构建的 `MuseDashSteamPresence.dll`、`MuseDashSteamPresence.Bootstrap.dll` 和 `PresenceController.bin` 覆盖到游戏目录的对应位置（或让主 DLL 的嵌入式 payload 在启动时自动释放）。重启游戏后，可在 `UserData/MuseDashSteamPresence/state/<session>.log` 看到：

```text
Controller 0.5.6-linux.1 started; native Steam transport on Linux/Proton.
Presence locator: native Linux steamclient.so interfaces ready.
Submitted real Steam AppID 774171: Muse Dash : <曲名>
Confirmed real Steam AppID 774171: Muse Dash : <曲名>
```

若仍看到旧的 `PresenceController.exe`（`0.5.4-beta.1` / `Presence locator audit failed`），通常是游戏进程还在使用旧插件或旧 payload，确认三处文件已更新并完全重启游戏即可。
