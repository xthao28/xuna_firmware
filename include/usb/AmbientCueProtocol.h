#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "../display/AmbientOverlay.h"
#include "UsbSignProtocol.h"

namespace xuna {
namespace usb {

// Wire contract: ADR-0031 §5 (RAM-only AmbientActivityCue over "XUS1").
// Frame: "XUS1"[4] | ver=0x01[1] | msgType=0x06[1] | payloadLen=8 u16 LE[2] | payload[8] | crc16[2]
static constexpr uint8_t kAmbientCueMsgType = 0x06;
static constexpr size_t kAmbientCuePayloadSize = 8;
static constexpr size_t kAmbientCueFrameSize = kHeaderSize + kAmbientCuePayloadSize + kCrcSize;

static constexpr uint8_t kAmbientFlagBlink = 0x01;
static constexpr uint8_t kAmbientFlagHeartbeatOnly = 0x02;
static constexpr uint8_t kAmbientFlagsReservedMask = 0xFC;

struct AmbientCuePayload {
  display::AmbientCueType cueType = display::AmbientCueType::Off;
  display::AmbientBadgeCode badgeCode = display::AmbientBadgeCode::None;
  uint8_t flags = 0;
  uint8_t reserved = 0;
  uint32_t ttlMs = 0;

  bool blink() const { return (flags & kAmbientFlagBlink) != 0u; }
  bool heartbeatOnly() const { return (flags & kAmbientFlagHeartbeatOnly) != 0u; }
};

inline bool isValidAmbientCuePayloadFields(const AmbientCuePayload& p) {
  if (static_cast<uint8_t>(p.cueType) >
      static_cast<uint8_t>(display::AmbientCueType::Badge)) {
    return false;
  }
  if (static_cast<uint8_t>(p.badgeCode) >
      static_cast<uint8_t>(display::AmbientBadgeCode::VoiceSpeaking)) {
    return false;
  }
  if ((p.flags & kAmbientFlagsReservedMask) != 0u) return false;
  if (p.reserved != 0u) return false;
  if (p.cueType == display::AmbientCueType::Off) {
    return p.ttlMs == 0u || (p.ttlMs >= display::AmbientOverlay::kMinTtlMs &&
                             p.ttlMs <= display::AmbientOverlay::kMaxTtlMs);
  }
  return p.ttlMs >= display::AmbientOverlay::kMinTtlMs &&
         p.ttlMs <= display::AmbientOverlay::kMaxTtlMs;
}

inline size_t encodeAmbientCuePayload(const AmbientCuePayload& p, uint8_t* out, size_t cap) {
  if (!out || cap < kAmbientCuePayloadSize || !isValidAmbientCuePayloadFields(p)) return 0;
  out[0] = static_cast<uint8_t>(p.cueType);
  out[1] = static_cast<uint8_t>(p.badgeCode);
  out[2] = p.flags;
  out[3] = p.reserved;
  put32Le(out + 4, p.ttlMs);
  return kAmbientCuePayloadSize;
}

inline bool decodeAmbientCuePayload(const uint8_t* in, size_t len, AmbientCuePayload& out) {
  if (!in || len != kAmbientCuePayloadSize) return false;
  AmbientCuePayload cand;
  cand.cueType = static_cast<display::AmbientCueType>(in[0]);
  cand.badgeCode = static_cast<display::AmbientBadgeCode>(in[1]);
  cand.flags = in[2];
  cand.reserved = in[3];
  cand.ttlMs = get32Le(in + 4);
  if (!isValidAmbientCuePayloadFields(cand)) return false;
  out = cand;
  return true;
}

inline size_t encodeAmbientCueFrame(const AmbientCuePayload& p, uint8_t* out, size_t cap) {
  if (!out || cap < kAmbientCueFrameSize) return 0;
  uint8_t payload[kAmbientCuePayloadSize] = {};
  if (encodeAmbientCuePayload(p, payload, sizeof(payload)) != kAmbientCuePayloadSize) return 0;
  out[0] = kMagic0;
  out[1] = kMagic1;
  out[2] = kMagic2;
  out[3] = kMagic3;
  out[4] = kProtocolVersion;
  out[5] = kAmbientCueMsgType;
  put16Le(out + 6, static_cast<uint16_t>(kAmbientCuePayloadSize));
  std::memcpy(out + kHeaderSize, payload, kAmbientCuePayloadSize);
  const uint16_t crc = crc16Ccitt(out, kHeaderSize + kAmbientCuePayloadSize);
  put16Le(out + kHeaderSize + kAmbientCuePayloadSize, crc);
  return kAmbientCueFrameSize;
}

inline bool decodeAmbientCueFrame(const uint8_t* frame, size_t len, AmbientCuePayload& out) {
  if (!frame || len != kAmbientCueFrameSize) return false;
  if (frame[0] != kMagic0 || frame[1] != kMagic1 || frame[2] != kMagic2 || frame[3] != kMagic3) {
    return false;
  }
  if (frame[4] != kProtocolVersion || frame[5] != kAmbientCueMsgType) return false;
  if (get16Le(frame + 6) != kAmbientCuePayloadSize) return false;
  const uint16_t actual = crc16Ccitt(frame, kHeaderSize + kAmbientCuePayloadSize);
  const uint16_t expected = get16Le(frame + kHeaderSize + kAmbientCuePayloadSize);
  if (actual != expected) return false;
  return decodeAmbientCuePayload(frame + kHeaderSize, kAmbientCuePayloadSize, out);
}

}  // namespace usb
}  // namespace xuna
