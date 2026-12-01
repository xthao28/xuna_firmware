#include <unity.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "../../include/usb/UsbSignHandler.h"
#include "../../include/usb/UsbSignProtocol.h"

using namespace xuna;
using namespace xuna::usb;

namespace {

const uint8_t kPetId[16] = {0xd9, 0x45, 0xc7, 0x70, 0x26, 0xfd, 0x4f, 0x4a,
                            0x8a, 0x89, 0x9b, 0xbf, 0xf4, 0xae, 0xed, 0x86};

// Static RAM footprint proof: UsbSignProtocol + UsbSignHandler stay well under 4 KB.
static_assert(sizeof(UsbSignFrameDecoder) + sizeof(UsbSignHandler) <= 4096u,
              "XUNA_USB_SIGN_V1 RAM footprint exceeds 4096 bytes");

void hexStr(const uint8_t* b, size_t n, char* out) {
  for (size_t i = 0; i < n; ++i) {
    std::snprintf(out + 2 * i, 3, "%02x", b[i]);
  }
}

IdentityRecord makeIdentity() {
  IdentityRecord rec;
  rec.hatchBootCounter = 1;
  rec.origin = IdentityOrigin::MigratedFromV1;
  std::memcpy(rec.petId, kPetId, sizeof(kPetId));
  return rec;
}

class FakeSigner : public IDeviceSigner {
 public:
  uint8_t key[65] = {};
  bool isReady = true;
  bool signOk = true;
  uint8_t lastDigest[32] = {};
  int calls = 0;

  FakeSigner() {
    key[0] = 0x04;
    for (unsigned i = 1; i < 65; ++i) key[i] = static_cast<uint8_t>(i);
  }

  bool ready() const override { return isReady; }
  const uint8_t* publicKey() const override { return key; }

  bool sign(const uint8_t digest[32], uint8_t signature[64]) override {
    ++calls;
    std::memcpy(lastDigest, digest, 32);
    if (!signOk) return false;
    // Digest-bound deterministic signature so wrong digests fail verification.
    for (size_t i = 0; i < 64; ++i) {
      signature[i] = static_cast<uint8_t>(digest[i % 32] ^ static_cast<uint8_t>(0xA5u + i));
    }
    return true;
  }

  bool verifyTestSig(const uint8_t digest[32], const uint8_t signature[64]) const {
    for (size_t i = 0; i < 64; ++i) {
      const uint8_t expected =
          static_cast<uint8_t>(digest[i % 32] ^ static_cast<uint8_t>(0xA5u + i));
      if (signature[i] != expected) return false;
    }
    return true;
  }
};

class MockUsbHost : public IUsbSignHost {
 public:
  std::vector<std::vector<uint8_t>> sentFrames;
  bool allowDisplay = true;
  int promptCalls = 0;
  int outcomeCalls = 0;
  int estopCalls = 0;
  uint8_t lastRiskTier = 0;
  char lastCode[7] = {};
  char lastSummary[97] = {};
  char lastPrompt[192] = {};
  UsbDecisionStatus lastOutcome = UsbDecisionStatus::Timeout;

  void sendFrame(const uint8_t* frame, size_t len) override {
    sentFrames.emplace_back(frame, frame + len);
  }

  bool showCosignPrompt(uint8_t riskTier, const char* shortCode, const char* summaryAscii,
                        const char* formattedPrompt, uint32_t) override {
    ++promptCalls;
    lastRiskTier = riskTier;
    std::snprintf(lastCode, sizeof(lastCode), "%s", shortCode ? shortCode : "");
    std::snprintf(lastSummary, sizeof(lastSummary), "%s", summaryAscii ? summaryAscii : "");
    std::snprintf(lastPrompt, sizeof(lastPrompt), "%s", formattedPrompt ? formattedPrompt : "");
    return allowDisplay;
  }

  void showCosignOutcome(UsbDecisionStatus status, uint32_t) override {
    ++outcomeCalls;
    lastOutcome = status;
  }

