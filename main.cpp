#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>
#include <tlhelp32.h>

#include "version.h"
#ifdef ENABLE_WARP
#include "warp.hpp"
#endif

namespace {
enum class CornerMode { Toggle, Disabled, Small, Default };

struct Options {
  CornerMode mode = CornerMode::Toggle;
  bool daemon = false;
  bool stop = false;
  bool warp = false;
  bool help = false;
  bool verbose = false;
};

Options parse_options(int argc, char **argv) {
  Options options;
  bool disable = false;
  bool use_small = false;
  bool enable = false;
  struct Flag {
    std::string_view name;
    std::string_view description;
    bool &selected;
  };
  Flag const flags[]{
      {"help", "Show all available options.", options.help},
#ifdef ENABLE_WARP
      {"no-patching", "Use the WARP method explicitly. Incompatible with --small.", options.warp},
#endif
      {"verbose", "Enable verbose output.", options.verbose},
      {"disable", "Disable rounded corners. Takes precedence over --small and --enable.", disable},
      {"small", "Use small rounded corners. Takes precedence over --enable.", use_small},
      {"enable", "Restore default rounded corners.", enable},
      {"daemon", "Re-apply after DWM restarts. Defaults to --disable.", options.daemon},
      {"stop", "Stop this session's daemon without changing corner style.", options.stop},
  };

  for (int i = 1; i < argc; ++i) {
    std::string_view arg = argv[i];
    while (arg.starts_with('-')) arg.remove_prefix(1);
#ifndef ENABLE_WARP
    if (arg == "no-patching") throw std::invalid_argument("--no-patching requires a build with ENABLE_WARP=ON");
#endif
    auto flag = std::ranges::find(flags, arg, &Flag::name);
    if (flag == std::end(flags)) throw std::invalid_argument(std::format("Unknown option: {}", argv[i]));
    flag->selected = true;
  }
  if (options.help) {
    std::string_view program = argv[0];
    std::cout << program.substr(program.find_last_of("/\\") + 1) << " [options]\nOptions:\n";
    for (auto const &flag : flags) std::cout << std::format("  --{:<20}: {}\n", flag.name, flag.description);
    return options;
  }
  if (options.stop && (options.daemon || options.warp || disable || use_small || enable))
    throw std::invalid_argument("--stop can only be combined with --verbose");
  if (options.warp && use_small) throw std::invalid_argument("--small cannot be combined with --no-patching");

  if (disable) options.mode = CornerMode::Disabled;
  else if (use_small) options.mode = CornerMode::Small;
  else if (enable) options.mode = CornerMode::Default;
  else if (options.daemon) options.mode = CornerMode::Disabled;
  return options;
}

struct HandleGuard {
  HANDLE handle{nullptr};

  HandleGuard() = default;
  explicit HandleGuard(HANDLE value) noexcept : handle{value} {}
  HandleGuard(HandleGuard const &) = delete;
  HandleGuard &operator=(HandleGuard const &) = delete;
  HandleGuard(HandleGuard &&other) noexcept : handle{std::exchange(other.handle, nullptr)} {}
  HandleGuard &operator=(HandleGuard &&other) noexcept {
    if (this != &other) {
      reset();
      handle = std::exchange(other.handle, nullptr);
    }
    return *this;
  }
  ~HandleGuard() { reset(); }

  void reset(HANDLE value = nullptr) noexcept {
    if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    handle = value;
  }

  [[nodiscard]] HANDLE get() const noexcept { return handle; }
  explicit operator bool() const noexcept { return handle && handle != INVALID_HANDLE_VALUE; }
};

struct ModuleGuard {
  HMODULE module{nullptr};

  ModuleGuard() = default;
  explicit ModuleGuard(HMODULE value) noexcept : module{value} {}
  ModuleGuard(ModuleGuard const &) = delete;
  ModuleGuard &operator=(ModuleGuard const &) = delete;
  ~ModuleGuard() {
    if (module) FreeLibrary(module);
  }

  [[nodiscard]] HMODULE get() const noexcept { return module; }
  explicit operator bool() const noexcept { return module != nullptr; }
};

struct TransientError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void win_error(std::string_view operation, DWORD code = GetLastError()) {
  auto message = std::format("{} ({}): {}", operation, code, std::system_category().message(code));
  if (code == ERROR_PARTIAL_COPY || code == ERROR_BAD_LENGTH || code == ERROR_INVALID_PARAMETER || code == ERROR_NOT_READY)
    throw TransientError(message);
  throw std::runtime_error(message);
}

std::span<float> rounding_section(HMODULE module) {
  auto base = reinterpret_cast<std::byte *>(module);
  auto dos = reinterpret_cast<IMAGE_DOS_HEADER const *>(base);
  MEMORY_BASIC_INFORMATION headers{};
  if (!VirtualQuery(base, &headers, sizeof(headers))) win_error("Failed to query udwm.dll headers");
  if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < static_cast<LONG>(sizeof(*dos)) ||
      static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > headers.RegionSize)
    throw std::runtime_error("Invalid udwm.dll DOS header");

