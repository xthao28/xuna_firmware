#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Arduino.h>
#include <BLEServer.h>
#include <cstdio>
#include <xuna/hid/ConsumerReport.h>
#include <xuna/hid/HidHostsCodec.h>
#include <xuna/hid/PairingConfirm.h>
#include <xuna/hid/RemoteMode.h>
#include <xuna/protocol/V1LifeCoreAdapter.h>
#include "HidBondNvs.h"
#include "HidPeerLinkManager.h"
#include "HidTypes.h"

namespace xuna {
namespace hid_detail {

struct HidPromptFlags {
  bool pairingWindowPending = false;
  bool forgetAllPending = false;
  bool approvalPending = false;
  bool approvalCancelPending = false;
};

struct HidDeferredState {
  bool ready = false;
  uint32_t requestId = 0;
  uint8_t result = 0;
};

inline hid::RemoteInput makeRemoteInput(bool happy, bool idle, bool happyHold,
                                        bool idleHold, bool bothHold) {
  hid::RemoteInput in;
  in.happy = happy;
  in.idle = idle;
  in.happyHold = happyHold;
  in.idleHold = idleHold;
  in.bothHold = bothHold;
  return in;
}

inline void flushPendingPrompts(HidPromptFlags &flags, uint32_t nowMs,
                                HidUiAction &ui,
                                uint32_t &lastBubbleRefreshMs) {
  if (flags.pairingWindowPending) {
    flags.pairingWindowPending = false;
    ui.wake = true;
    setUiSpeech(ui, "Đang mở ghép đôi Bluetooth (60s)", nowMs,
                lastBubbleRefreshMs);
  }
  if (flags.forgetAllPending) {
    flags.forgetAllPending = false;
    ui.wake = true;
    setUiSpeech(ui, "Xóa hết máy đã ghép? GPIO0 đồng ý · GPIO14 hủy", nowMs,
                lastBubbleRefreshMs);
  }
  if (flags.approvalPending) {
    flags.approvalPending = false;
    ui.wake = true;
    setUiSpeech(ui, "Duyệt thao tác? GPIO0 đồng ý · GPIO14 hủy", nowMs,
                lastBubbleRefreshMs);
  }
  if (flags.approvalCancelPending) {
    flags.approvalCancelPending = false;
    ui.clearSpeech = true;
  }
}

inline void stepPairingConfirm(hid::PairingConfirm &pairing,
                               HidPeerLinkManager &links,
                               const hid::RemoteInput &rawButtons,
                               uint32_t nowMs, HidUiAction &ui) {
  const auto pr = pairing.update(rawButtons, nowMs);
  if (pr.reply != hid::PairingReply::None) {
    links.sendConfirmReply(pr.replyToken, pr.reply == hid::PairingReply::Accept);
    ui.clearSpeech = true;
    Serial.printf("hid pairing_reply=%s\n",
                  pr.reply == hid::PairingReply::Accept ? "accept" : "reject");
  }
  if (pr.consumed)
    ui.consumed = true;
}

inline void stepForgetAllConfirm(hid::ForgetAllConfirm &confirm,
                                 HidPeerLinkManager &links, BLEServer *server,
                                 hid::HidSlotTable &slots,
                                 HidDeferredState &deferred,
                                 const hid::RemoteInput &rawButtons,
                                 uint32_t nowMs, HidUiAction &ui,
                                 uint32_t &lastBubbleRefreshMs) {
  if (ui.consumed || !confirm.pending())
    return;
  const auto fr = confirm.update(rawButtons, nowMs);
  if (fr.consumed)
    ui.consumed = true;
  if (fr.outcome == hid::ForgetAllConfirm::Outcome::Confirmed) {
    const uint16_t hConn = links.hidConnId();
    if (hConn != hid::HidLinkRoles::kNoConnId && hConn != links.appConnId() &&
        server) {
      server->disconnect(hConn);
    }
    forgetAllBonds();
    slots.forgetAll();
    saveSlotsToNvs(slots);
    deferred.requestId = fr.requestId;
    deferred.result = V1LifeCoreAdapter::kOk;
    deferred.ready = true;
    setUiSpeech(ui, "Đã xóa thiết bị đã ghép", nowMs, lastBubbleRefreshMs);
    Serial.println("hid forget_all confirmed=1");
  } else if (fr.outcome == hid::ForgetAllConfirm::Outcome::Expired) {
    deferred.requestId = fr.requestId;
    deferred.result = V1LifeCoreAdapter::kExpired;
    deferred.ready = true;
    ui.clearSpeech = true;
    Serial.println("hid forget_all confirmed=0");
  }
}

inline void stepActionApproval(hid::ActionApprovalConfirm &approval,
                               const hid::RemoteInput &rawButtons,
                               uint32_t nowMs, HidUiAction &ui,
                               uint32_t &lastBubbleRefreshMs) {
  if (ui.consumed || !approval.pending())
    return;
  const auto ar = approval.update(rawButtons, nowMs);
  if (ar.consumed)
    ui.consumed = true;
  if (ar.decision == hid::RemoteEventCode::ApprovalApprove) {
    ui.approvalDecision = uint8_t(hid::RemoteEventCode::ApprovalApprove);
    ui.sparkle = true;
    setUiSpeech(ui, "Đã duyệt thao tác", nowMs, lastBubbleRefreshMs);
    Serial.println("hid approval_decision=approve");
  } else if (ar.decision == hid::RemoteEventCode::ApprovalReject) {
    ui.approvalDecision = uint8_t(hid::RemoteEventCode::ApprovalReject);
    setUiSpeech(ui, "Đã từ chối thao tác", nowMs, lastBubbleRefreshMs);
    Serial.println("hid approval_decision=reject");
  } else if (ar.expired) {
    ui.clearSpeech = true;
    Serial.println("hid approval_decision=expired");
  }
}

template <typename RemoteResultT, typename SendKeyFn, typename FormatBubbleFn>
inline void applyRemoteModeResult(const RemoteResultT &rr, unsigned slotNum,
                                  uint32_t nowMs, HidUiAction &ui,
                                  uint32_t &lastBubbleRefreshMs,
                                  SendKeyFn sendKeyFn,
                                  FormatBubbleFn formatBubbleFn) {
  if (rr.enter) {
    ui.wake = true;
    ui.sparkle = true;
    char buf[96];
    formatBubbleFn(slotNum, buf, sizeof(buf));
    setUiSpeech(ui, buf, nowMs, lastBubbleRefreshMs);
    Serial.printf("hid remote=on slot=%u\n", slotNum);
  }
  if (rr.key != hid::ConsumerKey::None) {
    const bool sent = sendKeyFn(rr.key, nowMs);
    ui.sparkle = true;
    char buf[96];
    formatBubbleFn(slotNum, buf, sizeof(buf));
    setUiSpeech(ui, buf, nowMs, lastBubbleRefreshMs);
    Serial.printf("hid remote_key=0x%02x sent=%u\n",
                  unsigned(static_cast<uint8_t>(rr.key)), sent ? 1u : 0u);
  }
  if (rr.workflowSlot != 0) {
    ui.remoteWorkflowSlot = rr.workflowSlot;
    ui.sparkle = true;
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Đang chạy: phím tắt %u",
                  unsigned(rr.workflowSlot));
    setUiSpeech(ui, buf, nowMs, lastBubbleRefreshMs);
    Serial.printf("hid remote_workflow slot=%u\n", unsigned(rr.workflowSlot));
  }
  if (rr.stop) {
    sendKeyFn(hid::ConsumerKey::Stop, nowMs);
    ui.remoteStop = true;
    setUiSpeech(ui, "Đã dừng", nowMs, lastBubbleRefreshMs);
    Serial.println("hid remote=stop");
  }
  if (rr.exit) {
    if (!rr.stop && !ui.showSpeech)
      ui.clearSpeech = true;
    Serial.printf("hid remote=off advance_scene=%u stop=%u\n",
                  rr.advanceScene ? 1u : 0u, rr.stop ? 1u : 0u);
  }
  if (rr.advanceScene)
    ui.advanceScene = true;
  if (rr.consumed)
    ui.consumed = true;
}

template <typename FormatBubbleFn>
inline void refreshActiveOverlayBubble(bool pairingPending,
                                       uint32_t pairingPasskey,
                                       bool forgetAllPending,
                                       bool approvalPending, bool remoteActive,
                                       unsigned slotNum, uint32_t nowMs,
                                       HidUiAction &ui,
                                       uint32_t &lastBubbleRefreshMs,
                                       uint32_t refreshMs,
                                       FormatBubbleFn formatBubbleFn) {
  if (ui.showSpeech || ui.clearSpeech ||
      uint32_t(nowMs - lastBubbleRefreshMs) < refreshMs) {
    return;
  }
  if (pairingPending) {
    formatPasskeyPrompt(ui.speech, sizeof(ui.speech), pairingPasskey);
    ui.showSpeech = true;
    lastBubbleRefreshMs = nowMs;
  } else if (forgetAllPending) {
    setUiSpeech(ui, "Xóa hết máy đã ghép? GPIO0 đồng ý · GPIO14 hủy", nowMs,
                lastBubbleRefreshMs);
  } else if (approvalPending) {
    setUiSpeech(ui, "Duyệt thao tác? GPIO0 đồng ý · GPIO14 hủy", nowMs,
                lastBubbleRefreshMs);
  } else if (remoteActive) {
    char buf[96];
    formatBubbleFn(slotNum, buf, sizeof(buf));
    setUiSpeech(ui, buf, nowMs, lastBubbleRefreshMs);
  }
}

} // namespace hid_detail
} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