  void onEmergencyStop(uint32_t) override { ++estopCalls; }
};

UsbSignRequest makeGoldenSignRequest(uint32_t reqId = 42, uint8_t riskTier = 3,
                                     uint32_t ttlMs = 15000,
                                     const char* summary = "rm -rf build_cache") {
  UsbSignRequest req;
  req.requestId = reqId;
  for (unsigned i = 0; i < 32; ++i) {
    req.nonce[i] = static_cast<uint8_t>(i);
    req.argsSha256[i] = static_cast<uint8_t>(0x80u + i);
  }
  DeviceProof::cosignShortCode(req.nonce, req.argsSha256, req.expectedCode);
  req.riskTier = riskTier;
  req.ttlMs = ttlMs;
  req.summaryLen = static_cast<uint8_t>(std::strlen(summary));
  std::memcpy(req.summaryAscii, summary, req.summaryLen);
  req.summaryAscii[req.summaryLen] = '\0';
  return req;
}

std::vector<uint8_t> buildSignRequestFrame(const UsbSignRequest& req) {
  uint8_t payload[kMaxPayloadSize] = {};
  const size_t pLen = encodeSignRequestPayload(req, payload, sizeof(payload));
  TEST_ASSERT_GREATER_THAN_UINT32(0, static_cast<uint32_t>(pLen));
  uint8_t frame[kMaxFrameSize] = {};
  const size_t fLen = encodeFrame(UsbMsgType::SignRequest, payload,
                                  static_cast<uint16_t>(pLen), frame, sizeof(frame));
  TEST_ASSERT_GREATER_THAN_UINT32(0, static_cast<uint32_t>(fLen));
  return std::vector<uint8_t>(frame, frame + fLen);
}

bool decodeSingleFrame(const std::vector<uint8_t>& bytes, UsbMsgType& typeOut,
                       std::vector<uint8_t>& payloadOut) {
  UsbSignFrameDecoder dec;
  for (size_t i = 0; i < bytes.size(); ++i) {
    const auto st = dec.feed(bytes[i]);
    if (st == UsbSignFrameDecoder::DecodeStatus::InvalidFrame) return false;
    if (st == UsbSignFrameDecoder::DecodeStatus::FrameReady) {
      if (i + 1 != bytes.size()) return false;
      typeOut = dec.msgType();
      payloadOut.assign(dec.payload(), dec.payload() + dec.payloadLen());
      return true;
    }
  }
  return false;
}

void expectLastError(MockUsbHost& host, uint32_t expectedReqId, UsbErrorCode expectedCode) {
  TEST_ASSERT_FALSE(host.sentFrames.empty());
  UsbMsgType type = UsbMsgType::HelloReq;
  std::vector<uint8_t> payload;
  TEST_ASSERT_TRUE(decodeSingleFrame(host.sentFrames.back(), type, payload));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbMsgType::Error), static_cast<uint8_t>(type));
  UsbSignError err;
  TEST_ASSERT_TRUE(decodeErrorPayload(payload.data(), payload.size(), err));
  TEST_ASSERT_EQUAL_UINT32(expectedReqId, err.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(expectedCode),
                          static_cast<uint8_t>(err.errorCode));
}

}  // namespace

