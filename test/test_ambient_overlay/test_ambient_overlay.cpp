#include <unity.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "../../include/display/AmbientOverlay.h"
#include "../../include/usb/AmbientCueAdapter.h"
#include "../../include/usb/AmbientCueProtocol.h"
#include "../../include/usb/UsbSignHandler.h"
#include "../../include/usb/UsbSignProtocol.h"
#include "../../include/usb/VoiceApprovalCodeProtocol.h"

using namespace xuna;
using namespace xuna::display;
using namespace xuna::usb;

namespace {

static_assert(sizeof(AmbientOverlay) <= 64u, "AmbientOverlay RAM footprint too large");
static_assert(sizeof(AmbientCueAdapter) <= 64u, "AmbientCueAdapter RAM footprint too large");
static_assert(sizeof(UsbSignFrameDecoder) + sizeof(UsbSignHandler) <= 4096u,
              "XUNA_USB_SIGN_V1 RAM footprint exceeds 4096 bytes");
static_assert(kAmbientCueFrameSize == 18u, "AmbientCue wire frame must be 18 bytes");
static_assert(kVoiceApprovalFrameSize == 20u, "VoiceApproval wire frame must be 20 bytes");
static_assert(kVoiceApprovalAckFrameSize == 12u, "VoiceApproval ACK frame must be 12 bytes");

const uint8_t kPetId[16] = {0xd9, 0x45, 0xc7, 0x70, 0x26, 0xfd, 0x4f, 0x4a,
                            0x8a, 0x89, 0x9b, 0xbf, 0xf4, 0xae, 0xed, 0x86};

const uint8_t kAlpha[] = {255, 255, 255, 255};
const UiGlyph kGlyphs[] = {
    {' ', 0, 0, 0, 0, 0, 3},
    {'!', 0, 1, 2, 0, -2, 2},
    {'C', 0, 2, 2, 0, -2, 3},
    {'E', 0, 2, 2, 0, -2, 3},
    {'R', 0, 2, 2, 0, -2, 3},
};
const UiFont kMiniFont = {kGlyphs, 5, kAlpha, 2, 3};

uint16_t gPixels[320 * 170];

void fillCanvas(uint16_t color) {
  for (size_t i = 0; i < sizeof(gPixels) / sizeof(gPixels[0]); ++i) {
    gPixels[i] = color;
  }
}

std::vector<uint8_t> buildCueFrame(AmbientCueType cue, AmbientBadgeCode badge, uint8_t flags,
                                   uint8_t reserved, uint32_t ttlMs) {
  std::vector<uint8_t> out(kAmbientCueFrameSize, 0);
  out[0] = kMagic0;
  out[1] = kMagic1;
  out[2] = kMagic2;
  out[3] = kMagic3;
  out[4] = kProtocolVersion;
  out[5] = kAmbientCueMsgType;
  put16Le(out.data() + 6, static_cast<uint16_t>(kAmbientCuePayloadSize));
  out[kHeaderSize + 0] = static_cast<uint8_t>(cue);
  out[kHeaderSize + 1] = static_cast<uint8_t>(badge);
  out[kHeaderSize + 2] = flags;
  out[kHeaderSize + 3] = reserved;
  put32Le(out.data() + kHeaderSize + 4, ttlMs);
  const uint16_t crc = crc16Ccitt(out.data(), kHeaderSize + kAmbientCuePayloadSize);
  put16Le(out.data() + kHeaderSize + kAmbientCuePayloadSize, crc);
  return out;
}

std::vector<uint8_t> buildVoiceApprovalFrame(uint8_t action, const char digits[4],
                                             uint8_t reserved, uint32_t ttlMs) {
  std::vector<uint8_t> out(kVoiceApprovalFrameSize, 0);
  out[0] = kMagic0;
  out[1] = kMagic1;
  out[2] = kMagic2;
  out[3] = kMagic3;
  out[4] = kProtocolVersion;
  out[5] = kVoiceApprovalMsgType;
  put16Le(out.data() + 6, static_cast<uint16_t>(kVoiceApprovalPayloadSize));
  out[kHeaderSize + 0] = action;
  std::memcpy(out.data() + kHeaderSize + 1, digits, 4);
  out[kHeaderSize + 5] = reserved;
  put32Le(out.data() + kHeaderSize + 6, ttlMs);
  const uint16_t crc = crc16Ccitt(out.data(), kHeaderSize + kVoiceApprovalPayloadSize);
  put16Le(out.data() + kHeaderSize + kVoiceApprovalPayloadSize, crc);
  return out;
}

int countColorInRect(int rx, int ry, int rw, int rh, uint16_t color) {
  int hits = 0;
  for (int y = ry; y < ry + rh; ++y) {
    for (int x = rx; x < rx + rw; ++x) {
      if (gPixels[y * 320 + x] == color) ++hits;
    }
  }
  return hits;
}

class FakeSigner : public IDeviceSigner {
 public:
  uint8_t key[65] = {};
  FakeSigner() {
    key[0] = 0x04;
    for (unsigned i = 1; i < 65; ++i) key[i] = static_cast<uint8_t>(i);
  }
  bool ready() const override { return true; }
  const uint8_t* publicKey() const override { return key; }
  bool sign(const uint8_t digest[32], uint8_t signature[64]) override {
    for (size_t i = 0; i < 64; ++i) signature[i] = digest[i % 32];
    return true;
  }
};

class MockUsbHost : public IUsbSignHost {
 public:
  std::vector<std::vector<uint8_t>> sentFrames;
  int promptCalls = 0;

