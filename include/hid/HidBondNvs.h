#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Preferences.h>
#include <cstdint>
#include <esp_gap_ble_api.h>
#include <xuna/hid/HidHostsCodec.h>
#include <xuna/hid/RemoteMode.h>

namespace xuna {
namespace hid_detail {

inline void saveLayoutToNvs(uint8_t layout) {
  Preferences prefs;
  if (!prefs.begin("xuna_hid", false))
    return;
  prefs.putUChar("layout", layout == 1 ? 1u : 0u);
  prefs.end();
}

inline void loadSlotsAndLayoutFromNvs(hid::RemoteMode &remote,
                                      hid::HidSlotTable &slots) {
  {
    Preferences lprefs;
    if (lprefs.begin("xuna_hid", true)) {
      const uint8_t layout = lprefs.getUChar("layout", 0);
      remote.setLayout(layout == 1 ? hid::RemoteLayout::Workflows
                                   : hid::RemoteLayout::Media);
      lprefs.end();
    }
  }
  Preferences prefs;
  if (!prefs.begin("xuna_hid", true))
    return;
  uint8_t blob[hid::HidSlotTable::kBlobSize] = {};
  if (prefs.getBytesLength("slots") == sizeof(blob) &&
      prefs.getBytes("slots", blob, sizeof(blob)) == sizeof(blob)) {
    slots.decodeBlob(blob, sizeof(blob));
  }
  prefs.end();
}

inline void saveSlotsToNvs(const hid::HidSlotTable &slots) {
  Preferences prefs;
  if (!prefs.begin("xuna_hid", false))
    return;
  uint8_t blob[hid::HidSlotTable::kBlobSize] = {};
  slots.encodeBlob(blob);
  prefs.putBytes("slots", blob, sizeof(blob));
  prefs.end();
}

inline uint8_t bondCount() {
  const int n = esp_ble_get_bond_device_num();
  return n > 0 ? uint8_t(n > 255 ? 255 : n) : 0;
}

inline int loadBondList(esp_ble_bond_dev_t list[16]) {
  int devNum = esp_ble_get_bond_device_num();
  if (devNum <= 0)
    return 0;
  if (devNum > 16)
    devNum = 16;
  if (esp_ble_get_bond_device_list(&devNum, list) != ESP_OK)
    return -1;
  return devNum;
}

inline bool hasBondHash(const esp_ble_bond_dev_t *list, int devNum,
                        uint32_t addrHash) {
  for (int i = 0; i < devNum; ++i) {
    if (hid::HidSlotTable::hashAddress(list[i].bd_addr) == addrHash)
      return true;
  }
  return false;
}

inline bool pruneMissingBondSlots(hid::HidSlotTable &slots,
                                  const esp_ble_bond_dev_t *list, int devNum) {
  bool changed = false;
  for (uint8_t s = 0; s < hid::HidHostsCodec::kMaxSlots; ++s) {
    const auto &e = slots.entry(s);
    if (e.used && !hasBondHash(list, devNum, e.addrHash)) {
      slots.forgetSlot(s);
      changed = true;
    }
  }
  return changed;
}

inline bool ingestUnmappedBonds(hid::HidSlotTable &slots,
                                esp_ble_bond_dev_t *list, int devNum,
                                uint16_t currentDay) {
  bool changed = false;
  for (int i = 0; i < devNum; ++i) {
    if (slots.findByAddress(list[i].bd_addr) >= 0)
      continue;
    if (slots.canAcceptBond(list[i].bd_addr)) {
      slots.upsertAddress(list[i].bd_addr, false, currentDay);
      changed = true;
    } else {
      esp_ble_remove_bond_device(list[i].bd_addr);
    }
  }
  return changed;
}

inline void reconcileBondsWithSlots(hid::HidSlotTable &slots,
                                    uint16_t currentDay) {
  esp_ble_bond_dev_t list[16] = {};
  const int devNum = loadBondList(list);
  if (devNum < 0)
    return;
  const bool pruned = pruneMissingBondSlots(slots, list, devNum);
  const bool ingested = ingestUnmappedBonds(slots, list, devNum, currentDay);
  if (pruned || ingested)
    saveSlotsToNvs(slots);
}

inline void removeBondsByAddrHash(uint32_t hash) {
  esp_ble_bond_dev_t list[16] = {};
  const int devNum = loadBondList(list);
  for (int i = 0; i < devNum; ++i) {
    if (hid::HidSlotTable::hashAddress(list[i].bd_addr) == hash)
      esp_ble_remove_bond_device(list[i].bd_addr);
  }
}

inline int forgetAllBonds() {
  esp_ble_bond_dev_t list[16] = {};
  const int devNum = loadBondList(list);
  int removed = 0;
  for (int i = 0; i < devNum; ++i) {
    if (esp_ble_remove_bond_device(list[i].bd_addr) == ESP_OK)
      ++removed;
  }
  return removed;
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
