#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <cstring>
#include <esp_bt.h>
#include <esp_gap_ble_api.h>
#include <xuna/hid/HidHostsCodec.h>
#include <xuna/hid/HidLinkRoles.h>
#include "HidTypes.h"

namespace xuna {
namespace hid_detail {

// Thread-safe BLE peer address table, dual-link role tracker, and numeric
// confirmation token store shared between BT callbacks and the main loop.
class HidPeerLinkManager {
public:
  void onConnect(BLEServer *server, uint16_t connId, const esp_bd_addr_t bda,
                 uint32_t nowMs, HidSessionAtomics refs) {
    hid::HidLinkRoles::Action r;
    bool adv = false;
    portENTER_CRITICAL(&mux_);
    r = roles_.onConnect(connId, nowMs);
    if (!r.refuse) {
      rememberPeerLocked(connId, bda);
      syncAppAtomicsLocked(r, refs);
      adv = roles_.shouldAdvertise();
    }
    portEXIT_CRITICAL(&mux_);

    if (r.disconnect && r.disconnectConnId != hid::HidLinkRoles::kNoConnId) {
      server->disconnect(r.disconnectConnId);
      return;
    }
    if (connId <= 8) {
      esp_ble_tx_power_set(static_cast<esp_ble_power_type_t>(
                               ESP_BLE_PWR_TYPE_CONN_HDL0 + connId),
                           ESP_PWR_LVL_N0);
    }
    uint8_t remoteBda[ESP_BD_ADDR_LEN];
    std::memcpy(remoteBda, bda, ESP_BD_ADDR_LEN);
    server->updateConnParams(remoteBda, 0x10, 0x20, 0, 400);
    if (adv)
      BLEDevice::startAdvertising();
  }

  bool onDisconnect(uint16_t connId, HidSessionAtomics refs,
                    esp_bd_addr_t outBda) {
    hid::HidLinkRoles::Action r;
    bool adv = false;
    bool hadBda = false;
    portENTER_CRITICAL(&mux_);
    hadBda = bdaForConnIdLocked(connId, outBda);
    r = roles_.onDisconnect(connId);
    forgetPeerLocked(connId);
    syncAppAtomicsLocked(r, refs);
    adv = roles_.shouldAdvertise();
    portEXIT_CRITICAL(&mux_);

    if (adv)
      BLEDevice::startAdvertising();
    return hadBda;
  }

  bool onAppAccess(uint16_t connId, BLEServer *server, HidSessionAtomics refs) {
    if (connId == hid::HidLinkRoles::kNoConnId)
      return refs.appConn.load();
    hid::HidLinkRoles::Action r;
    bool isApp = false;
    portENTER_CRITICAL(&mux_);
    r = roles_.onAppAccess(connId);
    syncAppAtomicsLocked(r, refs);
    isApp = (roles_.appConnId() == connId);
    portEXIT_CRITICAL(&mux_);

    if (r.disconnect && r.disconnectConnId != hid::HidLinkRoles::kNoConnId &&
        server) {
      server->disconnect(r.disconnectConnId);
    }
    return isApp;
  }

  void tickSquatter(uint32_t nowMs, BLEServer *server, HidSessionAtomics refs) {
    hid::HidLinkRoles::Action tr;
    portENTER_CRITICAL(&mux_);
    tr = roles_.tick(nowMs);
    syncAppAtomicsLocked(tr, refs);
    portEXIT_CRITICAL(&mux_);
    if (tr.disconnect && tr.disconnectConnId != hid::HidLinkRoles::kNoConnId &&
        server) {
      Serial.printf("hid squatter_timeout conn=%u\n",
                    unsigned(tr.disconnectConnId));
      server->disconnect(tr.disconnectConnId);
    }
  }

  void applyEncryptedRole(uint16_t connId, bool encrypted, BLEServer *server) {
    hid::HidLinkRoles::Action r;
    bool adv = false;
    portENTER_CRITICAL(&mux_);
    r = roles_.onEncrypted(connId, encrypted);
    adv = roles_.shouldAdvertise();
    portEXIT_CRITICAL(&mux_);
    if (r.disconnect && r.disconnectConnId != hid::HidLinkRoles::kNoConnId &&
        server) {
      server->disconnect(r.disconnectConnId);
    }
    if (!adv)
      BLEDevice::getAdvertising()->stop();
  }

  void rememberPeer(uint16_t connId, const esp_bd_addr_t bda) {
    portENTER_CRITICAL(&mux_);
    rememberPeerLocked(connId, bda);
    portEXIT_CRITICAL(&mux_);
  }

  bool bdaForConnId(uint16_t connId, esp_bd_addr_t outBda) const {
    portENTER_CRITICAL(&mux_);
    const bool found = bdaForConnIdLocked(connId, outBda);
    portEXIT_CRITICAL(&mux_);
    return found;
  }

  void lookupAuthPeer(const esp_bd_addr_t bda, uint16_t &outConnId,
                      bool &outIsApp) const {
    outConnId = hid::HidLinkRoles::kNoConnId;
    outIsApp = false;
    portENTER_CRITICAL(&mux_);
    outConnId = connIdForBdaLocked(bda);
    if (outConnId != hid::HidLinkRoles::kNoConnId)
      outIsApp = (roles_.appConnId() == outConnId);
    portEXIT_CRITICAL(&mux_);
  }

