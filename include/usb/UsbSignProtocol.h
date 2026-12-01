#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace xuna {
namespace usb {

// Wire contract: XUNA_USB_SIGN_V1 (ADR-0027 Part A).
// Frame: "XUS1"[4] | ver=0x01[1] | msgType[1] | payloadLen u16 LE[2] | payload[len] | crc16 u16 LE[2]
static constexpr uint8_t kMagic0 = 'X';
static constexpr uint8_t kMagic1 = 'U';
static constexpr uint8_t kMagic2 = 'S';
static constexpr uint8_t kMagic3 = '1';
static constexpr uint8_t kProtocolVersion = 0x01;
static constexpr size_t kHeaderSize = 8;
static constexpr size_t kCrcSize = 2;
static constexpr size_t kMaxPayloadSize = 512;
static constexpr size_t kMaxFrameSize = kHeaderSize + kMaxPayloadSize + kCrcSize;  // 522 B

static constexpr size_t kHelloReqPayloadSize = 0;
static constexpr size_t kHelloRespPayloadSize = 86;
static constexpr size_t kSignRequestHeaderSize = 80;
static constexpr uint8_t kSignRequestMinSummaryLen = 1;
static constexpr uint8_t kSignRequestMaxSummaryLen = 96;
static constexpr uint32_t kSignRequestMinTtlMs = 5000;
static constexpr uint32_t kSignRequestMaxTtlMs = 60000;
static constexpr size_t kSignDecisionPayloadSize = 187;
static constexpr size_t kErrorHeaderSize = 6;
static constexpr uint8_t kErrorMaxDetailLen = 64;

enum class UsbMsgType : uint8_t {
  HelloReq = 0x01,
  HelloResp = 0x02,
  SignRequest = 0x03,
  SignDecision = 0x04,
  Error = 0x05,
};

enum class UsbDecisionStatus : uint8_t {
  Approved = 0x01,
  DeniedEstop = 0x02,
  Timeout = 0x03,
};

enum class UsbErrorCode : uint8_t {
  InvalidFrame = 1,
  InvalidRequest = 2,
  InvalidCode = 3,
  Busy = 4,
  NotReady = 5,
  CryptoFailed = 6,
};

struct UsbHelloResp {
  bool ready = false;
  uint8_t petId[16] = {};
  uint32_t generation = 0;
  uint8_t publicKey[65] = {};
};

struct UsbSignRequest {
  uint32_t requestId = 0;
  uint8_t nonce[32] = {};
  uint8_t argsSha256[32] = {};
  char expectedCode[7] = {};
  uint8_t riskTier = 0;
  uint32_t ttlMs = 0;
  uint8_t summaryLen = 0;
  char summaryAscii[kSignRequestMaxSummaryLen + 1] = {};
};

struct UsbSignDecision {
  uint32_t requestId = 0;
  UsbDecisionStatus status = UsbDecisionStatus::Timeout;
  uint8_t purpose = 0;
  uint8_t nonce[32] = {};
  uint8_t petId[16] = {};
  uint32_t generation = 0;
  uint8_t publicKey[65] = {};
  uint8_t signature[64] = {};
};

struct UsbSignError {
  uint32_t requestId = 0;
  UsbErrorCode errorCode = UsbErrorCode::InvalidFrame;
  uint8_t detailLen = 0;
  char detailAscii[kErrorMaxDetailLen + 1] = {};
};

inline void put16Le(uint8_t* out, uint16_t value) {
  out[0] = static_cast<uint8_t>(value & 0xFFu);
  out[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

inline uint16_t get16Le(const uint8_t* in) {
  return static_cast<uint16_t>(in[0]) | (static_cast<uint16_t>(in[1]) << 8);
}

inline void put32Le(uint8_t* out, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i) {
    out[i] = static_cast<uint8_t>((value >> (8u * i)) & 0xFFu);
  }
}

inline uint32_t get32Le(const uint8_t* in) {
  uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i) {
    value |= static_cast<uint32_t>(in[i]) << (8u * i);
  }
  return value;
}

// CRC-16-CCITT (poly 0x1021, init 0xFFFF, refIn=false, refOut=false, xorOut=0x0000).
inline uint16_t crc16Ccitt(const uint8_t* data, size_t len) {
  uint16_t crc = 0xFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc = static_cast<uint16_t>(crc ^ (static_cast<uint16_t>(data[i]) << 8));
    for (int bit = 0; bit < 8; ++bit) {
      if (crc & 0x8000u) {
        crc = static_cast<uint16_t>((crc << 1) ^ 0x1021u);
      } else {
        crc = static_cast<uint16_t>(crc << 1);
      }
    }
  }
  return crc;
}