  void sendFrame(const uint8_t* frame, size_t len) override {
    sentFrames.emplace_back(frame, frame + len);
  }
  bool showCosignPrompt(uint8_t, const char*, const char*, const char*, uint32_t) override {
    ++promptCalls;
    return true;
  }
  void showCosignOutcome(UsbDecisionStatus, uint32_t) override {}
  void onEmergencyStop(uint32_t) override {}
};

}  // namespace

void test_ram_footprint_and_constants() {
  TEST_ASSERT_TRUE(sizeof(AmbientOverlay) <= 64u);
  TEST_ASSERT_TRUE(sizeof(AmbientCueAdapter) <= 64u);
  TEST_ASSERT_EQUAL_UINT8(0x06u, kAmbientCueMsgType);
  TEST_ASSERT_EQUAL_UINT32(8u, static_cast<uint32_t>(kAmbientCuePayloadSize));
  TEST_ASSERT_EQUAL_UINT32(18u, static_cast<uint32_t>(kAmbientCueFrameSize));
}

void test_valid_rec_alert_badge_and_rendering() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  Canvas canvas{gPixels, 320, 170};

  // 1. REC cue with blink
  const auto recFrame =
      buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback, kAmbientFlagBlink, 0, 30000);
  adapter.feedBytes(recFrame.data(), recFrame.size(), overlay, 1000u);
  TEST_ASSERT_TRUE(overlay.active());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Rec),
                          static_cast<uint8_t>(overlay.cueType()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientBadgeCode::MicLoopback),
                          static_cast<uint8_t>(overlay.badgeCode()));
  TEST_ASSERT_TRUE(overlay.blink());
  TEST_ASSERT_EQUAL_UINT32(30000u, overlay.ttlMs());
  TEST_ASSERT_EQUAL_UINT32(1000u, overlay.lastUpdateMs());

  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 1000u, false));
  // Outside corner pill stays untouched; dot at (257, 10) is bright red; border at (252, 4) is red.
  TEST_ASSERT_EQUAL_HEX16(0x0000u, gPixels[0]);
  TEST_ASSERT_EQUAL_HEX16(ambient::kRecRed, gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);
  TEST_ASSERT_EQUAL_HEX16(ambient::kRecRed,
                          gPixels[(ambient::kDefaultY + 6) * 320 + (ambient::kDefaultX + 5)]);

  // Blink off-phase at +500 ms draws dim dot
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 1500u, false));
  TEST_ASSERT_EQUAL_HEX16(ambient::kRecRedDim,
                          gPixels[(ambient::kDefaultY + 6) * 320 + (ambient::kDefaultX + 5)]);

  // Also test rendering with an explicit UiFont
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.drawOverlay(canvas, 1000u, false, &kMiniFont));
  TEST_ASSERT_EQUAL_HEX16(ambient::kRecRed, gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);

  // 2. Alert (!) cue
  const auto alertFrame =
      buildCueFrame(AmbientCueType::Alert, AmbientBadgeCode::ApprovalR3, 0, 0, 15000);
  adapter.feedBytes(alertFrame.data(), alertFrame.size(), overlay, 2000u);
  TEST_ASSERT_TRUE(overlay.active());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Alert),
                          static_cast<uint8_t>(overlay.cueType()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientBadgeCode::ApprovalR3),
                          static_cast<uint8_t>(overlay.badgeCode()));
  TEST_ASSERT_FALSE(overlay.blink());
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 2000u, false));
  TEST_ASSERT_EQUAL_HEX16(ambient::kAlertAmber,
                          gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);

  // 3. Badge cue
  const auto badgeFrame =
      buildCueFrame(AmbientCueType::Badge, AmbientBadgeCode::FileTransfer, 0, 0, 1000);
  adapter.feedBytes(badgeFrame.data(), badgeFrame.size(), overlay, 3000u);
  TEST_ASSERT_TRUE(overlay.active());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Badge),
                          static_cast<uint8_t>(overlay.cueType()));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientBadgeCode::FileTransfer),
                          static_cast<uint8_t>(overlay.badgeCode()));
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 3000u, false));
  TEST_ASSERT_EQUAL_HEX16(ambient::kBadgeTeal,
                          gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);
}

