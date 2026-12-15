// SPDX-License-Identifier: Apache-2.0
#include "target_uart.hpp"

#include <cstring>

namespace XrDap
{

namespace
{

constexpr uint32_t PackFormat(uint8_t data_bits, uint8_t parity, uint8_t stop_bits)
{
  return static_cast<uint32_t>(data_bits) | (static_cast<uint32_t>(parity) << 8U) |
         (static_cast<uint32_t>(stop_bits) << 16U);
}

uint8_t ToControlParity(LibXR::UART::Parity p)
{
  switch (p)
  {
    case LibXR::UART::Parity::ODD:
      return Control::kUartParityOdd;
    case LibXR::UART::Parity::EVEN:
      return Control::kUartParityEven;
    case LibXR::UART::Parity::NO_PARITY:
    default:
      return Control::kUartParityNone;
  }
}

uint8_t ToControlStopBits(uint8_t stop_bits)
{
  return stop_bits == 2U ? Control::kUartStopBits2 : Control::kUartStopBits1;
}

bool ToLibxrUartConfig(const Control::UartConfig& in, LibXR::UART::Configuration& out)
{
  if (!Control::IsValidUartConfig(in))
  {
    return false;
  }
  out.baudrate = in.baud;
  out.data_bits = in.data_bits;
  switch (in.parity)
  {
    case Control::kUartParityNone:
      out.parity = LibXR::UART::Parity::NO_PARITY;
      break;
    case Control::kUartParityOdd:
      out.parity = LibXR::UART::Parity::ODD;
      break;
    case Control::kUartParityEven:
      out.parity = LibXR::UART::Parity::EVEN;
      break;
    default:
      return false;
  }
  switch (in.stop_bits)
  {
    case Control::kUartStopBits1:
      out.stop_bits = 1U;
      break;
    case Control::kUartStopBits2:
      out.stop_bits = 2U;
      break;
    default:
      return false;
  }
  return true;
}

}  // namespace

TargetUart::TargetUart(WakeFun wake_fn, void* wake_ctx)
    : uart_(Board::kTargetUartId, {uart_dma_rx_, sizeof(uart_dma_rx_)},
            {uart_dma_tx_, sizeof(uart_dma_tx_)}, Board::kUartTx.Port(),
            Board::kUartTx.Mask(), Board::kUartRx.Port(), Board::kUartRx.Mask(), 0U,
            kTxQueueSize, {115200U, LibXR::UART::Parity::NO_PARITY, 8U, 1U}),
      cdc_(kCdcDataInEndpoint, kCdcDataOutEndpoint, kCdcCommEndpoint, kCdcRxBytes,
           kCdcTxBytes, kTxQueueSize, "XR-DAP UART Control", "XR-DAP UART Data"),
      wake_fn_(wake_fn),
      wake_ctx_(wake_ctx)
{
  auto init_wake = [this](WakeChannel& wake)
  {
    struct Ctx
    {
      TargetUart* self;
      WakeChannel* wake;
    };
    wake.cb = LibXR::Callback<LibXR::ErrorCode>::Create(
        [](bool in_isr, Ctx ctx, LibXR::ErrorCode ec)
        {
          ctx.wake->state.store(
              ec == LibXR::ErrorCode::OK ? WakeChannel::kByteReady : WakeChannel::kIdle,
              std::memory_order_release);
          if (ctx.self->wake_fn_ != nullptr)
          {
            ctx.self->wake_fn_(ctx.self->wake_ctx_, in_isr);
          }
        },
        Ctx{this, &wake});
    wake.op = LibXR::ReadOperation(wake.cb);
  };
  init_wake(cdc_wake_);
  init_wake(uart_wake_);
  cdc_.SetOnSetLineCodingCallback(LibXR::Callback<LibXR::UART::Configuration>::Create(
      [](bool in_isr, TargetUart* self, LibXR::UART::Configuration cfg)
      {
        const uint32_t fmt = PackFormat(cfg.data_bits, ToControlParity(cfg.parity),
                                        ToControlStopBits(cfg.stop_bits));
        self->usb_cfg_seq_.fetch_add(1U, std::memory_order_acq_rel);
        self->usb_cfg_baud_.store(cfg.baudrate, std::memory_order_release);
        self->usb_cfg_fmt_.store(fmt, std::memory_order_release);
        self->usb_cfg_seq_.fetch_add(1U, std::memory_order_release);
        if (self->wake_fn_ != nullptr)
        {
          self->wake_fn_(self->wake_ctx_, in_isr);
        }
      },
      this));

  cdc_.SetOnSetControlLineStateCallback(LibXR::Callback<bool, bool>::Create(
      [](bool in_isr, TargetUart* self, bool, bool)
      {
        if (self->wake_fn_ != nullptr)
        {
          self->wake_fn_(self->wake_ctx_, in_isr);
        }
      },
      this));
}

bool TargetUart::ArmWake(LibXR::UART& port, WakeChannel& wake)
{
  const uint32_t st = wake.state.load(std::memory_order_acquire);
  if (st != WakeChannel::kIdle)
  {
    return st == WakeChannel::kByteReady;
  }
  if (port.read_port_->Size() != 0U)
  {
    return true;
  }
  wake.state.store(WakeChannel::kArmed, std::memory_order_release);
  if (port.Read({&wake.byte, 1U}, wake.op, false) != LibXR::ErrorCode::OK)
  {
    uint32_t expected = WakeChannel::kArmed;
    (void)wake.state.compare_exchange_strong(expected, WakeChannel::kIdle,
                                             std::memory_order_acq_rel);
    return false;
  }
  return wake.state.load(std::memory_order_acquire) == WakeChannel::kByteReady;
}

uint16_t TargetUart::ReadNonBlocking(LibXR::UART& port, WakeChannel& wake, uint8_t* dst,
                                     uint16_t cap)
{
  if (dst == nullptr || cap == 0U)
  {
    return 0U;
  }
  const uint32_t st = wake.state.load(std::memory_order_acquire);
  if (st == WakeChannel::kArmed)
  {
    return 0U;
  }
  uint16_t count = 0U;
  if (st == WakeChannel::kByteReady)
  {
    dst[0] = wake.byte;
    count = 1U;
    wake.state.store(WakeChannel::kIdle, std::memory_order_release);
  }
  const uint16_t rem_cap = static_cast<uint16_t>(cap - count);
  if (rem_cap == 0U)
  {
    return count;
  }
  const size_t avail = port.read_port_->Size();
  if (avail == 0U)
  {
    return count;
  }
  const size_t n = avail < rem_cap ? avail : rem_cap;
  LibXR::ReadOperation op;
  if (port.Read({dst + count, n}, op, false) != LibXR::ErrorCode::OK)
  {
    return count;
  }
  return static_cast<uint16_t>(count + n);
}

bool TargetUart::ChannelHasData(const LibXR::UART& port, const WakeChannel& wake)
{
  const uint32_t st = wake.state.load(std::memory_order_acquire);
  if (st == WakeChannel::kByteReady)
  {
    return true;
  }
  return st == WakeChannel::kIdle && port.read_port_->Size() != 0U;
}

uint16_t TargetUart::WriteNonBlocking(LibXR::UART& port, const uint8_t* src,
                                      uint16_t len) const
{
  if (src == nullptr || len == 0U)
  {
    return 0U;
  }
  const size_t space = port.write_port_->EmptySize();
  if (space == 0U)
  {
    return 0U;
  }
  const size_t n = len < space ? len : space;
  LibXR::WriteOperation op;
  if (port.Write({src, n}, op, false) != LibXR::ErrorCode::OK)
  {
    return 0U;
  }
  return static_cast<uint16_t>(n);
}

LibXR::ErrorCode TargetUart::ApplyLocalUartConfig(const Control::UartConfig& cfg,
                                                  bool relax,
                                                  Control::UartConfig& applied)
{
  Control::UartConfig candidates[4];
  size_t count = 0U;
  candidates[count++] = cfg;
  if (relax)
  {
    Control::UartConfig c = cfg;
    c.stop_bits = Control::kUartStopBits1;
    candidates[count++] = c;
    c.parity = Control::kUartParityNone;
    candidates[count++] = c;
    c.data_bits = 8U;
    candidates[count++] = c;
  }

  LibXR::ErrorCode last_ec = LibXR::ErrorCode::ARG_ERR;
  for (size_t i = 0U; i < count; ++i)
  {
    LibXR::UART::Configuration hw{};
    if (!ToLibxrUartConfig(candidates[i], hw))
    {
      continue;
    }
    const LibXR::ErrorCode ec = uart_.SetConfig(hw, false);
    if (ec == LibXR::ErrorCode::OK)
    {
      applied = candidates[i];
      return LibXR::ErrorCode::OK;
    }
    last_ec = ec;
    if (ec == LibXR::ErrorCode::BUSY)
    {
      return ec;
    }
  }
  return last_ec;
}

void TargetUart::SyncCdcLineCoding(const Control::UartConfig& cfg)
{
  LibXR::UART::Configuration hw{};
  if (ToLibxrUartConfig(cfg, hw))
  {
    (void)cdc_.SetConfig(hw, false);
  }
}

bool TargetUart::ApplyPendingUsbLineCoding()
{
  const uint32_t seq1 = usb_cfg_seq_.load(std::memory_order_acquire);
  if ((seq1 & 1U) != 0U || seq1 == applied_usb_cfg_seq_)
  {
    return false;
  }
  const uint32_t baud = usb_cfg_baud_.load(std::memory_order_acquire);
  const uint32_t fmt = usb_cfg_fmt_.load(std::memory_order_acquire);
  const uint32_t seq2 = usb_cfg_seq_.load(std::memory_order_acquire);
  if (seq1 != seq2)
  {
    return true;
  }

  Control::UartConfig requested = current_cfg_;
  requested.baud = baud;
  requested.data_bits = static_cast<uint8_t>(fmt & 0xFFU);
  requested.parity = static_cast<uint8_t>((fmt >> 8U) & 0xFFU);
  requested.stop_bits = static_cast<uint8_t>((fmt >> 16U) & 0xFFU);

  if (!Control::IsValidUartConfig(requested))
  {
    applied_usb_cfg_seq_ = seq1;
    return false;
  }

  if (UseRemote())
  {
    current_cfg_ = requested;
    if (radio_.request_config != nullptr)
    {
      (void)radio_.request_config(radio_.ctx, current_cfg_);
    }
    applied_usb_cfg_seq_ = seq1;
    return false;
  }

  Control::UartConfig applied = current_cfg_;
  const LibXR::ErrorCode ec = ApplyLocalUartConfig(requested, true, applied);
  if (ec == LibXR::ErrorCode::BUSY)
  {
    return true;  // UART TX 正忙，下轮重试 / Retry next round once UART TX is idle.
  }
  if (ec == LibXR::ErrorCode::OK)
  {
    current_cfg_ = applied;
  }
  applied_usb_cfg_seq_ = seq1;
  return false;
}

bool TargetUart::Poll(bool sampling)
{
  uint8_t line_state = 0U;
  if (cdc_.IsDtrSet())
  {
    line_state |= Control::kUartLineDtr;
  }
  if (cdc_.IsRtsSet())
  {
    line_state |= Control::kUartLineRts;
  }
  const uint8_t prev_line_state = current_cfg_.line_state;
  current_cfg_.line_state = line_state;

  const bool use_remote = UseRemote();
  if (radio_.set_uart_active != nullptr)
  {
    const bool cdc_has_rx = ChannelHasData(cdc_, cdc_wake_);
    const bool host_open = cdc_.IsDtrSet() || cdc_has_rx;
    // 采样期间抑制离线 30 ms 无线探测，已建立的无线会话不受影响 / Suppress offline
    // 30 ms peer probes while sampling; an already-established remote session stays up.
    radio_.set_uart_active(radio_.ctx, host_open && (!sampling || use_remote));
  }

  if (use_remote && (!was_remote_ || line_state != prev_line_state) &&
      radio_.request_config != nullptr)
  {
    (void)radio_.request_config(radio_.ctx, current_cfg_);
  }
  was_remote_ = use_remote;

  bool busy = ApplyPendingUsbLineCoding();
  const bool remote_active = RemoteActive();

  if (!use_remote && !remote_active)
  {
    uint8_t buf[kBridgeChunkBytes];

    // CDC -> 本地 UART（按 UART 写空间限量读取，保留 USB OUT NAK 反压）/
    // CDC -> local UART (bounded by UART TX space to preserve USB OUT NAK backpressure).
    const size_t uart_space = uart_.write_port_->EmptySize();
    if (uart_space != 0U)
    {
      const uint16_t want = static_cast<uint16_t>(
          uart_space < kBridgeChunkBytes ? uart_space : kBridgeChunkBytes);
      const uint16_t got = ReadNonBlocking(cdc_, cdc_wake_, buf, want);
      if (got != 0U)
      {
        const uint16_t written = WriteNonBlocking(uart_, buf, got);
        local_tx_bytes_ += written;
        local_tx_drop_ += static_cast<uint32_t>(got - written);
        busy = true;
      }
    }

    // 本地 UART -> CDC / local UART -> CDC.
    const size_t cdc_space = cdc_.write_port_->EmptySize();
    if (cdc_space != 0U)
    {
      const uint16_t want = static_cast<uint16_t>(
          cdc_space < kBridgeChunkBytes ? cdc_space : kBridgeChunkBytes);
      const uint16_t got = ReadNonBlocking(uart_, uart_wake_, buf, want);
      if (got != 0U)
      {
        const uint16_t written = WriteNonBlocking(cdc_, buf, got);
        local_rx_bytes_ += written;
        local_rx_drop_ += static_cast<uint32_t>(got - written);
        busy = true;
      }
    }

    busy = ArmWake(cdc_, cdc_wake_) || busy;
    busy = ArmWake(uart_, uart_wake_) || busy;
    return busy;
  }

  // 无线模式：在当前活动输入端挂空闲唤醒 / Wireless mode: keep idle wake armed on the
  // active local input.
  if (remote_active)
  {
    busy = ArmWake(uart_, uart_wake_) || busy;
  }
  else
  {
    busy = ArmWake(cdc_, cdc_wake_) || busy;
  }
  return busy;
}

bool TargetUart::Control(const uint8_t* req, uint16_t len, uint8_t* resp, uint16_t cap,
                         uint16_t& out)
{
  if (req == nullptr || len < 1U || req[0] != Control::kOpUartConfig)
  {
    return false;
  }
  bool is_set = false;
  Control::UartConfig requested{};
  if (!Control::ParseUartConfigRequest(req, len, is_set, requested))
  {
    out = Control::StatusOnly(Control::kOpUartConfig, Control::kStatusBadRequest, resp,
                              cap);
    return true;
  }

  if (is_set)
  {
    if (UseRemote())
    {
      if (radio_.request_config == nullptr ||
          !radio_.request_config(radio_.ctx, requested))
      {
        out = Control::StatusOnly(Control::kOpUartConfig, Control::kStatusBadRequest,
                                  resp, cap);
        return true;
      }
      current_cfg_ = requested;
      SyncCdcLineCoding(current_cfg_);
    }
    else
    {
      Control::UartConfig applied{};
      const LibXR::ErrorCode ec = ApplyLocalUartConfig(requested, false, applied);
      if (ec != LibXR::ErrorCode::OK)
      {
        const uint8_t status =
            ec == LibXR::ErrorCode::BUSY ? 2U : Control::kStatusBadRequest;
        out = Control::StatusOnly(Control::kOpUartConfig, status, resp, cap);
        return true;
      }
      current_cfg_ = applied;
      SyncCdcLineCoding(current_cfg_);
    }
  }

  uint8_t flags = 0U;
  if (cdc_.IsDtrSet() || RemoteActive())
  {
    flags |= Control::kUartFlagActive;
  }
  if (UseRemote())
  {
    flags |= Control::kUartFlagRemote;
  }
  if (ConfigSyncPending())
  {
    flags |= Control::kUartFlagSyncPending;
  }
  out = Control::EncodeUartConfigResponse(Control::kStatusOk, current_cfg_, flags, resp,
                                          cap);
  return true;
}

void TargetUart::FillDiag(Control::DiagInfo& info) const
{
  info.uart_tx_bytes += local_tx_bytes_;
  info.uart_rx_bytes += local_rx_bytes_;
  info.uart_tx_drop += local_tx_drop_;
  info.uart_rx_drop += local_rx_drop_;
}

uint16_t TargetUart::ReadTx(uint8_t* dst, uint16_t cap)
{
  if (RemoteActive())
  {
    return ReadNonBlocking(uart_, uart_wake_, dst, cap);
  }
  return ReadNonBlocking(cdc_, cdc_wake_, dst, cap);
}

uint16_t TargetUart::WriteRx(const uint8_t* src, uint16_t len)
{
  if (RemoteActive())
  {
    return WriteNonBlocking(uart_, src, len);
  }
  return WriteNonBlocking(cdc_, src, len);
}

uint16_t TargetUart::AvailableRxSpace() const
{
  const size_t space =
      RemoteActive() ? uart_.write_port_->EmptySize() : cdc_.write_port_->EmptySize();
  return space > 0xFFFFU ? 0xFFFFU : static_cast<uint16_t>(space);
}

uint8_t TargetUart::ApplyConfig(const Radio::UartLineConfig& cfg, uint32_t& applied_baud)
{
  Control::UartConfig applied{};
  const LibXR::ErrorCode ec = ApplyLocalUartConfig(cfg, true, applied);
  if (ec != LibXR::ErrorCode::OK)
  {
    applied_baud = current_cfg_.baud;
    return ec == LibXR::ErrorCode::BUSY ? 2U : Control::kStatusBadRequest;
  }
  current_cfg_ = applied;
  applied_baud = applied.baud;
  return Control::kStatusOk;
}

bool TargetUart::HasTxData() const
{
  if (RemoteActive())
  {
    return ChannelHasData(uart_, uart_wake_);
  }
  return ChannelHasData(cdc_, cdc_wake_);
}

}  // namespace XrDap