  auto nt = reinterpret_cast<IMAGE_NT_HEADERS64 const *>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
      nt->FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64) ||
      dos->e_lfanew + sizeof(*nt) + nt->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > headers.RegionSize)
    throw std::runtime_error("Invalid udwm.dll PE headers");

  auto sections = reinterpret_cast<IMAGE_SECTION_HEADER const *>(nt + 1);
  for (auto const &section : std::span(sections, nt->FileHeader.NumberOfSections)) {
    if (std::memcmp(section.Name, ".rdata\0", IMAGE_SIZEOF_SHORT_NAME) != 0) continue;
    auto const size = nt->OptionalHeader.SizeOfImage;
    if (section.VirtualAddress >= size || section.Misc.VirtualSize > size - section.VirtualAddress ||
        section.VirtualAddress % alignof(float) != 0)
      throw std::runtime_error("Invalid udwm.dll .rdata bounds");
    return {reinterpret_cast<float *>(base + section.VirtualAddress), section.Misc.VirtualSize / sizeof(float)};
  }
  throw std::runtime_error("Missing udwm.dll .rdata section");
}

uintptr_t find_module_base(DWORD pid) {
  HandleGuard snapshot{CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid)};
  if (!snapshot) win_error("Failed to snapshot DWM modules");
  MODULEENTRY32W entry{.dwSize = sizeof(MODULEENTRY32W)};
  if (!Module32FirstW(snapshot.get(), &entry)) {
    if (GetLastError() == ERROR_NO_MORE_FILES) throw TransientError("DWM modules are not ready");
    win_error("Failed to enumerate DWM modules");
  }
  do {
    if (_wcsicmp(entry.szModule, L"udwm.dll") == 0) return reinterpret_cast<uintptr_t>(entry.modBaseAddr);
  } while (Module32NextW(snapshot.get(), &entry));
  if (GetLastError() != ERROR_NO_MORE_FILES) win_error("Failed to enumerate DWM modules");
  throw TransientError("Failed to find udwm.dll module inside dwm.exe process!");
}

void enable_debug_privilege() {
  TOKEN_PRIVILEGES privilege{};
  privilege.PrivilegeCount = 1;
  privilege.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (!LookupPrivilegeValue(nullptr, SE_DEBUG_NAME, &privilege.Privileges[0].Luid)) win_error("LookupPrivilegeValue");
  HANDLE raw{};
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &raw)) win_error("OpenProcessToken");
  HandleGuard token{raw};
  if (!AdjustTokenPrivileges(token.get(), FALSE, &privilege, 0, nullptr, nullptr) || GetLastError() == ERROR_NOT_ALL_ASSIGNED)
    win_error("Failed to enable SeDebugPrivilege. Run as administrator");
}

template <typename T>
T read_value(HANDLE process, T const *ptr) {
  T value{};
  SIZE_T bytes{};
  if (!ReadProcessMemory(process, ptr, &value, sizeof(value), &bytes)) win_error("Failed to read DWM value");
  if (bytes != sizeof(value)) throw TransientError("Incomplete DWM read");
  return value;
}

template <typename T>
void write_value(HANDLE process, T *ptr, T value) {
  SIZE_T bytes{};
  if (!WriteProcessMemory(process, ptr, &value, sizeof(value), &bytes)) win_error("Failed to write DWM value");
  if (bytes != sizeof(value)) throw TransientError("Incomplete DWM write");
}

class WritableRadius {
  HANDLE process;
  float *address;
  DWORD original{};

 public:
  WritableRadius(HANDLE process, float *address) : process(process), address(address) {
    if (!VirtualProtectEx(process, address, sizeof(float), PAGE_READWRITE, &original)) win_error("Failed to unprotect radius");
  }
  WritableRadius(WritableRadius const &) = delete;
  WritableRadius &operator=(WritableRadius const &) = delete;
  void restore() {
    DWORD ignored{};
    if (!VirtualProtectEx(process, address, sizeof(float), original, &ignored)) win_error("Failed to restore radius protection");
    address = nullptr;
  }
  ~WritableRadius() {
    DWORD ignored{};
    if (address && !VirtualProtectEx(process, address, sizeof(float), original, &ignored))
      std::cerr << "Failed to restore radius protection: " << GetLastError() << '\n';
  }
};