void test_off_cue_clears_immediately() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  const auto recFrame =
      buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback, kAmbientFlagBlink, 0, 30000);
  adapter.feedBytes(recFrame.data(), recFrame.size(), overlay, 100u);
  TEST_ASSERT_TRUE(overlay.active());

  const auto offFrame =
      buildCueFrame(AmbientCueType::Off, AmbientBadgeCode::None, 0, 0, 0);
  adapter.feedBytes(offFrame.data(), offFrame.size(), overlay, 200u);
  TEST_ASSERT_FALSE(overlay.active());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Off),
                          static_cast<uint8_t>(overlay.cueType()));
  TEST_ASSERT_FALSE(overlay.shouldRender(false));
}

void test_heartbeat_renewal_and_30s_timeout_with_millis_wrap() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;

  const uint32_t t0 = 0xFFFFE000u;  // 8192 ms before 32-bit wrap
  const auto recFrame =
      buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback, kAmbientFlagBlink, 0, 30000);
  adapter.feedBytes(recFrame.data(), recFrame.size(), overlay, t0);
  TEST_ASSERT_TRUE(overlay.active());

  // 20 s later (past uint32_t wrap): still active, renew via heartbeatOnly
  const uint32_t t1 = t0 + 20000u;
  overlay.tick(t1, true);
  TEST_ASSERT_TRUE(overlay.active());

  const auto hbFrame = buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback,
                                     kAmbientFlagHeartbeatOnly, 0, 30000);
  adapter.feedBytes(hbFrame.data(), hbFrame.size(), overlay, t1);
  TEST_ASSERT_TRUE(overlay.active());
  TEST_ASSERT_TRUE(overlay.blink());  // preserved across heartbeatOnly
  TEST_ASSERT_EQUAL_UINT32(t1, overlay.lastUpdateMs());

  // At +29999 ms after heartbeat: still active
  overlay.tick(t1 + 29999u, true);
  TEST_ASSERT_TRUE(overlay.active());

  // At +30000 ms after heartbeat: auto-clears cleanly
  overlay.tick(t1 + 30000u, true);
  TEST_ASSERT_FALSE(overlay.active());
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Off),
                          static_cast<uint8_t>(overlay.cueType()));

  // Wrap boundary right across 0xFFFFFFFF -> 0x00000000 without renewal
  const uint32_t tWrapStart = 0xFFFFFF00u;
  adapter.feedBytes(recFrame.data(), recFrame.size(), overlay, tWrapStart);
  overlay.tick(tWrapStart + 29999u, true);
  TEST_ASSERT_TRUE(overlay.active());
  overlay.tick(tWrapStart + 30000u, true);
  TEST_ASSERT_FALSE(overlay.active());
}

void test_usb_disconnect_clears_immediately() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  Canvas canvas{gPixels, 320, 170};

  const auto frame =
      buildCueFrame(AmbientCueType::Alert, AmbientBadgeCode::TaskBusy, 0, 0, 30000);
  adapter.feedBytes(frame.data(), frame.size(), overlay, 1000u);
  TEST_ASSERT_TRUE(overlay.active());

  overlay.tick(1050u, false);  // usbConnected == false
  TEST_ASSERT_FALSE(overlay.active());
  TEST_ASSERT_FALSE(overlay.shouldRender(false));
  fillCanvas(0x5555u);
  TEST_ASSERT_FALSE(overlay.renderToCanvas(canvas, 1050u, false));
  TEST_ASSERT_EQUAL_HEX16(0x5555u, gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);
}

void test_cosign_visual_priority_suppresses_overlay() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  Canvas canvas{gPixels, 320, 170};

  const auto frame =
      buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback, kAmbientFlagBlink, 0, 30000);
  adapter.feedBytes(frame.data(), frame.size(), overlay, 1000u);
  TEST_ASSERT_TRUE(overlay.shouldRender(false));
  TEST_ASSERT_FALSE(overlay.shouldRender(true));

  fillCanvas(0x1234u);
  TEST_ASSERT_FALSE(overlay.renderToCanvas(canvas, 1000u, true));
  for (size_t i = 0; i < sizeof(gPixels) / sizeof(gPixels[0]); ++i) {
    TEST_ASSERT_EQUAL_HEX16(0x1234u, gPixels[i]);
  }
}