inline bool isValidMsgType(uint8_t raw) {
  return raw >= static_cast<uint8_t>(UsbMsgType::HelloReq) &&
         raw <= static_cast<uint8_t>(UsbMsgType::Error);
}

inline bool isPrintableAscii(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    if (data[i] < 0x20u || data[i] > 0x7Eu) return false;
  }
  return true;
}

inline bool isDigitsAscii(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    if (data[i] < '0' || data[i] > '9') return false;
  }
  return true;
}

inline size_t encodeFrame(UsbMsgType type, const uint8_t* payload, uint16_t payloadLen,
                          uint8_t* outBuf, size_t outCap) {
  if (!outBuf || payloadLen > kMaxPayloadSize) return 0;
  if (payloadLen > 0 && !payload) return 0;
  const size_t total = kHeaderSize + static_cast<size_t>(payloadLen) + kCrcSize;
  if (outCap < total) return 0;
  outBuf[0] = kMagic0;
  outBuf[1] = kMagic1;
  outBuf[2] = kMagic2;
  outBuf[3] = kMagic3;
  outBuf[4] = kProtocolVersion;
  outBuf[5] = static_cast<uint8_t>(type);
  put16Le(outBuf + 6, payloadLen);
  if (payloadLen > 0) {
    std::memcpy(outBuf + kHeaderSize, payload, payloadLen);
  }
  const uint16_t crc = crc16Ccitt(outBuf, kHeaderSize + static_cast<size_t>(payloadLen));
  put16Le(outBuf + kHeaderSize + payloadLen, crc);
  return total;
}

inline size_t encodeHelloRespPayload(const UsbHelloResp& resp, uint8_t* out, size_t cap) {
  if (!out || cap < kHelloRespPayloadSize) return 0;
  std::memset(out, 0, kHelloRespPayloadSize);
  out[0] = resp.ready ? 1u : 0u;
  if (resp.ready) {
    std::memcpy(out + 1, resp.petId, 16);
    put32Le(out + 17, resp.generation);
    std::memcpy(out + 21, resp.publicKey, 65);
  }
  return kHelloRespPayloadSize;
}

inline bool decodeHelloRespPayload(const uint8_t* in, size_t len, UsbHelloResp& out) {
  if (!in || len != kHelloRespPayloadSize || in[0] > 1u) return false;
  out = UsbHelloResp();
  out.ready = (in[0] == 1u);
  if (out.ready) {
    std::memcpy(out.petId, in + 1, 16);
    out.generation = get32Le(in + 17);
    std::memcpy(out.publicKey, in + 21, 65);
  }
  return true;
}

inline bool validSignRequestFields(const UsbSignRequest& req) {
  if (req.requestId == 0) return false;
  if (!isDigitsAscii(reinterpret_cast<const uint8_t*>(req.expectedCode), 6)) return false;
  if (req.riskTier != 2 && req.riskTier != 3) return false;
  if (req.ttlMs < kSignRequestMinTtlMs || req.ttlMs > kSignRequestMaxTtlMs) return false;
  if (req.summaryLen < kSignRequestMinSummaryLen || req.summaryLen > kSignRequestMaxSummaryLen) {
    return false;
  }
  return isPrintableAscii(reinterpret_cast<const uint8_t*>(req.summaryAscii), req.summaryLen);
}

inline size_t encodeSignRequestPayload(const UsbSignRequest& req, uint8_t* out, size_t cap) {
  if (!out || !validSignRequestFields(req)) return 0;
  const size_t total = kSignRequestHeaderSize + static_cast<size_t>(req.summaryLen);
  if (cap < total) return 0;
  put32Le(out, req.requestId);
  std::memcpy(out + 4, req.nonce, 32);
  std::memcpy(out + 36, req.argsSha256, 32);
  std::memcpy(out + 68, req.expectedCode, 6);
  out[74] = req.riskTier;
  put32Le(out + 75, req.ttlMs);
  out[79] = req.summaryLen;
  std::memcpy(out + 80, req.summaryAscii, req.summaryLen);
  return total;
}

