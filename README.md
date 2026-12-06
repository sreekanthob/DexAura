# DexAura

DexAura is a native Windows 11 x64 taskbar network speed meter. It shows live upload and download speeds and provides a dashboard for bandwidth history, per-app data usage, and screen time.

## Run DexAura

1. Download `DexAura-v1.14.0-win-x64.zip` from [GitHub Releases](https://github.com/sreekanthob/DexAura/releases).
2. Extract it to a folder you plan to keep. Run `DexAura.exe` to start the taskbar meter.
3. Open the dashboard from the tray icon or run `DexAura.exe --report`. Use **Start at sign-in** on the Settings page to control automatic startup.

DexAura and its collector are currently unsigned. Windows may show a publisher warning. The release includes a SHA-256 checksum.

The optional live per-app collector requires administrator approval when you enable it. Windows-provided app attribution may be incomplete. For optional Windows taskbar materials, see [ExplorerTAP setup](ExplorerTAP.SOURCE.md).

## Screenshots

The dashboard and Taskbar Studio screenshots use demo data and a sample taskbar.

![DexAura dashboard with sample network usage, screen time, and per-app totals](docs/images/dashboard-demo.png)

![DexAura Taskbar Studio showing the Liquid Glass preview, placement settings, and widget controls](docs/images/taskbar-demo.png)

## Build from source

Use Windows 11 x64 with an [x64 UCRT LLVM-MinGW toolchain](https://github.com/mstorsjo/llvm-mingw/releases) extracted locally. Point the build at the toolchain directory containing `bin`.

```powershell
.\build.ps1 -Toolchain 'C:\Tools\llvm-mingw'
```

The build writes `DexAura.exe` and `NetMeterCollector.exe` into the project directory. Add `-AppOnly` to build only the main executable.

## Usage notes

- Automatic taskbar placement targets the primary taskbar. The Start menu shortcut opens quick usage, which requires a visible meter. The tray icon or `--report` opens the full dashboard.
- DexAura uses the existing NetMeter settings and history when upgrading an earlier local installation.
- Third-party components have their own terms. See the [Liquid Glass notice](LiquidGlass.LICENSE) and [ExplorerTAP notice](ExplorerTAP.LICENSE.md). The repository has no project-wide license.
