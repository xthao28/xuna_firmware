#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <BLE2902.h>
#include <BLECharacteristic.h>
#include <cstddef>
#include <cstdint>
#include <esp_gatts_api.h>
#include <xuna/hid/ConsumerReport.h>
#include <xuna/hid/HidLinkRoles.h>

namespace xuna {
namespace hid_detail {

struct HidKeyReleaseState {
  bool pending = false;
  uint16_t connId = hid::HidLinkRoles::kNoConnId;
  uint32_t atMs = 0;
};

// Targeted GATT notification to the app connection ID only (UDC-2 §5.1).
inline void notifyAppCharacteristic(BLECharacteristic *chr, const uint8_t *data,
                                    size_t len, bool appConnected,
                                    uint16_t connId, esp_gatt_if_t gattsIf) {
  if (!chr || !data || len == 0)
    return;
  if (!appConnected || connId == hid::HidLinkRoles::kNoConnId ||
      gattsIf == ESP_GATT_IF_NONE) {
    return;
  }
  auto *cccd = reinterpret_cast<BLE2902 *>(
      chr->getDescriptorByUUID(BLEUUID(static_cast<uint16_t>(0x2902))));
  if (cccd && !cccd->getNotifications())
    return;
  esp_ble_gatts_send_indicate(gattsIf, connId, chr->getHandle(), uint16_t(len),
                              const_cast<uint8_t *>(data), false);
}

inline bool sendHidKeyReport(hid::ConsumerKey key, uint32_t nowMs,
                             BLECharacteristic *input, bool hidConnected,
                             uint16_t connId, esp_gatt_if_t gattsIf,
                             HidKeyReleaseState &release) {
  const uint8_t report = hid::pressReport(key);
  if (!report || !input)
    return false;
  if (!hidConnected || connId == hid::HidLinkRoles::kNoConnId ||
      gattsIf == ESP_GATT_IF_NONE) {
    return false;
  }
  if (release.pending) {
    uint8_t rel = hid::kReleaseReport;
    esp_ble_gatts_send_indicate(gattsIf, release.connId, input->getHandle(), 1,
                                &rel, false);
    release.pending = false;
  }
  uint8_t press = report;
  if (esp_ble_gatts_send_indicate(gattsIf, connId, input->getHandle(), 1,
                                  &press, false) != ESP_OK) {
    return false;
  }
  release.pending = true;
  release.connId = connId;
  release.atMs = nowMs + hid::kMinReleaseDelayMs;
  return true;
}

inline void serviceScheduledKeyRelease(uint32_t nowMs, BLECharacteristic *input,
                                       bool hidConnected, esp_gatt_if_t gattsIf,
                                       HidKeyReleaseState &release) {
  if (!release.pending || uint32_t(nowMs - release.atMs) >= 0x80000000U)
    return;
  release.pending = false;
  if (hidConnected && gattsIf != ESP_GATT_IF_NONE && input) {
    uint8_t rel = hid::kReleaseReport;
    esp_ble_gatts_send_indicate(gattsIf, release.connId, input->getHandle(), 1,
                                &rel, false);
  }
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
