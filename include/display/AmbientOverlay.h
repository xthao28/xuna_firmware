#pragma once

#include <cstdint>
#include <cstring>
#include <xuna/visual/TextRaster.h>

namespace xuna {
namespace display {

// RAM-only ambient desk activity cue types (ADR-0031 §5, W6-D4).
// Zero Flash/NVS/Preferences/LittleFS dependencies or writes.
enum class AmbientCueType : uint8_t {
  Off = 0x00,
  Rec = 0x01,
  Alert = 0x02,
  Badge = 0x03,
};

enum class AmbientBadgeCode : uint8_t {
  None = 0x00,
  MicLoopback = 0x01,
  ApprovalR3 = 0x02,
  FileTransfer = 0x03,
  TaskBusy = 0x04,
  VoiceListening = 0x05,
  VoiceSpeaking = 0x06,
};

namespace ambient {

constexpr uint16_t kDefaultX = 252;
constexpr uint16_t kDefaultY = 4;
constexpr uint16_t kPillW = 64;
constexpr uint16_t kPillH = 18;
constexpr uint16_t kPillBg = 0x18c4;      // #1A1820
constexpr uint16_t kTextLight = 0xf75b;   // #F3EAD8
constexpr uint16_t kRecRed = 0xf800;      // bright red dot
constexpr uint16_t kRecRedDim = 0x6000;   // dim red dot during blink off-phase
constexpr uint16_t kAlertAmber = 0xfd20;  // amber alert pill accent
constexpr uint16_t kBadgeTeal = 0x05f7;   // teal activity badge accent

struct MiniGlyph {
  char ch;
  uint16_t bits;
};

inline uint16_t miniGlyphBits(char ch) {
  static const MiniGlyph kTable[] = {
      {'R', 0x6B6D}, {'E', 0x79CE}, {'C', 0x3923}, {'!', 0x2482}, {'M', 0x5FED},
      {'I', 0x7497}, {'3', 0x62E6}, {'F', 0x79E4}, {'L', 0x4927}, {'B', 0x6B6E},
      {'U', 0x5B6F}, {'S', 0x388E}, {'Y', 0x5A92}, {'A', 0x2BED}, {'T', 0x7492},
      {'O', 0x2B6A}, {'K', 0x5B6D}, {'P', 0x6BA4}, {'0', 0x7B6F}, {'1', 0x2C97},
      {'2', 0x73E7}, {'4', 0x5BC9}, {'5', 0x79CF}, {'6', 0x79EF}, {'7', 0x7252},
      {'8', 0x7BEF}, {'9', 0x7BCF},
  };
  for (unsigned i = 0; i < sizeof(kTable) / sizeof(kTable[0]); ++i) {
    if (kTable[i].ch == ch) return kTable[i].bits;
  }
  return 0u;
}

inline void drawMiniGlyph(Canvas& c, int x, int y, char ch, uint16_t color) {
  const uint16_t bits = miniGlyphBits(ch);
  if (bits == 0u) return;
  for (int row = 0; row < 5; ++row) {
    const int py = y + row * 2;
    for (int col = 0; col < 3; ++col) {
      const unsigned shift = static_cast<unsigned>((4 - row) * 3 + (2 - col));
      if ((bits >> shift) & 1u) {
        fillRect(c, x + col * 2, py, 2, 2, color);
      }
    }
  }
}

inline void drawMiniText(Canvas& c, int x, int y, const char* text, uint16_t color) {
  if (!text) return;
  for (const char* p = text; *p; ++p) {
    drawMiniGlyph(c, x, y, *p, color);
    x += 8;
  }
}

inline void drawOutlineRect(Canvas& c, int x, int y, int w, int h, uint16_t border,
                            uint16_t fill) {
  fillRect(c, x, y, w, h, border);
  if (w > 2 && h > 2) {
    fillRect(c, x + 1, y + 1, w - 2, h - 2, fill);
  }
}

inline const char* badgeLabel(AmbientCueType cue, AmbientBadgeCode code) {
  static const char* const kBadgeNames[] = {"ACT", "MIC", "R3", "FILE", "BUSY", "LST", "SPK"};
  static const char* const kAlertNames[] = {"!", "!MIC", "!R3", "!FL", "!BSY", "!LST", "!SPK"};
  const uint8_t idx = static_cast<uint8_t>(code);
  if (cue == AmbientCueType::Rec) return "REC";
  if (cue == AmbientCueType::Alert) return (idx <= 6u) ? kAlertNames[idx] : "!";
  if (cue == AmbientCueType::Badge) return (idx <= 6u) ? kBadgeNames[idx] : "ACT";
  return "";
}

inline uint16_t accentFor(AmbientCueType cue) {
  if (cue == AmbientCueType::Rec) return kRecRed;
  if (cue == AmbientCueType::Alert) return kAlertAmber;
  return kBadgeTeal;
}

}  // namespace ambient

// Strictly RAM-only corner overlay state for ESP32-S3 LCD (ADR-0031 §5, ADR-0039b).
class AmbientOverlay {
 public:
  static constexpr uint32_t kMinTtlMs = 1000u;
  static constexpr uint32_t kMaxTtlMs = 30000u;
  static constexpr uint32_t kBlinkPeriodMs = 500u;

