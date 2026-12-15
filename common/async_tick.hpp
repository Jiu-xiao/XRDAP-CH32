// SPDX-License-Identifier: Apache-2.0
#pragma once

// 1 ms millisecond tick for LibXR::DriverAsyncCondition on bare-metal CH32.
//
// Uses the QingKe V4 free-running 64-bit SysTick compare interrupt (STIE) without
// resetting or auto-reloading SysTick->CNT, so LibXR::CH32Timebase continues to read a
// monotonic HCLK counter. Call Start() once after LibXR::CH32Timebase and before
// constructing any LibXR USB device (CH32USBOtgHS / CH32USBOtgFS construct DetachTimer,
// which requires DriverAsyncCondition::HasTickSource()).
//
// CH32 裸机上的 LibXR::DriverAsyncCondition 1 ms 节拍源。
// 使用青稞 V4 自由运行的 64 位 SysTick 比较中断（STIE），不清零也不重装 SysTick->CNT，
// 保持 LibXR::CH32Timebase 的单调 HCLK 计数。在构造 CH32Timebase 之后、构造任何 USB
// 设备之前调用一次 Start()（CH32USBOtgHS / CH32USBOtgFS 构造 DetachTimer 时要求已登记
// 节拍源）。

namespace XrDap::AsyncTick
{

/// @brief 登记 DriverAsyncCondition 节拍源并启动 1 ms SysTick 比较中断 /
///        Register the DriverAsyncCondition tick source and start the 1 ms SysTick
///        compare interrupt.
void Start();

}  // namespace XrDap::AsyncTick