void test_fail_closed_invalid_frames_leave_overlay_unchanged() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;

  const auto seed =
      buildCueFrame(AmbientCueType::Badge, AmbientBadgeCode::TaskBusy, 0, 0, 10000);
  adapter.feedBytes(seed.data(), seed.size(), overlay, 5000u);
  TEST_ASSERT_TRUE(overlay.active());
  TEST_ASSERT_EQUAL_UINT32(1u, adapter.acceptedCount());

  auto assertRejected = [&](const std::vector<uint8_t>& badFrame) {
    adapter.feedBytes(badFrame.data(), badFrame.size(), overlay, 6000u);
    TEST_ASSERT_TRUE(overlay.active());
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Badge),
                            static_cast<uint8_t>(overlay.cueType()));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientBadgeCode::TaskBusy),
                            static_cast<uint8_t>(overlay.badgeCode()));
    TEST_ASSERT_EQUAL_UINT32(10000u, overlay.ttlMs());
    TEST_ASSERT_EQUAL_UINT32(5000u, overlay.lastUpdateMs());
  };

  // 1. Bad CRC-16
  auto badCrc = buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::None, 0, 0, 5000);
  badCrc.back() ^= 0x01u;
  assertRejected(badCrc);

  // 2. Bad cueType (> 0x03)
  assertRejected(buildCueFrame(static_cast<AmbientCueType>(0x04), AmbientBadgeCode::None, 0, 0, 5000));

  // 3. Bad badgeCode (> 0x06)
  assertRejected(buildCueFrame(AmbientCueType::Badge, static_cast<AmbientBadgeCode>(0x07), 0, 0, 5000));

  // 4. Non-zero reserved flags (bits 2..7)
  assertRejected(buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::None, 0x04, 0, 5000));
  assertRejected(buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::None, 0x80, 0, 5000));

  // 5. Non-zero reserved byte
  assertRejected(buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::None, 0, 0x01, 5000));

  // 6. ttlMs == 0 when cueType != Off, ttlMs == 999, ttlMs > 30000
  assertRejected(buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::None, 0, 0, 0));
  assertRejected(buildCueFrame(AmbientCueType::Alert, AmbientBadgeCode::None, 0, 0, 999));
  assertRejected(buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::None, 0, 0, 30001));
  assertRejected(buildCueFrame(AmbientCueType::Off, AmbientBadgeCode::None, 0, 0, 30001));

  // 7. Bad payloadLen (!= 8) for 0x06
  std::vector<uint8_t> badLen = {'X', 'U', 'S', '1', 0x01, 0x06, 0x07, 0x00, 0, 0};
  assertRejected(badLen);
  adapter.reset();

  // 8. Encode / decode direct guard checks
  AmbientCuePayload p;
  p.cueType = AmbientCueType::Rec;
  p.ttlMs = 0;
  uint8_t buf[kAmbientCueFrameSize] = {};
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(encodeAmbientCueFrame(p, buf, sizeof(buf))));
  TEST_ASSERT_TRUE(adapter.rejectedCount() >= 10u);
}

void test_demux_with_usb_sign_handler_and_xus1_in_payload() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  UsbSignHandler signHandler;
  FakeSigner signer;
  MockUsbHost host;
  IdentityRecord id;
  id.hatchBootCounter = 1;
  id.origin = IdentityOrigin::MigratedFromV1;
  std::memcpy(id.petId, kPetId, sizeof(kPetId));
  UsbSignDeviceContext ctx{&id, 7u, &signer, &host};

  // 1. Noise + HELLO_REQ -> forwarded cleanly to UsbSignHandler
  const char* noise = "XUNA boot\r\n";
  adapter.feedBytes(reinterpret_cast<const uint8_t*>(noise), std::strlen(noise), overlay, 100u,
                    &signHandler, &ctx);
  uint8_t helloFrame[kMaxFrameSize] = {};
  const size_t helloLen = encodeHelloReqFrame(helloFrame, sizeof(helloFrame));
  adapter.feedBytes(helloFrame, helloLen, overlay, 110u, &signHandler, &ctx);
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(host.sentFrames.size()));
  TEST_ASSERT_FALSE(overlay.active());

  // 2. AmbientCue REC -> applied to overlay, ZERO error frames emitted by UsbSignHandler
  const auto recFrame =
      buildCueFrame(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback, kAmbientFlagBlink, 0, 30000);
  adapter.feedBytes(recFrame.data(), recFrame.size(), overlay, 200u, &signHandler, &ctx);
  TEST_ASSERT_TRUE(overlay.active());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(host.sentFrames.size()));

  // 3. SignRequest whose nonce intentionally contains "XUS1\x01\x06\x08\x00"
  UsbSignRequest req;
  req.requestId = 91u;
  for (unsigned i = 0; i < 32; ++i) {
    req.nonce[i] = static_cast<uint8_t>(i);
    req.argsSha256[i] = static_cast<uint8_t>(0x50u + i);
  }
  req.nonce[4] = 'X';
  req.nonce[5] = 'U';
  req.nonce[6] = 'S';
  req.nonce[7] = '1';
  req.nonce[8] = 0x01;
  req.nonce[9] = 0x06;
  req.nonce[10] = 0x08;
  req.nonce[11] = 0x00;
  DeviceProof::cosignShortCode(req.nonce, req.argsSha256, req.expectedCode);
  req.riskTier = 3;
  req.ttlMs = 15000;
  const char* summary = "rm -rf /tmp/x";
  req.summaryLen = static_cast<uint8_t>(std::strlen(summary));
  std::memcpy(req.summaryAscii, summary, req.summaryLen);

  uint8_t reqPayload[kMaxPayloadSize] = {};
  const size_t pLen = encodeSignRequestPayload(req, reqPayload, sizeof(reqPayload));
  uint8_t reqFrame[kMaxFrameSize] = {};
  const size_t fLen = encodeFrame(UsbMsgType::SignRequest, reqPayload, static_cast<uint16_t>(pLen),
                                  reqFrame, sizeof(reqFrame));
  adapter.feedBytes(reqFrame, fLen, overlay, 300u, &signHandler, &ctx);

  TEST_ASSERT_TRUE(signHandler.awaitingConfirm());
  TEST_ASSERT_EQUAL_INT(1, host.promptCalls);
  TEST_ASSERT_FALSE(overlay.shouldRender(signHandler.awaitingConfirm()));

  // 4. Corrupt 0x06 prefix immediately followed by valid Alert 0x06 frame -> resyncs
  const uint8_t badPrefix[4] = {'X', 'U', 'S', '1'};
  adapter.feedBytes(badPrefix, sizeof(badPrefix), overlay, 400u, &signHandler, &ctx);
  const auto alertFrame =
      buildCueFrame(AmbientCueType::Alert, AmbientBadgeCode::ApprovalR3, 0, 0, 5000);
  adapter.feedBytes(alertFrame.data(), alertFrame.size(), overlay, 410u, &signHandler, &ctx);
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(AmbientCueType::Alert),
                          static_cast<uint8_t>(overlay.cueType()));
}

