#pragma once
#if defined(XUNA_HID) && XUNA_HID
#include <Arduino.h>
#include <BLE2902.h>
#include <BLEDevice.h>
#include <BLESecurity.h>
#include <BLEServer.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <esp_gap_ble_api.h>
#include <esp_gatts_api.h>
#include <xuna/hid/ConsumerReport.h>
#include <xuna/hid/HidHostsCodec.h>
#include <xuna/hid/HidLinkRoles.h>
#include <xuna/hid/PairingConfirm.h>
#include <xuna/hid/PairingWindow.h>
#include <xuna/hid/RemoteMode.h>
#include <xuna/protocol/V1LifeCoreAdapter.h>
#include "hid/HidBondNvs.h"
#include "hid/HidCommands.h"
#include "hid/HidDiagnosticsSerial.h"
#include "hid/HidEventQueues.h"
#include "hid/HidGattSetup.h"
#include "hid/HidGattTransport.h"
#include "hid/HidInteractionSteps.h"
#include "hid/HidPeerLinkManager.h"
#include "hid/HidTypes.h"
#if defined(XUNA_AMS) && XUNA_AMS
#include "AmsGattClient.h"
#endif

namespace xuna {

// Board-side BLE HID Consumer Control peripheral glue and UDC-2 host manager.
// Keeps all state-machine decisions in pure xuna::hid::* headers and copies
// Bluedroid callback data through lock-free queues.
class HidManager : public IHidControl {
public:
  static constexpr uint32_t kDiagIntervalMs = 10000;
  static constexpr uint32_t kBubbleRefreshMs = 4000;
  using UiAction = hid_detail::HidUiAction;

  bool begin(BLEServer *server, BLEService *customService,
             const char *customServiceUuid) {
    server_ = server;
    gapQueue_ = xQueueCreate(8, sizeof(hid_detail::HidGapEvent));
    gattsQueue_ = xQueueCreate(16, sizeof(hid_detail::HidGattsEvent));
    if (!gapQueue_ || !gattsQueue_)
      return false;

    instancePtr() = this;
    BLEDevice::setCustomGapHandler(&HidManager::gapCallback);
    BLEDevice::setCustomGattsHandler(&HidManager::gattsCallback);

    hid_detail::setupHidGattAndAdv(server, customService, customServiceUuid,
                                   security_, gatt_);
    hid_detail::loadSlotsAndLayoutFromNvs(remote_, slots_);
    hid_detail::reconcileBondsWithSlots(slots_, currentDay_);
#if defined(XUNA_AMS) && XUNA_AMS
    if (!ams_.begin())
      return false;
#endif
    return true;
  }

  // IHidControl implementation (UDC-2 opcodes 12 and 13).
  bool canSendConsumerKey() const override {
#if defined(XUNA_AMS) && XUNA_AMS
    if (ams_.ready())
      return true;
#endif
    return hidConnected() && gatt_.input != nullptr;
  }

  uint8_t sendConsumerKey(uint8_t usageIndex, uint8_t source,
                          uint32_t now) override {
    hid::ConsumerKey key = hid::ConsumerKey::None;
    if (!hid::keyFromIndex(usageIndex, key))
      return V1LifeCoreAdapter::kInvalidArgument;
    if (!sendKey(key, now))
      return V1LifeCoreAdapter::kNotReady;
    Serial.printf("hid cmd_key=0x%02x src=%u\n",
                  unsigned(static_cast<uint8_t>(key)), unsigned(source));
    return V1LifeCoreAdapter::kOk;
  }

  uint8_t handleHidHosts(uint8_t subOp, uint8_t slot, uint32_t requestId,
                         uint32_t now) override {
    auto ctx = makeCommandContext();
    return hid_detail::dispatchHidHostsCommand(subOp, slot, requestId, now,
                                               ctx);
  }

  void openPairingWindow(uint32_t nowMs) { pairingWindow_.open(nowMs); }

  bool takeDeferredResult(uint32_t &requestId, uint8_t &result) {
    if (!deferred_.ready)
      return false;
    deferred_.ready = false;
    requestId = deferred_.requestId;
    result = deferred_.result;
    return true;
  }

  // Targeted GATT notification to the app connection ID only (UDC-2 §5.1).
  void notifyApp(BLECharacteristic *chr, const uint8_t *data,
                 size_t len) const {
    hid_detail::notifyAppCharacteristic(chr, data, len, appConnected(),
                                        appConnId(), gattsIf_.load());
  }

  void encodeHidHosts(uint32_t nowMs, uint8_t out[hid::HidHostsCodec::kSize]) {
    const uint8_t hostSlot = links_.connectedSlot(slots_, true);
    const uint8_t appSlot = links_.connectedSlot(slots_, false);
    const bool winOpen =
        pairingWindow_.isOpen(nowMs, slots_.usedCount(), inEgg_, qrCardOpen_);
    const hid::HidHostsProjection proj = slots_.buildProjection(
        true, hostSlot, appSlot, remote_.active(), winOpen,
        pairing_.pending() || forgetAllConfirm_.pending(), currentDay_);
    hid::HidHostsCodec::encode(proj, out);
  }

