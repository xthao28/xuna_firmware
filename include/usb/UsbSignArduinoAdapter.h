#pragma once
#include <Arduino.h>
#include <xuna/AnimationManager.h>
#include <xuna/visual/Backlight.h>
#include "BleManager.h"
#include "DisplayManager.h"
#include "usb/UsbSignHandler.h"

namespace xuna {
namespace usb {

// Arduino/LCD/Serial host adapter for XUNA_USB_SIGN_V1 (ADR-0027 Part A, S9).
class UsbSignArduinoHost : public IUsbSignHost {
 public:
  UsbSignArduinoHost(DisplayManager& display, AnimationManager& anim,
                     PowerPacer& pacer, bool& displayReady, BleManager& ble,
                     bool& bleReady)
      : display_(display),
        anim_(anim),
        pacer_(pacer),
        displayReady_(displayReady),
        ble_(ble),
        bleReady_(bleReady) {}

  void disableHidSerial() {
#if defined(XUNA_HID) && XUNA_HID
    ble_.hid().setSerialDiagEnabled(false);
#endif
  }

  void sendFrame(const uint8_t* frame, size_t len) override {
    Serial.write(frame, len);
    Serial.flush();
  }

  bool showCosignPrompt(uint8_t, const char*, const char*,
                        const char* formattedPrompt, uint32_t nowMs) override {
    if (!displayReady_) return false;  // S9 fail-closed: never sign without LCD
    if (display_.screenSleeping()) display_.wake(nowMs, anim_.state());
    if (display_.cardOpen()) display_.closeCard();
    if (!display_.showSpeech(formattedPrompt, nowMs)) return false;
    pacer_.touch(nowMs);
    return true;
  }

  void showCosignOutcome(UsbDecisionStatus status, uint32_t nowMs) override {
    if (!displayReady_) return;
    if (status == UsbDecisionStatus::Approved) {
      display_.showEffect(EffectKind::Sparkle, nowMs);
      display_.showSpeech("Đã đồng ký USB", nowMs);
    } else if (status == UsbDecisionStatus::DeniedEstop) {
      display_.showEffect(EffectKind::Puff, nowMs);
      display_.showSpeech("Đã từ chối + E-Stop", nowMs);
    } else {
      display_.clearSpeech();
    }
    pacer_.touch(nowMs);
  }

  void onEmergencyStop(uint32_t nowMs) override {
    Serial.println("usb_cosign estop=1");
#if defined(XUNA_HID) && XUNA_HID
    if (bleReady_) ble_.remoteEvent(1, nowMs);
#else
    (void)nowMs;
#endif
  }

 private:
  DisplayManager& display_;
  AnimationManager& anim_;
  PowerPacer& pacer_;
  bool& displayReady_;
  BleManager& ble_;
  bool& bleReady_;
};

inline bool stepUsbSignButtons(UsbSignHandler& handler,
                               const UsbSignDeviceContext& ctx, bool happy,
                               bool idle, bool happyHold, bool idleHold,
                               bool bothHold, bool consumed, uint32_t nowMs) {
  UsbSignButtons btns;
  btns.happy = happy;
  btns.idle = idle;
  btns.happyHold = happyHold;
  btns.idleHold = idleHold;
  btns.bothHold = bothHold;
  btns.alreadyConsumed = consumed;
  return handler.updateButtons(btns, ctx, nowMs).consumed;
}

inline void drainUsbSignSerial(UsbSignHandler& handler,
                               const UsbSignDeviceContext& ctx,
                               uint32_t nowMs) {
  while (Serial.available() > 0) {
    const int ch = Serial.read();
    if (ch < 0) break;
    handler.feedByte(static_cast<uint8_t>(ch), ctx, nowMs);
  }
}

}  // namespace usb
}  // namespace xuna
