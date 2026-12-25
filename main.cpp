#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <concepts>
#include <cstdio>
#include <cstring>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>
#include <tlhelp32.h>

#include "Zydis/Zydis.h"
#include "llvm_56379_workaround.hpp"

struct Option {
  std::wstring_view name{};
  std::wstring_view desc{};
  bool value{};
};

namespace oberrich::detail {
using namespace std::string_view_literals;
static constexpr Option help_option{L"help"sv, L"Shows all available options."sv};

static bool verbose_enabled{};
}  // namespace oberrich::detail

inline void set_verbose(bool enabled) noexcept { oberrich::detail::verbose_enabled = enabled; }

inline bool get_verbose() noexcept { return oberrich::detail::verbose_enabled; }

inline void verbose(auto &&...args) {
  if (get_verbose()) (std::cout << ... << std::forward<decltype(args)>(args));
}

template <std::size_t N>
struct ProgramOptions {
  explicit ProgramOptions(auto &&...opts)
      : argc{0},
        argv{CommandLineToArgvW(GetCommandLineW(), &argc)},
        command{argv && argc > 0 ? argv[0] : L""},
        program_name{command.substr(std::size(command) - std::ranges::distance(command | std::views::reverse |
                                                                               std::views::take_while([](auto const c) constexpr noexcept {
                                                                                 return c != L'/' && c != L'\\';
                                                                               })))},
        options{std::array{oberrich::detail::help_option, std::forward<decltype(opts)>(opts)...}} {
    using namespace std::string_view_literals;

    if (!argv) throw std::runtime_error("Failed to parse command line.");

    constexpr auto trim_and_wrap = [](std::wstring_view str) constexpr noexcept {
      constexpr auto is_dash = [](auto const c) constexpr noexcept { return c == L'-'; };
      return static_cast<std::wstring_view>(str | std::views::drop_while(is_dash));
    };

    for (auto const arg : std::span{argv + 1, argv + argc} | std::views::transform(trim_and_wrap)) {
      for (auto &option : options) {
        if (option.name == arg) option.value = true;
      }
    }

    constexpr std::wstring_view program_name_friendly{L"Win11 Toggle Rounded Corners"sv};
    constexpr std::wstring_view version{L"v1.4"sv};
    constexpr std::wstring_view license{L"MIT License"};
    constexpr std::wstring_view copyright_year{L"2024"sv};
    constexpr std::wstring_view author{L"oberrich, sfc9982"sv};

    std::wcout << std::format(L"{} {}\nCopyright (C) {} {}, {}\n\n"sv, program_name_friendly, version, copyright_year, author, license);

    if (std::as_const(*this)[L"help"sv].value) print_help();
  }

  ProgramOptions(ProgramOptions const &) = delete;
  ProgramOptions &operator=(ProgramOptions const &) = delete;

  ~ProgramOptions() {
    if (argv) LocalFree(argv);
  }

  template <typename ValT>
  [[nodiscard]] constexpr std::optional<std::reference_wrapper<ValT>> get(std::wstring_view name) const {
    if (auto result = std::ranges::find_if(options, [name](auto const &option) constexpr noexcept { return option.name == name; });
        result != std::end(options))
      return {*result};
    return {};
  }

  constexpr Option &operator[](std::wstring_view name) { return get<Option>(name).value().get(); }
  constexpr Option const &operator[](std::wstring_view name) const { return get<Option const>(name).value().get(); }

  void print_help() const {
    using namespace std::string_view_literals;
    std::wcout << std::format(L"{} [options]\nOptions:\n"sv, program_name);
    for (auto const &option : options) std::wcout << std::format(L"  --{: <20}: {}\n"sv, option.name, option.desc);
    std::wcout << L'\n';
  }

  int argc{};
  LPWSTR *argv{};
  std::wstring_view command;
  std::wstring_view program_name;
  std::array<Option, N> options;
};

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

template <typename... Options>
ProgramOptions(Options...) -> ProgramOptions<sizeof...(Options) + 1>;

namespace detail {
static inline bool assert_status(ZyanStatus status, std::source_location const location = std::source_location::current()) {
  if (ZYAN_FAILED(status))
    throw std::runtime_error(std::format("{}({}): assertion failed with status {:#x}", location.file_name(), location.line(), status));
  return ZYAN_SUCCESS(status);
}
}  // namespace detail

enum struct DecoderStatus : bool { kDone = false, kNext = true };

