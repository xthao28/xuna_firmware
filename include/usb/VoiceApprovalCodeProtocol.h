#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "../display/AmbientOverlay.h"
#include "UsbSignProtocol.h"

namespace xuna {
namespace usb {

// Wire contract: ADR-0039b §3.5 (RAM-only LCD 4-digit S17 approval code over "XUS1").
// Request 0x07 (20 B): "XUS1"[4] | ver=0x01[1] | 0x07[1] | len=10[2] | payload[10] | crc16[2]
// ACK     0x87 (12 B): "XUS1"[4] | ver=0x01[1] | 0x87[1] | len=2[2]  | payload[2]  | crc16[2]
static constexpr uint8_t kVoiceApprovalMsgType = 0x07;
static constexpr uint8_t kVoiceApprovalAckMsgType = 0x87;
static constexpr size_t kVoiceApprovalPayloadSize = 10;
static constexpr size_t kVoiceApprovalFrameSize =
    kHeaderSize + kVoiceApprovalPayloadSize + kCrcSize;
static constexpr size_t kVoiceApprovalAckPayloadSize = 2;
static constexpr size_t kVoiceApprovalAckFrameSize =
    kHeaderSize + kVoiceApprovalAckPayloadSize + kCrcSize;

enum class VoiceApprovalAction : uint8_t {
  Clear = 0x00,
  ShowCode = 0x01,
};

enum class VoiceApprovalAckStatus : uint8_t {
  Displayed = 0x00,
  Cleared = 0x01,
  Rejected = 0x02,
};

struct VoiceApprovalCodePayload {
  VoiceApprovalAction action = VoiceApprovalAction::Clear;
  char digits[5] = {};
  uint8_t reserved = 0;
  uint32_t ttlMs = 0;
};

struct VoiceApprovalAckPayload {
  VoiceApprovalAckStatus status = VoiceApprovalAckStatus::Rejected;
  uint8_t reserved = 0;
};

inline bool isAllZero4(const char* buf) {
  for (size_t i = 0; i < 4u; ++i) {
    if (buf[i] != '\0') return false;
  }
  return true;
}

inline bool isValidVoiceApprovalPayloadFields(const VoiceApprovalCodePayload& p) {
  if (p.reserved != 0u) return false;
  if (p.action == VoiceApprovalAction::Clear) {
    return isAllZero4(p.digits) && p.ttlMs == 0u;
  }
  if (p.action == VoiceApprovalAction::ShowCode) {
    const uint8_t* raw = reinterpret_cast<const uint8_t*>(p.digits);
    return isDigitsAscii(raw, 4u) && p.ttlMs >= display::AmbientOverlay::kMinTtlMs &&
           p.ttlMs <= display::AmbientOverlay::kMaxTtlMs;
  }
  return false;
}

inline size_t encodeVoiceApprovalPayload(const VoiceApprovalCodePayload& p, uint8_t* out,
                                         size_t cap) {
  if (!out || cap < kVoiceApprovalPayloadSize || !isValidVoiceApprovalPayloadFields(p)) {
    return 0;
  }
  out[0] = static_cast<uint8_t>(p.action);
  std::memcpy(out + 1, p.digits, 4u);
  out[5] = p.reserved;
  put32Le(out + 6, p.ttlMs);
  return kVoiceApprovalPayloadSize;
}

inline bool decodeVoiceApprovalPayload(const uint8_t* in, size_t len,
                                       VoiceApprovalCodePayload& out) {
  if (!in || len != kVoiceApprovalPayloadSize) return false;
  VoiceApprovalCodePayload cand;
  cand.action = static_cast<VoiceApprovalAction>(in[0]);
  std::memcpy(cand.digits, in + 1, 4u);
  cand.digits[4] = '\0';
  cand.reserved = in[5];
  cand.ttlMs = get32Le(in + 6);
  if (!isValidVoiceApprovalPayloadFields(cand)) return false;
  out = cand;
  return true;
}

inline size_t encodeVoiceApprovalFrame(const VoiceApprovalCodePayload& p, uint8_t* out,
                                       size_t cap) {
  if (!out || cap < kVoiceApprovalFrameSize) return 0;
  uint8_t payload[kVoiceApprovalPayloadSize] = {};
  if (encodeVoiceApprovalPayload(p, payload, sizeof(payload)) != kVoiceApprovalPayloadSize) {
    return 0;
  }
  out[0] = kMagic0;
  out[1] = kMagic1;
  out[2] = kMagic2;
  out[3] = kMagic3;
  out[4] = kProtocolVersion;
  out[5] = kVoiceApprovalMsgType;
  put16Le(out + 6, static_cast<uint16_t>(kVoiceApprovalPayloadSize));
  std::memcpy(out + kHeaderSize, payload, kVoiceApprovalPayloadSize);
  const uint16_t crc = crc16Ccitt(out, kHeaderSize + kVoiceApprovalPayloadSize);
  put16Le(out + kHeaderSize + kVoiceApprovalPayloadSize, crc);
  return kVoiceApprovalFrameSize;
}

inline bool hasValidXus1HeaderAndCrc(const uint8_t* frame, size_t len, uint8_t msgType,
                                     uint16_t payloadSize) {
  const size_t expectedLen = kHeaderSize + static_cast<size_t>(payloadSize) + kCrcSize;
  if (!frame || len != expectedLen) return false;
  static const uint8_t kMagic[4] = {kMagic0, kMagic1, kMagic2, kMagic3};
  if (std::memcmp(frame, kMagic, 4u) != 0) return false;
  if (frame[4] != kProtocolVersion || frame[5] != msgType) return false;
  if (get16Le(frame + 6) != payloadSize) return false;
  const uint16_t actual = crc16Ccitt(frame, kHeaderSize + static_cast<size_t>(payloadSize));
  return actual == get16Le(frame + kHeaderSize + static_cast<size_t>(payloadSize));
}

inline bool decodeVoiceApprovalFrame(const uint8_t* frame, size_t len,
                                     VoiceApprovalCodePayload& out) {
  if (!hasValidXus1HeaderAndCrc(frame, len, kVoiceApprovalMsgType, kVoiceApprovalPayloadSize)) {
    return false;
  }
  return decodeVoiceApprovalPayload(frame + kHeaderSize, kVoiceApprovalPayloadSize, out);
}

inline size_t encodeVoiceApprovalAckFrame(VoiceApprovalAckStatus status, uint8_t* out,
                                          size_t cap) {
  if (!out || cap < kVoiceApprovalAckFrameSize) return 0;
  if (static_cast<uint8_t>(status) > static_cast<uint8_t>(VoiceApprovalAckStatus::Rejected)) {
    return 0;
  }
  out[0] = kMagic0;
  out[1] = kMagic1;
  out[2] = kMagic2;
  out[3] = kMagic3;
  out[4] = kProtocolVersion;
  out[5] = kVoiceApprovalAckMsgType;
  put16Le(out + 6, static_cast<uint16_t>(kVoiceApprovalAckPayloadSize));
  out[kHeaderSize + 0] = static_cast<uint8_t>(status);
  out[kHeaderSize + 1] = 0u;
  const uint16_t crc = crc16Ccitt(out, kHeaderSize + kVoiceApprovalAckPayloadSize);
  put16Le(out + kHeaderSize + kVoiceApprovalAckPayloadSize, crc);
  return kVoiceApprovalAckFrameSize;
}

inline bool decodeVoiceApprovalAckFrame(const uint8_t* frame, size_t len,
                                        VoiceApprovalAckPayload& out) {
  if (!hasValidXus1HeaderAndCrc(frame, len, kVoiceApprovalAckMsgType,
                                kVoiceApprovalAckPayloadSize)) {
    return false;
  }
  const uint8_t rawStatus = frame[kHeaderSize + 0];
  if (rawStatus > static_cast<uint8_t>(VoiceApprovalAckStatus::Rejected) ||
      frame[kHeaderSize + 1] != 0u) {
    return false;
  }
  out.status = static_cast<VoiceApprovalAckStatus>(rawStatus);
  out.reserved = 0u;
  return true;
}

}  // namespace usb
}  // namespace xuna
