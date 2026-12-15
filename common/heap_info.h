// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

  /**
   * @brief 未被 _sbrk 分配的剩余堆字节数 / Remaining heap bytes not yet handed out by
   *        _sbrk.
   */
  uint32_t XrDapFreeHeapBytes(void);

#ifdef __cplusplus
}
#endif
