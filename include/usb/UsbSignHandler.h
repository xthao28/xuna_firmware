#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <xuna/base/Sha256.h>
#include <xuna/identity/DeviceProof.h>
#include <xuna/identity/IdentityRecord.h>
#include "UsbSignProtocol.h"

namespace xuna {
namespace usb {

// Port injected by firmware/src/main.cpp (or unit tests on native host).
class IUsbSignHost {
 public:
  virtual ~IUsbSignHost() {}
  virtual void sendFrame(const uint8_t* frame, size_t len) = 0;
  // Must wake screen, close any card, and render 6-digit code + risk tier + summary.
  // Returning false fails closed (no AwaitingConfirm, no signing).
  virtual bool showCosignPrompt(uint8_t riskTier, const char* shortCode,
                                const char* summaryAscii, const char* formattedPrompt,
                                uint32_t nowMs) = 0;
  virtual void showCosignOutcome(UsbDecisionStatus status, uint32_t nowMs) = 0;
  virtual void onEmergencyStop(uint32_t nowMs) = 0;
};

struct UsbSignDeviceContext {
  const IdentityRecord* identity = nullptr;
  uint32_t generation = 0;
  IDeviceSigner* signer = nullptr;
  IUsbSignHost* host = nullptr;

  UsbSignDeviceContext() = default;
  UsbSignDeviceContext(const IdentityRecord* id, uint32_t gen, IDeviceSigner* sig,
                       IUsbSignHost* h)
      : identity(id), generation(gen), signer(sig), host(h) {}
};

struct UsbSignButtons {
  bool happy = false;
  bool idle = false;
  bool happyHold = false;
  bool idleHold = false;
  bool bothHold = false;
  bool alreadyConsumed = false;
};

struct UsbSignStepResult {
  bool consumed = false;
  bool decided = false;
  UsbDecisionStatus status = UsbDecisionStatus::Timeout;
};

// Direct USB CDC hardware co-signer (XUNA_USB_SIGN_V1, ADR-0027 Part A, S9).
// Fixed-size buffers only; zero dynamic heap allocations and hardware-free.
class UsbSignHandler {
 public:
  static constexpr uint32_t kBubbleRefreshMs = 4000;
  enum class State : uint8_t { Idle = 0, AwaitingConfirm = 1 };

  static void formatCosignPrompt(char* out, size_t cap, uint8_t riskTier, const char* code,
                                 const char* summaryAscii) {
    if (!out || cap == 0) return;
    const char* safeCode = (code && std::strlen(code) >= 6) ? code : "------";
    const char* safeSummary = (summaryAscii && summaryAscii[0]) ? summaryAscii : "";
    std::snprintf(out, cap, "Đồng ký R%u: %.3s %.3s · %s · GPIO0 đồng ý · GPIO14 hủy",
                  unsigned(riskTier), safeCode, safeCode + 3, safeSummary);
  }

  void reset() {
    decoder_.reset();
    clearPending();
  }

  State state() const { return state_; }
  bool awaitingConfirm() const { return state_ == State::AwaitingConfirm && promptShown_; }
  const UsbSignRequest& pendingRequest() const { return pending_; }

  void feedBytes(const uint8_t* data, size_t len, const UsbSignDeviceContext& ctx,
                 uint32_t nowMs) {
    if (!data) return;
    for (size_t i = 0; i < len; ++i) {
      feedByte(data[i], ctx, nowMs);
    }
  }

  void feedByte(uint8_t byte, const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    const auto status = decoder_.feed(byte);
    if (status == UsbSignFrameDecoder::DecodeStatus::None) return;
    if (status == UsbSignFrameDecoder::DecodeStatus::InvalidFrame) {
      sendError(ctx, 0, UsbErrorCode::InvalidFrame, "invalid_frame");
      return;
    }
    dispatchFrame(ctx, nowMs);
  }

  UsbSignStepResult updateButtons(const UsbSignButtons& buttons, const UsbSignDeviceContext& ctx,
                                  uint32_t nowMs) {
    UsbSignStepResult out;
    if (state_ != State::AwaitingConfirm || !promptShown_) return out;
    if (uint32_t(nowMs - pendingSinceMs_) >= pending_.ttlMs) {
      handleTimeout(ctx, nowMs);
      out.decided = true;
      out.status = UsbDecisionStatus::Timeout;
      return out;
    }
    if (!buttons.alreadyConsumed) {
      if (buttons.happy) return handleApprove(ctx, nowMs);
      if (buttons.idle) return handleDenyEstop(ctx, nowMs);
      if (buttons.happyHold || buttons.idleHold || buttons.bothHold) {
        out.consumed = true;
      }
    }
    if (uint32_t(nowMs - bubbleRefreshAtMs_) >= kBubbleRefreshMs) {
      refreshPrompt(ctx, nowMs);
    }
    return out;
  }

