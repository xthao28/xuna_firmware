#include <unity.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "../../include/display/AmbientOverlay.h"
#include "../../include/usb/AmbientCueAdapter.h"
#include "../../include/usb/AmbientCueProtocol.h"
#include "../../include/usb/UsbSignHandler.h"
#include "../../include/usb/UsbSignProtocol.h"

using namespace xuna;
using namespace xuna::display;
using namespace xuna::usb;

namespace {

static_assert(sizeof(AmbientOverlay) <= 64u, "AmbientOverlay RAM footprint too large");
static_assert(sizeof(AmbientCueAdapter) <= 64u, "AmbientCueAdapter RAM footprint too large");
static_assert(sizeof(UsbSignFrameDecoder) + sizeof(UsbSignHandler) <= 4096u,
              "XUNA_USB_SIGN_V1 RAM footprint exceeds 4096 bytes");
static_assert(kAmbientCueFrameSize == 18u, "AmbientCue wire frame must be 18 bytes");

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

  // 3. Bad badgeCode (> 0x04)
  assertRejected(buildCueFrame(AmbientCueType::Badge, static_cast<AmbientBadgeCode>(0x05), 0, 0, 5000));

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
  return UNITY_END();
}
