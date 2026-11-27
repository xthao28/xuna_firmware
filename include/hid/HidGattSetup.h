#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <BLEAdvertising.h>
#include <BLEDevice.h>
#include <BLEHIDDevice.h>
#include <BLESecurity.h>
#include <BLEServer.h>
#include <cstdint>
#include <esp_gap_ble_api.h>
#include <xuna/hid/ConsumerReport.h>

namespace xuna {
namespace hid_detail {

struct HidGattHandles {
  BLEHIDDevice *hid = nullptr;
  BLECharacteristic *input = nullptr;
  uint16_t serviceStart = 0;
  uint16_t serviceEnd = 0;
  uint16_t hidStart = 0;
  uint16_t hidEnd = 0;
};

inline void setCharacteristicPerm(BLEService *svc, uint16_t uuid16,
                                  esp_gatt_perm_t perm) {
  if (!svc)
    return;
  if (auto *c = svc->getCharacteristic(BLEUUID(uuid16)))
    c->setAccessPermissions(perm);
}

inline void setDescriptorPerm(BLECharacteristic *chr, uint16_t uuid16,
                              esp_gatt_perm_t perm) {
  if (!chr)
    return;
  if (auto *d = chr->getDescriptorByUUID(BLEUUID(uuid16)))
    d->setAccessPermissions(perm);
}

inline void applyHogpEncryptionPerms(BLEHIDDevice *hid,
                                     BLECharacteristic *input) {
  // HOGP §7.1: require link encryption on all HID
  // characteristics/descriptors.
  constexpr esp_gatt_perm_t kEncPerm =
      ESP_GATT_PERM_READ_ENCRYPTED | ESP_GATT_PERM_WRITE_ENCRYPTED;
  if (auto *hidSvc = hid->hidService()) {
    setCharacteristicPerm(hidSvc, 0x2a4a, kEncPerm);
    setCharacteristicPerm(hidSvc, 0x2a4b, kEncPerm);
  }
  if (auto *c = hid->hidControl())
    c->setAccessPermissions(kEncPerm);
  if (auto *c = hid->protocolMode())
    c->setAccessPermissions(kEncPerm);
  if (input) {
    input->setAccessPermissions(kEncPerm);
    setDescriptorPerm(input, 0x2902, kEncPerm);
    setDescriptorPerm(input, 0x2908, kEncPerm);
  }
}

inline void configureHidSecurity(BLESecurity &security) {
  // LE Secure Connections + MITM (Numeric Comparison via DisplayYesNo) +
  // Bonding. Do NOT register BLESecurityCallbacks (avoids synchronous
  // onConfirmPIN in BT task).
  security.setAuthenticationMode(ESP_LE_AUTH_REQ_SC_MITM_BOND);
  security.setCapability(ESP_IO_CAP_IO);
  security.setInitEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  security.setRespEncryptionKey(ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK);
  security.setKeySize(16);
  uint8_t onlySpecified = ESP_BLE_ONLY_ACCEPT_SPECIFIED_AUTH_ENABLE;
  esp_ble_gap_set_security_param(ESP_BLE_SM_ONLY_ACCEPT_SPECIFIED_SEC_AUTH,
                                 &onlySpecified, sizeof(uint8_t));
}

inline void configureHidAdvertising(const char *customServiceUuid) {
  // Advertising payload must fit in 31 bytes:
  // flags (3) + 128-bit XUNA UUID (18) + 16-bit 0x1812 UUID (4) + appearance
  // 0x03C0 (4) = 29 B. Device name stays in scan response.
  auto *adv = BLEDevice::getAdvertising();
  BLEAdvertisementData advData;
  advData.setFlags(ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT);
  advData.setCompleteServices(BLEUUID(customServiceUuid));
  advData.setCompleteServices(BLEUUID(static_cast<uint16_t>(0x1812)));
  advData.setAppearance(GENERIC_HID);
  adv->setAdvertisementData(advData);

  BLEAdvertisementData scanResp;
  scanResp.setName("XUNA");
  adv->setScanResponseData(scanResp);
}

inline void setupHidGattAndAdv(BLEServer *server, BLEService *customService,
                               const char *customServiceUuid,
                               BLESecurity &security, HidGattHandles &out) {
  out.serviceStart = customService ? customService->getHandle() : 0;
  out.serviceEnd = uint16_t(out.serviceStart + 56);

  out.hid = new BLEHIDDevice(server);
  // BLEHIDDevice::manufacturer(std::string) in Arduino-ESP32 2.0.14 requires
  // calling manufacturer() first so the 0x2a29 characteristic is created.
  out.hid->manufacturer()->setValue("XUNA");
  out.hid->pnp(0x01, 0x02E5, 0x0001, 0x0100);
  out.hid->hidInfo(0x00, 0x02);
  out.hid->reportMap(const_cast<uint8_t *>(hid::kConsumerReportMap),
                     sizeof(hid::kConsumerReportMap));
  out.input = out.hid->inputReport(hid::kConsumerReportId);

  if (auto *devInfo = out.hid->deviceInfo()) {
    const uint16_t h = devInfo->getHandle();
    if (h > out.serviceStart)
      out.serviceEnd = h;
  }
  if (auto *hidSvc = out.hid->hidService()) {
    out.hidStart = hidSvc->getHandle();
    out.hidEnd = uint16_t(out.hidStart + 32);
  }
  applyHogpEncryptionPerms(out.hid, out.input);
  out.hid->startServices();
  configureHidSecurity(security);
  configureHidAdvertising(customServiceUuid);
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