 private:
  static bool constantTimeEq6(const char a[6], const char b[6]) {
    uint8_t diff = 0;
    for (size_t i = 0; i < 6; ++i) {
      diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(a[i] ^ b[i]));
    }
    return diff == 0;
  }

  static bool deviceReady(const UsbSignDeviceContext& ctx) {
    return ctx.identity && ctx.identity->valid() && ctx.signer && ctx.signer->ready();
  }

  void clearPending() {
    state_ = State::Idle;
    promptShown_ = false;
    pendingSinceMs_ = 0;
    bubbleRefreshAtMs_ = 0;
    std::memset(pending_.nonce, 0, sizeof(pending_.nonce));
    std::memset(pending_.argsSha256, 0, sizeof(pending_.argsSha256));
    std::memset(pending_.expectedCode, 0, sizeof(pending_.expectedCode));
    std::memset(pending_.summaryAscii, 0, sizeof(pending_.summaryAscii));
    pending_ = UsbSignRequest();
  }

  void sendError(const UsbSignDeviceContext& ctx, uint32_t requestId, UsbErrorCode code,
                 const char* detail) {
    if (!ctx.host) return;
    const size_t n = encodeErrorFrame(requestId, code, detail, txBuf_, sizeof(txBuf_));
    if (n > 0) ctx.host->sendFrame(txBuf_, n);
  }

  void sendDecision(const UsbSignDeviceContext& ctx, const UsbSignDecision& dec) {
    if (!ctx.host) return;
    const size_t n = encodeSignDecisionFrame(dec, txBuf_, sizeof(txBuf_));
    if (n > 0) ctx.host->sendFrame(txBuf_, n);
  }

  void dispatchFrame(const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    const UsbMsgType type = decoder_.msgType();
    if (type == UsbMsgType::HelloReq) {
      handleHelloReq(ctx);
      return;
    }
    if (type == UsbMsgType::SignRequest) {
      handleSignRequest(ctx, nowMs);
      return;
    }
    sendError(ctx, 0, UsbErrorCode::InvalidFrame, "unexpected_msg_type");
  }

  void handleHelloReq(const UsbSignDeviceContext& ctx) {
    if (decoder_.payloadLen() != kHelloReqPayloadSize) {
      sendError(ctx, 0, UsbErrorCode::InvalidFrame, "invalid_hello_len");
      return;
    }
    UsbHelloResp resp;
    if (deviceReady(ctx)) {
      resp.ready = true;
      std::memcpy(resp.petId, ctx.identity->petId, sizeof(resp.petId));
      resp.generation = ctx.generation;
      std::memcpy(resp.publicKey, ctx.signer->publicKey(), sizeof(resp.publicKey));
    }
    if (!ctx.host) return;
    const size_t n = encodeHelloRespFrame(resp, txBuf_, sizeof(txBuf_));
    if (n > 0) ctx.host->sendFrame(txBuf_, n);
  }

  void handleSignRequest(const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    UsbSignRequest req;
    uint32_t rawRequestId = 0;
    if (!decodeSignRequestPayload(decoder_.payload(), decoder_.payloadLen(), req, &rawRequestId)) {
      sendError(ctx, rawRequestId, UsbErrorCode::InvalidRequest, "invalid_sign_request");
      return;
    }
    if (state_ == State::AwaitingConfirm) {
      sendError(ctx, req.requestId, UsbErrorCode::Busy, "cosign_busy");
      return;
    }
    if (!deviceReady(ctx) || !ctx.host) {
      sendError(ctx, req.requestId, UsbErrorCode::NotReady, "device_not_ready");
      return;
    }
    char computedCode[DeviceProof::kShortCodeDigits + 1] = {};
    DeviceProof::cosignShortCode(req.nonce, req.argsSha256, computedCode);
    if (!constantTimeEq6(req.expectedCode, computedCode)) {
      sendError(ctx, req.requestId, UsbErrorCode::InvalidCode, "code_mismatch");
      return;
    }
    char prompt[192] = {};
    formatCosignPrompt(prompt, sizeof(prompt), req.riskTier, req.expectedCode, req.summaryAscii);
    if (!ctx.host->showCosignPrompt(req.riskTier, req.expectedCode, req.summaryAscii, prompt,
                                    nowMs)) {
      sendError(ctx, req.requestId, UsbErrorCode::NotReady, "display_unavailable");
      return;
    }
    pending_ = req;
    state_ = State::AwaitingConfirm;
    promptShown_ = true;
    pendingSinceMs_ = nowMs;
    bubbleRefreshAtMs_ = nowMs;
  }

  void refreshPrompt(const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    if (!ctx.host) return;
    char prompt[192] = {};
    formatCosignPrompt(prompt, sizeof(prompt), pending_.riskTier, pending_.expectedCode,
                       pending_.summaryAscii);
    ctx.host->showCosignPrompt(pending_.riskTier, pending_.expectedCode, pending_.summaryAscii,
                               prompt, nowMs);
    bubbleRefreshAtMs_ = nowMs;
  }