  void onConnect(BLEServer *server, uint16_t connId, const esp_bd_addr_t bda,
                 uint32_t nowMs, std::atomic<uint32_t> &session,
                 std::atomic<bool> &appConn, std::atomic<uint16_t> &central) {
    links_.onConnect(server, connId, bda, nowMs, {session, appConn, central});
  }

  void onDisconnect(uint16_t connId, std::atomic<uint32_t> &session,
                    std::atomic<bool> &appConn,
                    std::atomic<uint16_t> &central) {
    esp_bd_addr_t discBda = {};
    const bool hadBda =
        links_.onDisconnect(connId, {session, appConn, central}, discBda);
#if defined(XUNA_AMS) && XUNA_AMS
    if (hadBda)
      ams_.onPeerDisconnected(discBda);
#else
    (void)hadBda;
#endif
  }

  bool onAppAccessFromCallback(uint16_t connId, std::atomic<uint32_t> &session,
                               std::atomic<bool> &appConn,
                               std::atomic<uint16_t> &central) {
    return links_.onAppAccess(connId, server_, {session, appConn, central});
  }

  bool shouldAdvertise() const { return links_.shouldAdvertise(); }
  bool appConnected() const { return links_.appConnected(); }
  uint16_t appConnId() const { return links_.appConnId(); }
  bool hidConnected() const { return links_.hidConnected(); }
  uint8_t linkCount() const { return links_.linkCount(); }
  uint16_t hidConnId() const { return links_.hidConnId(); }
  bool releasePending() const { return release_.pending; }
  bool overlayKeepAlive() const {
    return pairing_.pending() || forgetAllConfirm_.pending() ||
           actionApproval_.pending() || remote_.active();
  }

  void recordLoopGap(uint32_t us) { diag_.recordLoopGap(us); }
  void recordRender(uint32_t us) { diag_.recordRender(us); }
  void recordBleCmdResult(uint8_t res) { diag_.recordBleCmdResult(res); }
  void setSerialDiagEnabled(bool enabled) { diag_.setSerialEnabled(enabled); }

  bool sendKey(hid::ConsumerKey key, uint32_t nowMs) {
#if defined(XUNA_AMS) && XUNA_AMS
    if (ams_.ready() && ams_.sendConsumerKey(key))
      return true;
#endif
    return hid_detail::sendHidKeyReport(key, nowMs, gatt_.input, hidConnected(),
                                        hidConnId(), gattsIf_.load(), release_);
  }

  // Runs on the main loop task: drains GAP/GATTS queues, drives HidLinkRoles
  // squatter timeout, PairingConfirm, ForgetAllConfirm, RemoteMode, scheduled
  // key releases, and serial commands/diagnostics.
  UiAction update(bool inEgg, bool qrCardOpen, uint16_t currentDay, bool happy,
                  bool idle, bool happyHold, bool idleHold, bool bothHold,
                  bool buttonsAlreadyConsumed, uint32_t nowMs,
                  std::atomic<uint32_t> &session, std::atomic<bool> &appConn,
                  std::atomic<uint16_t> &central) {
    inEgg_ = inEgg;
    qrCardOpen_ = qrCardOpen;
    currentDay_ = currentDay;
    hid_detail::HidSessionAtomics refs{session, appConn, central};

    UiAction ui;
    auto qctx = makeQueueContext();
    hid_detail::drainHidQueues(gattsQueue_, gapQueue_, nowMs, ui, qctx, refs);
#if defined(XUNA_AMS) && XUNA_AMS
    const bool amsTrackChanged = ams_.update(nowMs);
#else
    const bool amsTrackChanged = false;
#endif
    hid_detail::flushPendingPrompts(prompts_, nowMs, ui, lastBubbleRefreshMs_);
    links_.tickSquatter(nowMs, server_, refs);
    hid_detail::serviceScheduledKeyRelease(nowMs, gatt_.input, hidConnected(),
                                           gattsIf_.load(), release_);

    const auto rawButtons =
        hid_detail::makeRemoteInput(happy, idle, happyHold, idleHold, bothHold);
    hid_detail::stepPairingConfirm(pairing_, links_, rawButtons, nowMs, ui);
    hid_detail::stepForgetAllConfirm(forgetAllConfirm_, links_, server_, slots_,
                                     deferred_, rawButtons, nowMs, ui,
                                     lastBubbleRefreshMs_);
    hid_detail::stepActionApproval(actionApproval_, rawButtons, nowMs, ui,
                                   lastBubbleRefreshMs_);
    const unsigned slotNum = stepRemoteMode(rawButtons, buttonsAlreadyConsumed,
                                            amsTrackChanged, nowMs, ui);

    hid_detail::refreshActiveOverlayBubble(
        pairing_.pending(), pairing_.passkey(), forgetAllConfirm_.pending(),
        actionApproval_.pending(), remote_.active(), slotNum, nowMs, ui,
        lastBubbleRefreshMs_, kBubbleRefreshMs,
        [this](unsigned s, char *b, size_t c) {
          formatRemoteBubbleText(s, b, c);
        });
    diag_.serviceSerial(nowMs, ui,
                        [this](const char *l, uint32_t t, UiAction &a) {
                          auto cctx = makeCommandContext();
                          hid_detail::handleHidSerialCommand(
                              l, t, a, cctx,
                              [this]() { printStatusLine(); },
                              [this](hid::ConsumerKey k, uint32_t ms) {
                                return sendKey(k, ms);
                              });
                        });
    diag_.tickDiag(nowMs, kDiagIntervalMs, links_, slots_.usedCount());
    return ui;
  }

