#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Arduino.h>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <esp_heap_caps.h>
#include <xuna/base/LatencyHistogram.h>
#include <xuna/hid/ConsumerReport.h>
#include <xuna/protocol/V1LifeCoreAdapter.h>
#include "HidBondNvs.h"
#include "HidPeerLinkManager.h"
#include "HidTypes.h"

namespace xuna {
namespace hid_detail {

// Loop/render/BLE diagnostics counters and non-blocking serial line buffer.
class HidDiagnostics {
public:
  void recordLoopGap(uint32_t us) { gaps_.add(us); }

  void recordRender(uint32_t us) {
    if (us > renderMaxUs_)
      renderMaxUs_ = us;
  }

  void recordBleCmdResult(uint8_t result) {
    if (result != 0 && result != V1LifeCoreAdapter::kDeferred)
      ++bleCmdFail_;
  }

  void printStatusLine(const HidPeerLinkManager &links,
                       uint8_t slotsUsed) const {
    Serial.printf(
        "hid links=%u app=%u host=%u bonds=%u slots=%u heap_int_min=%u "
        "heap_int_largest=%u psram_free=%u "
        "loop_p50=%u loop_p99=%u loop_max=%u render_max=%u "
        "ble_cmd_fail=%u resets=%u\n",
        unsigned(links.linkCount()), links.appConnected() ? 1u : 0u,
        links.hidConnected() ? 1u : 0u, unsigned(bondCount()),
        unsigned(slotsUsed),
        unsigned(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL |
                                                 MALLOC_CAP_8BIT)),
        unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL |
                                                  MALLOC_CAP_8BIT)),
        unsigned(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        unsigned(gaps_.percentileUs(500)), unsigned(gaps_.percentileUs(990)),
        unsigned(gaps_.maxUs()), unsigned(renderMaxUs_), unsigned(bleCmdFail_),
        unsigned(resets_));
  }

  void tickDiag(uint32_t nowMs, uint32_t intervalMs,
                const HidPeerLinkManager &links, uint8_t slotsUsed) {
    if (uint32_t(nowMs - lastDiagMs_) >= intervalMs) {
      lastDiagMs_ = nowMs;
      printStatusLine(links, slotsUsed);
    }
  }

  void setSerialEnabled(bool enabled) { serialEnabled_ = enabled; }
  bool serialEnabled() const { return serialEnabled_; }

  template <typename CommandFn>
  void serviceSerial(uint32_t nowMs, HidUiAction &ui, CommandFn onLine) {
    if (!serialEnabled_)
      return;
    while (Serial.available() > 0) {
      const int ch = Serial.read();
      if (ch < 0)
        break;
      if (ch == '\r' || ch == '\n') {
        if (cmdLen_ > 0) {
          cmdBuf_[cmdLen_] = 0;
          onLine(cmdBuf_, nowMs, ui);
          cmdLen_ = 0;
        }
      } else if (cmdLen_ + 1 < sizeof(cmdBuf_)) {
        cmdBuf_[cmdLen_++] = char(ch);
      }
    }
  }

private:
  LatencyHistogram<201, 1000> gaps_;
  uint32_t renderMaxUs_ = 0;
  uint32_t bleCmdFail_ = 0;
  uint32_t resets_ = 0;
  uint32_t lastDiagMs_ = 0;
  char cmdBuf_[64] = {};
  size_t cmdLen_ = 0;
  bool serialEnabled_ = true;
};

template <typename SendKeyFn>
inline void handleHidSendSerial(const char *arg, uint32_t nowMs,
                                SendKeyFn sendKeyFn) {
  const int idx = std::atoi(arg);
  hid::ConsumerKey key = hid::ConsumerKey::None;
  const bool valid =
      idx >= 1 && idx <= 7 && hid::keyFromIndex(uint8_t(idx), key);
  const bool sent = valid && sendKeyFn(key, nowMs);
  Serial.printf("hid send idx=%d valid=%u sent=%u\n", idx, valid ? 1u : 0u,
                sent ? 1u : 0u);
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
