// SPDX-License-Identifier: Apache-2.0
#include "probe.hpp"

#include "async_tick.hpp"
#include "heap_info.h"
#include "libxr.hpp"
#include "probe_info.hpp"
#include "reserved_ram.h"
#include "target_reset.hpp"
#include "xrdap/control/control.hpp"

namespace XrDap
{

namespace
{

// SWD 位操作时序，CPU 周期（LibXR SwdGpioTiming），每板标定 / SWD bit-bang timing in
// CPU cycles (LibXR SwdGpioTiming), calibrated per board.
constexpr LibXR::Debug::SwdGpioTiming kSwdTiming{
    Board::kSwdStepCycles, Board::kSwdInterceptCycles, Board::kSwdFastCycles};
// JTAG 延时循环每微秒次数（约 3 周期/次，略保守以不超速）/ JTAG busy-loop iterations
// per microsecond (~3 CPU cycles/iter, slightly conservative to avoid overshooting).
constexpr uint32_t kJtagLoopsPerUs = (XRDAP_APP_SYSCLK_HZ + 2'999'999U) / 3'000'000U;
// 没有部件有事时主循环最长等多久。 / Longest wait of the main loop when no part has
// work.
constexpr uint32_t kStepWaitMs = 10;

constexpr auto kStrings = LibXR::USB::DescriptorStrings::MakeLanguagePack(
    LibXR::USB::DescriptorStrings::Language::EN_US, kVendorName, kUsbProductName,
    kSerialPrefix);

// DFU DETACH：在启动信箱里留下请求，复位进入引导程序。 / DFU DETACH: leave a request in
// the boot mailbox and reset into the bootloader.
void RestartIntoBootloader(void*)
{
  auto* mailbox = reinterpret_cast<volatile uint32_t*>(XRDAP_BOOT_MAILBOX_ADDR);
  mailbox[0] = XRDAP_BOOT_REQUEST_MAGIC0;
  mailbox[1] = XRDAP_BOOT_REQUEST_MAGIC1;
  NVIC_SystemReset();
}

}  // namespace

Probe::DfuRuntime::DfuRuntime()
    : ResetCountingUsb<LibXR::USB::DfuRuntimeClass>(RestartIntoBootloader)
{
}

Probe::BoardInit::BoardInit() { Board::Init(); }

Probe::PlatformInit::PlatformInit()
{
  LibXR::PlatformInit();
  AsyncTick::Start();
}

void Probe::WakeThunk(void* ctx, bool in_isr)
{
  static_cast<Probe*>(ctx)->dap_.WakeStep(in_isr);
}

Probe::Probe()
    : swd_(swclk_, swdio_, XRDAP_APP_SYSCLK_HZ, kSwdTiming),
      jtag_(swclk_, swdio_, tdi_, tdo_, kJtagLoopsPerUs),
      nreset_(TargetResetOutput(Board::kNreset)),
      dap_(kDapInEndpoint, kDapOutEndpoint, swd_, &nreset_),
      uart_(&Probe::WakeThunk, this),
      vendor_(swd_),
      exec_(dap_, vendor_, activity_),
      tick_(vendor_),
      usb_(Family::kUsbVid, Family::kUsbPid, kUsbBcd, {&kStrings},
           {{&dap_, &uart_.CdcClass(), &dfu_}}, {ChipUid(), kChipUidSize})
{
  dap_.SetJtag(&jtag_);
  dap_.BindExecutor(exec_);
  FormatSerial(ChipUid(), kChipUidSize, serial_);
  SetProbeInfo(dap_, {kProductName, Board::kName, serial_, kFirmwareVersion});
  // USB 端点解绑（复位/断开）让连在 USB 上的连接作废。 / A USB unbind (reset/disconnect)
  // lapses a connection on USB.
  vendor_.SetUsbResetSource(&dfu_.BusResets());
  exec_.SetControl(&Probe::HandleControl, this);
  usb_.Init(false);
  usb_.Start(false);
}

uint16_t Probe::HandleControl(void* ctx, const uint8_t* req, uint16_t len, uint8_t* resp,
                              uint16_t cap)
{
  auto* self = static_cast<Probe*>(ctx);
  if (req == nullptr || len < 1U)
  {
    return Control::StatusOnly(0U, Control::kStatusBadRequest, resp, cap);
  }
  if (req[0] == Control::kOpDiag)
  {
    if (len != 1U)
    {
      return Control::StatusOnly(Control::kOpDiag, Control::kStatusBadRequest, resp, cap);
    }
    Control::DiagInfo info{};
    info.free_heap = XrDapFreeHeapBytes();
    info.min_free_heap = info.free_heap;
    info.uptime_ms = static_cast<uint32_t>(LibXR::Timebase::GetMilliseconds());
    if (self->vendor_.Sampling())
    {
      info.flags |= Control::kDiagFlagSampling;
    }
    self->uart_.FillDiag(info);
    for (size_t i = 0; i < self->part_count_; ++i)
    {
      self->parts_[i]->FillDiag(info);
    }
    return Control::EncodeDiagResponse(info, resp, cap);
  }
  uint16_t out = 0;
  if (self->uart_.Control(req, len, resp, cap, out))
  {
    return out;
  }
  for (size_t i = 0; i < self->part_count_; ++i)
  {
    if (self->parts_[i]->Control(req, len, resp, cap, out))
    {
      return out;
    }
  }
  return Control::StatusOnly(req[0], Control::kStatusUnsupported, resp, cap);
}

void Probe::SetForwarder(Exec::Forwarder forwarder, void* ctx)
{
  exec_.SetForwarder(forwarder, ctx);
}

void Probe::ExecuteHere(Transport t, const uint8_t* req, uint16_t len, uint8_t* resp,
                        uint16_t cap, uint16_t& out, uint32_t* link_token)
{
  exec_.ExecuteHere(t, req, len, resp, cap, out, link_token);
}

void Probe::ControlHere(const uint8_t* req, uint16_t len, uint8_t* resp, uint16_t cap,
                        uint16_t& out)
{
  exec_.ControlHere(req, len, resp, cap, out);
}

void Probe::LinkLost(Transport t, uint32_t token) { exec_.LinkLost(t, token); }

void Probe::Run(std::initializer_list<Part*> parts)
{
  parts_ = parts.begin();
  part_count_ = parts.size();
  for (;;)
  {
    guard_.Feed();
    bool busy = uart_.Poll(vendor_.Sampling());
    for (Part* part : parts)
    {
      busy = part->Poll() || busy;
    }
    exec_.Run(tick_, busy ? 0U : kStepWaitMs);
    dfu_.Process();
  }
}

}  // namespace XrDap
