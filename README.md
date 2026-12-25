# Win11 Toggle Rounded Corners
A simple utility to disable window rounded corners on Windows 11

Build with CMake and several tweaks.

Based on https://github.com/rich-ayr/win11-toggle-rounded-corners.

Compiled pass on MinGW Clang/GCC and Visual Studio MSVC 2019/2022.

### Differences from upstream

- UAC Manifest
- Optional WARP mode using Zydis 4.0.0
- CMake build
- One daemon per session that re-applies the selected style after `dwm.exe` restarts
- Linux MinGW-w64 cross-build helpers for Cloud Agents

### Build on Windows

```bat
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Initialize the Zydis submodule first if needed:

```bat
git submodule update --init --recursive
```

### Build on Linux (MinGW-w64 cross compile)

Requires the POSIX MinGW thread model (`std::thread`), Ninja, and Wine for smoke tests.

```bash
bash scripts/cloud-agent-install.sh   # apt packages + Zydis submodule
bash scripts/build-mingw.sh           # Release PE32+ executable
```

Or configure manually:

```bash
cmake -S . -B cmake-build-mingw -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build cmake-build-mingw --parallel
```

Regression coverage for the MinGW path:

```bash
bash scripts/test-mingw-regression.sh
```

#### Wine notes

The cross-built `win11-toggle-rounded-corners.exe` is a 64-bit Windows GUI binary. Under Wine it prints the banner and options, then exits with `Failed to find dwm process.` because Desktop Window Manager is not present on Linux. That is the expected smoke-test result.

Ubuntu may suggest installing `wine32`. It is not required for this 64-bit executable; you can ignore the message.

### Installer

Choose disabled or small corners, automatic startup, and whether to keep the utility running after DWM restarts. The defaults are disabled corners, startup for all administrators, and daemon mode. The current-user option targets the administrator running setup. Standard accounts cannot run the elevated task.

The logon task runs on battery power and has no execution time limit. Uncheck automatic startup during setup to remove the existing task. **Run now** uses the same style and daemon choices. Upgrading or uninstalling stops daemons running from the installation path.

To package a single-configuration Windows build with Inno Setup 6.3 or newer, run `ISCC.exe setup.iss` from the repository root. The default executable directory is `build`. For other layouts, specify the directory containing the EXE, for example `ISCC.exe /DBuildDir=build\Release setup.iss`.

### Usage

Run elevated (UAC / administrator):

```text
win11-toggle-rounded-corners.exe --disable
win11-toggle-rounded-corners.exe --small
win11-toggle-rounded-corners.exe --enable
win11-toggle-rounded-corners.exe --small --daemon
win11-toggle-rounded-corners.exe --stop
```

With no arguments the utility toggles between disabled and default corners. `--small` selects a small radius and `--enable` restores the original radii. When combined, `--disable` takes priority over `--small`, which takes priority over `--enable`.

`--daemon` defaults to `--disable`. Starting the same daemon twice is harmless. Starting a different daemon mode replaces the existing preference in that session. Temporary DWM startup failures retry after 1, 2, 4, 8, then 15 seconds until successful. Permission and compatibility errors end the daemon.

`--stop` stops the daemon in the current session and leaves the current appearance and logon task in place. It succeeds even when no daemon is running. Only `--verbose` may accompany it.

`--no-patching` explicitly selects the WARP method for disabling or restoring corners. It is incompatible with `--small`. Use `--help` for the full option list.