void test_crc16_ccitt_golden_vector() {
  const uint8_t vec[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  TEST_ASSERT_EQUAL_HEX16(0x29B1u, crc16Ccitt(vec, sizeof(vec)));
  TEST_ASSERT_EQUAL_HEX16(0xFFFFu, crc16Ccitt(vec, 0));
}

void test_ram_footprint_within_4kb() {
  const size_t total = sizeof(UsbSignFrameDecoder) + sizeof(UsbSignHandler);
  TEST_ASSERT_TRUE(total <= 4096u);
}

void test_frame_decoder_ignores_noisy_serial_text_and_resyncs() {
  uint8_t helloFrame[kMaxFrameSize] = {};
  const size_t helloLen = encodeHelloReqFrame(helloFrame, sizeof(helloFrame));
  TEST_ASSERT_EQUAL_UINT32(10, static_cast<uint32_t>(helloLen));

  const char* noise1 = "XUNA 0.2.0 boot\r\nheap_free=240000\nXUN_partial_magic";
  const char* noise2 = "\npersona t_s=10 cur=50\r\n";

  // Prefix with truncated corrupt "XUS1" header immediately followed by valid frame.
  const uint8_t corruptPrefix[4] = {'X', 'U', 'S', '1'};

  UsbSignFrameDecoder dec;
  int readyCount = 0;
  int invalidCount = 0;

  for (const char* p = noise1; *p; ++p) {
    const auto st = dec.feed(static_cast<uint8_t>(*p));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbSignFrameDecoder::DecodeStatus::None),
                            static_cast<uint8_t>(st));
  }
  for (uint8_t b : corruptPrefix) {
    if (dec.feed(b) == UsbSignFrameDecoder::DecodeStatus::InvalidFrame) ++invalidCount;
  }
  for (size_t i = 0; i < helloLen; ++i) {
    const auto st = dec.feed(helloFrame[i]);
    if (st == UsbSignFrameDecoder::DecodeStatus::InvalidFrame) ++invalidCount;
    if (st == UsbSignFrameDecoder::DecodeStatus::FrameReady) {
      ++readyCount;
      TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbMsgType::HelloReq),
                              static_cast<uint8_t>(dec.msgType()));
      TEST_ASSERT_EQUAL_UINT16(0, dec.payloadLen());
    }
  }
  for (const char* p = noise2; *p; ++p) {
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbSignFrameDecoder::DecodeStatus::None),
                            static_cast<uint8_t>(dec.feed(static_cast<uint8_t>(*p))));
  }
  TEST_ASSERT_EQUAL_INT(1, invalidCount);
  TEST_ASSERT_EQUAL_INT(1, readyCount);
}

void test_hello_req_resp_ready_and_not_ready() {
  UsbSignHandler handler;
  FakeSigner signer;
  MockUsbHost host;
  const IdentityRecord id = makeIdentity();

  uint8_t reqFrame[kMaxFrameSize] = {};
  const size_t reqLen = encodeHelloReqFrame(reqFrame, sizeof(reqFrame));

  // Ready device
  UsbSignDeviceContext ctx{&id, 38u, &signer, &host};
  handler.feedBytes(reqFrame, reqLen, ctx, 100);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(host.sentFrames.size()));
  UsbMsgType type = UsbMsgType::HelloReq;
  std::vector<uint8_t> payload;
  TEST_ASSERT_TRUE(decodeSingleFrame(host.sentFrames[0], type, payload));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbMsgType::HelloResp), static_cast<uint8_t>(type));
  TEST_ASSERT_EQUAL_UINT32(kHelloRespPayloadSize, static_cast<uint32_t>(payload.size()));
  UsbHelloResp resp;
  TEST_ASSERT_TRUE(decodeHelloRespPayload(payload.data(), payload.size(), resp));
  TEST_ASSERT_TRUE(resp.ready);
  TEST_ASSERT_EQUAL_MEMORY(kPetId, resp.petId, 16);
  TEST_ASSERT_EQUAL_UINT32(38u, resp.generation);
  TEST_ASSERT_EQUAL_MEMORY(signer.key, resp.publicKey, 65);

  // Not-ready device (missing identity) -> zeroed petId/generation/pubkey
  host.sentFrames.clear();
  UsbSignDeviceContext notReadyCtx{nullptr, 38u, &signer, &host};
  handler.feedBytes(reqFrame, reqLen, notReadyCtx, 200);
  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(host.sentFrames.size()));
  TEST_ASSERT_TRUE(decodeSingleFrame(host.sentFrames[0], type, payload));
  TEST_ASSERT_TRUE(decodeHelloRespPayload(payload.data(), payload.size(), resp));
  TEST_ASSERT_FALSE(resp.ready);
  TEST_ASSERT_EQUAL_UINT32(0u, resp.generation);
  for (uint8_t b : resp.petId) TEST_ASSERT_EQUAL_UINT8(0, b);
  for (uint8_t b : resp.publicKey) TEST_ASSERT_EQUAL_UINT8(0, b);
}

