#pragma once

#include <cmath>
#include <cstdio>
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

/// WCAG relative luminance (0.0 for black, 1.0 for white) of a validated #RRGGBB colour.
inline double RelativeLuminance(const std::string& hex) {
  auto linear = [&](size_t index) {
    const double c = HexChannel(hex, index) / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linear(0) + 0.7152 * linear(1) + 0.0722 * linear(2);
}

/// Whether a validated #RRGGBB surface reads as dark and calls for light foreground text.
inline bool IsHexDark(const std::string& hex) {
  return RelativeLuminance(hex) < 0.2;
}

/// Choose the higher contrast of black and white against a solid accent fill.
inline bool UseBlackOnAccent(const std::string& hex) {
  const double luminance = RelativeLuminance(hex);
  return (luminance + 0.05) / 0.05 > 1.05 / (luminance + 0.05);
}

/// `from` blended `amount` (0.0–1.0) of the way towards `to`, as a lowercase #rrggbb colour.
inline std::string MixHex(const std::string& from, const std::string& to, double amount) {
  char buffer[8];
  int channels[3];
  for (size_t index = 0; index < 3; ++index) {
    const double value = HexChannel(from, index) * (1.0 - amount) + HexChannel(to, index) * amount;
    channels[index] = static_cast<int>(value + 0.5);
  }
  std::snprintf(buffer, sizeof(buffer), "#%02x%02x%02x", channels[0], channels[1], channels[2]);
  return buffer;
}

}  // namespace internal
}  // namespace dazzle_updater
