#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <esp_gap_ble_api.h>
#include <xuna/hid/HidLinkRoles.h>

namespace xuna {
namespace hid_detail {

struct HidUiAction {
  bool wake = false;
  bool closeCard = false;
  bool showSpeech = false;
  bool clearSpeech = false;
  bool sparkle = false;
  bool advanceScene = false;
  bool consumed = false;
  bool remoteStop = false;
  uint8_t remoteWorkflowSlot = 0;
  uint8_t approvalDecision = 0;
  char speech[96] = {};
};

struct HidGapEvent {
  enum class Type : uint8_t {
    NumericConfirm,
    PasskeyNotify,
    AuthComplete
  } type;
  esp_bd_addr_t bda;
  uint32_t passkey;
  bool success;
  uint8_t failReason;
};

struct HidGattsEvent {
  enum class Type : uint8_t { Connect, AppAccess, HidAccess } type;
  uint16_t connId;
  esp_bd_addr_t bda;
};

struct HidPeerEntry {
  bool active = false;
  uint16_t connId = hid::HidLinkRoles::kNoConnId;
  esp_bd_addr_t bda = {};
};

struct HidSessionAtomics {
  std::atomic<uint32_t> &session;
  std::atomic<bool> &appConn;
  std::atomic<uint16_t> &central;
};

inline void formatPasskeyPrompt(char *out, size_t cap, uint32_t passkey) {
  const unsigned hi = unsigned((passkey / 1000u) % 1000u);
  const unsigned lo = unsigned(passkey % 1000u);
  std::snprintf(out, cap,
                "Ghép đôi: %03u %03u · GPIO0 đồng ý · GPIO14 từ chối", hi, lo);
}

inline void setUiSpeech(HidUiAction &ui, const char *text, uint32_t nowMs,
                        uint32_t &lastBubbleRefreshMs) {
  std::snprintf(ui.speech, sizeof(ui.speech), "%s", text);
  ui.showSpeech = true;
  ui.clearSpeech = false;
  lastBubbleRefreshMs = nowMs;
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