inline bool decodeSignRequestPayload(const uint8_t* in, size_t len, UsbSignRequest& out,
                                     uint32_t* requestIdOut = nullptr) {
  if (requestIdOut) *requestIdOut = (in && len >= 4) ? get32Le(in) : 0;
  if (!in || len < kSignRequestHeaderSize + kSignRequestMinSummaryLen ||
      len > kSignRequestHeaderSize + kSignRequestMaxSummaryLen) {
    return false;
  }
  const uint8_t summaryLen = in[79];
  if (len != kSignRequestHeaderSize + static_cast<size_t>(summaryLen)) return false;
  UsbSignRequest cand;
  cand.requestId = get32Le(in);
  std::memcpy(cand.nonce, in + 4, 32);
  std::memcpy(cand.argsSha256, in + 36, 32);
  std::memcpy(cand.expectedCode, in + 68, 6);
  cand.expectedCode[6] = '\0';
  cand.riskTier = in[74];
  cand.ttlMs = get32Le(in + 75);
  cand.summaryLen = summaryLen;
  std::memcpy(cand.summaryAscii, in + 80, summaryLen);
  cand.summaryAscii[summaryLen] = '\0';
  if (!validSignRequestFields(cand)) return false;
  out = cand;
  return true;
}

inline size_t encodeSignDecisionPayload(const UsbSignDecision& dec, uint8_t* out, size_t cap) {
  if (!out || cap < kSignDecisionPayloadSize) return 0;
  put32Le(out, dec.requestId);
  out[4] = static_cast<uint8_t>(dec.status);
  out[5] = dec.purpose;
  std::memcpy(out + 6, dec.nonce, 32);
  std::memcpy(out + 38, dec.petId, 16);
  put32Le(out + 54, dec.generation);
  std::memcpy(out + 58, dec.publicKey, 65);
  std::memcpy(out + 123, dec.signature, 64);
  return kSignDecisionPayloadSize;
}

inline bool decodeSignDecisionPayload(const uint8_t* in, size_t len, UsbSignDecision& out) {
  if (!in || len != kSignDecisionPayloadSize) return false;
  const uint8_t statusRaw = in[4];
  if (statusRaw < static_cast<uint8_t>(UsbDecisionStatus::Approved) ||
      statusRaw > static_cast<uint8_t>(UsbDecisionStatus::Timeout)) {
    return false;
  }
  const uint8_t purpose = in[5];
  if (purpose != 0 && purpose != 4 && purpose != 5) return false;
  out = UsbSignDecision();
  out.requestId = get32Le(in);
  out.status = static_cast<UsbDecisionStatus>(statusRaw);
  out.purpose = purpose;
  std::memcpy(out.nonce, in + 6, 32);
  std::memcpy(out.petId, in + 38, 16);
  out.generation = get32Le(in + 54);
  std::memcpy(out.publicKey, in + 58, 65);
  std::memcpy(out.signature, in + 123, 64);
  return true;
}

inline size_t encodeErrorPayload(uint32_t requestId, UsbErrorCode code, const char* detail,
                                 uint8_t* out, size_t cap) {
  if (!out || cap < kErrorHeaderSize) return 0;
  uint8_t detailLen = 0;
  if (detail) {
    while (detail[detailLen] != '\0' && detailLen < kErrorMaxDetailLen &&
           (kErrorHeaderSize + detailLen) < cap) {
      const uint8_t ch = static_cast<uint8_t>(detail[detailLen]);
      out[kErrorHeaderSize + detailLen] = (ch >= 0x20u && ch <= 0x7Eu) ? ch : '?';
      ++detailLen;
    }
  }
  put32Le(out, requestId);
  out[4] = static_cast<uint8_t>(code);
  out[5] = detailLen;
  return kErrorHeaderSize + static_cast<size_t>(detailLen);
}

inline bool decodeErrorPayload(const uint8_t* in, size_t len, UsbSignError& out) {
  if (!in || len < kErrorHeaderSize || len > kErrorHeaderSize + kErrorMaxDetailLen) return false;
  const uint8_t codeRaw = in[4];
  if (codeRaw < static_cast<uint8_t>(UsbErrorCode::InvalidFrame) ||
      codeRaw > static_cast<uint8_t>(UsbErrorCode::CryptoFailed)) {
    return false;
  }
  const uint8_t detailLen = in[5];
  if (detailLen > kErrorMaxDetailLen || len != kErrorHeaderSize + static_cast<size_t>(detailLen)) {
    return false;
  }
  out = UsbSignError();
  out.requestId = get32Le(in);
  out.errorCode = static_cast<UsbErrorCode>(codeRaw);
  out.detailLen = detailLen;
  if (detailLen > 0) std::memcpy(out.detailAscii, in + kErrorHeaderSize, detailLen);
  out.detailAscii[detailLen] = '\0';
  return true;
}

inline size_t encodeHelloReqFrame(uint8_t* out, size_t cap) {
  return encodeFrame(UsbMsgType::HelloReq, nullptr, 0, out, cap);
}

