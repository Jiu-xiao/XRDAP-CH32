// SPDX-License-Identifier: Apache-2.0
#include "async_tick.hpp"

#include <cstdint>

#include "driver_async_condition.hpp"
#include "xrdap_chip.h"

namespace XrDap::AsyncTick
{

namespace
{

constexpr uint32_t kSysTickIntEnable = 1U << 1U;
constexpr uint32_t kMaxCatchUpTicks = 16U;

uint32_t g_ticks_per_ms = 0U;
uint64_t g_next_deadline = 0ULL;

uint64_t ReadCounter()
{
  auto* const words = reinterpret_cast<volatile uint32_t*>(&SysTick->CNT);
  uint32_t high_before = 0U;
  uint32_t low = 0U;
  uint32_t high_after = 0U;
  do
  {
    high_before = words[1];
    low = words[0];
    high_after = words[1];
  } while (high_before != high_after);
  return (static_cast<uint64_t>(high_after) << 32U) | low;
}

void WriteCompare(uint64_t cmp)
{
  auto* const words = reinterpret_cast<volatile uint32_t*>(&SysTick->CMP);
  // Write the high word to max first so the 64-bit comparator never triggers on a
  // half-updated value while SysTick->CNT keeps running.
  words[1] = 0xFFFFFFFFU;
  words[0] = static_cast<uint32_t>(cmp);
  words[1] = static_cast<uint32_t>(cmp >> 32U);
}

bool DeadlineReached(uint64_t now, uint64_t deadline)
{
  return ((now - deadline) & (1ULL << 63U)) == 0U;
}

}  // namespace

void Start()
{
  LibXR::DriverAsyncCondition::RegisterTickSource();
  g_ticks_per_ms = SystemCoreClock / 1000U;
  if (g_ticks_per_ms == 0U)
  {
    g_ticks_per_ms = 1U;
  }

  NVIC_DisableIRQ(SysTick_IRQn);
  // Lowest priority so the 1 ms tick never preempts USB, DMA, or SamplerTick ISRs.
  NVIC_SetPriority(SysTick_IRQn, 0xF0U);
  g_next_deadline = ReadCounter() + g_ticks_per_ms;
  WriteCompare(g_next_deadline);
  SysTick->SR = 0U;
  NVIC_ClearPendingIRQ(SysTick_IRQn);
  SysTick->CTLR |= kSysTickIntEnable;
  NVIC_EnableIRQ(SysTick_IRQn);
}

void OnSysTickIsr()
{
  if ((SysTick->SR & 1U) == 0U || g_ticks_per_ms == 0U)
  {
    return;
  }

  uint32_t elapsed = 0U;
  uint64_t now = ReadCounter();
  do
  {
    if (DeadlineReached(now, g_next_deadline))
    {
      uint32_t step = 0U;
      while (step < kMaxCatchUpTicks && DeadlineReached(now, g_next_deadline))
      {
        g_next_deadline += g_ticks_per_ms;
        ++step;
      }
      if (DeadlineReached(now, g_next_deadline))
      {
        // Avoid 64-bit software division inside ISR when catching up from a long stall.
        g_next_deadline = now + g_ticks_per_ms;
      }
      WriteCompare(g_next_deadline);
      const uint32_t room = kMaxCatchUpTicks - elapsed;
      elapsed += step < room ? step : room;
    }
    SysTick->SR = 0U;
    now = ReadCounter();
  } while (DeadlineReached(now, g_next_deadline));

  for (uint32_t i = 0U; i < elapsed; ++i)
  {
    LibXR::DriverAsyncCondition::OnTick(1U);
  }
}

}  // namespace XrDap::AsyncTick

extern "C" __attribute__((interrupt("WCH-Interrupt-fast"))) void SysTick_Handler(void)
{
  XrDap::AsyncTick::OnSysTickIsr();
}
