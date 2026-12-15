// SPDX-License-Identifier: Apache-2.0
#pragma once

// Target UART passthrough (USB CDC ACM + on-chip USART) for bare-metal CH32 probes.
//
// Operates in three mutually exclusive, non-blocking routing states in the main loop:
//   1. Wired local (default, and always on v305): USB CDC <-> local CH32UART.
//   2. Wireless host (wdap/linkw when RadioLink::UartUseRemote() is true):
//      USB CDC <-> RadioUartChannel (over 2.4 GHz radio).
//   3. Wireless remote (wdap/linkw when RadioLink::RemoteUartActive() is true):
//      local CH32UART <-> RadioUartChannel.
//
// Also serves Control::kOpUartConfig (0x41) and contributes UART counters to
// Control::kOpDiag (0x40). Uses 1-byte async wake reads on CDC/UART so Probe::Run wakes
// immediately from idle WaitForWork() without waiting for kStepWaitMs.
//
// CH32 裸机探针的目标串口透传（USB CDC ACM + 片上 USART）。
// 在主循环里按三种互斥的非阻塞路由态工作：
//   1. 有线本地（默认，v305 始终处于此态）：USB CDC <-> 本板 CH32UART；
//   2. 无线主机（wdap/linkw 且 RadioLink::UartUseRemote() 为真）：USB CDC <->
//   无线子信道；
//   3. 无线远端（wdap/linkw 且 RadioLink::RemoteUartActive() 为真）：本板 CH32UART <->
//   无线子信道。
// 同时处理控制口 0x41（kOpUartConfig）并向 0x40（kOpDiag）提供串口计数。

#include <atomic>
#include <cstddef>
#include <cstdint>

#include XRDAP_BOARD_HEADER
#include "cdc/cdc_uart.hpp"
#include "ch32_uart.hpp"
#include "chip_usb.hpp"
#include "xrdap/control/control.hpp"
#include "xrdap/radio/uart_channel.hpp"

namespace XrDap
{

class TargetUart final : public Radio::UartPort
{
 public:
  using WakeFun = void (*)(void* ctx, bool in_isr);

  struct RadioHooks
  {
    bool (*use_remote)(void* ctx) = nullptr;
    bool (*remote_active)(void* ctx) = nullptr;
    bool (*config_pending)(void* ctx) = nullptr;
    void (*set_uart_active)(void* ctx, bool active) = nullptr;
    bool (*request_config)(void* ctx, const Control::UartConfig& cfg) = nullptr;
    void* ctx = nullptr;
  };

  /// @brief 构造片上 USART 与 USB CDC ACM，在 USB 枚举之前调用 / Construct on-chip
  ///        USART and USB CDC ACM before USB enumeration.
  TargetUart(WakeFun wake_fn, void* wake_ctx);

  TargetUart(const TargetUart&) = delete;
  TargetUart& operator=(const TargetUart&) = delete;

  /// @brief USB 配置里的 CDC 设备类 / USB CDC device class for the USB configuration.
  LibXR::USB::DeviceClass& CdcClass() { return cdc_; }

  /// @brief 由 RadioPart 挂载无线串口回调（有线板不调用）/ Attached by RadioPart on
  ///        wireless boards (not called on wired-only boards).
  void AttachRadio(const RadioHooks& hooks) { radio_ = hooks; }

  /// @brief 主循环每轮调用：同步线缆参数、驱动有线透传、挂空闲唤醒 / Called every main
  ///        loop round: sync line coding, bridge local UART, arm idle wakeups.
  /// @param sampling DAP 厂商采样正在运行时抑制离线 30 ms 探测 / Suppresses offline
  ///        peer probes while vendor sampling is active.
  /// @return 本轮搬运了数据或仍有挂起配置重试时为 true / true if work was done or retry
  ///         is needed.
  bool Poll(bool sampling);

  /// @brief 处理 Control::kOpUartConfig (0x41) / Handle Control::kOpUartConfig (0x41).
  bool Control(const uint8_t* req, uint16_t len, uint8_t* resp, uint16_t cap,
               uint16_t& out);

