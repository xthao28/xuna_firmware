#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Arduino.h>
#include <BLEServer.h>
#include <cstring>
#include <xuna/hid/ConsumerReport.h>
#include <xuna/hid/HidHostsCodec.h>
#include <xuna/hid/HidLinkRoles.h>
#include <xuna/hid/PairingWindow.h>
#include <xuna/hid/RemoteMode.h>
#include <xuna/protocol/V1LifeCoreAdapter.h>
#include "HidBondNvs.h"
#include "HidDiagnosticsSerial.h"
#include "HidInteractionSteps.h"
#include "HidPeerLinkManager.h"
#include "HidTypes.h"
#if defined(XUNA_AMS) && XUNA_AMS
#include "../AmsGattClient.h"
#endif

namespace xuna {
namespace hid_detail {

struct HidCommandContext {
  BLEServer *server;
  HidPeerLinkManager &links;
  hid::HidSlotTable &slots;
  hid::PairingWindow &pairingWindow;
  hid::ForgetAllConfirm &forgetAllConfirm;
  hid::ActionApprovalConfirm &actionApproval;
  hid::RemoteMode &remote;
  HidPromptFlags &prompts;
  uint32_t &lastBubbleRefreshMs;
#if defined(XUNA_AMS) && XUNA_AMS
  AmsGattClient &ams;
#endif
};

inline void forgetHostSlot(uint8_t slot, HidCommandContext &ctx) {
  if (slot >= hid::HidHostsCodec::kMaxSlots)
    return;
  const auto &entry = ctx.slots.entry(slot);
  const uint32_t hash = entry.used ? entry.addrHash : 0;
  if (hash != 0) {
    const uint16_t toDisc = ctx.links.findConnIdByAddrHash(hash);
    if (toDisc != hid::HidLinkRoles::kNoConnId && ctx.server)
      ctx.server->disconnect(toDisc);
    removeBondsByAddrHash(hash);
  }
  if (ctx.slots.forgetSlot(slot))
    saveSlotsToNvs(ctx.slots);
}

inline uint8_t handleApprovalSubOp(uint8_t subOp, uint8_t slot, uint32_t now,
                                   HidCommandContext &ctx) {
  if (subOp == 5) {
    if (slot > hid::ActionApprovalConfirm::kMaxTimeoutSec)
      return V1LifeCoreAdapter::kInvalidArgument;
    ctx.actionApproval.start(slot, now);
    ctx.prompts.approvalPending = true;
    Serial.printf("hid hosts_cmd=prompt_approval timeout_sec=%u\n",
                  unsigned(slot));
    return V1LifeCoreAdapter::kOk;
  }
  if (slot != 0)
    return V1LifeCoreAdapter::kInvalidArgument;
  if (ctx.actionApproval.pending()) {
    ctx.actionApproval.cancel();
    ctx.prompts.approvalCancelPending = true;
  }
  Serial.println("hid hosts_cmd=cancel_approval");
  return V1LifeCoreAdapter::kOk;
}

inline uint8_t dispatchHidHostsCommand(uint8_t subOp, uint8_t slot,
                                       uint32_t requestId, uint32_t now,
                                       HidCommandContext &ctx) {
  switch (subOp) {
  case 1:
    if (slot >= hid::HidHostsCodec::kMaxSlots)
      return V1LifeCoreAdapter::kInvalidArgument;
    forgetHostSlot(slot, ctx);
    Serial.printf("hid hosts_cmd=forget_slot slot=%u\n", unsigned(slot));
    return V1LifeCoreAdapter::kOk;
  case 2:
    ctx.forgetAllConfirm.start(requestId, now);
    ctx.prompts.forgetAllPending = true;
    Serial.printf("hid hosts_cmd=forget_all_prompt req=%u\n",
                  unsigned(requestId));
    return V1LifeCoreAdapter::kDeferred;
  case 3:
    ctx.pairingWindow.open(now);
    ctx.prompts.pairingWindowPending = true;
    Serial.println("hid hosts_cmd=open_pairing_window");
    return V1LifeCoreAdapter::kOk;
  case 4:
    if (slot > 1)
      return V1LifeCoreAdapter::kInvalidArgument;
    ctx.remote.setLayout(slot == 1 ? hid::RemoteLayout::Workflows
                                   : hid::RemoteLayout::Media);
    saveLayoutToNvs(slot);
    Serial.printf("hid hosts_cmd=set_layout layout=%u\n", unsigned(slot));
    return V1LifeCoreAdapter::kOk;
  case 5:
  case 6:
    return handleApprovalSubOp(subOp, slot, now, ctx);
  default:
    return V1LifeCoreAdapter::kInvalidArgument;
  }
}

template <typename PrintStatusFn, typename SendKeyFn>
inline void handleHidSerialCommand(const char *line, uint32_t nowMs,
                                   HidUiAction &ui, HidCommandContext &ctx,
                                   PrintStatusFn printStatusFn,
                                   SendKeyFn sendKeyFn) {
  while (*line == ' ')
    ++line;
  if (std::strcmp(line, "hid status") == 0) {
    printStatusFn();
  } else if (std::strcmp(line, "hid forget") == 0) {
    const int removed = forgetAllBonds();
    ctx.slots.forgetAll();
    saveSlotsToNvs(ctx.slots);
    Serial.printf("hid forget removed=%d\n", removed);
  } else if (std::strcmp(line, "hid window") == 0) {
    ctx.pairingWindow.open(nowMs);
    setUiSpeech(ui, "Đang mở ghép đôi Bluetooth (60s)", nowMs,
                ctx.lastBubbleRefreshMs);
    Serial.println("hid window=open");
  } else if (std::strncmp(line, "hid send ", 9) == 0) {
    handleHidSendSerial(line + 9, nowMs, sendKeyFn);
  } else if (std::strcmp(line, "hid stop") == 0) {
    const bool sent = sendKeyFn(hid::ConsumerKey::Stop, nowMs);
    setUiSpeech(ui, "Đã dừng", nowMs, ctx.lastBubbleRefreshMs);
    Serial.printf("hid stop sent=%u\n", sent ? 1u : 0u);
#if defined(XUNA_AMS) && XUNA_AMS
  } else if (std::strcmp(line, "ams status") == 0) {
    Serial.printf(
        "ams ready=%u mask=0x%04x playing=%u title=\"%s\" artist=\"%s\"\n",
        ctx.ams.ready() ? 1u : 0u,
        unsigned(ctx.ams.model().supportedCommandsMask()),
        ctx.ams.model().playing() ? 1u : 0u, ctx.ams.model().title(),
        ctx.ams.model().artist());
#endif
  }
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
