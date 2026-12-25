#include "warp.hpp"

#include <Zydis/Zydis.h>

#include <format>
#include <iostream>
#include <stdexcept>

namespace {
void check_status(ZyanStatus status, char const *operation) {
  if (ZYAN_FAILED(status)) throw std::runtime_error(std::format("{} failed with Zydis status {:#x}", operation, status));
}
}  // namespace

std::ptrdiff_t locate_udwm_desktop_manager(HMODULE module, bool verbose) {
  auto address = reinterpret_cast<ZyanU64>(GetProcAddress(module, MAKEINTRESOURCEA(101)));
  if (!address) throw std::runtime_error("Failed to locate DwmClientStartup in udwm.dll");

  ZydisDecoder decoder{};
  check_status(ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64), "Decoder initialization");
  ZydisFormatter formatter{};
  if (verbose) check_status(ZydisFormatterInit(&formatter, ZYDIS_FORMATTER_STYLE_INTEL), "Formatter initialization");

  // Follow the first call in DwmClientStartup and look for the desktop manager store.
  bool followed_call = false;
  for (;;) {
    ZydisDecodedInstruction instruction{};
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT]{};
    check_status(ZydisDecoderDecodeFull(&decoder, reinterpret_cast<void const *>(address), ZYDIS_MAX_INSTRUCTION_LENGTH,
                                       &instruction, operands), "Instruction decoding");
    if (instruction.mnemonic == ZYDIS_MNEMONIC_RET) break;
    if (verbose) {
      char text[256]{};
      check_status(ZydisFormatterFormatInstruction(&formatter, &instruction, operands, instruction.operand_count_visible,
                                                   text, sizeof(text), address, nullptr), "Instruction formatting");
      std::cout << std::format("  {:#x}: {}\n", address, text);
    }

    auto const &first = operands[0];
    bool call = !followed_call && instruction.mnemonic == ZYDIS_MNEMONIC_CALL;
    bool store = instruction.mnemonic == ZYDIS_MNEMONIC_MOV && first.type == ZYDIS_OPERAND_TYPE_MEMORY &&
                 first.mem.segment == ZYDIS_REGISTER_DS;
    if (!call && !store) {
      address += instruction.length;
      continue;
    }
    ZyanU64 target{};
    check_status(ZydisCalcAbsoluteAddress(&instruction, &first, address, &target), "Address calculation");
    if (!target) break;
    if (store) {
      if (!followed_call) break;
      return static_cast<std::ptrdiff_t>(target - reinterpret_cast<ZyanU64>(module));
    }
    address = target;
    followed_call = true;
  }
  throw std::runtime_error("Failed to locate g_pdmInstance RVA inside udwm.dll.");
}
