#!/usr/bin/env bash
# Check submodule setup, cross-compilation, installation and CLI behavior.
set -euo pipefail
export ENABLE_WARP=ON

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

pass=0
fail=0

ok() {
  echo "PASS: $1"
  pass=$((pass + 1))
}

die() {
  echo "FAIL: $1" >&2
  fail=$((fail + 1))
}

require_cmd() {
  command -v "$1" >/dev/null 2>&1 || {
    echo "error: missing required command: $1" >&2
    exit 1
  }
}

require_cmd cmake
require_cmd ninja
require_cmd flock
require_cmd git
require_cmd wine
require_cmd x86_64-w64-mingw32-g++-posix

build_dir="${root}/cmake-build-mingw-regression"
install_prefix="${root}/output/mingw-regression"
rm -rf "${build_dir}" "${install_prefix}"

echo "== 1) Out-of-repo install + submodule ensure =="
# Start from a missing Zydis checkout, then invoke the helper and the
# cloud-agent install script while the caller's cwd is outside the repo.
git -C "${root}" submodule deinit -f deps/zydis >/dev/null 2>&1 || true
rm -rf "${root}/deps/zydis"
mkdir -p "${root}/deps/zydis"
(
  cd /tmp
  bash "${root}/scripts/lib/ensure-submodules.sh"
)
if [[ -f "${root}/deps/zydis/CMakeLists.txt" ]] \
  && [[ -f "${root}/deps/zydis/dependencies/zycore/CMakeLists.txt" ]]; then
  ok "ensure-submodules.sh succeeds when invoked from /tmp"
else
  die "Zydis/Zycore missing after out-of-repo ensure-submodules.sh"
fi

git -C "${root}" submodule deinit -f deps/zydis >/dev/null 2>&1 || true
rm -rf "${root}/deps/zydis"
mkdir -p "${root}/deps/zydis"
(
  cd /tmp
  bash "${root}/scripts/cloud-agent-install.sh"
)
if [[ -f "${root}/deps/zydis/CMakeLists.txt" ]] \
  && [[ -f "${root}/deps/zydis/dependencies/zycore/CMakeLists.txt" ]]; then
  ok "cloud-agent-install.sh checks out Zydis when invoked from /tmp"
else
  die "Zydis missing after out-of-repo cloud-agent-install.sh"
fi

echo "== 2) Concurrent submodule initialization =="
git -C "${root}" submodule deinit -f deps/zydis >/dev/null 2>&1 || true
rm -rf "${root}/deps/zydis"
mkdir -p "${root}/deps/zydis"
tmp_a="$(mktemp)"
tmp_b="$(mktemp)"
set +e
(
  cd /tmp
  bash "${root}/scripts/lib/ensure-submodules.sh"
) >"${tmp_a}" 2>&1 &
pid_a=$!
(
  cd /
  bash "${root}/scripts/lib/ensure-submodules.sh"
) >"${tmp_b}" 2>&1 &
pid_b=$!
wait "${pid_a}"
status_a=$?
wait "${pid_b}"
status_b=$?
set -e
if [[ "${status_a}" -eq 0 && "${status_b}" -eq 0 ]] \
  && [[ -f "${root}/deps/zydis/CMakeLists.txt" ]] \
  && ! grep -Eiq 'unable to create|index\.lock|Unable to create|another git process' "${tmp_a}" "${tmp_b}"; then
  ok "two concurrent ensure-submodules.sh callers both exit 0"
else
  echo "----- concurrent caller A (exit ${status_a}) -----" >&2
  cat "${tmp_a}" >&2 || true
  echo "----- concurrent caller B (exit ${status_b}) -----" >&2
  cat "${tmp_b}" >&2 || true
  die "concurrent submodule ensure failed or left Zydis unchecked out"
fi
rm -f "${tmp_a}" "${tmp_b}"

echo "== 3) Real cross-compile configure + cmake --install =="
cmake -S "${root}" -B "${build_dir}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="${root}/cmake/mingw-w64-x86_64.cmake" \
  -DCMAKE_INSTALL_PREFIX="${install_prefix}"