void test_sign_request_fail_closed_validation_and_errors() {
  UsbSignHandler handler;
  FakeSigner signer;
  MockUsbHost host;
  const IdentityRecord id = makeIdentity();
  UsbSignDeviceContext ctx{&id, 38u, &signer, &host};

  // 1. Bad CRC -> ERROR(INVALID_FRAME)
  std::vector<uint8_t> badCrc = buildSignRequestFrame(makeGoldenSignRequest(10));
  badCrc.back() ^= 0xFFu;
  handler.feedBytes(badCrc.data(), badCrc.size(), ctx, 100);
  expectLastError(host, 0, UsbErrorCode::InvalidFrame);

  // 2. Oversized payloadLen (513 > 512) -> ERROR(INVALID_FRAME)
  uint8_t oversized[10] = {'X', 'U', 'S', '1', 0x01, 0x03, 0x01, 0x02, 0x00, 0x00};
  handler.feedBytes(oversized, sizeof(oversized), ctx, 200);
  expectLastError(host, 0, UsbErrorCode::InvalidFrame);
  handler.reset();

  // 3. Invalid expectedCode -> ERROR(INVALID_CODE=3)
  UsbSignRequest badCodeReq = makeGoldenSignRequest(11);
  badCodeReq.expectedCode[0] = (badCodeReq.expectedCode[0] == '0') ? '1' : '0';
  auto badCodeFrame = buildSignRequestFrame(badCodeReq);
  handler.feedBytes(badCodeFrame.data(), badCodeFrame.size(), ctx, 300);
  expectLastError(host, 11, UsbErrorCode::InvalidCode);

  // 4. Non-printable summaryAscii -> ERROR(INVALID_REQUEST=2)
  auto nonPrintFrame = buildSignRequestFrame(makeGoldenSignRequest(12, 2, 10000, "git status"));
  // Corrupt one byte of summaryAscii to '\n' (0x0A) and recompute CRC.
  nonPrintFrame[kHeaderSize + 80] = 0x0Au;
  const uint16_t crc = crc16Ccitt(nonPrintFrame.data(), nonPrintFrame.size() - 2);
  put16Le(nonPrintFrame.data() + nonPrintFrame.size() - 2, crc);
  handler.feedBytes(nonPrintFrame.data(), nonPrintFrame.size(), ctx, 400);
  expectLastError(host, 12, UsbErrorCode::InvalidRequest);

  // 5. Invalid riskTier (1) / ttlMs (4999, 60001) / requestId (0) / summaryLen (0) -> INVALID_REQUEST
  auto badTierFrame = buildSignRequestFrame(makeGoldenSignRequest(13, 2, 10000, "ok"));
  badTierFrame[kHeaderSize + 74] = 1u;
  put16Le(badTierFrame.data() + badTierFrame.size() - 2,
          crc16Ccitt(badTierFrame.data(), badTierFrame.size() - 2));
  handler.feedBytes(badTierFrame.data(), badTierFrame.size(), ctx, 500);
  expectLastError(host, 13, UsbErrorCode::InvalidRequest);

  auto badTtlFrame = buildSignRequestFrame(makeGoldenSignRequest(23, 2, 5000, "ok"));
  put32Le(badTtlFrame.data() + kHeaderSize + 75, 4999u);
  put16Le(badTtlFrame.data() + badTtlFrame.size() - 2,
          crc16Ccitt(badTtlFrame.data(), badTtlFrame.size() - 2));
  handler.feedBytes(badTtlFrame.data(), badTtlFrame.size(), ctx, 510);
  expectLastError(host, 23, UsbErrorCode::InvalidRequest);

  auto badReqIdFrame = buildSignRequestFrame(makeGoldenSignRequest(24, 2, 5000, "ok"));
  put32Le(badReqIdFrame.data() + kHeaderSize, 0u);
  put16Le(badReqIdFrame.data() + badReqIdFrame.size() - 2,
          crc16Ccitt(badReqIdFrame.data(), badReqIdFrame.size() - 2));
  handler.feedBytes(badReqIdFrame.data(), badReqIdFrame.size(), ctx, 520);
  expectLastError(host, 0, UsbErrorCode::InvalidRequest);

  // Bad HELLO_REQ payload length (!= 0) -> ERROR(INVALID_FRAME=1)
  const uint8_t badHelloPayload = 0x01;
  uint8_t badHelloFrame[kMaxFrameSize] = {};
  const size_t badHelloLen =
      encodeFrame(UsbMsgType::HelloReq, &badHelloPayload, 1, badHelloFrame, sizeof(badHelloFrame));
  handler.feedBytes(badHelloFrame, badHelloLen, ctx, 530);
  expectLastError(host, 0, UsbErrorCode::InvalidFrame);

  // 6. Not ready (signer not ready) -> ERROR(NOT_READY=5)
  signer.isReady = false;
  auto validFrame = buildSignRequestFrame(makeGoldenSignRequest(14));
  handler.feedBytes(validFrame.data(), validFrame.size(), ctx, 600);
  expectLastError(host, 14, UsbErrorCode::NotReady);
  signer.isReady = true;

  // 7. Display unavailable (S9 fail-closed) -> ERROR(NOT_READY=5) and not AwaitingConfirm
  host.allowDisplay = false;
  handler.feedBytes(validFrame.data(), validFrame.size(), ctx, 700);
  expectLastError(host, 14, UsbErrorCode::NotReady);
  TEST_ASSERT_FALSE(handler.awaitingConfirm());
  host.allowDisplay = true;

  // 8. Busy while AwaitingConfirm -> ERROR(BUSY=4)
  handler.feedBytes(validFrame.data(), validFrame.size(), ctx, 800);
  TEST_ASSERT_TRUE(handler.awaitingConfirm());
  auto secondFrame = buildSignRequestFrame(makeGoldenSignRequest(15));
  handler.feedBytes(secondFrame.data(), secondFrame.size(), ctx, 900);
  expectLastError(host, 15, UsbErrorCode::Busy);
  TEST_ASSERT_EQUAL_UINT32(14, handler.pendingRequest().requestId);
  TEST_ASSERT_EQUAL_INT(0, signer.calls);
}

