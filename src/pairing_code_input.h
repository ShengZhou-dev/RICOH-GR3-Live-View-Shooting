#pragma once

#include <stddef.h>
#include <stdint.h>

class PairingCodeInput {
public:
  static constexpr size_t kDigitCount = 6;

  void clear() {
    for (size_t i = 0; i < kDigitCount; ++i) {
      _digits[i] = 0;
    }
    _cursor = 0;
  }

  void incrementSelected() {
    _digits[_cursor] = static_cast<uint8_t>((_digits[_cursor] + 1U) % 10U);
  }

  void selectNext() {
    _cursor = static_cast<uint8_t>((_cursor + 1U) % kDigitCount);
  }

  uint32_t value() const {
    uint32_t result = 0;
    for (size_t i = 0; i < kDigitCount; ++i) {
      result = result * 10U + _digits[i];
    }
    return result;
  }

  const uint8_t* digits() const { return _digits; }
  uint8_t cursor() const { return _cursor; }

private:
  uint8_t _digits[kDigitCount] = {};
  uint8_t _cursor = 0;
};