void test_voice_listening_and_speaking_badges_and_glyphs() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  Canvas canvas{gPixels, 320, 170};

  // Preserve '3' = 0x62E6 and verify '0'..'9' and 'P' are all non-zero and distinct.
  TEST_ASSERT_EQUAL_HEX16(0x62E6u, ambient::miniGlyphBits('3'));
  TEST_ASSERT_NOT_EQUAL(0u, ambient::miniGlyphBits('P'));
  uint16_t seen[11] = {};
  const char chars[11] = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'P'};
  for (int i = 0; i < 11; ++i) {
    seen[i] = ambient::miniGlyphBits(chars[i]);
    TEST_ASSERT_NOT_EQUAL(0u, seen[i]);
    for (int j = 0; j < i; ++j) {
      TEST_ASSERT_NOT_EQUAL(seen[j], seen[i]);
    }
  }

  TEST_ASSERT_EQUAL_STRING("LST", ambient::badgeLabel(AmbientCueType::Badge,
                                                      AmbientBadgeCode::VoiceListening));
  TEST_ASSERT_EQUAL_STRING("!LST", ambient::badgeLabel(AmbientCueType::Alert,
                                                       AmbientBadgeCode::VoiceListening));
  TEST_ASSERT_EQUAL_STRING("SPK", ambient::badgeLabel(AmbientCueType::Badge,
                                                      AmbientBadgeCode::VoiceSpeaking));
  TEST_ASSERT_EQUAL_STRING("!SPK", ambient::badgeLabel(AmbientCueType::Alert,
                                                       AmbientBadgeCode::VoiceSpeaking));

  // VoiceListening 0x05 badge renders "LST"
  const auto lstFrame = buildCueFrame(AmbientCueType::Badge, AmbientBadgeCode::VoiceListening,
                                      0, 0, 12000);
  adapter.feedBytes(lstFrame.data(), lstFrame.size(), overlay, 100u);
  TEST_ASSERT_TRUE(overlay.active());
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 100u, false));
  TEST_ASSERT_EQUAL_HEX16(ambient::kBadgeTeal,
                          gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);
  for (int i = 0; i < 3; ++i) {
    TEST_ASSERT_TRUE(countColorInRect(ambient::kDefaultX + 15 + i * 8, ambient::kDefaultY + 4,
                                      6, 10, ambient::kTextLight) > 0);
  }

  // VoiceSpeaking 0x06 badge renders "SPK" (including 'P')
  const auto spkFrame = buildCueFrame(AmbientCueType::Badge, AmbientBadgeCode::VoiceSpeaking,
                                      0, 0, 12000);
  adapter.feedBytes(spkFrame.data(), spkFrame.size(), overlay, 200u);
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 200u, false));
  for (int i = 0; i < 3; ++i) {
    TEST_ASSERT_TRUE(countColorInRect(ambient::kDefaultX + 15 + i * 8, ambient::kDefaultY + 4,
                                      6, 10, ambient::kTextLight) > 0);
  }
}

