// SPDX-License-Identifier: Apache-2.0
// Explicit instantiation of SwdGeneralGPIO in its own translation unit compiled at -O2 so
// the calibrated SWD bit-bang cycle timing (Board::kSwd*Cycles) stays unchanged while the
// rest of the application compiles with -Os for flash fit.
//
// 将 SwdGeneralGPIO 显式实例化在单独的 -O2 编译单元里，保持标定好的 SWD 位翻转周期时序
// （Board::kSwd*Cycles），同时应用其余代码用 -Os 压缩 Flash 体积。

#include XRDAP_BOARD_HEADER
#include "debug/swd_general_gpio.hpp"
#include "fast_gpio.hpp"

namespace LibXR::Debug
{
template class SwdGeneralGPIO<XrDap::FastGpioFor<XrDap::Board::kSwclk>,
                              XrDap::FastGpioFor<XrDap::Board::kSwdio>>;
}  // namespace LibXR::Debug