  void clearCue() {
    lastUpdateMs_ = 0;
    ttlMs_ = 0;
    cueType_ = AmbientCueType::Off;
    badgeCode_ = AmbientBadgeCode::None;
    active_ = false;
    blink_ = false;
  }

  void clearVoiceCode() {
    std::memset(voiceCode_, 0, sizeof(voiceCode_));
    voiceCodeActive_ = false;
    voiceCodeSinceMs_ = 0;
    voiceCodeTtlMs_ = 0;
  }

  void clear() {
    clearCue();
    clearVoiceCode();
  }

  static bool isValidArgs(AmbientCueType cueType, AmbientBadgeCode badgeCode, uint32_t ttlMs) {
    if (static_cast<uint8_t>(cueType) > static_cast<uint8_t>(AmbientCueType::Badge)) return false;
    if (static_cast<uint8_t>(badgeCode) > static_cast<uint8_t>(AmbientBadgeCode::VoiceSpeaking)) {
      return false;
    }
    if (cueType == AmbientCueType::Off) {
      return ttlMs == 0u || (ttlMs >= kMinTtlMs && ttlMs <= kMaxTtlMs);
    }
    return ttlMs >= kMinTtlMs && ttlMs <= kMaxTtlMs;
  }

  static bool isValidVoiceCode(const char* digits, uint32_t ttlMs) {
    if (!digits) return false;
    if (ttlMs < kMinTtlMs || ttlMs > kMaxTtlMs) return false;
    for (int i = 0; i < 4; ++i) {
      if (digits[i] < '0' || digits[i] > '9') return false;
    }
    return true;
  }

  bool applyCue(AmbientCueType cueType, AmbientBadgeCode badgeCode, bool blink,
                bool heartbeatOnly, uint32_t ttlMs, uint32_t nowMs) {
    if (!isValidArgs(cueType, badgeCode, ttlMs)) return false;
    if (cueType == AmbientCueType::Off) {
      clearCue();
      return true;
    }
    if (heartbeatOnly && active_ && cueType_ == cueType && badgeCode_ == badgeCode) {
      lastUpdateMs_ = nowMs;
      ttlMs_ = ttlMs;
      if (blink) blink_ = true;
      return true;
    }
    active_ = true;
    cueType_ = cueType;
    badgeCode_ = badgeCode;
    blink_ = blink;
    lastUpdateMs_ = nowMs;
    ttlMs_ = ttlMs;
    return true;
  }

  bool applyVoiceCode(const char digits[4], uint32_t ttlMs, uint32_t nowMs) {
    if (!isValidVoiceCode(digits, ttlMs)) return false;
    std::memcpy(voiceCode_, digits, 4);
    voiceCode_[4] = '\0';
    voiceCodeActive_ = true;
    voiceCodeSinceMs_ = nowMs;
    voiceCodeTtlMs_ = ttlMs;
    return true;
  }

  void tick(uint32_t nowMs, bool usbConnected) {
    if (!usbConnected) {
      clear();
      return;
    }
    if (active_ && uint32_t(nowMs - lastUpdateMs_) >= ttlMs_) {
      clearCue();
    }
    if (voiceCodeActive_ && uint32_t(nowMs - voiceCodeSinceMs_) >= voiceCodeTtlMs_) {
      clearVoiceCode();
    }
  }

  bool shouldRender(bool cosignAwaitingConfirm) const {
    return !cosignAwaitingConfirm && (active_ || voiceCodeActive_);
  }

