// SPDX-License-Identifier: Apache-2.0
// Tests of the parts of app/ that write registers, on the build machine: tests/fake
// stands in for the WCH headers, LibXR's GPIO driver and XRDAP-Core's vendor extension.
//
// 在编译机上测试 app/ 里写寄存器的部分：tests/fake 代替 WCH 头文件、LibXR 的 GPIO 驱动
// 和 XRDAP-Core 的厂商扩展。

#include <cstdio>

#include "async_tick.hpp"
#include "board_pin.hpp"
#include "ch32_gpio.hpp"
#include "ch32v30x.h"
#include "driver_async_condition.hpp"
#include "sampler_tick.hpp"
#include "target_reset.hpp"

extern "C" void TIM7_IRQHandler(void);
extern "C" void SysTick_Handler(void);

namespace
{
int failures = 0;
int checks = 0;

#define CHECK(cond)                                               \
  do                                                              \
  {                                                               \
    ++checks;                                                     \
    if (!(cond))                                                  \
    {                                                             \
      ++failures;                                                 \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                             \
  } while (0)

using namespace XrDap;

// The pin is high the moment it becomes an output, on the reset pin of every board (wdap;
// v305 and linkw), on a pin of another port, and on a port whose clock is still off.
void TestTargetResetStaysHigh()
{
  for (const BoardPin pin :
       {BoardPin{kPortB, 12}, BoardPin{kPortC, 1}, BoardPin{kPortC, 8}})
  {
    Fake::Reset();
    const LibXR::CH32GPIO gpio = TargetResetOutput(pin);
    CHECK(gpio.HighAsOutput());
  }
}

// The timer counts at 1 MHz from the core clock: the board's clocks and, with the crystal
// not started, the internal oscillator.
void TestSamplerTickCountsMicroseconds()
{
  DapVendor vendor;
  SamplerTick tick(vendor);
  for (const uint32_t clock_hz : {216000000U, 144000000U, 8000000U})
  {
    SystemCoreClock = clock_hz;
    tick.Start(1000U);
    CHECK(Fake::tim7.PSC == clock_hz / 1000000U - 1U);
    CHECK(Fake::tim7.ATRLR == 999U);
  }
}

// A period longer than the 16-bit counter is split into equal timer periods, and every
// repeat-th interrupt is a tick.
void TestSamplerTickLongPeriod()
{
  DapVendor vendor;
  SamplerTick tick(vendor);
  SystemCoreClock = 216000000U;
  tick.Start(200000U);  // 4 periods of 50 ms
  CHECK(Fake::tim7.ATRLR == 49999U);
  for (int i = 0; i < 8; ++i)
  {
    Fake::tim7_update_pending = true;
    TIM7_IRQHandler();
    CHECK(!Fake::tim7_update_pending);
    CHECK(vendor.ticks == static_cast<uint32_t>((i + 1) / 4));
  }
  TIM7_IRQHandler();  // nothing pending
  CHECK(vendor.ticks == 2U);
}

// AsyncTick registers DriverAsyncCondition's tick source, leaves SysTick free-running
// (no auto-reload / count-down), advances the 64-bit compare register per 1 ms, and
// bounds catch-up ticks after a long stall.
void TestAsyncTickSysTickCompare()
{
  LibXR::DriverAsyncCondition::Reset();
  Fake::systick = {};
  Fake::systick.CTLR = (1U << 0) | (1U << 2);  // STE | STCLK (as set by main.c)
  Fake::systick.CNT = 123456ULL;
  Fake::systick_irq_enabled = false;
  Fake::systick_priority = 0U;
  SystemCoreClock = 216000000U;

  AsyncTick::Start();
  CHECK(LibXR::DriverAsyncCondition::registered == 1U);
  CHECK(Fake::systick_irq_enabled);
  CHECK(Fake::systick_priority == 0xF0U);
  CHECK(Fake::systick.CTLR == ((1U << 0) | (1U << 1) | (1U << 2)));
  CHECK(Fake::systick.CMP == 123456ULL + 216000ULL);

  // Spurious entry with SR == 0 does nothing.
  Fake::systick.SR = 0U;
  SysTick_Handler();
  CHECK(LibXR::DriverAsyncCondition::tick_calls == 0U);

  // Single 1 ms match.
  Fake::systick.CNT = 123456ULL + 216000ULL;
  Fake::systick.SR = 1U;
  SysTick_Handler();
  CHECK(Fake::systick.SR == 0U);
  CHECK(Fake::systick.CMP == 123456ULL + 432000ULL);
  CHECK(LibXR::DriverAsyncCondition::tick_calls == 1U);
  CHECK(LibXR::DriverAsyncCondition::tick_ms_sum == 1U);

  // Overdue by 3.5 ms -> delivers 4 ticks of 1 ms each.
  Fake::systick.CNT = 123456ULL + 432000ULL + 3ULL * 216000ULL + 108000ULL;
  Fake::systick.SR = 1U;
  SysTick_Handler();
  CHECK(Fake::systick.SR == 0U);
  CHECK(Fake::systick.CMP == 123456ULL + 432000ULL + 4ULL * 216000ULL);
  CHECK(LibXR::DriverAsyncCondition::tick_calls == 5U);
  CHECK(LibXR::DriverAsyncCondition::tick_ms_sum == 5U);

  // Huge stall (e.g. debugger halt for 1 s) caps catch-up at 16 ticks and fast-forwards
  // CMP to CNT + 1 ms without software division.
  const uint64_t stall_cnt = Fake::systick.CNT + 216000000ULL;
  Fake::systick.CNT = stall_cnt;
  Fake::systick.SR = 1U;
  SysTick_Handler();
  CHECK(Fake::systick.SR == 0U);
  CHECK(Fake::systick.CMP == stall_cnt + 216000ULL);
  CHECK(LibXR::DriverAsyncCondition::tick_calls == 21U);
  SysTick_Handler();
  CHECK(LibXR::DriverAsyncCondition::tick_calls == 21U);
}
}  // namespace

int main()
{
  TestTargetResetStaysHigh();
  TestSamplerTickCountsMicroseconds();
  TestSamplerTickLongPeriod();
  TestAsyncTickSysTickCompare();
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