  uint16_t findConnIdByAddrHash(uint32_t hash) const {
    uint16_t found = hid::HidLinkRoles::kNoConnId;
    portENTER_CRITICAL(&mux_);
    for (size_t i = 0; i < 4; ++i) {
      if (peers_[i].active &&
          hid::HidSlotTable::hashAddress(peers_[i].bda) == hash) {
        found = peers_[i].connId;
        break;
      }
    }
    portEXIT_CRITICAL(&mux_);
    return found;
  }

  uint8_t connectedSlot(const hid::HidSlotTable &slots, bool forHid) const {
    esp_bd_addr_t bda = {};
    bool found = false;
    portENTER_CRITICAL(&mux_);
    if (forHid && roles_.hidConnected()) {
      found = bdaForConnIdLocked(roles_.hidConnId(), bda);
    } else if (!forHid && roles_.appConnected()) {
      found = bdaForConnIdLocked(roles_.appConnId(), bda);
    }
    portEXIT_CRITICAL(&mux_);
    if (!found)
      return hid::HidHostsCodec::kNoSlot;
    const int idx = slots.findByAddress(bda);
    return idx >= 0 ? uint8_t(idx) : hid::HidHostsCodec::kNoSlot;
  }

  uint8_t allocToken(const esp_bd_addr_t bda) {
    const uint8_t t = uint8_t(nextToken_ & 3u);
    ++nextToken_;
    std::memcpy(tokenBda_[t], bda, ESP_BD_ADDR_LEN);
    return t;
  }

  void sendConfirmReply(uint8_t token, bool accept) {
    esp_bd_addr_t bda;
    std::memcpy(bda, tokenBda_[token & 3u], ESP_BD_ADDR_LEN);
    esp_ble_confirm_reply(bda, accept);
  }

  bool shouldAdvertise() const {
    portENTER_CRITICAL(&mux_);
    const bool s = roles_.shouldAdvertise();
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  bool appConnected() const {
    portENTER_CRITICAL(&mux_);
    const bool c = roles_.appConnected();
    portEXIT_CRITICAL(&mux_);
    return c;
  }

  uint16_t appConnId() const {
    portENTER_CRITICAL(&mux_);
    const uint16_t id = roles_.appConnId();
    portEXIT_CRITICAL(&mux_);
    return id;
  }

  bool hidConnected() const {
    portENTER_CRITICAL(&mux_);
    const bool c = roles_.hidConnected();
    portEXIT_CRITICAL(&mux_);
    return c;
  }

  uint8_t linkCount() const {
    portENTER_CRITICAL(&mux_);
    const uint8_t n = roles_.linkCount();
    portEXIT_CRITICAL(&mux_);
    return n;
  }

  uint16_t hidConnId() const {
    portENTER_CRITICAL(&mux_);
    const uint16_t id = roles_.hidConnId();
    portEXIT_CRITICAL(&mux_);
    return id;
  }

private:
  void syncAppAtomicsLocked(const hid::HidLinkRoles::Action &action,
                            HidSessionAtomics refs) {
    refs.appConn.store(roles_.appConnected());
    refs.central.store(roles_.appConnId());
    if (action.sessionBump)
      ++refs.session;
  }

  void rememberPeerLocked(uint16_t connId, const esp_bd_addr_t bda) {
    for (size_t i = 0; i < 4; ++i) {
      if (peers_[i].active && peers_[i].connId == connId) {
        std::memcpy(peers_[i].bda, bda, ESP_BD_ADDR_LEN);
        return;
      }
    }
    for (size_t i = 0; i < 4; ++i) {
      if (!peers_[i].active) {
        peers_[i].active = true;
        peers_[i].connId = connId;
        std::memcpy(peers_[i].bda, bda, ESP_BD_ADDR_LEN);
        return;
      }
    }
  }

  void forgetPeerLocked(uint16_t connId) {
    for (size_t i = 0; i < 4; ++i) {
      if (peers_[i].active && peers_[i].connId == connId) {
        peers_[i].active = false;
        peers_[i].connId = hid::HidLinkRoles::kNoConnId;
      }
    }
  }

  uint16_t connIdForBdaLocked(const esp_bd_addr_t bda) const {
    for (size_t i = 0; i < 4; ++i) {
      if (peers_[i].active &&
          std::memcmp(peers_[i].bda, bda, ESP_BD_ADDR_LEN) == 0) {
        return peers_[i].connId;
      }
    }
    return hid::HidLinkRoles::kNoConnId;
  }

  bool bdaForConnIdLocked(uint16_t connId, esp_bd_addr_t outBda) const {
    if (connId == hid::HidLinkRoles::kNoConnId)
      return false;
    for (size_t i = 0; i < 4; ++i) {
      if (peers_[i].active && peers_[i].connId == connId) {
        std::memcpy(outBda, peers_[i].bda, ESP_BD_ADDR_LEN);
        return true;
      }
    }
    return false;
  }

  mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  HidPeerEntry peers_[4] = {};
  esp_bd_addr_t tokenBda_[4] = {};
  uint8_t nextToken_ = 0;
  hid::HidLinkRoles roles_;
};

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