void test_voice_approval_code_show_clear_ack_and_rendering() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  MockUsbHost host;
  UsbSignDeviceContext ctx{nullptr, 0u, nullptr, &host};
  Canvas canvas{gPixels, 320, 170};

  // Seed an active SPK cue first to verify voice code overlays cleanly and 0x06 Off preserves code.
  const auto spkFrame = buildCueFrame(AmbientCueType::Badge, AmbientBadgeCode::VoiceSpeaking,
                                      0, 0, 15000);
  adapter.feedBytes(spkFrame.data(), spkFrame.size(), overlay, 1000u, nullptr, &ctx);
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(host.sentFrames.size()));

  const char digits[4] = {'4', '8', '2', '9'};
  const auto showFrame = buildVoiceApprovalFrame(
      static_cast<uint8_t>(VoiceApprovalAction::ShowCode), digits, 0u, 30000u);
  adapter.feedBytes(showFrame.data(), showFrame.size(), overlay, 1500u, nullptr, &ctx);

  TEST_ASSERT_TRUE(overlay.voiceCodeActive());
  TEST_ASSERT_EQUAL_STRING("4829", overlay.voiceCode());
  TEST_ASSERT_EQUAL_UINT32(1500u, overlay.voiceCodeSinceMs());
  TEST_ASSERT_EQUAL_UINT32(30000u, overlay.voiceCodeTtlMs());
  TEST_ASSERT_TRUE(overlay.shouldRender(false));
  TEST_ASSERT_TRUE(overlay.shouldRenderVoiceCode(false));

  // Verify exact 12-byte 0x87 Displayed ACK
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(host.sentFrames.size()));
  TEST_ASSERT_EQUAL_UINT32(12u, static_cast<uint32_t>(host.sentFrames[0].size()));
  VoiceApprovalAckPayload ack;
  TEST_ASSERT_TRUE(decodeVoiceApprovalAckFrame(host.sentFrames[0].data(),
                                               host.sentFrames[0].size(), ack));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VoiceApprovalAckStatus::Displayed),
                          static_cast<uint8_t>(ack.status));

  // Canvas renders amber border/dot and all 4 digit glyphs ('4','8','2','9')
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 1500u, false));
  TEST_ASSERT_EQUAL_HEX16(ambient::kAlertAmber,
                          gPixels[ambient::kDefaultY * 320 + ambient::kDefaultX]);
  TEST_ASSERT_EQUAL_HEX16(ambient::kAlertAmber,
                          gPixels[(ambient::kDefaultY + 6) * 320 + (ambient::kDefaultX + 5)]);
  for (int i = 0; i < 4; ++i) {
    TEST_ASSERT_TRUE(countColorInRect(ambient::kDefaultX + 15 + i * 8, ambient::kDefaultY + 4,
                                      6, 10, ambient::kTextLight) > 0);
  }

  // Also test rendering remaining digits '0','1','3','5','6','7' via direct applyVoiceCode
  const char otherDigits[4] = {'0', '1', '5', '7'};
  TEST_ASSERT_TRUE(overlay.applyVoiceCode(otherDigits, 1000u, 1600u));
  fillCanvas(0x0000u);
  TEST_ASSERT_TRUE(overlay.renderToCanvas(canvas, 1600u, false));
  for (int i = 0; i < 4; ++i) {
    TEST_ASSERT_TRUE(countColorInRect(ambient::kDefaultX + 15 + i * 8, ambient::kDefaultY + 4,
                                      6, 10, ambient::kTextLight) > 0);
  }

  // 0x06 Off clears ambient badge without wiping active 0x07 voice approval code
  const auto offFrame = buildCueFrame(AmbientCueType::Off, AmbientBadgeCode::None, 0, 0, 0);
  adapter.feedBytes(offFrame.data(), offFrame.size(), overlay, 1700u, nullptr, &ctx);
  TEST_ASSERT_FALSE(overlay.active());
  TEST_ASSERT_TRUE(overlay.voiceCodeActive());

  // 0x07 Clear (0x00) clears voice code and emits 0x87 Cleared ACK
  const char zeros[4] = {0, 0, 0, 0};
  const auto clearFrame = buildVoiceApprovalFrame(
      static_cast<uint8_t>(VoiceApprovalAction::Clear), zeros, 0u, 0u);
  adapter.feedBytes(clearFrame.data(), clearFrame.size(), overlay, 1800u, nullptr, &ctx);
  TEST_ASSERT_FALSE(overlay.voiceCodeActive());
  TEST_ASSERT_EQUAL_UINT8(0u, static_cast<uint8_t>(overlay.voiceCode()[0]));
  TEST_ASSERT_FALSE(overlay.shouldRenderVoiceCode(false));
  TEST_ASSERT_FALSE(overlay.shouldRender(false));
  TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(host.sentFrames.size()));
  TEST_ASSERT_TRUE(decodeVoiceApprovalAckFrame(host.sentFrames[1].data(),
                                               host.sentFrames[1].size(), ack));
  TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VoiceApprovalAckStatus::Cleared),
                          static_cast<uint8_t>(ack.status));
}