void test_s9_prompt_before_gpio0_approve_and_p256_digest() {
  UsbSignHandler handler;
  FakeSigner signer;
  MockUsbHost host;
  const IdentityRecord id = makeIdentity();
  UsbSignDeviceContext ctx{&id, 38u, &signer, &host};

  // Pressing GPIO0 before any request must do nothing.
  UsbSignButtons pressHappy;
  pressHappy.happy = true;
  auto idleStep = handler.updateButtons(pressHappy, ctx, 100);
  TEST_ASSERT_FALSE(idleStep.consumed);
  TEST_ASSERT_FALSE(idleStep.decided);
  TEST_ASSERT_EQUAL_INT(0, signer.calls);

  const UsbSignRequest req = makeGoldenSignRequest(77, 3, 20000, "git push origin main");
  TEST_ASSERT_EQUAL_STRING("334494", req.expectedCode);
  const auto frame = buildSignRequestFrame(req);
  handler.feedBytes(frame.data(), frame.size(), ctx, 1000);

  // S9: LCD prompt rendered with 6-digit code "334 494", R3, and summary BEFORE button press.
  TEST_ASSERT_TRUE(handler.awaitingConfirm());
  TEST_ASSERT_EQUAL_INT(1, host.promptCalls);
  TEST_ASSERT_EQUAL_UINT8(3, host.lastRiskTier);
  TEST_ASSERT_EQUAL_STRING("334494", host.lastCode);
  TEST_ASSERT_EQUAL_STRING("git push origin main", host.lastSummary);
  TEST_ASSERT_NOT_NULL(std::strstr(host.lastPrompt, "R3"));
  TEST_ASSERT_NOT_NULL(std::strstr(host.lastPrompt, "334 494"));
  TEST_ASSERT_NOT_NULL(std::strstr(host.lastPrompt, "git push origin main"));
  TEST_ASSERT_EQUAL_INT(0, signer.calls);

  // Consumed button press (e.g. woke screen) must NOT sign.
  UsbSignButtons consumedHappy;
  consumedHappy.happy = true;
  consumedHappy.alreadyConsumed = true;
  auto ignored = handler.updateButtons(consumedHappy, ctx, 1050);
  TEST_ASSERT_FALSE(ignored.decided);
  TEST_ASSERT_EQUAL_INT(0, signer.calls);
  TEST_ASSERT_TRUE(handler.awaitingConfirm());

  // Real GPIO0 press -> signs ProofPurpose::Approve (4) and emits SIGN_DECISION(APPROVED).
  host.sentFrames.clear();
  auto approved = handler.updateButtons(pressHappy, ctx, 1200);
  TEST_ASSERT_TRUE(approved.consumed);
  TEST_ASSERT_TRUE(approved.decided);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbDecisionStatus::Approved),
                          static_cast<uint8_t>(approved.status));
  TEST_ASSERT_FALSE(handler.awaitingConfirm());
  TEST_ASSERT_EQUAL_INT(1, signer.calls);

  char digestHex[65] = {};
  hexStr(signer.lastDigest, 32, digestHex);
  TEST_ASSERT_EQUAL_STRING(
      "367e8f3fb08f754f0895e36ec00dcbc42fd2b23c02306b6ad9cadaeffb0061e4", digestHex);

  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(host.sentFrames.size()));
  TEST_ASSERT_EQUAL_UINT32(kHeaderSize + kSignDecisionPayloadSize + kCrcSize,
                           static_cast<uint32_t>(host.sentFrames[0].size()));
  UsbMsgType type = UsbMsgType::HelloReq;
  std::vector<uint8_t> payload;
  TEST_ASSERT_TRUE(decodeSingleFrame(host.sentFrames[0], type, payload));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbMsgType::SignDecision),
                          static_cast<uint8_t>(type));
  UsbSignDecision dec;
  TEST_ASSERT_TRUE(decodeSignDecisionPayload(payload.data(), payload.size(), dec));
  TEST_ASSERT_EQUAL_UINT32(77u, dec.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbDecisionStatus::Approved),
                          static_cast<uint8_t>(dec.status));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ProofPurpose::Approve), dec.purpose);
  TEST_ASSERT_EQUAL_MEMORY(req.nonce, dec.nonce, 32);
  TEST_ASSERT_EQUAL_MEMORY(kPetId, dec.petId, 16);
  TEST_ASSERT_EQUAL_UINT32(38u, dec.generation);
  TEST_ASSERT_EQUAL_MEMORY(signer.key, dec.publicKey, 65);
  TEST_ASSERT_TRUE(signer.verifyTestSig(signer.lastDigest, dec.signature));
}