struct Radius {
  float *address;
  float original;
  float previous;
};

constexpr float disabled_radius = 0.001f;
constexpr float small_radius = 4.f;

float target_radius(CornerMode mode, float original) {
  if (mode == CornerMode::Disabled) return disabled_radius;
  if (mode == CornerMode::Small) return small_radius;
  return original;
}

void set_radii(HANDLE process, uintptr_t base, HMODULE module, Options const &options) {
  auto mode = options.mode;
  std::vector<Radius> radii;
  for (auto &original : rounding_section(module)) {
    if (original != small_radius && original != 8.f) continue;
    auto offset = reinterpret_cast<uintptr_t>(&original) - reinterpret_cast<uintptr_t>(module);
    auto address = reinterpret_cast<float *>(base + offset);
    auto previous = read_value(process, address);
    if (previous != original && previous != disabled_radius && previous != small_radius)
      throw std::runtime_error("Unexpected DWM radius value. Check Windows compatibility.");
    radii.push_back({address, original, previous});
  }
  if (radii.empty()) throw std::runtime_error("No rounding constants found in udwm.dll. Check Windows compatibility.");
  if (mode == CornerMode::Toggle) {
    bool disabled = std::ranges::all_of(radii, [](auto const &r) { return r.previous == disabled_radius; });
    mode = disabled ? CornerMode::Default : CornerMode::Disabled;
  }

  // Read every target first so a failed write can be rolled back to the exact prior state.
  std::vector<Radius> changed;
  changed.reserve(radii.size());
  try {
    for (auto const &radius : radii) {
      auto value = target_radius(mode, radius.original);
      if (value == radius.previous) continue;
      if (options.verbose) std::cout << std::format("Writing {} to border radius {:#x}\n", value, reinterpret_cast<uintptr_t>(radius.address));
      WritableRadius writable(process, radius.address);
      changed.push_back(radius);
      write_value(process, radius.address, value);
      writable.restore();
    }
  } catch (...) {
    for (auto const &radius : changed) {
      try {
        WritableRadius writable(process, radius.address);
        write_value(process, radius.address, radius.previous);
        writable.restore();
      } catch (std::exception const &error) {
        std::cerr << "Failed to roll back radius: " << error.what() << '\n';
      }
    }
    throw;
  }
}

#ifdef ENABLE_WARP
void set_warp(HANDLE process, uintptr_t base, HMODULE module, Options const &options) {
  auto mode = options.mode;
  auto rva = locate_udwm_desktop_manager(module, options.verbose);
  auto manager = read_value(process, reinterpret_cast<desktop_manager_proto *const *>(base + rva));
  if (!manager) throw TransientError("DWM desktop manager is not ready");
  auto sharp = &manager->enable_sharp_corners;
  bool disabled = mode == CornerMode::Toggle ? !read_value(process, sharp) : mode == CornerMode::Disabled;
  write_value(process, sharp, disabled);
}
#endif

class SessionMutex {
  HandleGuard mutex;
  bool owned = false;

 public:
  explicit SessionMutex(wchar_t const *name) : mutex(CreateMutexW(nullptr, FALSE, name)) {
    if (!mutex) win_error("CreateMutex");
  }
  bool acquire(DWORD timeout) {
    auto result = WaitForSingleObject(mutex.get(), timeout);
    if (result == WAIT_TIMEOUT) return false;
    if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) win_error("Failed to wait for session mutex");
    owned = true;
    return true;
  }
  ~SessionMutex() {
    if (owned) ReleaseMutex(mutex.get());
  }
};