  void printStatusLine() const {
    diag_.printStatusLine(links_, slots_.usedCount());
  }

private:
  static HidManager *&instancePtr() {
    static HidManager *p = nullptr;
    return p;
  }

  static void gapCallback(esp_gap_ble_cb_event_t event,
                          esp_ble_gap_cb_param_t *param) {
    HidManager *inst = instancePtr();
    if (inst)
      hid_detail::enqueueGapEvent(inst->gapQueue_, event, param);
  }

  static void gattsCallback(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                            esp_ble_gatts_cb_param_t *param) {
    HidManager *inst = instancePtr();
    if (!inst)
      return;
    if (gatts_if != ESP_GATT_IF_NONE)
      inst->gattsIf_.store(gatts_if);
    hid_detail::enqueueGattsEvent(inst->gattsQueue_, inst->gatt_, event, param);
  }

  hid_detail::HidQueueContext makeQueueContext() {
    return {server_,     links_,
            slots_,      pairingWindow_,
            pairing_,
#if defined(XUNA_AMS) && XUNA_AMS
            ams_,
#endif
            inEgg_,      qrCardOpen_,
            currentDay_, lastBubbleRefreshMs_};
  }

  hid_detail::HidCommandContext makeCommandContext() {
    return {server_,
            links_,
            slots_,
            pairingWindow_,
            forgetAllConfirm_,
            actionApproval_,
            remote_,
            prompts_,
            lastBubbleRefreshMs_
#if defined(XUNA_AMS) && XUNA_AMS
            ,
            ams_
#endif
    };
  }

  unsigned stepRemoteMode(const hid::RemoteInput &rawButtons,
                          bool buttonsAlreadyConsumed, bool amsTrackChanged,
                          uint32_t nowMs, UiAction &ui) {
    hid::RemoteInput rBtn;
    if (!buttonsAlreadyConsumed && !ui.consumed)
      rBtn = rawButtons;
    const bool hostReady = hidConnected()
#if defined(XUNA_AMS) && XUNA_AMS
                           || ams_.ready()
#endif
        ;
    const auto rr = remote_.update(rBtn, hostReady, nowMs, inEgg_);
    const uint8_t hSlot = links_.connectedSlot(slots_, true);
    const unsigned slotNum =
        unsigned(hSlot < hid::HidHostsCodec::kMaxSlots ? hSlot + 1u : 1u);
    hid_detail::applyRemoteModeResult(
        rr, slotNum, nowMs, ui, lastBubbleRefreshMs_,
        [this](hid::ConsumerKey k, uint32_t t) { return sendKey(k, t); },
        [this](unsigned s, char *b, size_t c) {
          formatRemoteBubbleText(s, b, c);
        });
    if (amsTrackChanged && remote_.active() && !ui.showSpeech &&
        !ui.clearSpeech) {
      char buf[96];
      formatRemoteBubbleText(slotNum, buf, sizeof(buf));
      hid_detail::setUiSpeech(ui, buf, nowMs, lastBubbleRefreshMs_);
    }
    return slotNum;
  }

  void formatRemoteBubbleText(unsigned slotNum, char *out, size_t cap) const {
#if defined(XUNA_AMS) && XUNA_AMS
    if (ams_.ready()) {
      ams_.model().formatRemoteBubble(slotNum, out, cap);
      return;
    }
#endif
    std::snprintf(out, cap, "Remote > máy %u", slotNum);
  }

  BLEServer *server_ = nullptr;
  hid_detail::HidGattHandles gatt_;
  BLESecurity security_;
  QueueHandle_t gapQueue_ = nullptr;
  QueueHandle_t gattsQueue_ = nullptr;
  std::atomic<esp_gatt_if_t> gattsIf_{ESP_GATT_IF_NONE};

  hid_detail::HidPeerLinkManager links_;
  hid::PairingConfirm pairing_;
  hid::PairingWindow pairingWindow_;
  hid::ForgetAllConfirm forgetAllConfirm_;
  hid::ActionApprovalConfirm actionApproval_;
  hid::HidSlotTable slots_;
  hid::RemoteMode remote_;
#if defined(XUNA_AMS) && XUNA_AMS
  AmsGattClient ams_;
#endif
  hid_detail::HidPromptFlags prompts_;
  hid_detail::HidDeferredState deferred_;
  hid_detail::HidDiagnostics diag_;

  bool inEgg_ = false;
  bool qrCardOpen_ = false;
  uint16_t currentDay_ = 0xFFFF;
  hid_detail::HidKeyReleaseState release_;
  uint32_t lastBubbleRefreshMs_ = 0;
};

} // namespace xuna
#endif // defined(XUNA_HID) && XUNA_HID