void test_gpio14_deny_triggers_estop_and_signs_stop_purpose() {
  UsbSignHandler handler;
  FakeSigner signer;
  MockUsbHost host;
  const IdentityRecord id = makeIdentity();
  UsbSignDeviceContext ctx{&id, 38u, &signer, &host};

  const UsbSignRequest req = makeGoldenSignRequest(88, 2, 15000, "write config.json");
  const auto frame = buildSignRequestFrame(req);
  handler.feedBytes(frame.data(), frame.size(), ctx, 2000);
  TEST_ASSERT_TRUE(handler.awaitingConfirm());

  host.sentFrames.clear();
  UsbSignButtons pressIdle;
  pressIdle.idle = true;
  auto res = handler.updateButtons(pressIdle, ctx, 2300);
  TEST_ASSERT_TRUE(res.consumed);
  TEST_ASSERT_TRUE(res.decided);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbDecisionStatus::DeniedEstop),
                          static_cast<uint8_t>(res.status));
  TEST_ASSERT_FALSE(handler.awaitingConfirm());
  TEST_ASSERT_EQUAL_INT(1, host.estopCalls);
  TEST_ASSERT_EQUAL_INT(1, signer.calls);

  char digestHex[65] = {};
  hexStr(signer.lastDigest, 32, digestHex);
  TEST_ASSERT_EQUAL_STRING(
      "d830a3e9a593634051a0a3420dfdebf1a048058a392b49849c3d1ea39a59a021", digestHex);

  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(host.sentFrames.size()));
  UsbMsgType type = UsbMsgType::HelloReq;
  std::vector<uint8_t> payload;
  TEST_ASSERT_TRUE(decodeSingleFrame(host.sentFrames[0], type, payload));
  UsbSignDecision dec;
  TEST_ASSERT_TRUE(decodeSignDecisionPayload(payload.data(), payload.size(), dec));
  TEST_ASSERT_EQUAL_UINT32(88u, dec.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbDecisionStatus::DeniedEstop),
                          static_cast<uint8_t>(dec.status));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(ProofPurpose::Stop), dec.purpose);
  TEST_ASSERT_EQUAL_MEMORY(signer.key, dec.publicKey, 65);
  TEST_ASSERT_TRUE(signer.verifyTestSig(signer.lastDigest, dec.signature));
}

