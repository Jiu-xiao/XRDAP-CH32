// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace LibXR
{

class DriverAsyncCondition
{
 public:
  static inline uint32_t registered = 0U;
  static inline uint32_t tick_calls = 0U;
  static inline uint32_t tick_ms_sum = 0U;

  static void Reset()
  {
    registered = 0U;
    tick_calls = 0U;
    tick_ms_sum = 0U;
  }

  static void RegisterTickSource() { ++registered; }

  static void OnTick(uint32_t elapsed_ms = 1U)
  {
    ++tick_calls;
    tick_ms_sum += elapsed_ms;
  }
};

}  // namespace LibXR