void test_voice_approval_code_fail_closed_invalid_frames() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  MockUsbHost host;
  UsbSignDeviceContext ctx{nullptr, 0u, nullptr, &host};

  const char seedDigits[4] = {'1', '3', '5', '7'};
  const auto seedFrame = buildVoiceApprovalFrame(
      static_cast<uint8_t>(VoiceApprovalAction::ShowCode), seedDigits, 0u, 20000u);
  adapter.feedBytes(seedFrame.data(), seedFrame.size(), overlay, 1000u, nullptr, &ctx);
  TEST_ASSERT_TRUE(overlay.voiceCodeActive());
  TEST_ASSERT_EQUAL_UINT32(1u, static_cast<uint32_t>(host.sentFrames.size()));

  auto assertVoiceRejected = [&](const std::vector<uint8_t>& badFrame) {
    const size_t before = host.sentFrames.size();
    adapter.feedBytes(badFrame.data(), badFrame.size(), overlay, 1100u, nullptr, &ctx);
    TEST_ASSERT_TRUE(overlay.voiceCodeActive());
    TEST_ASSERT_EQUAL_STRING("1357", overlay.voiceCode());
    TEST_ASSERT_EQUAL_UINT32(20000u, overlay.voiceCodeTtlMs());
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(before + 1u),
                             static_cast<uint32_t>(host.sentFrames.size()));
    VoiceApprovalAckPayload ack;
    TEST_ASSERT_TRUE(decodeVoiceApprovalAckFrame(host.sentFrames.back().data(),
                                                 host.sentFrames.back().size(), ack));
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(VoiceApprovalAckStatus::Rejected),
                            static_cast<uint8_t>(ack.status));
  };

  // 1. Bad CRC-16
  auto badCrc = buildVoiceApprovalFrame(0x01, "2468", 0u, 15000u);
  badCrc.back() ^= 0xFFu;
  assertVoiceRejected(badCrc);

  // 2. Non-digit characters on ShowCode ('a', '/', ':', '\0')
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "48a9", 0u, 15000u));
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "4/29", 0u, 15000u));
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "4:29", 0u, 15000u));
  const char zeros[4] = {0, 0, 0, 0};
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, zeros, 0u, 15000u));

  // 3. Invalid TTL on ShowCode (0, 999, 30001)
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "2468", 0u, 0u));
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "2468", 0u, 999u));
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "2468", 0u, 30001u));

  // 4. Non-zero digits or non-zero TTL on Clear
  assertVoiceRejected(buildVoiceApprovalFrame(0x00, "1234", 0u, 0u));
  assertVoiceRejected(buildVoiceApprovalFrame(0x00, zeros, 0u, 1000u));

  // 5. Invalid action (0x02) & non-zero reserved byte
  assertVoiceRejected(buildVoiceApprovalFrame(0x02, "1234", 0u, 15000u));
  assertVoiceRejected(buildVoiceApprovalFrame(0x01, "1234", 1u, 15000u));

  // 6. Bad payload length (!= 10) for 0x07
  const std::vector<uint8_t> badLen = {'X', 'U', 'S', '1', 0x01, 0x07, 0x09, 0x00, 0, 0};
  assertVoiceRejected(badLen);
  adapter.reset();

  // 7. Direct encode guard rejects invalid payload
  VoiceApprovalCodePayload invalidP;
  invalidP.action = VoiceApprovalAction::ShowCode;
  std::memcpy(invalidP.digits, "99x9", 4);
  invalidP.ttlMs = 5000u;
  uint8_t buf[kVoiceApprovalFrameSize] = {};
  TEST_ASSERT_EQUAL_UINT32(0u, static_cast<uint32_t>(encodeVoiceApprovalFrame(invalidP, buf, sizeof(buf))));
}

void test_voice_code_ttl_expiry_usb_disconnect_and_cosign_busy() {
  AmbientOverlay overlay;
  AmbientCueAdapter adapter;
  UsbSignHandler signHandler;
  FakeSigner signer;
  MockUsbHost host;
  IdentityRecord id;
  id.hatchBootCounter = 1;
  id.origin = IdentityOrigin::MigratedFromV1;
  std::memcpy(id.petId, kPetId, sizeof(kPetId));
  UsbSignDeviceContext ctx{&id, 7u, &signer, &host};
  Canvas canvas{gPixels, 320, 170};

  // 1. 30s TTL expiry across uint32_t wrap-around
  const uint32_t tWrap = 0xFFFFFF00u;
  TEST_ASSERT_TRUE(overlay.applyVoiceCode("0719", 30000u, tWrap));
  overlay.tick(tWrap + 29999u, true);
  TEST_ASSERT_TRUE(overlay.voiceCodeActive());
  overlay.tick(tWrap + 30000u, true);
  TEST_ASSERT_FALSE(overlay.voiceCodeActive());
  TEST_ASSERT_EQUAL_UINT8(0u, static_cast<uint8_t>(overlay.voiceCode()[0]));

  // 2. USB disconnect clears immediately
  TEST_ASSERT_TRUE(overlay.applyVoiceCode("6042", 30000u, 1000u));
  TEST_ASSERT_TRUE(overlay.voiceCodeActive());
  overlay.tick(1010u, false);
  TEST_ASSERT_FALSE(overlay.voiceCodeActive());
  TEST_ASSERT_FALSE(overlay.shouldRenderVoiceCode(false));

  // 3. cosignBusy suppression (both direct boolean and UsbSignHandler::awaitingConfirm)
  TEST_ASSERT_TRUE(overlay.applyVoiceCode("8391", 30000u, 2000u));
  TEST_ASSERT_TRUE(overlay.shouldRenderVoiceCode(false));
  TEST_ASSERT_FALSE(overlay.shouldRenderVoiceCode(true));
  fillCanvas(0x4321u);
  TEST_ASSERT_FALSE(overlay.renderToCanvas(canvas, 2000u, true));
  for (size_t i = 0; i < sizeof(gPixels) / sizeof(gPixels[0]); ++i) {
    TEST_ASSERT_EQUAL_HEX16(0x4321u, gPixels[i]);
  }

  UsbSignRequest req;
  req.requestId = 77u;
  for (unsigned i = 0; i < 32; ++i) {
    req.nonce[i] = static_cast<uint8_t>(i + 1u);
    req.argsSha256[i] = static_cast<uint8_t>(0x80u + i);
  }
  DeviceProof::cosignShortCode(req.nonce, req.argsSha256, req.expectedCode);
  req.riskTier = 3;
  req.ttlMs = 15000;
  std::memcpy(req.summaryAscii, "deploy", 6);
  req.summaryLen = 6;
  uint8_t reqPayload[kMaxPayloadSize] = {};
  const size_t pLen = encodeSignRequestPayload(req, reqPayload, sizeof(reqPayload));
  uint8_t reqFrame[kMaxFrameSize] = {};
  const size_t fLen = encodeFrame(UsbMsgType::SignRequest, reqPayload, static_cast<uint16_t>(pLen),
                                  reqFrame, sizeof(reqFrame));
  adapter.feedBytes(reqFrame, fLen, overlay, 2100u, &signHandler, &ctx);
  TEST_ASSERT_TRUE(signHandler.awaitingConfirm());
  TEST_ASSERT_FALSE(overlay.shouldRenderVoiceCode(signHandler.awaitingConfirm()));
  TEST_ASSERT_FALSE(overlay.shouldRender(signHandler.awaitingConfirm()));
}

