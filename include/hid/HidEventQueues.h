#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Arduino.h>
#include <BLEServer.h>
#include <cstdio>
#include <cstring>
#include <esp_gap_ble_api.h>
#include <esp_gatts_api.h>
#include <xuna/hid/HidHostsCodec.h>
#include <xuna/hid/PairingConfirm.h>
#include <xuna/hid/PairingWindow.h>
#include "HidBondNvs.h"
#include "HidGattSetup.h"
#include "HidPeerLinkManager.h"
#include "HidTypes.h"
#if defined(XUNA_AMS) && XUNA_AMS
#include "../AmsGattClient.h"
#endif

namespace xuna {
namespace hid_detail {

struct HidQueueContext {
  BLEServer *server;
  HidPeerLinkManager &links;
  hid::HidSlotTable &slots;
  hid::PairingWindow &pairingWindow;
  hid::PairingConfirm &pairing;
#if defined(XUNA_AMS) && XUNA_AMS
  AmsGattClient &ams;
#endif
  bool inEgg;
  bool qrCardOpen;
  uint16_t currentDay;
  uint32_t &lastBubbleRefreshMs;
};

inline bool inHandleRange(uint16_t handle, uint16_t start, uint16_t end) {
  return start > 0 && handle >= start && handle < end;
}

inline void enqueueGapEvent(QueueHandle_t queue, esp_gap_ble_cb_event_t event,
                            esp_ble_gap_cb_param_t *param) {
  if (!queue || !param)
    return;
  HidGapEvent ev = {};
  switch (event) {
  case ESP_GAP_BLE_NC_REQ_EVT:
    ev.type = HidGapEvent::Type::NumericConfirm;
    std::memcpy(ev.bda, param->ble_security.key_notif.bd_addr, ESP_BD_ADDR_LEN);
    ev.passkey = param->ble_security.key_notif.passkey;
    xQueueSend(queue, &ev, 0);
    break;
  case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
    ev.type = HidGapEvent::Type::PasskeyNotify;
    std::memcpy(ev.bda, param->ble_security.key_notif.bd_addr, ESP_BD_ADDR_LEN);
    ev.passkey = param->ble_security.key_notif.passkey;
    xQueueSend(queue, &ev, 0);
    break;
  case ESP_GAP_BLE_AUTH_CMPL_EVT:
    ev.type = HidGapEvent::Type::AuthComplete;
    std::memcpy(ev.bda, param->ble_security.auth_cmpl.bd_addr, ESP_BD_ADDR_LEN);
    ev.success = param->ble_security.auth_cmpl.success;
    ev.failReason = param->ble_security.auth_cmpl.fail_reason;
    xQueueSend(queue, &ev, 0);
    break;
  default:
    break;
  }
}

inline void enqueueGattsAccess(QueueHandle_t queue,
                               const HidGattHandles &handles, uint16_t handle,
                               uint16_t connId) {
  HidGattsEvent ev = {};
  if (inHandleRange(handle, handles.serviceStart, handles.serviceEnd)) {
    ev.type = HidGattsEvent::Type::AppAccess;
  } else if (inHandleRange(handle, handles.hidStart, handles.hidEnd)) {
    ev.type = HidGattsEvent::Type::HidAccess;
  } else {
    return;
  }
  ev.connId = connId;
  xQueueSend(queue, &ev, 0);
}

inline void enqueueGattsEvent(QueueHandle_t queue,
                              const HidGattHandles &handles,
                              esp_gatts_cb_event_t event,
                              esp_ble_gatts_cb_param_t *param) {
  if (!queue || !param)
    return;
  switch (event) {
  case ESP_GATTS_CONNECT_EVT: {
    HidGattsEvent ev = {};
    ev.type = HidGattsEvent::Type::Connect;
    ev.connId = param->connect.conn_id;
    std::memcpy(ev.bda, param->connect.remote_bda, ESP_BD_ADDR_LEN);
    xQueueSend(queue, &ev, 0);
    break;
  }
  case ESP_GATTS_READ_EVT:
    enqueueGattsAccess(queue, handles, param->read.handle, param->read.conn_id);
    break;
  case ESP_GATTS_WRITE_EVT:
    enqueueGattsAccess(queue, handles, param->write.handle,
                       param->write.conn_id);
    break;
  default:
    break;
  }
}

inline void handleGattsConnect(HidGattsEvent &ge, HidQueueContext &ctx,
                               HidSessionAtomics refs) {
  ctx.links.rememberPeer(ge.connId, ge.bda);
  const int existingSlot = ctx.slots.findByAddress(ge.bda);
  if (existingSlot < 0)
    return;
  ctx.slots.upsertAddress(ge.bda, false, ctx.currentDay);
  if (ctx.slots.entry(uint8_t(existingSlot)).isAppPhone &&
      !ctx.links.appConnected()) {
    ctx.links.onAppAccess(ge.connId, ctx.server, refs);
  }
#if defined(XUNA_AMS) && XUNA_AMS
  ctx.ams.onPeerEncrypted(ge.bda);
#endif
}

inline void handleGattsAppAccess(const HidGattsEvent &ge, HidQueueContext &ctx,
                                 HidSessionAtomics refs) {
  if (!ctx.links.onAppAccess(ge.connId, ctx.server, refs))
    return;
  esp_bd_addr_t bda = {};
  if (!ctx.links.bdaForConnId(ge.connId, bda))
    return;
  const int slot = ctx.slots.findByAddress(bda);
  if (slot >= 0 && !ctx.slots.entry(uint8_t(slot)).isAppPhone) {
    ctx.slots.markAppPhone(hid::HidSlotTable::hashAddress(bda), ctx.currentDay);
    saveSlotsToNvs(ctx.slots);
  }
}

inline void handleGapNumericConfirm(HidGapEvent &ev, uint32_t nowMs,
                                    HidUiAction &ui, HidQueueContext &ctx) {
  const bool existingSlot = ctx.slots.findByAddress(ev.bda) >= 0;
  if (!ctx.pairingWindow.allowPrompt(nowMs, ctx.slots.usedCount(), ctx.inEgg,
                                     ctx.qrCardOpen, existingSlot)) {
    esp_ble_confirm_reply(ev.bda, false);
    Serial.println("hid nc_req rejected=window_closed");
    return;
  }
  const uint8_t token = ctx.links.allocToken(ev.bda);
  const auto r = ctx.pairing.request(ev.passkey, token, nowMs);
  if (r.reply != hid::PairingReply::None) {
    ctx.links.sendConfirmReply(r.replyToken,
                               r.reply == hid::PairingReply::Accept);
  }
  if (r.show) {
    ui.wake = true;
    ui.closeCard = true;
    formatPasskeyPrompt(ui.speech, sizeof(ui.speech), r.passkey);
    ui.showSpeech = true;
    ui.clearSpeech = false;
    ctx.lastBubbleRefreshMs = nowMs;
    Serial.printf("hid nc_req passkey=%06u\n",
                  unsigned(r.passkey % 1000000u));
  }
}

inline void handleGapPasskeyNotify(const HidGapEvent &ev, uint32_t nowMs,
                                   HidUiAction &ui, HidQueueContext &ctx) {
  const bool existingSlot = ctx.slots.findByAddress(ev.bda) >= 0;
  if (!ctx.pairingWindow.allowPrompt(nowMs, ctx.slots.usedCount(), ctx.inEgg,
                                     ctx.qrCardOpen, existingSlot)) {
    Serial.println("hid passkey_notif rejected=window_closed");
    return;
  }
  ui.wake = true;
  ui.closeCard = true;
  std::snprintf(ui.speech, sizeof(ui.speech), "Mã ghép đôi: %03u %03u",
                unsigned((ev.passkey / 1000u) % 1000u),
                unsigned(ev.passkey % 1000u));
  ui.showSpeech = true;
  ui.clearSpeech = false;
  ctx.lastBubbleRefreshMs = nowMs;
  Serial.printf("hid passkey_notif passkey=%06u\n",
                unsigned(ev.passkey % 1000000u));
}

inline void handleGapAuthComplete(HidGapEvent &ev, HidQueueContext &ctx) {
  uint16_t connId = hid::HidLinkRoles::kNoConnId;
  bool isApp = false;
  ctx.links.lookupAuthPeer(ev.bda, connId, isApp);
  Serial.printf("hid auth_cmpl conn=%u success=%u reason=0x%02x\n",
                unsigned(connId), ev.success ? 1u : 0u,
                unsigned(ev.failReason));
  if (ev.success) {
    if (!ctx.slots.canAcceptBond(ev.bda)) {
      esp_ble_remove_bond_device(ev.bda);
      if (connId != hid::HidLinkRoles::kNoConnId && ctx.server)
        ctx.server->disconnect(connId);
      Serial.println("hid auth_cmpl rejected=slots_full");
      return;
    }
    ctx.slots.upsertAddress(ev.bda, isApp, ctx.currentDay);
    saveSlotsToNvs(ctx.slots);
    ctx.pairingWindow.onBondSuccess();
#if defined(XUNA_AMS) && XUNA_AMS
    ctx.ams.onPeerEncrypted(ev.bda);
#endif
  }
  if (connId != hid::HidLinkRoles::kNoConnId)
    ctx.links.applyEncryptedRole(connId, ev.success, ctx.server);
}

inline void drainHidQueues(QueueHandle_t gattsQueue, QueueHandle_t gapQueue,
                           uint32_t nowMs, HidUiAction &ui,
                           HidQueueContext &ctx, HidSessionAtomics refs) {
  HidGattsEvent ge;
  while (xQueueReceive(gattsQueue, &ge, 0) == pdTRUE) {
    if (ge.type == HidGattsEvent::Type::Connect) {
      handleGattsConnect(ge, ctx, refs);
    } else if (ge.type == HidGattsEvent::Type::AppAccess) {
      handleGattsAppAccess(ge, ctx, refs);
    } else if (ge.type == HidGattsEvent::Type::HidAccess) {
      ctx.links.applyEncryptedRole(ge.connId, true, ctx.server);
    }
  }
  HidGapEvent ev;
  while (xQueueReceive(gapQueue, &ev, 0) == pdTRUE) {
    if (ev.type == HidGapEvent::Type::NumericConfirm) {
      handleGapNumericConfirm(ev, nowMs, ui, ctx);
    } else if (ev.type == HidGapEvent::Type::PasskeyNotify) {
      handleGapPasskeyNotify(ev, nowMs, ui, ctx);
    } else if (ev.type == HidGapEvent::Type::AuthComplete) {
      handleGapAuthComplete(ev, ctx);
    }
  }
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