struct Instruction : ZydisDecodedInstruction {
  DecoderStatus follow() {
    if (auto target = calc_abs())
      address = target - length;
    else
      detail::assert_status(ZYAN_STATUS_INVALID_ARGUMENT);
    return DecoderStatus::kNext;
  }

  ZyanU64 calc_abs(std::size_t n = 0u) {
    if (n >= ZYDIS_MAX_OPERAND_COUNT_VISIBLE) detail::assert_status(ZYAN_STATUS_INVALID_ARGUMENT);

    ZyanU64 absolute{};
    detail::assert_status(ZydisCalcAbsoluteAddress(this, &operands[n], address, &absolute));
    return absolute;
  };

  ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT_VISIBLE];
  ZyanU64 address;
};

template <typename T>
concept DecoderCallback = std::invocable<T, Instruction &> && std::convertible_to<std::invoke_result_t<T, Instruction &>, DecoderStatus>;

struct Decoder : ZydisDecoder {
  Decoder()
      : ZydisDecoder_() {
    detail::assert_status(ZydisDecoderInit(this, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64));
  }

  static ZyanStatus ZydisDecoderDecodeFull(ZydisDecoder const *decoder, void const *buffer, ZyanUSize length,
                                           ZydisDecodedInstruction *instruction, ZydisDecodedOperand *operands) {
    if (!decoder || !instruction || !operands) {
      return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    if (!buffer || !length) {
      return ZYDIS_STATUS_NO_MORE_DATA;
    }

    if (decoder->decoder_mode[ZYDIS_DECODER_MODE_MINIMAL]) {
      return ZYAN_STATUS_MISSING_DEPENDENCY;
    }

    ZydisDecoderContext context;
    ZYAN_CHECK(ZydisDecoderDecodeInstruction(decoder, &context, buffer, length, instruction));

    ZyanU8 const count = instruction->operand_count_visible;

    if (!count) {
      return ZYAN_STATUS_SUCCESS;
    }

    return ZydisDecoderDecodeOperands(decoder, &context, instruction, operands, count);
  }

  void disassemble(ZyanU64 address, DecoderCallback auto &&callback) {
    Instruction instrn{};
    instrn.address = address;

    while (detail::assert_status(
        Decoder::ZydisDecoderDecodeFull(this, reinterpret_cast<ZyanU8 const *>(instrn.address), 32, &instrn, instrn.operands))) {
      if (callback(instrn) == DecoderStatus::kDone) return;

      instrn.address += instrn.length;
    }
  }
};

struct Formatter : ZydisFormatter {
  Formatter()
      : ZydisFormatter_() {
    detail::assert_status(ZydisFormatterInit(this, ZYDIS_FORMATTER_STYLE_INTEL));
    detail::assert_status(ZydisFormatterSetProperty(this, ZYDIS_FORMATTER_PROP_IMM_SIGNEDNESS, ZYDIS_SIGNEDNESS_AUTO));
  }

  std::string_view operator()(ZydisInstructionCategory const category) const noexcept { return {ZydisCategoryGetString(category)}; }
  std::string_view operator()(ZydisRegister const register_) const noexcept { return {ZydisRegisterGetString(register_)}; }
  std::string_view operator()(ZydisMnemonic const mnemonic) const noexcept { return {ZydisMnemonicGetString(mnemonic)}; }
  std::string_view operator()(ZydisISASet const isa_set) const noexcept { return {ZydisISASetGetString(isa_set)}; }
  std::string_view operator()(ZydisISAExt const isa_ext) const noexcept { return {ZydisISAExtGetString(isa_ext)}; }

  std::string operator()(ZydisDecodedInstruction const &instrn, ZydisDecodedOperand const *operands, ZyanU64 const address) const {
    static auto constexpr kMaxChars = 256;
    auto buffer = std::make_unique<char[]>(kMaxChars);
    ZydisFormatterFormatInstruction(this, &instrn, operands, instrn.operand_count_visible, buffer.get(), kMaxChars, address, ZYAN_NULL);
    return std::format("  {:#x}: {}", address, buffer.get());
  }