  bool shouldRenderVoiceCode(bool cosignAwaitingConfirm) const {
    return !cosignAwaitingConfirm && voiceCodeActive_;
  }

  bool blinkPhaseOn(uint32_t nowMs) const {
    if (!blink_) return true;
    return ((uint32_t(nowMs - lastUpdateMs_) / kBlinkPeriodMs) & 1u) == 0u;
  }

  uint32_t visualSignature(uint32_t nowMs) const {
    if (voiceCodeActive_) {
      uint32_t packed = 0x80000000u;
      for (int i = 0; i < 4; ++i) {
        const uint32_t d = static_cast<uint32_t>(voiceCode_[i] - '0') & 0x0Fu;
        packed |= (d << static_cast<unsigned>((3 - i) * 4));
      }
      return packed;
    }
    if (!active_) return 0u;
    return (static_cast<uint32_t>(cueType_) << 8) |
           (static_cast<uint32_t>(badgeCode_) << 1) |
           (blinkPhaseOn(nowMs) ? 1u : 0u);
  }

  bool renderToCanvas(Canvas& canvas, uint32_t nowMs, bool cosignAwaitingConfirm,
                      const UiFont* font = nullptr, int x = ambient::kDefaultX,
                      int y = ambient::kDefaultY) const {
    if (!shouldRender(cosignAwaitingConfirm) || !canvas.pixels) return false;
    if (shouldRenderVoiceCode(cosignAwaitingConfirm)) {
      renderPill(canvas, ambient::kAlertAmber, ambient::kAlertAmber, voiceCode_,
                 ambient::kTextLight, font, x, y);
      return true;
    }
    const uint16_t accent = ambient::accentFor(cueType_);
    const bool phaseOn = blinkPhaseOn(nowMs);
    const uint16_t dotColor =
        (cueType_ == AmbientCueType::Rec && !phaseOn) ? ambient::kRecRedDim : accent;
    const char* label = ambient::badgeLabel(cueType_, badgeCode_);
    const uint16_t fg = phaseOn ? ambient::kTextLight : accent;
    renderPill(canvas, accent, dotColor, label, fg, font, x, y);
    return true;
  }

  bool drawOverlay(Canvas& canvas, uint32_t nowMs, bool cosignAwaitingConfirm,
                   const UiFont* font = nullptr, int x = ambient::kDefaultX,
                   int y = ambient::kDefaultY) const {
    return renderToCanvas(canvas, nowMs, cosignAwaitingConfirm, font, x, y);
  }

  bool active() const { return active_; }
  AmbientCueType cueType() const { return cueType_; }
  AmbientBadgeCode badgeCode() const { return badgeCode_; }
  bool blink() const { return blink_; }
  uint32_t lastUpdateMs() const { return lastUpdateMs_; }
  uint32_t ttlMs() const { return ttlMs_; }
  bool voiceCodeActive() const { return voiceCodeActive_; }
  const char* voiceCode() const { return voiceCode_; }
  uint32_t voiceCodeSinceMs() const { return voiceCodeSinceMs_; }
  uint32_t voiceCodeTtlMs() const { return voiceCodeTtlMs_; }

 private:
  static void renderPill(Canvas& canvas, uint16_t accent, uint16_t dotColor, const char* label,
                         uint16_t fg, const UiFont* font, int x, int y) {
    ambient::drawOutlineRect(canvas, x, y, ambient::kPillW, ambient::kPillH, accent,
                             ambient::kPillBg);
    fillRect(canvas, x + 5, y + 6, 6, 6, dotColor);
    if (font) {
      drawText(canvas, *font, x + 15, y + 13, label, fg);
    } else {
      ambient::drawMiniText(canvas, x + 15, y + 4, label, fg);
    }
  }

  uint32_t lastUpdateMs_ = 0;
  uint32_t ttlMs_ = 0;
  uint32_t voiceCodeSinceMs_ = 0;
  uint32_t voiceCodeTtlMs_ = 0;
  AmbientCueType cueType_ = AmbientCueType::Off;
  AmbientBadgeCode badgeCode_ = AmbientBadgeCode::None;
  bool active_ = false;
  bool blink_ = false;
  char voiceCode_[5] = {};
  bool voiceCodeActive_ = false;
};

}  // namespace display
}  // namespace xuna