inline size_t encodeHelloRespFrame(const UsbHelloResp& resp, uint8_t* out, size_t cap) {
  uint8_t payload[kHelloRespPayloadSize];
  const size_t n = encodeHelloRespPayload(resp, payload, sizeof(payload));
  return n ? encodeFrame(UsbMsgType::HelloResp, payload, static_cast<uint16_t>(n), out, cap) : 0;
}

inline size_t encodeSignDecisionFrame(const UsbSignDecision& dec, uint8_t* out, size_t cap) {
  uint8_t payload[kSignDecisionPayloadSize];
  const size_t n = encodeSignDecisionPayload(dec, payload, sizeof(payload));
  return n ? encodeFrame(UsbMsgType::SignDecision, payload, static_cast<uint16_t>(n), out, cap) : 0;
}

inline size_t encodeErrorFrame(uint32_t requestId, UsbErrorCode code, const char* detail,
                               uint8_t* out, size_t cap) {
  uint8_t payload[kErrorHeaderSize + kErrorMaxDetailLen];
  const size_t n = encodeErrorPayload(requestId, code, detail, payload, sizeof(payload));
  return n ? encodeFrame(UsbMsgType::Error, payload, static_cast<uint16_t>(n), out, cap) : 0;
}

// Incremental byte-by-byte frame decoder that ignores unrelated serial text
// lines and resynchronizes reliably on "XUS1" magic preambles.
class UsbSignFrameDecoder {
 public:
  enum class DecodeStatus : uint8_t { None = 0, FrameReady = 1, InvalidFrame = 2 };

  void reset() {
    len_ = 0;
    expectedLen_ = 0;
    magicPos_ = 0;
  }

  DecodeStatus feed(uint8_t byte) {
    if (magicPos_ < 4) {
      feedMagicByte(byte);
      return DecodeStatus::None;
    }
    buf_[len_++] = byte;
    if (len_ == kHeaderSize && !validHeaderAt(buf_ + 4, expectedLen_)) {
      resync(kHeaderSize);
      return DecodeStatus::InvalidFrame;
    }
    const size_t total = kHeaderSize + static_cast<size_t>(expectedLen_) + kCrcSize;
    if (len_ < total) return DecodeStatus::None;
    const uint16_t actual = crc16Ccitt(buf_, kHeaderSize + static_cast<size_t>(expectedLen_));
    const uint16_t expected = get16Le(buf_ + kHeaderSize + static_cast<size_t>(expectedLen_));
    if (actual != expected) {
      resync(total);
      return DecodeStatus::InvalidFrame;
    }
    magicPos_ = 0;
    len_ = 0;
    return DecodeStatus::FrameReady;
  }

  UsbMsgType msgType() const { return static_cast<UsbMsgType>(buf_[5]); }
  const uint8_t* payload() const { return buf_ + kHeaderSize; }
  uint16_t payloadLen() const { return expectedLen_; }

 private:
  void feedMagicByte(uint8_t byte) {
    static const uint8_t kMagic[4] = {kMagic0, kMagic1, kMagic2, kMagic3};
    if (byte == kMagic[magicPos_]) {
      buf_[magicPos_++] = byte;
      if (magicPos_ == 4) {
        len_ = 4;
        expectedLen_ = 0;
      }
      return;
    }
    magicPos_ = (byte == kMagic0) ? 1 : 0;
    if (magicPos_ == 1) buf_[0] = byte;
  }

  bool validHeaderAt(const uint8_t* hdr4, uint16_t& pLenOut) const {
    if (hdr4[0] != kProtocolVersion || !isValidMsgType(hdr4[1])) return false;
    const uint16_t pLen = get16Le(hdr4 + 2);
    if (pLen > kMaxPayloadSize) return false;
    pLenOut = pLen;
    return true;
  }

  void resync(size_t total) {
    magicPos_ = 0;
    len_ = 0;
    expectedLen_ = 0;
    for (size_t i = 1; i < total; ++i) {
      feedMagicByte(buf_[i]);
      if (magicPos_ < 4) continue;
      const size_t rem = total - (i + 1);
      if (rem >= kHeaderSize - 4) {
        uint16_t pLen = 0;
        if (!validHeaderAt(buf_ + i + 1, pLen) ||
            4 + rem >= kHeaderSize + static_cast<size_t>(pLen) + kCrcSize) {
          magicPos_ = 0;
          len_ = 0;
          continue;
        }
        expectedLen_ = pLen;
      }
      if (rem > 0) std::memmove(buf_ + 4, buf_ + i + 1, rem);
      len_ = 4 + rem;
      return;
    }
  }

  uint8_t buf_[kMaxFrameSize] = {};
  size_t len_ = 0;
  uint16_t expectedLen_ = 0;
  uint8_t magicPos_ = 0;
};

}  // namespace usb
}  // namespace xuna
