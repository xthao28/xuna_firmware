#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "AmbientCueProtocol.h"
#include "UsbSignHandler.h"
#include "VoiceApprovalCodeProtocol.h"

namespace xuna {
namespace usb {

// Incremental "XUS1" demultiplexer/adapter for msgType 0x06 (AmbientCue)
// and msgType 0x07 (VoiceApprovalCode). Routes valid frames into RAM-only
// AmbientOverlay, emits 0x87 ACKs for 0x07, and forwards other frames intact.
class AmbientCueAdapter {
 public:
  static constexpr size_t kAdapterBufSize =
      (kVoiceApprovalFrameSize > kAmbientCueFrameSize) ? kVoiceApprovalFrameSize
                                                       : kAmbientCueFrameSize;

  enum class FeedResult : uint8_t {
    Pending = 0,
    Applied = 1,
    Rejected = 2,
    Forwarded = 3,
  };

  void reset() {
    std::memset(buf_, 0, sizeof(buf_));
    forwardRem_ = 0;
    len_ = 0;
    magicPos_ = 0;
  }

  FeedResult feedByte(uint8_t byte, display::AmbientOverlay& overlay, uint32_t nowMs,
                      UsbSignHandler* signHandler = nullptr,
                      const UsbSignDeviceContext* signCtx = nullptr) {
    if (forwardRem_ > 0u) {
      --forwardRem_;
      forwardOne(byte, signHandler, signCtx, nowMs);
      return FeedResult::Forwarded;
    }
    if (magicPos_ < 4u) {
      return handleMagicByte(byte, signHandler, signCtx, nowMs);
    }
    buf_[len_++] = byte;
    if (len_ == kHeaderSize) {
      return handleHeader(signHandler, signCtx, nowMs);
    }
    if (len_ == expectedFrameLen()) {
      return handleCompleteFrame(overlay, nowMs, signHandler, signCtx);
    }
    return FeedResult::Pending;
  }

  void feedBytes(const uint8_t* data, size_t len, display::AmbientOverlay& overlay,
                 uint32_t nowMs, UsbSignHandler* signHandler = nullptr,
                 const UsbSignDeviceContext* signCtx = nullptr) {
    if (!data) return;
    for (size_t i = 0; i < len; ++i) {
      feedByte(data[i], overlay, nowMs, signHandler, signCtx);
    }
  }

  uint32_t acceptedCount() const { return acceptedCount_; }
  uint32_t rejectedCount() const { return rejectedCount_; }

 private:
  static void forwardOne(uint8_t byte, UsbSignHandler* signHandler,
                         const UsbSignDeviceContext* signCtx, uint32_t nowMs) {
    if (signHandler && signCtx) {
      signHandler->feedByte(byte, *signCtx, nowMs);
    }
  }

  static void forwardRange(const uint8_t* data, size_t len, UsbSignHandler* signHandler,
                           const UsbSignDeviceContext* signCtx, uint32_t nowMs) {
    if (!signHandler || !signCtx) return;
    signHandler->feedBytes(data, len, *signCtx, nowMs);
  }

  FeedResult handleMagicByte(uint8_t byte, UsbSignHandler* signHandler,
                             const UsbSignDeviceContext* signCtx, uint32_t nowMs) {
    static const uint8_t kMagic[4] = {kMagic0, kMagic1, kMagic2, kMagic3};
    if (byte == kMagic[magicPos_]) {
      buf_[magicPos_++] = byte;
      len_ = magicPos_;
      return FeedResult::Pending;
    }
    if (magicPos_ > 0u) {
      forwardRange(buf_, magicPos_, signHandler, signCtx, nowMs);
      magicPos_ = 0;
      len_ = 0;
    }
    if (byte == kMagic0) {
      buf_[0] = byte;
      magicPos_ = 1;
      len_ = 1;
      return FeedResult::Pending;
    }
    forwardOne(byte, signHandler, signCtx, nowMs);
    return FeedResult::Forwarded;
  }

  void forwardNonCueHeader(UsbSignHandler* signHandler, const UsbSignDeviceContext* signCtx,
                           uint32_t nowMs) {
    const uint8_t ver = buf_[4];
    const uint8_t msgType = buf_[5];
    const uint16_t pLen = get16Le(buf_ + 6);
    if (ver == kProtocolVersion && isValidMsgType(msgType)) {
      forwardRange(buf_, kHeaderSize, signHandler, signCtx, nowMs);
      if (pLen <= kMaxPayloadSize) {
        forwardRem_ = static_cast<uint16_t>(pLen + kCrcSize);
      }
      magicPos_ = 0;
      len_ = 0;
      return;
    }
    forwardOne(buf_[0], signHandler, signCtx, nowMs);
    resyncTail(kHeaderSize, signHandler, signCtx, nowMs);
  }

  static bool isAdapterMsgType(uint8_t ver, uint8_t msgType) {
    return ver == kProtocolVersion &&
           (msgType == kAmbientCueMsgType || msgType == kVoiceApprovalMsgType);
  }

  static uint16_t expectedPayloadLen(uint8_t msgType) {
    return (msgType == kVoiceApprovalMsgType)
               ? static_cast<uint16_t>(kVoiceApprovalPayloadSize)
               : static_cast<uint16_t>(kAmbientCuePayloadSize);
  }

  size_t expectedFrameLen() const {
    return (buf_[5] == kVoiceApprovalMsgType) ? kVoiceApprovalFrameSize : kAmbientCueFrameSize;
  }