  std::string operator()(Instruction const &instrn) const { return (*this)(instrn, instrn.operands, instrn.address); }
};

struct desktop_manager_proto {
  [[maybe_unused]] void *unknown0[3];
  [[maybe_unused]] uint8_t unknown1[2];
  [[maybe_unused]] bool rounded_shadow_enabled;
  bool enable_sharp_corners;
  [[maybe_unused]] bool enable_rounded_corners;
};

static_assert(offsetof(desktop_manager_proto, enable_rounded_corners) == 0x1C, "alignment issues (wrong arch)");

std::optional<std::ptrdiff_t> locate_udwm_desktop_manager() {
  ModuleGuard udwm_dll{LoadLibraryExW(L"udwm.dll", nullptr, DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_SEARCH_SYSTEM32)};
  if (!udwm_dll) return {};

  auto const dwm_client_startup = reinterpret_cast<uint64_t>(GetProcAddress(udwm_dll.get(), MAKEINTRESOURCE(101)));
  if (!dwm_client_startup) return {};

  struct DynamicData {
    ZyanU64 instance{};
    bool found_create{};
  };
  DynamicData dyn_data{};

  Formatter formatter{};
  Decoder decoder{};
  decoder.disassemble(dwm_client_startup, [&formatter, &dyn_data](Instruction &instrn) -> DecoderStatus {
    if (instrn.mnemonic == ZYDIS_MNEMONIC_RET) throw std::out_of_range("Failed to disasm: Reached end of function");

    verbose(formatter(instrn), '\n');

    if (!dyn_data.found_create && instrn.mnemonic == ZYDIS_MNEMONIC_CALL) {
      dyn_data.found_create = true;
      return instrn.follow();
    }

    if (auto const &op0 = instrn.operands[0];
        instrn.mnemonic == ZYDIS_MNEMONIC_MOV && op0.type == ZYDIS_OPERAND_TYPE_MEMORY && op0.mem.segment == ZYDIS_REGISTER_DS) {
      dyn_data.instance = instrn.calc_abs();
      return DecoderStatus::kDone;
    }

    return DecoderStatus::kNext;
  });

  if (!dyn_data.instance || !dyn_data.found_create) return {};

  return static_cast<std::ptrdiff_t>(dyn_data.instance - reinterpret_cast<ZyanU64>(udwm_dll.get()));
}

enum class CornerMode { Toggle, Disabled, Small, Default };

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

void set_radii(HANDLE process, uintptr_t base, CornerMode mode) {
  ModuleGuard module{LoadLibraryExW(L"udwm.dll", nullptr, DONT_RESOLVE_DLL_REFERENCES | LOAD_LIBRARY_SEARCH_SYSTEM32)};
  if (!module) win_error("Failed to map udwm.dll locally");
  std::vector<Radius> radii;
  for (auto &original : rounding_section(module.get())) {
    if (original != small_radius && original != 8.f) continue;
    auto offset = reinterpret_cast<uintptr_t>(&original) - reinterpret_cast<uintptr_t>(module.get());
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
      verbose(std::format("Writing {} to border radius {:#x}\n", value, reinterpret_cast<uintptr_t>(radius.address)));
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

void set_warp(HANDLE process, uintptr_t base, CornerMode mode) {
  auto rva = locate_udwm_desktop_manager();
  if (!rva) throw std::runtime_error("Failed to locate g_pdmInstance RVA inside udwm.dll.");
  auto manager = read_value(process, reinterpret_cast<desktop_manager_proto *const *>(base + *rva));
  if (!manager) throw TransientError("DWM desktop manager is not ready");
  auto sharp = &manager->enable_sharp_corners;
  bool disabled = mode == CornerMode::Toggle ? !read_value(process, sharp) : mode == CornerMode::Disabled;
  write_value(process, sharp, disabled);
}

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

HandleGuard apply_rounded_corners(CornerMode mode, bool no_patching, bool daemon) {
  using namespace std::chrono_literals;
  auto deadline = std::chrono::steady_clock::now() + 5s;
  DWORD pid{};
  do {
    auto window = FindWindowA("Dwm", nullptr);
    if (window && GetWindowThreadProcessId(window, &pid) && pid) break;
    if (daemon || std::chrono::steady_clock::now() >= deadline) throw TransientError("Failed to find dwm process.");
    std::this_thread::sleep_for(250ms);
  } while (true);

  // One-shot invocations can overlap a daemon re-applying after restart.
  SessionMutex update(L"Local\\Win11ToggleRoundedCorners.Apply");
  if (!update.acquire(5000)) throw TransientError("Timed out waiting for another corner update");
  DWORD access = PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE;
  if (daemon) access |= SYNCHRONIZE;
  HandleGuard process{OpenProcess(access, FALSE, pid)};
  if (!process) win_error("Failed to open dwm.exe process");
  verbose(std::format("Found dwm.exe process, pid: {}.\n", pid));
  try {
    auto base = find_module_base(pid);
    if (no_patching) set_warp(process.get(), base, mode);
    else set_radii(process.get(), base, mode);
  } catch (std::exception const &) {
    if (daemon && WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0)
      throw TransientError("DWM exited while applying the preference");
    throw;
  }
  return process;
}

// Serialize commands, including the interval between stopping one mode and publishing its replacement.
bool start_or_stop(SessionMutex &owner, HandleGuard &stop, HandleGuard &mode_marker, CornerMode mode, bool warp, bool stopping) {
  SessionMutex command(L"Local\\Win11ToggleRoundedCorners.Command");
  if (!command.acquire(15000)) throw std::runtime_error("Timed out waiting for another daemon command");
  // Setup can also signal an installed daemon in another logged-in session.
  DWORD session{};
  if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) win_error("Failed to identify session");
  auto stop_name = std::format(L"Global\\Win11ToggleRoundedCorners.Stop.{}", session);
  auto marker = std::format(L"Local\\Win11ToggleRoundedCorners.Mode.{}.{}", static_cast<int>(mode), warp);
  if (!owner.acquire(0)) {
    if (!stopping) {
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
  if (stopping) return false;
  stop.reset(CreateEventW(nullptr, TRUE, FALSE, stop_name.c_str()));
  if (!stop || !ResetEvent(stop.get())) win_error("Failed to initialize daemon stop event");
  mode_marker.reset(CreateEventW(nullptr, TRUE, FALSE, marker.c_str()));
  if (!mode_marker) win_error("Failed to publish daemon mode");
  return true;
}

void run_daemon(CornerMode mode, bool warp, HANDLE stop) {
  DWORD delay = 1000;
  for (;;) {
    HandleGuard process;
    try {
      process = apply_rounded_corners(mode, warp, true);
    } catch (TransientError const &error) {
      std::cerr << error.what() << " Retrying in " << delay / 1000 << "s.\n";
      auto result = WaitForSingleObject(stop, delay);
      if (result == WAIT_OBJECT_0) return;
      if (result != WAIT_TIMEOUT) win_error("Failed to wait during daemon retry");
      delay = (std::min)(delay * 2, 15000UL);
      continue;
    }
    delay = 1000;
    verbose("Daemon mode: waiting for dwm.exe to restart...\n");
    HANDLE handles[]{stop, process.get()};
    auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (result == WAIT_OBJECT_0) return;
    if (result != WAIT_OBJECT_0 + 1) win_error("Failed to wait for DWM restart");
  }
}

int main() try {
  using namespace std::string_view_literals;
  ProgramOptions const options{
      Option{L"no-patching"sv, L"Use the WARP method explicitly. Incompatible with --small."sv},
      Option{L"verbose"sv, L"Enable verbose output."sv},
      Option{L"disable"sv, L"Disable rounded corners. Takes precedence over --small and --enable."sv},
      Option{L"small"sv, L"Use small rounded corners. Takes precedence over --enable."sv},
      Option{L"enable"sv, L"Restore default rounded corners."sv},
      Option{L"daemon"sv, L"Re-apply after DWM restarts. Defaults to --disable."sv},
      Option{L"stop"sv, L"Stop this session's daemon without changing corner style."sv}};
  if (options[L"help"sv].value) return 0;
  set_verbose(options[L"verbose"sv].value);
  bool daemon = options[L"daemon"sv].value;
  bool stopping = options[L"stop"sv].value;
  bool warp = options[L"no-patching"sv].value;
  CornerMode mode = CornerMode::Toggle;
  if (options[L"disable"sv].value) mode = CornerMode::Disabled;
  else if (options[L"small"sv].value) mode = CornerMode::Small;
  else if (options[L"enable"sv].value) mode = CornerMode::Default;
  else if (daemon) mode = CornerMode::Disabled;

  if (stopping && (daemon || warp || mode != CornerMode::Toggle))
    throw std::invalid_argument("--stop can only be combined with --verbose");
  if (warp && options[L"small"sv].value) throw std::invalid_argument("--small cannot be combined with --no-patching");

  if (!stopping) enable_debug_privilege();
  if (daemon || stopping) {
    SessionMutex owner(L"Local\\Win11ToggleRoundedCorners.Owner");
    HandleGuard stop, mode_marker;
    if (start_or_stop(owner, stop, mode_marker, mode, warp, stopping)) run_daemon(mode, warp, stop.get());
  } else {
    apply_rounded_corners(mode, warp, false);
    std::cout << "Rounded corner preference applied.\n";
  }
  return 0;
} catch (std::exception const &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