HandleGuard apply_rounded_corners(Options const &options) {
  using namespace std::chrono_literals;
  auto deadline = std::chrono::steady_clock::now() + 5s;
  DWORD pid{};
  do {
    auto window = FindWindowA("Dwm", nullptr);
    if (window && GetWindowThreadProcessId(window, &pid) && pid) break;
    if (options.daemon || std::chrono::steady_clock::now() >= deadline) throw TransientError("Failed to find dwm process.");
    std::this_thread::sleep_for(250ms);
  } while (true);

  // One-shot invocations can overlap a daemon re-applying after restart.
  SessionMutex update(L"Local\\Win11ToggleRoundedCorners.Apply");
  if (!update.acquire(5000)) throw TransientError("Timed out waiting for another corner update");
  DWORD access = PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE;
  if (options.daemon) access |= SYNCHRONIZE;
  HandleGuard process{OpenProcess(access, FALSE, pid)};
  if (!process) win_error("Failed to open dwm.exe process");
  if (options.verbose) std::cout << std::format("Found dwm.exe process, pid: {}.\n", pid);
  try {
    auto base = find_module_base(pid);
    ModuleGuard module{LoadLibraryExW(L"udwm.dll", nullptr, DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_SEARCH_SYSTEM32)};
    if (!module) win_error("Failed to map udwm.dll locally");
#ifdef ENABLE_WARP
    if (options.warp) {
      set_warp(process.get(), base, module.get(), options);
      return process;
    }
#endif
    set_radii(process.get(), base, module.get(), options);
  } catch (std::exception const &) {
    if (options.daemon && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0)
      throw TransientError("DWM exited while applying the preference");
    throw;
  }
  return process;
}

// Serialize commands, including the interval between stopping one mode and publishing its replacement.
bool start_or_stop(SessionMutex &owner, HandleGuard &stop, HandleGuard &mode_marker, Options const &options) {
  SessionMutex command(L"Local\\Win11ToggleRoundedCorners.Command");
  if (!command.acquire(15000)) throw std::runtime_error("Timed out waiting for another daemon command");
  // Setup can also signal an installed daemon in another logged-in session.
  DWORD session{};
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) win_error("Failed to identify session");
  auto stop_name = std::format(L"Global\\Win11ToggleRoundedCorners.Stop.{}", session);
  auto marker = std::format(L"Local\\Win11ToggleRoundedCorners.Mode.{}.{}", static_cast<int>(options.mode), options.warp);
  if (!owner.acquire(0)) {
    if (!options.stop) {
      HandleGuard same_mode{OpenEventW(SYNCHRONIZE, FALSE, marker.c_str())};
      if (same_mode) return false;
      if (GetLastError() != ERROR_FILE_NOT_FOUND) win_error("Failed to query daemon mode");
    }
    HandleGuard existing{OpenEventW(EVENT_MODIFY_STATE, FALSE, stop_name.c_str())};
    if (existing) {
      if (!SetEvent(existing.get())) win_error("Failed to signal daemon");
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
      win_error("Failed to open daemon stop event");
    }
    if (!owner.acquire(10000)) throw std::runtime_error("Timed out stopping daemon");
  }
  if (options.stop) return false;
  stop.reset(CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str()));
  if (!stop || !ResetEvent(stop.get())) win_error("Failed to initialize daemon stop event");
  mode_marker.reset(CreateEventW(nullptr, TRUE, FALSE, marker.c_str()));
  if (!mode_marker) win_error("Failed to publish daemon mode");
  return true;
}

void run_daemon(Options const &options, HANDLE stop) {
  DWORD delay = 1000;
  for (;;) {
    HandleGuard process;
    try {
      process = apply_rounded_corners(options);
    } catch (TransientError const &error) {
      std::cerr << error.what() << " Retrying in " << delay / 1000 << "s.\n";
      auto result = WaitForSingleObject(stop, delay);
      if (result == WAIT_OBJECT_0) return;
      if (result != WAIT_TIMEOUT) win_error("Failed to wait during daemon retry");
      delay = std::min(delay * 2, 15000UL);
      continue;
    }
    delay = 1000;
    if (options.verbose) std::cout << "Daemon mode: waiting for dwm.exe to restart...\n";
    HANDLE handles[]{stop, process.get()};
    auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (result == WAIT_OBJECT_0) return;
    if (result != WAIT_OBJECT_0 + 1) win_error("Failed to wait for DWM restart");
  }
}

}  // namespace

int main(int argc, char **argv) try {
  std::cout << "Win11 Toggle Rounded Corners v" APP_VERSION "\nCopyright (C) 2024 oberrich, sfc9982, MIT License\n\n";
  auto const options = parse_options(argc, argv);
  if (options.help) return 0;
  if (!options.stop) enable_debug_privilege();
  if (options.daemon || options.stop) {
    SessionMutex owner(L"Local\\Win11ToggleRoundedCorners.Owner");
    HandleGuard stop, mode_marker;
    if (start_or_stop(owner, stop, mode_marker, options))
      run_daemon(options, stop.get());
  } else {
    apply_rounded_corners(options);
    std::cout << "Rounded corner preference applied.\n";
  }
  return 0;
} catch (std::exception const &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
