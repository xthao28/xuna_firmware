#pragma once
#include <Arduino.h>
#include <xuna/AnimationManager.h>
#include <xuna/life/LifeCore.h>
#include <xuna/protocol/V1LifeCoreAdapter.h>
#include <xuna/visual/Backlight.h>
#include "BleManager.h"
#include "DisplayManager.h"
#include "ScenePreference.h"
#include "display/AmbientOverlay.h"
#include "usb/UsbSignHandler.h"

namespace xuna {

// Applies pending display settings from BLE/LifeCore to display, pacer, and NVS.
inline void applyPendingDisplaySettings(V1LifeCoreAdapter& adapter,
                                        DisplayManager& display,
                                        PowerPacer& pacer,
                                        ScenePreference& scenePreference,
                                        AnimationManager& animation,
                                        bool displayReady, uint32_t now) {
  uint8_t bright = 0;
  bool sleepOn = true;
  bool hasTheme = false;
  uint8_t themeCode = 0;
  if (!adapter.takeDisplaySettings(bright, sleepOn, hasTheme, themeCode)) {
    return;
  }
  const auto preset = brightnessPresetFrom(bright);
  display.setBrightnessPreset(preset);
  pacer.setSleepEnabled(sleepOn);
  const bool savedB = scenePreference.saveBrightness(preset);
  const bool savedS = scenePreference.saveScreenSleep(sleepOn);
  bool savedT = true;
  if (hasTheme) {
    display.setColorThemeCode(themeCode);
    savedT = scenePreference.saveColorTheme(themeCode);
  }
  pacer.touch(now);
  if (displayReady) display.wake(now, animation.state());
  Serial.printf(
      "display_settings brightness=%u screen_sleep=%u theme=%u saved=%u\n",
      unsigned(static_cast<uint8_t>(preset)), sleepOn ? 1u : 0u,
      unsigned(display.colorThemeCode()),
      (savedB && savedS && savedT) ? 1u : 0u);
}

// Applies queued BLE speech subtitles and HID feedback bubbles to the display.
inline void applyBleAndHidSpeech(BleManager& ble, V1LifeCoreAdapter& adapter,
                                 DisplayManager& display, PowerPacer& pacer,
                                 AnimationManager& animation, bool bleReady,
                                 bool displayReady, uint32_t now) {
  if (!bleReady || !displayReady) return;
  const char* said = nullptr;
  switch (ble.takeSpeech(said)) {
    case 1:
      if (display.screenSleeping()) display.wake(now, animation.state());
      display.showSpeech(said, now);
      pacer.touch(now);
      break;
    case 2:
      display.clearSpeech();
      pacer.touch(now);
      break;
    default:
      break;
  }
  const char* hidSaid = nullptr;
  if (adapter.takeHidFeedback(hidSaid)) {
    if (display.screenSleeping()) display.wake(now, animation.state());
    display.showSpeech(hidSaid, now);
    display.showEffect(EffectKind::Sparkle, now);
    pacer.touch(now);
  }
}

// Updates epigenetic tint and symbiotic room prop from current pet state.
inline void updateSymbioticRoomVisual(const LifeCore& core,
                                      const V1LifeCoreAdapter& adapter,
                                      DisplayManager& display,
                                      const AnimationManager& animation,
                                      const IdentityRecord* readyIdentity) {
  if (!readyIdentity) return;
  const auto& g = core.personality().genome();
  uint8_t domTrait = 0;
  int16_t maxTrait = Temperament::effective(g, TraitId::Curiosity);
  for (uint8_t t = 1; t < 5; ++t) {
    const int16_t val =
        Temperament::effective(g, static_cast<TraitId>(t));
    if (val > maxTrait) {
      maxTrait = val;
      domTrait = t;
    }
  }
  display.setEpigeneticTint(
      EpigeneticPalette::tintForPet(readyIdentity->petId, domTrait));
  const auto act = adapter.last().activity;
  const auto prop =
      (animation.state() == PetState::Sleep)
          ? RoomPropKind::DreamBubble
      : (act == Activity::Playing || act == Activity::Observing)
          ? RoomPropKind::FocusLamp
      : (animation.state() == PetState::Happy)
          ? RoomPropKind::CoRegHeart
          : RoomPropKind::None;
  display.setRoomProp(prop);
}

inline void logMemoryStats() {
  Serial.printf("heap_free=%u heap_min=%u psram_heap_total=%u psram_free=%u\n",
                ESP.getFreeHeap(), ESP.getMinFreeHeap(), ESP.getPsramSize(),
                ESP.getFreePsram());
}

// Pushes the RAM-only ambient corner overlay without growing main.cpp::loop CC.
inline void pushAmbientCornerOverlay(DisplayManager& display,
                                     const display::AmbientOverlay& overlay,
                                     const usb::UsbSignHandler& usbSign,
                                     const BleManager& ble, bool bleReady,
                                     uint32_t now) {
  const bool cosignBusy =
      usbSign.awaitingConfirm() || (bleReady && ble.proofAwaitingConfirm());
  display.pushAmbientCorner(overlay, now, cosignBusy);
}

}  // namespace xuna