void test_timeout_clears_state_and_emits_zero_signature() {
  UsbSignHandler handler;
  FakeSigner signer;
  MockUsbHost host;
  const IdentityRecord id = makeIdentity();
  UsbSignDeviceContext ctx{&id, 38u, &signer, &host};

  const UsbSignRequest req = makeGoldenSignRequest(99, 2, 5000, "edit src/app.ts");
  const auto frame = buildSignRequestFrame(req);
  handler.feedBytes(frame.data(), frame.size(), ctx, 1000);
  TEST_ASSERT_TRUE(handler.awaitingConfirm());

  // Not expired yet at +4999 ms
  UsbSignButtons noBtn;
  auto before = handler.updateButtons(noBtn, ctx, 5999);
  TEST_ASSERT_FALSE(before.decided);
  TEST_ASSERT_TRUE(handler.awaitingConfirm());

  // Expired at +5000 ms (even if happy is pressed simultaneously, timeout wins!)
  UsbSignButtons pressHappy;
  pressHappy.happy = true;
  auto expired = handler.updateButtons(pressHappy, ctx, 6000);
  TEST_ASSERT_TRUE(expired.decided);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbDecisionStatus::Timeout),
                          static_cast<uint8_t>(expired.status));
  TEST_ASSERT_FALSE(handler.awaitingConfirm());
  TEST_ASSERT_EQUAL_INT(0, signer.calls);

  TEST_ASSERT_EQUAL_UINT32(1, static_cast<uint32_t>(host.sentFrames.size()));
  UsbMsgType type = UsbMsgType::HelloReq;
  std::vector<uint8_t> payload;
  TEST_ASSERT_TRUE(decodeSingleFrame(host.sentFrames[0], type, payload));
  UsbSignDecision dec;
  TEST_ASSERT_TRUE(decodeSignDecisionPayload(payload.data(), payload.size(), dec));
  TEST_ASSERT_EQUAL_UINT32(99u, dec.requestId);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(UsbDecisionStatus::Timeout),
                          static_cast<uint8_t>(dec.status));
  TEST_ASSERT_EQUAL_UINT8(0, dec.purpose);
  for (uint8_t b : dec.publicKey) TEST_ASSERT_EQUAL_UINT8(0, b);
  for (uint8_t b : dec.signature) TEST_ASSERT_EQUAL_UINT8(0, b);
}

void test_crypto_failure_emits_error_and_no_decision() {
  UsbSignHandler handler;
  FakeSigner signer;
  signer.signOk = false;
  MockUsbHost host;
  const IdentityRecord id = makeIdentity();
  UsbSignDeviceContext ctx{&id, 38u, &signer, &host};

  const auto frame = buildSignRequestFrame(makeGoldenSignRequest(101));
  handler.feedBytes(frame.data(), frame.size(), ctx, 100);
  UsbSignButtons pressHappy;
  pressHappy.happy = true;
  auto res = handler.updateButtons(pressHappy, ctx, 200);
  TEST_ASSERT_TRUE(res.consumed);
  TEST_ASSERT_FALSE(res.decided);
  TEST_ASSERT_FALSE(handler.awaitingConfirm());
  expectLastError(host, 101, UsbErrorCode::CryptoFailed);
}

void setUp() {}
void tearDown() {}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_crc16_ccitt_golden_vector);
  RUN_TEST(test_ram_footprint_within_4kb);
  RUN_TEST(test_frame_decoder_ignores_noisy_serial_text_and_resyncs);
  RUN_TEST(test_hello_req_resp_ready_and_not_ready);
  RUN_TEST(test_sign_request_fail_closed_validation_and_errors);
  RUN_TEST(test_s9_prompt_before_gpio0_approve_and_p256_digest);
  RUN_TEST(test_gpio14_deny_triggers_estop_and_signs_stop_purpose);
  RUN_TEST(test_timeout_clears_state_and_emits_zero_signature);
  RUN_TEST(test_crypto_failure_emits_error_and_no_decision);
  return UNITY_END();
}