void test_visual_signature_uniqueness() {
  AmbientOverlay overlay;
  TEST_ASSERT_EQUAL_UINT32(0u, overlay.visualSignature(100u));

  overlay.applyCue(AmbientCueType::Badge, AmbientBadgeCode::VoiceListening, false, false,
                   10000u, 100u);
  const uint32_t sigLst = overlay.visualSignature(100u);
  overlay.applyCue(AmbientCueType::Badge, AmbientBadgeCode::VoiceSpeaking, false, false,
                   10000u, 100u);
  const uint32_t sigSpk = overlay.visualSignature(100u);
  overlay.applyCue(AmbientCueType::Rec, AmbientBadgeCode::MicLoopback, true, false,
                   10000u, 100u);
  const uint32_t sigRecOn = overlay.visualSignature(100u);
  const uint32_t sigRecOff = overlay.visualSignature(600u);

  TEST_ASSERT_NOT_EQUAL(0u, sigLst);
  TEST_ASSERT_NOT_EQUAL(sigLst, sigSpk);
  TEST_ASSERT_NOT_EQUAL(sigSpk, sigRecOn);
  TEST_ASSERT_NOT_EQUAL(sigRecOn, sigRecOff);

  const char* codes[] = {"0000", "0001", "1234", "4829", "9999"};
  uint32_t codeSigs[5] = {};
  for (int i = 0; i < 5; ++i) {
    TEST_ASSERT_TRUE(overlay.applyVoiceCode(codes[i], 10000u, 200u));
    codeSigs[i] = overlay.visualSignature(200u);
    TEST_ASSERT_NOT_EQUAL(0u, codeSigs[i]);
    TEST_ASSERT_NOT_EQUAL(sigLst, codeSigs[i]);
    TEST_ASSERT_NOT_EQUAL(sigSpk, codeSigs[i]);
    TEST_ASSERT_NOT_EQUAL(sigRecOn, codeSigs[i]);
    for (int j = 0; j < i; ++j) {
      TEST_ASSERT_NOT_EQUAL(codeSigs[j], codeSigs[i]);
    }
  }
}

void setUp() {}
void tearDown() {}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ram_footprint_and_constants);
  RUN_TEST(test_valid_rec_alert_badge_and_rendering);
  RUN_TEST(test_off_cue_clears_immediately);
  RUN_TEST(test_heartbeat_renewal_and_30s_timeout_with_millis_wrap);
  RUN_TEST(test_usb_disconnect_clears_immediately);
  RUN_TEST(test_cosign_visual_priority_suppresses_overlay);
  RUN_TEST(test_fail_closed_invalid_frames_leave_overlay_unchanged);
  RUN_TEST(test_demux_with_usb_sign_handler_and_xus1_in_payload);
  RUN_TEST(test_voice_listening_and_speaking_badges_and_glyphs);
  RUN_TEST(test_voice_approval_code_show_clear_ack_and_rendering);
  RUN_TEST(test_voice_approval_code_fail_closed_invalid_frames);
  RUN_TEST(test_voice_code_ttl_expiry_usb_disconnect_and_cosign_busy);
  RUN_TEST(test_visual_signature_uniqueness);
  return UNITY_END();
}