  UsbSignStepResult handleApprove(const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    UsbSignStepResult res;
    res.consumed = true;
    const uint32_t reqId = pending_.requestId;
    if (!deviceReady(ctx)) {
      clearPending();
      sendError(ctx, reqId, UsbErrorCode::NotReady, "device_not_ready");
      return res;
    }
    uint8_t payload[DeviceProof::kApprovePayloadSize];
    DeviceProof::approvePayload(pending_.argsSha256, pending_.expectedCode, payload);
    uint8_t msg[DeviceProof::kMessageSize];
    DeviceProof::message(pending_.nonce, ctx.identity->petId, ProofPurpose::Approve,
                         ctx.generation, payload, sizeof(payload), msg);
    uint8_t digest[Sha256::kSize];
    Sha256::hash(msg, sizeof(msg), digest);
    UsbSignDecision dec;
    dec.requestId = reqId;
    dec.status = UsbDecisionStatus::Approved;
    dec.purpose = static_cast<uint8_t>(ProofPurpose::Approve);
    std::memcpy(dec.nonce, pending_.nonce, sizeof(dec.nonce));
    std::memcpy(dec.petId, ctx.identity->petId, sizeof(dec.petId));
    dec.generation = ctx.generation;
    std::memcpy(dec.publicKey, ctx.signer->publicKey(), sizeof(dec.publicKey));
    const bool signedOk = ctx.signer->sign(digest, dec.signature);
    clearPending();
    if (!signedOk) {
      sendError(ctx, reqId, UsbErrorCode::CryptoFailed, "sign_failed");
      return res;
    }
    if (ctx.host) ctx.host->showCosignOutcome(UsbDecisionStatus::Approved, nowMs);
    sendDecision(ctx, dec);
    res.decided = true;
    res.status = UsbDecisionStatus::Approved;
    return res;
  }

  UsbSignStepResult handleDenyEstop(const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    UsbSignStepResult res;
    res.consumed = true;
    if (ctx.host) ctx.host->onEmergencyStop(nowMs);
    const uint32_t reqId = pending_.requestId;
    if (!deviceReady(ctx)) {
      clearPending();
      sendError(ctx, reqId, UsbErrorCode::NotReady, "device_not_ready");
      return res;
    }
    uint8_t msg[DeviceProof::kMessageSize];
    DeviceProof::message(pending_.nonce, ctx.identity->petId, ProofPurpose::Stop, ctx.generation,
                         DeviceProof::stopPayload(), DeviceProof::kStopPayloadSize, msg);
    uint8_t digest[Sha256::kSize];
    Sha256::hash(msg, sizeof(msg), digest);
    UsbSignDecision dec;
    dec.requestId = reqId;
    dec.status = UsbDecisionStatus::DeniedEstop;
    dec.purpose = static_cast<uint8_t>(ProofPurpose::Stop);
    std::memcpy(dec.nonce, pending_.nonce, sizeof(dec.nonce));
    std::memcpy(dec.petId, ctx.identity->petId, sizeof(dec.petId));
    dec.generation = ctx.generation;
    std::memcpy(dec.publicKey, ctx.signer->publicKey(), sizeof(dec.publicKey));
    const bool signedOk = ctx.signer->sign(digest, dec.signature);
    clearPending();
    if (!signedOk) {
      sendError(ctx, reqId, UsbErrorCode::CryptoFailed, "sign_failed");
      return res;
    }
    if (ctx.host) ctx.host->showCosignOutcome(UsbDecisionStatus::DeniedEstop, nowMs);
    sendDecision(ctx, dec);
    res.decided = true;
    res.status = UsbDecisionStatus::DeniedEstop;
    return res;
  }

  void handleTimeout(const UsbSignDeviceContext& ctx, uint32_t nowMs) {
    UsbSignDecision dec;
    dec.requestId = pending_.requestId;
    dec.status = UsbDecisionStatus::Timeout;
    dec.purpose = 0;
    std::memcpy(dec.nonce, pending_.nonce, sizeof(dec.nonce));
    if (ctx.identity && ctx.identity->valid()) {
      std::memcpy(dec.petId, ctx.identity->petId, sizeof(dec.petId));
    }
    dec.generation = ctx.generation;
    clearPending();
    if (ctx.host) ctx.host->showCosignOutcome(UsbDecisionStatus::Timeout, nowMs);
    sendDecision(ctx, dec);
  }

  UsbSignFrameDecoder decoder_;
  UsbSignRequest pending_;
  uint8_t txBuf_[kMaxFrameSize] = {};
  State state_ = State::Idle;
  bool promptShown_ = false;
  uint32_t pendingSinceMs_ = 0;
  uint32_t bubbleRefreshAtMs_ = 0;
};

}  // namespace usb
}  // namespace xuna
