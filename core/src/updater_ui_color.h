#pragma once

#include <cmath>
#include <cstdlib>
#include <string>

namespace dazzle_updater {
namespace internal {

/// Only literal sRGB colours may reach a backend (in particular, GTK's stylesheet).
inline bool IsHexColor(const std::string& value) {
  return value.size() == 7 && value[0] == '#' &&
         value.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos;
}

/// Red, green or blue (indices 0, 1, 2) of a validated #RRGGBB colour.
inline int HexChannel(const std::string& hex, size_t index) {
  return static_cast<int>(std::strtol(hex.substr(1 + 2 * index, 2).c_str(), nullptr, 16));
}

/// Choose the higher contrast of black and white against a solid accent fill.
inline bool UseBlackOnAccent(const std::string& hex) {
  auto linear = [&](size_t index) {
    const double c = HexChannel(hex, index) / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  const double luminance = 0.2126 * linear(0) + 0.7152 * linear(1) + 0.0722 * linear(2);
  return (luminance + 0.05) / 0.05 > 1.05 / (luminance + 0.05);
}

}  // namespace internal
}  // namespace dazzle_updater
