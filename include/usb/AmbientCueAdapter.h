#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include "AmbientCueProtocol.h"
#include "UsbSignHandler.h"

namespace xuna {
namespace usb {

// Incremental "XUS1" demultiplexer/adapter for msgType 0x06 (AmbientCue).
// Routes valid 0x06 cues into RAM-only AmbientOverlay without bloating
// UsbSignFrameDecoder + UsbSignHandler, and forwards non-0x06 frames intact.
class AmbientCueAdapter {
 public:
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
    if (len_ == kAmbientCueFrameSize) {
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

  FeedResult handleHeader(UsbSignHandler* signHandler, const UsbSignDeviceContext* signCtx,
                          uint32_t nowMs) {
    const uint8_t ver = buf_[4];
    const uint8_t msgType = buf_[5];
    const uint16_t pLen = get16Le(buf_ + 6);
    if (ver == kProtocolVersion && msgType == kAmbientCueMsgType) {
      if (pLen == kAmbientCuePayloadSize) return FeedResult::Pending;
      ++rejectedCount_;
      resyncTail(kHeaderSize, signHandler, signCtx, nowMs);
      return FeedResult::Rejected;
    }
    forwardNonCueHeader(signHandler, signCtx, nowMs);
    return FeedResult::Forwarded;
  }

  FeedResult handleCompleteFrame(display::AmbientOverlay& overlay, uint32_t nowMs,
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

  void resyncTail(size_t total, UsbSignHandler* signHandler,
                  const UsbSignDeviceContext* signCtx, uint32_t nowMs) {
    uint8_t tail[kAmbientCueFrameSize] = {};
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
          if (buf_[4] == kProtocolVersion && buf_[5] == kAmbientCueMsgType) {
            if (get16Le(buf_ + 6) != kAmbientCuePayloadSize) {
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

  uint8_t buf_[kAmbientCueFrameSize] = {};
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