  static void emitVoiceAck(VoiceApprovalAckStatus status, const UsbSignDeviceContext* signCtx) {
    if (!signCtx || !signCtx->host) return;
    uint8_t ack[kVoiceApprovalAckFrameSize] = {};
    const size_t n = encodeVoiceApprovalAckFrame(status, ack, sizeof(ack));
    if (n > 0u) signCtx->host->sendFrame(ack, n);
  }

  FeedResult handleHeader(UsbSignHandler* signHandler, const UsbSignDeviceContext* signCtx,
                          uint32_t nowMs) {
    const uint8_t ver = buf_[4];
    const uint8_t msgType = buf_[5];
    const uint16_t pLen = get16Le(buf_ + 6);
    if (isAdapterMsgType(ver, msgType)) {
      if (pLen == expectedPayloadLen(msgType)) return FeedResult::Pending;
      ++rejectedCount_;
      if (msgType == kVoiceApprovalMsgType) {
        emitVoiceAck(VoiceApprovalAckStatus::Rejected, signCtx);
      }
      resyncTail(kHeaderSize, signHandler, signCtx, nowMs);
      return FeedResult::Rejected;
    }
    forwardNonCueHeader(signHandler, signCtx, nowMs);
    return FeedResult::Forwarded;
  }

  FeedResult handleCompleteCueFrame(display::AmbientOverlay& overlay, uint32_t nowMs,
                                    UsbSignHandler* signHandler,
                                    const UsbSignDeviceContext* signCtx) {
    AmbientCuePayload payload;
    if (decodeAmbientCueFrame(buf_, kAmbientCueFrameSize, payload) &&
        overlay.applyCue(payload.cueType, payload.badgeCode, payload.blink(),
                         payload.heartbeatOnly(), payload.ttlMs, nowMs)) {
      ++acceptedCount_;
      magicPos_ = 0;
      len_ = 0;
      return FeedResult::Applied;
    }
    ++rejectedCount_;
    resyncTail(kAmbientCueFrameSize, signHandler, signCtx, nowMs);
    return FeedResult::Rejected;
  }

  FeedResult handleCompleteVoiceApprovalFrame(display::AmbientOverlay& overlay, uint32_t nowMs,
                                              UsbSignHandler* signHandler,
                                              const UsbSignDeviceContext* signCtx) {
    VoiceApprovalCodePayload payload;
    if (decodeVoiceApprovalFrame(buf_, kVoiceApprovalFrameSize, payload)) {
      if (payload.action == VoiceApprovalAction::Clear) {
        overlay.clearVoiceCode();
        ++acceptedCount_;
        magicPos_ = 0;
        len_ = 0;
        emitVoiceAck(VoiceApprovalAckStatus::Cleared, signCtx);
        return FeedResult::Applied;
      }
      if (overlay.applyVoiceCode(payload.digits, payload.ttlMs, nowMs)) {
        ++acceptedCount_;
        magicPos_ = 0;
        len_ = 0;
        emitVoiceAck(VoiceApprovalAckStatus::Displayed, signCtx);
        return FeedResult::Applied;
      }
    }
    ++rejectedCount_;
    emitVoiceAck(VoiceApprovalAckStatus::Rejected, signCtx);
    resyncTail(kVoiceApprovalFrameSize, signHandler, signCtx, nowMs);
    return FeedResult::Rejected;
  }

  FeedResult handleCompleteFrame(display::AmbientOverlay& overlay, uint32_t nowMs,
                                 UsbSignHandler* signHandler,
                                 const UsbSignDeviceContext* signCtx) {
    if (buf_[5] == kVoiceApprovalMsgType) {
      return handleCompleteVoiceApprovalFrame(overlay, nowMs, signHandler, signCtx);
    }
    return handleCompleteCueFrame(overlay, nowMs, signHandler, signCtx);
  }

  void resyncTail(size_t total, UsbSignHandler* signHandler,
                  const UsbSignDeviceContext* signCtx, uint32_t nowMs) {
    uint8_t tail[kAdapterBufSize] = {};
    const size_t count = (total > 1u) ? (total - 1u) : 0u;
    if (count > 0u) std::memcpy(tail, buf_ + 1, count);
    magicPos_ = 0;
    len_ = 0;
    for (size_t i = 0; i < count; ++i) {
      if (forwardRem_ > 0u) {
        --forwardRem_;
        forwardOne(tail[i], signHandler, signCtx, nowMs);
      } else if (magicPos_ < 4u) {
        handleMagicByte(tail[i], signHandler, signCtx, nowMs);
      } else {
        buf_[len_++] = tail[i];
        if (len_ == kHeaderSize) {
          if (isAdapterMsgType(buf_[4], buf_[5])) {
            if (get16Le(buf_ + 6) != expectedPayloadLen(buf_[5])) {
              magicPos_ = 0;
              len_ = 0;
            }
          } else {
            forwardNonCueHeader(signHandler, signCtx, nowMs);
          }
        }
      }
    }
  }

  uint8_t buf_[kAdapterBufSize] = {};
  uint16_t forwardRem_ = 0;
  uint8_t len_ = 0;
  uint8_t magicPos_ = 0;
  uint32_t acceptedCount_ = 0;
  uint32_t rejectedCount_ = 0;
};

#if defined(ARDUINO)
#include <Arduino.h>
inline void drainAmbientAndUsbSignSerial(AmbientCueAdapter& cueAdapter,
                                         display::AmbientOverlay& overlay,
                                         UsbSignHandler& signHandler,
                                         const UsbSignDeviceContext& signCtx,
                                         uint32_t nowMs) {
  while (Serial.available() > 0) {
    const int ch = Serial.read();
    if (ch < 0) break;
    cueAdapter.feedByte(static_cast<uint8_t>(ch), overlay, nowMs, &signHandler, &signCtx);
  }
}
#endif

}  // namespace usb
}  // namespace xuna
