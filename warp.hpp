#pragma once

#include <cstddef>
#include <cstdint>
#include <windows.h>

struct desktop_manager_proto {
  [[maybe_unused]] void *unknown0[3];
  [[maybe_unused]] uint8_t unknown1[2];
  [[maybe_unused]] bool rounded_shadow_enabled;
  bool enable_sharp_corners;
  [[maybe_unused]] bool enable_rounded_corners;
};

static_assert(offsetof(desktop_manager_proto, enable_rounded_corners) == 0x1C, "alignment issues (wrong arch)");

std::ptrdiff_t locate_udwm_desktop_manager(HMODULE module, bool verbose);
