# Win11 Toggle Rounded Corners

Choose square, small, or default window corners on Windows 11 x64. The optional daemon reapplies the selected style when Desktop Window Manager (DWM) restarts.

Based on [Rich Ayr's original utility](https://github.com/rich-ayr/win11-toggle-rounded-corners). This fork adds per-session daemon control, optional WARP support, and CMake builds for MSVC and MinGW-w64.

## Usage

Run from an elevated terminal.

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

In builds with WARP support, `--no-patching` explicitly selects the WARP method for disabling or restoring corners. It is incompatible with `--small`. Unknown options fail before any DWM access. Use `--help` for the full option list.

## Installer

Choose disabled or small corners, automatic startup, and whether to keep the utility running after DWM restarts. The defaults are disabled corners, startup for all administrators, and daemon mode. The current-user option targets the administrator running setup. Standard accounts cannot run the elevated task.

The logon task runs on battery power and has no execution time limit. Uncheck automatic startup during setup to remove the existing task. **Run now** uses the same style and daemon choices. Upgrading or uninstalling stops daemons running from the installation path.

## Building

Use CMake 3.21 or newer and a C++20 compiler with `std::format` support. WARP is enabled by default and uses the pinned Zydis and Zycore submodules. To build without either dependency, skip submodule initialization and configure with `-DENABLE_WARP=OFF`. This removes `--no-patching` from the help text and rejects it if supplied.

### Windows with Visual Studio 2022 or newer

```bat
git submodule update --init --recursive
cmake -S . -B build -A x64 -DMSVC_USE_STATIC_CRT=ON
cmake --build build --config Release
ISCC.exe /DBuildDir=build\Release setup.iss
```

The final step requires Inno Setup 6.3 or newer and writes the installer next to the executable. For single-configuration builds in `build`, run `ISCC.exe setup.iss`. The example links the MSVC runtime statically for distribution. Omit `-DMSVC_USE_STATIC_CRT=ON` for the default dynamic runtime.

Set the version in the `project()` declaration in `CMakeLists.txt`. CMake generates the CLI banner version and Windows version resources. Inno Setup reads the product version from the compiled executable.

### Linux with MinGW-w64

Requires the POSIX MinGW thread model (`std::thread`), Ninja, and Wine for smoke tests.

```bash
bash scripts/cloud-agent-install.sh   # apt packages + Zydis submodule
bash scripts/build-mingw.sh           # Release PE32+ executable
```

To skip Zydis, set `export ENABLE_WARP=OFF` before both commands. To configure manually, run the following commands after initializing submodules or add `-DENABLE_WARP=OFF` to the configure command.

```bash
cmake -S . -B cmake-build-mingw -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build cmake-build-mingw --parallel
```

Run the regression suite in a disposable checkout. It resets the submodule checkout, tests concurrent initialization, cross-compiles, installs and checks the CLI under Wine.

```bash
xvfb-run -a bash scripts/test-mingw-regression.sh
```

Wine lacks Windows DWM, so the one-shot test expects `Failed to find dwm process.`