  /// @brief 累加本地有线串口计数到诊断结构 / Add local wired UART counters into DiagInfo.
  void FillDiag(Control::DiagInfo& info) const;

  // ---- Radio::UartPort（非阻塞，主循环调用 / non-blocking, main loop only）----
  uint16_t ReadTx(uint8_t* dst, uint16_t cap) override;
  uint16_t WriteRx(const uint8_t* src, uint16_t len) override;
  uint16_t AvailableRxSpace() const override;
  uint8_t ApplyConfig(const Radio::UartLineConfig& cfg, uint32_t& applied_baud) override;
  bool HasTxData() const override;

 private:
#if XRDAP_RAM_SIZE <= 0x8000
  static constexpr size_t kUartDmaRxBytes = 256U;
  static constexpr size_t kUartDmaTxBytes = 256U;
  static constexpr size_t kCdcRxBytes = 256U;
  static constexpr size_t kCdcTxBytes = 256U;
  static constexpr size_t kTxQueueSize = 4U;
#else
  static constexpr size_t kUartDmaRxBytes = 256U;
  static constexpr size_t kUartDmaTxBytes = 512U;
  static constexpr size_t kCdcRxBytes = 256U;
  static constexpr size_t kCdcTxBytes = 512U;
  static constexpr size_t kTxQueueSize = 8U;
#endif
  static constexpr size_t kBridgeChunkBytes = 64U;

  bool UseRemote() const
  {
    return radio_.use_remote != nullptr && radio_.use_remote(radio_.ctx);
  }
  bool RemoteActive() const
  {
    return radio_.remote_active != nullptr && radio_.remote_active(radio_.ctx);
  }
  bool ConfigSyncPending() const
  {
    return radio_.config_pending != nullptr && radio_.config_pending(radio_.ctx);
  }

  struct WakeChannel
  {
    static constexpr uint32_t kIdle = 0U;
    static constexpr uint32_t kArmed = 1U;
    static constexpr uint32_t kByteReady = 2U;

    std::atomic<uint32_t> state{kIdle};
    uint8_t byte = 0U;
    LibXR::Callback<LibXR::ErrorCode> cb;
    LibXR::ReadOperation op;
  };

  bool ArmWake(LibXR::UART& port, WakeChannel& wake);
  uint16_t ReadNonBlocking(LibXR::UART& port, WakeChannel& wake, uint8_t* dst,
                           uint16_t cap);
  uint16_t WriteNonBlocking(LibXR::UART& port, const uint8_t* src, uint16_t len) const;
  static bool ChannelHasData(const LibXR::UART& port, const WakeChannel& wake);

  LibXR::ErrorCode ApplyLocalUartConfig(const Control::UartConfig& cfg, bool relax,
                                        Control::UartConfig& applied);
  void SyncCdcLineCoding(const Control::UartConfig& cfg);
  bool ApplyPendingUsbLineCoding();

  alignas(4) uint8_t uart_dma_rx_[kUartDmaRxBytes] = {};
  alignas(4) uint8_t uart_dma_tx_[kUartDmaTxBytes] = {};
  LibXR::CH32UART uart_;
  LibXR::USB::CDCUart cdc_;

  WakeFun wake_fn_ = nullptr;
  void* wake_ctx_ = nullptr;
  RadioHooks radio_{};

  WakeChannel cdc_wake_{};
  WakeChannel uart_wake_{};

  // USB ISR -> 主循环的 SET_LINE_CODING 单写者序号锁 / Single-writer seqlock from USB
  // ISR SET_LINE_CODING callback to the main loop.
  std::atomic<uint32_t> usb_cfg_seq_{0U};
  std::atomic<uint32_t> usb_cfg_baud_{115200U};
  std::atomic<uint32_t> usb_cfg_fmt_{0U};
  uint32_t applied_usb_cfg_seq_ = 0U;

  Control::UartConfig current_cfg_{};
  bool was_remote_ = false;

  uint32_t local_tx_bytes_ = 0U;
  uint32_t local_rx_bytes_ = 0U;
  uint32_t local_tx_drop_ = 0U;
  uint32_t local_rx_drop_ = 0U;
};

}  // namespace XrDap