system_cmake="$(echo "${build_dir}"/CMakeFiles/*/CMakeSystem.cmake)"
cross="$(sed -n 's/^set(CMAKE_CROSSCOMPILING "\([^"]*\)").*/\1/p' "${system_cmake}" | head -1)"
if [[ "${cross}" == "TRUE" ]] \
  && grep -q 'set(CMAKE_SYSTEM_NAME "Windows")' "${system_cmake}" \
  && grep -q 'set(CMAKE_HOST_SYSTEM_NAME "Linux")' "${system_cmake}"; then
  ok "CMAKE_CROSSCOMPILING remains TRUE for the MinGW Windows toolchain"
else
  die "expected Linux-hosted Windows cross compile with CMAKE_CROSSCOMPILING=TRUE, got '${cross}'"
fi
if grep -Eq 'CMAKE_CROSSCOMPILING.*(OFF|FALSE|FORCE)' "${root}/cmake/mingw-w64-x86_64.cmake"; then
  die "toolchain still forces CMAKE_CROSSCOMPILING off"
else
  ok "toolchain file does not force CMAKE_CROSSCOMPILING off"
fi

if grep -R "RUNTIME_DEPENDENCIES" "${build_dir}/cmake_install.cmake" >/dev/null 2>&1; then
  die "cmake_install.cmake still contains RUNTIME_DEPENDENCIES under cross compile"
else
  ok "cross-compile install rule omits RUNTIME_DEPENDENCIES"
fi

cmake --build "${build_dir}" --parallel
cmake --install "${build_dir}" --prefix "${install_prefix}"
installed_exe="${install_prefix}/bin/win11-toggle-rounded-corners.exe"
if [[ -f "${installed_exe}" ]] && file "${installed_exe}" | grep -q 'PE32+ executable'; then
  ok "cmake --install places the PE executable without host runtime scanning"
else
  die "cmake --install did not produce ${installed_exe}"
fi

echo "== 4) Wine smoke (minimal product action) =="
export WINEDEBUG=-all
set +e
wine_help="$(wine "${installed_exe}" --help 2>&1)"
help_exit=$?
wine_disable="$(wine "${installed_exe}" --disable 2>&1)"
disable_exit=$?
wine_conflict="$(wine "$installed_exe" --small --no-patching 2>&1)"
conflict_exit=$?
wine_stop_conflict="$(wine "$installed_exe" --stop --daemon 2>&1)"
stop_conflict_exit=$?
wine_stop="$(wine "$installed_exe" --stop --verbose 2>&1)"
stop_exit=$?
wine_typo="$(wine "$installed_exe" --disbale 2>&1)"
typo_exit=$?
set -e
version="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build_dir/CMakeCache.txt")"
if [[ -n "$version" && $wine_help == *"Win11 Toggle Rounded Corners v$version"* ]] \
  && echo "${wine_help}" | grep -q -- '--daemon' \
  && echo "$wine_help" | grep -q -- '--small' \
  && echo "$wine_help" | grep -q -- '--stop' \
  && [[ "${help_exit}" -eq 0 ]]; then
  ok "Wine --help prints v$version banner with --daemon and exits 0"
else
  echo "${wine_help}" >&2
  die "Wine --help smoke failed (exit ${help_exit})"
fi
if echo "${wine_disable}" | grep -q 'Failed to find dwm process' \
  && [[ "${disable_exit}" -eq 1 ]]; then
  ok "Wine --disable exits 1 with the expected DWM-missing message"
else
  echo "${wine_disable}" >&2
  die "Wine --disable smoke failed (exit ${disable_exit})"
fi

if [[ $conflict_exit -eq 1 && $wine_conflict == *'--small cannot be combined with --no-patching'* \
   && $stop_conflict_exit -eq 1 && $wine_stop_conflict == *'--stop can only be combined with --verbose'* ]]; then
  ok "Incompatible options fail before accessing DWM"
else
  die "Unexpected conflict handling: $wine_conflict / $wine_stop_conflict"
fi
if [[ $typo_exit -eq 1 && $wine_typo == *'Unknown option: --disbale'* ]]; then
  ok "Misspelled options fail before toggling corners"
else
  die "Unexpected unknown option response: $wine_typo"
fi
if [[ $stop_exit -eq 0 ]]; then
  ok "Stopping an absent daemon succeeds"
else
  die "Wine --stop failed: $wine_stop"
fi

echo "== 5) Custom install prefix and WARP-free build =="
prefix_probe="${root}/output/mingw-prefix-probe"
rm -rf "${build_dir}" "${prefix_probe}"
cmake -S "${root}" -B "${build_dir}" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="${root}/cmake/mingw-w64-x86_64.cmake" \
  -DCMAKE_INSTALL_PREFIX="${prefix_probe}" -DENABLE_WARP=OFF
cached_prefix="$(awk -F= '/^CMAKE_INSTALL_PREFIX:PATH=/{print $2; exit}' "${build_dir}/CMakeCache.txt")"
if [[ "${cached_prefix}" == "${prefix_probe}" ]]; then
  ok "CMAKE_INSTALL_PREFIX from -D is preserved in the cache"
else
  die "expected CMAKE_INSTALL_PREFIX=${prefix_probe}, got '${cached_prefix}'"
fi

cmake --build "$build_dir" --parallel
cmake --install "$build_dir"
minimal_exe="$prefix_probe/bin/win11-toggle-rounded-corners.exe"
minimal_help="$(wine "$minimal_exe" --help 2>&1)"
if [[ $minimal_help == *'--small'* && $minimal_help != *'--no-patching'* ]]; then
  ok "WARP-free help lists only supported modes"
else
  die "Unexpected WARP-free help: $minimal_help"
fi
minimal_exit=0
minimal_error="$(wine "$minimal_exe" --no-patching 2>&1)" || minimal_exit=$?
if [[ $minimal_exit -eq 1 && $minimal_error == *'ENABLE_WARP=ON'* ]]; then
  ok "WARP-free build rejects --no-patching"
else
  die "Unexpected WARP-free mode response: $minimal_error"
fi

echo
echo "Regression summary: ${pass} passed, ${fail} failed"
if [[ "${fail}" -ne 0 ]]; then
  exit 1
fi
