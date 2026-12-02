#include <cstring>
#include <unity.h>

#include <xuna/tricks/TeachableTricks.h>

using namespace xuna;

void setUp() {}
void tearDown() {}

// 1. Positive reinforcement increases weight and selectActionForCue picks it.
void test_positive_reinforcement_and_selection() {
  TeachableTricks tricks;
  uint8_t slotIdx = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok,
                    tricks.defineTrick(0, ActionId::Happy, slotIdx));
  TEST_ASSERT_EQUAL_UINT8(0, slotIdx);

  // Equal initial weights -> deterministic tie-break picks first in allowed[].
  const ActionId allowedAll[] = {ActionId::Idle, ActionId::Happy, ActionId::Curious};
  ActionId chosen = ActionId::Curious;
  TEST_ASSERT_TRUE(tricks.selectActionForCue(0, allowedAll, 3, chosen));
  TEST_ASSERT_EQUAL(ActionId::Idle, chosen);
  TEST_ASSERT_EQUAL_UINT32(0u, tricks.weightRawQ16(0, ActionId::Happy));

  // Explicit owner-confirmed positive reward for Happy increases weight.
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(0, ActionId::Happy, true, true, 10, 101));
  const uint32_t w1 = tricks.weightRawQ16(0, ActionId::Happy);
  TEST_ASSERT_TRUE(w1 > 0u);
  // First update: alpha = 1/2 = 0.5 -> weight = 0.5 * 65536 = 32768.
  TEST_ASSERT_EQUAL_UINT32(32768u, w1);

  // Subsequent reward continues increasing weight toward 1.0 (65536).
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(0, ActionId::Happy, true, true, 10, 102));
  const uint32_t w2 = tricks.weightRawQ16(0, ActionId::Happy);
  TEST_ASSERT_TRUE(w2 > w1);
  TEST_ASSERT_TRUE(w2 <= 65536u);

  TEST_ASSERT_TRUE(tricks.selectActionForCue(0, allowedAll, 3, chosen));
  TEST_ASSERT_EQUAL(ActionId::Happy, chosen);

  // Negative reward on Happy reduces its weight.
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(0, ActionId::Happy, false, true, 10, 103));
  TEST_ASSERT_TRUE(tricks.weightRawQ16(0, ActionId::Happy) < w2);
}

// 2. ActionGate masking, out-of-range action guard, and unconfigured cue guard.
void test_action_gate_and_bounds_guards() {
  TeachableTricks tricks;
  uint8_t slotIdx = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok,
                    tricks.defineTrick(1, ActionId::Happy, slotIdx));

  // Train Happy as strongly preferred, Curious mildly preferred, Idle at 0.
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(1, ActionId::Happy, true, true, 5, 201));
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(1, ActionId::Happy, true, true, 5, 202));
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(1, ActionId::Curious, true, true, 5, 203));
  TEST_ASSERT_TRUE(tricks.weightRawQ16(1, ActionId::Happy) >
                   tricks.weightRawQ16(1, ActionId::Curious));

  // Gate excludes Happy -> must pick allowed fallback (Curious), never Happy.
  const ActionId gateNoHappy[] = {ActionId::Idle, ActionId::Curious};
  ActionId chosen = ActionId::Happy;
  TEST_ASSERT_TRUE(tricks.selectActionForCue(1, gateNoHappy, 2, chosen));
  TEST_ASSERT_EQUAL(ActionId::Curious, chosen);

  // Out-of-range action entries in allowed[] are safely ignored (P1-1 guard).
  const ActionId gateWithInvalid[] = {
      static_cast<ActionId>(kMaxTrickActions),
      static_cast<ActionId>(99),
      ActionId::Idle};
  TEST_ASSERT_TRUE(tricks.selectActionForCue(1, gateWithInvalid, 3, chosen));
  TEST_ASSERT_EQUAL(ActionId::Idle, chosen);

  // If ALL allowed[] entries are out of range -> returns false.
  const ActionId gateOnlyInvalid[] = {
      static_cast<ActionId>(kMaxTrickActions),
      static_cast<ActionId>(255)};
  TEST_ASSERT_FALSE(tricks.selectActionForCue(1, gateOnlyInvalid, 2, chosen));

  // Unconfigured cue, out-of-range cue, null pointer, zero count -> false.
  TEST_ASSERT_FALSE(tricks.selectActionForCue(2, gateNoHappy, 2, chosen));
  TEST_ASSERT_FALSE(
      tricks.selectActionForCue(kMaxTrickCues, gateNoHappy, 2, chosen));
  TEST_ASSERT_FALSE(tricks.selectActionForCue(1, 0, 2, chosen));
  TEST_ASSERT_FALSE(tricks.selectActionForCue(1, gateNoHappy, 0, chosen));

  // weightRawQ16 bounds-checks cueId and action -> returns 0 when out of range.
  TEST_ASSERT_EQUAL_UINT32(0u, tricks.weightRawQ16(kMaxTrickCues, ActionId::Happy));
  TEST_ASSERT_EQUAL_UINT32(
      0u, tricks.weightRawQ16(1, static_cast<ActionId>(kMaxTrickActions)));
  TEST_ASSERT_EQUAL_UINT32(0u, tricks.weightRawQ16(255, static_cast<ActionId>(255)));
}

// 3. Fail-closed D6: ownerConfirmed == false returns GateRejected without mutation.
void test_gate_rejected_when_unconfirmed() {
  TeachableTricks tricks;
  uint8_t slotIdx = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok,
                    tricks.defineTrick(0, ActionId::Curious, slotIdx));

  // Seed one confirmed trial so state is non-zero.
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(0, ActionId::Curious, true, true, 12, 301));

  TeachableTricks snapshot;
  std::memcpy(&snapshot, &tricks, sizeof(TeachableTricks));

  // Unconfirmed positive and negative trials must both fail closed.
  TEST_ASSERT_EQUAL(
      TrickResult::GateRejected,
      tricks.recordExplicitTrial(0, ActionId::Curious, true, false, 13, 302));
  TEST_ASSERT_EQUAL(
      TrickResult::GateRejected,
      tricks.recordExplicitTrial(0, ActionId::Idle, false, false, 13, 303));
  TEST_ASSERT_EQUAL(0, std::memcmp(&snapshot, &tricks, sizeof(TeachableTricks)));

  // Even for invalid cue/action, unconfirmed trial fails closed with GateRejected.
  TEST_ASSERT_EQUAL(
      TrickResult::GateRejected,
      tricks.recordExplicitTrial(kMaxTrickCues, ActionId::Curious, true, false,
                                 13, 304));
  TEST_ASSERT_EQUAL(0, std::memcmp(&snapshot, &tricks, sizeof(TeachableTricks)));

  // Confirmed invalid arguments return InvalidArg / NotFound.
  TEST_ASSERT_EQUAL(
      TrickResult::InvalidArg,
      tricks.recordExplicitTrial(kMaxTrickCues, ActionId::Curious, true, true,
                                 13, 305));
  TEST_ASSERT_EQUAL(
      TrickResult::InvalidArg,
      tricks.recordExplicitTrial(0, static_cast<ActionId>(kMaxTrickActions),
                                 true, true, 13, 306));
  TEST_ASSERT_EQUAL(
      TrickResult::NotFound,
      tricks.recordExplicitTrial(7, ActionId::Curious, true, true, 13, 307));
}

// 4. Acquisition boundary: <5 trials, >=5 with <80%, and >=5 with >=80%.
void test_acquisition_boundaries() {
  // Case A: 4/4 (100% accuracy, < 5 trials) stays Practicing.
  TeachableTricks t;
  uint8_t s0 = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok, t.defineTrick(0, ActionId::Happy, s0));
  for (uint64_t i = 1; i <= 4; ++i) {
    TEST_ASSERT_EQUAL(
        TrickResult::Ok,
        t.recordExplicitTrial(0, ActionId::Happy, true, true, 1, 400 + i));
    TEST_ASSERT_EQUAL(TrickStatus::Practicing, t.slot(s0).status);
  }
  TEST_ASSERT_EQUAL_UINT8(100, TeachableTricks::accuracyPct(t.slot(s0).retention));
  TEST_ASSERT_EQUAL_UINT64(0u, t.slot(s0).learnedEvidenceId);

  // 5th trial is a miss -> 4/5 = 80%, BUT !hit so must NOT transition on miss?
  // Wait: let's test < 80% explicitly: 3 hits + 2 misses = 60% -> Practicing.
  TeachableTricks tLow;
  uint8_t s1 = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok, tLow.defineTrick(1, ActionId::Happy, s1));
  tLow.recordExplicitTrial(1, ActionId::Happy, true, true, 1, 501);
  tLow.recordExplicitTrial(1, ActionId::Happy, true, true, 1, 502);
  tLow.recordExplicitTrial(1, ActionId::Happy, true, true, 1, 503);
  tLow.recordExplicitTrial(1, ActionId::Happy, false, true, 1, 504);
  tLow.recordExplicitTrial(1, ActionId::Happy, false, true, 1, 505);
  TEST_ASSERT_EQUAL_UINT8(5, tLow.slot(s1).retention.recentCount);
  TEST_ASSERT_EQUAL_UINT8(60, TeachableTricks::accuracyPct(tLow.slot(s1).retention));
  TEST_ASSERT_EQUAL(TrickStatus::Practicing, tLow.slot(s1).status);

  // Case B: 1 miss + 4 hits = 4/5 = 80% ending on a hit -> Learned!
  TeachableTricks tExact;
  uint8_t s2 = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok, tExact.defineTrick(2, ActionId::Curious, s2));
  tExact.recordExplicitTrial(2, ActionId::Curious, false, true, 2, 601);
  tExact.recordExplicitTrial(2, ActionId::Curious, true, true, 2, 602);
  tExact.recordExplicitTrial(2, ActionId::Curious, true, true, 2, 603);
  tExact.recordExplicitTrial(2, ActionId::Curious, true, true, 2, 604);
  TEST_ASSERT_EQUAL(TrickStatus::Practicing, tExact.slot(s2).status);
  tExact.recordExplicitTrial(2, ActionId::Curious, true, true, 2, 605);
  TEST_ASSERT_EQUAL_UINT8(80, TeachableTricks::accuracyPct(tExact.slot(s2).retention));
  TEST_ASSERT_EQUAL(TrickStatus::Learned, tExact.slot(s2).status);
  TEST_ASSERT_EQUAL_UINT64(605u, tExact.slot(s2).learnedEvidenceId);

  // Case C: Wrong action even with explicitReward == true is NOT a hit.
  TeachableTricks tWrong;
  uint8_t s3 = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok, tWrong.defineTrick(3, ActionId::Happy, s3));
  for (uint64_t i = 1; i <= 5; ++i) {
    tWrong.recordExplicitTrial(3, ActionId::Idle, true, true, 2, 700 + i);
  }
  TEST_ASSERT_EQUAL_UINT16(5, tWrong.slot(s3).retention.totalTrials);
  TEST_ASSERT_EQUAL_UINT16(0, tWrong.slot(s3).retention.positiveTrials);
  TEST_ASSERT_EQUAL(TrickStatus::Practicing, tWrong.slot(s3).status);
}

// 5. FSRS onDayElapsed decay, !hit while Fading guard, and recovery preserving evidence.
void test_fsrs_decay_and_recovery_preserving_evidence() {
  TeachableTricks tricks;
  uint8_t slotIdx = 255;
  TEST_ASSERT_EQUAL(TrickResult::Ok,
                    tricks.defineTrick(0, ActionId::Happy, slotIdx));

  // Day 10: 5/5 hits -> Learned, stabilityDays = 1 + 5 = 6 (first hit: 1+1=2?
  // wait: 1->2->3->4->5->6 across 5 same-day hits).
  for (uint64_t i = 1; i <= 5; ++i) {
    TEST_ASSERT_EQUAL(
        TrickResult::Ok,
        tricks.recordExplicitTrial(0, ActionId::Happy, true, true, 10, 800 + i));
  }
  TEST_ASSERT_EQUAL(TrickStatus::Learned, tricks.slot(slotIdx).status);
  TEST_ASSERT_EQUAL_UINT64(805u, tricks.slot(slotIdx).learnedEvidenceId);
  const uint16_t stabilityBefore = tricks.slot(slotIdx).retention.stabilityDays;
  TEST_ASSERT_EQUAL_UINT16(6, stabilityBefore);

  // Untrusted day 0 is a no-op.
  tricks.onDayElapsed(0);
  TEST_ASSERT_EQUAL(TrickStatus::Learned, tricks.slot(slotIdx).status);
  TEST_ASSERT_EQUAL_UINT16(65535u, tricks.slot(slotIdx).retention.readinessQ16);

  // Advance enough days for readinessQ16 < 32768 (need elapsed > 9 * 6 = 54 days).
  // elapsed = 60 -> decay = (60 * 65535) / (60 + 54) = 3932100 / 114 = 34492
  // readiness = 65535 - 34492 = 31043 < 32768 -> Fading!
  tricks.onDayElapsed(70);
  TEST_ASSERT_EQUAL(TrickStatus::Fading, tricks.slot(slotIdx).status);
  TEST_ASSERT_EQUAL_UINT16(31043u, tricks.slot(slotIdx).retention.readinessQ16);

  // Evidence and trial counters MUST be preserved across decay.
  TEST_ASSERT_EQUAL_UINT16(5, tricks.slot(slotIdx).retention.totalTrials);
  TEST_ASSERT_EQUAL_UINT16(5, tricks.slot(slotIdx).retention.positiveTrials);
  TEST_ASSERT_EQUAL_UINT8(5, tricks.slot(slotIdx).retention.recentCount);
  TEST_ASSERT_EQUAL_UINT64(805u, tricks.slot(slotIdx).learnedEvidenceId);

  // CRITICAL P1-1 guard: a failed (!hit) trial while Fading MUST NOT restore
  // Learned even though accuracyPct is still 5/6 = 83% (>= 80%).
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(0, ActionId::Happy, false, true, 70, 806));
  TEST_ASSERT_EQUAL_UINT8(83, TeachableTricks::accuracyPct(tricks.slot(slotIdx).retention));
  TEST_ASSERT_EQUAL(TrickStatus::Fading, tricks.slot(slotIdx).status);
  TEST_ASSERT_EQUAL_UINT16(stabilityBefore,
                           tricks.slot(slotIdx).retention.stabilityDays);

  // Subsequent hit on day 70 (> lastPracticedDay 10) restores Learned,
  // doubles stabilityDays (6 -> 12), resets readiness, and updates evidence ID.
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(0, ActionId::Happy, true, true, 70, 807));
  TEST_ASSERT_EQUAL(TrickStatus::Learned, tricks.slot(slotIdx).status);
  TEST_ASSERT_EQUAL_UINT16(65535u, tricks.slot(slotIdx).retention.readinessQ16);
  TEST_ASSERT_EQUAL_UINT16(12u, tricks.slot(slotIdx).retention.stabilityDays);
  TEST_ASSERT_EQUAL_UINT16(7u, tricks.slot(slotIdx).retention.totalTrials);
  TEST_ASSERT_EQUAL_UINT16(6u, tricks.slot(slotIdx).retention.positiveTrials);
  TEST_ASSERT_EQUAL_UINT64(807u, tricks.slot(slotIdx).learnedEvidenceId);
}

// 6. forgetTrick clears slot & weights; kMaxTrickSlots = 8 capacity limit returns Full.
void test_forget_and_capacity_limit() {
  TeachableTricks tricks;

  // Invalid args & NotFound.
  uint8_t s = 255;
  TEST_ASSERT_EQUAL(TrickResult::InvalidArg,
                    tricks.defineTrick(kMaxTrickCues, ActionId::Idle, s));
  TEST_ASSERT_EQUAL(
      TrickResult::InvalidArg,
      tricks.defineTrick(0, static_cast<ActionId>(kMaxTrickActions), s));
  TEST_ASSERT_EQUAL(TrickResult::InvalidArg, tricks.forgetTrick(kMaxTrickCues));
  TEST_ASSERT_EQUAL(TrickResult::NotFound, tricks.forgetTrick(0));

  // Fill all 8 slots (cues 0..7).
  for (uint8_t c = 0; c < kMaxTrickSlots; ++c) {
    TEST_ASSERT_EQUAL(TrickResult::Ok,
                      tricks.defineTrick(c, ActionId::Happy, s));
    TEST_ASSERT_EQUAL_UINT8(c, s);
  }

  // Duplicate check works when slots are not full; when all 8 slots are occupied,
  // capacity limit returns Full.
  TEST_ASSERT_EQUAL(TrickResult::Full,
                    tricks.defineTrick(0, ActionId::Curious, s));

  // Train cue 3 so its weights and trials are non-zero, then forget it.
  TEST_ASSERT_EQUAL(
      TrickResult::Ok,
      tricks.recordExplicitTrial(3, ActionId::Happy, true, true, 5, 901));
  TEST_ASSERT_TRUE(tricks.weightRawQ16(3, ActionId::Happy) > 0u);
  TEST_ASSERT_EQUAL_INT8(3, tricks.findSlotByCue(3));

  TEST_ASSERT_EQUAL(TrickResult::Ok, tricks.forgetTrick(3));
  TEST_ASSERT_EQUAL_INT8(-1, tricks.findSlotByCue(3));
  TEST_ASSERT_EQUAL(TrickStatus::Empty, tricks.slot(3).status);
  TEST_ASSERT_EQUAL_UINT32(0u, tricks.weightRawQ16(3, ActionId::Happy));
  TEST_ASSERT_EQUAL_UINT16(0u, tricks.slot(3).retention.totalTrials);

  // Now 1 slot is free: defining an already-active cue returns Duplicate.
  TEST_ASSERT_EQUAL(TrickResult::Duplicate,
                    tricks.defineTrick(2, ActionId::Curious, s));

  // Re-defining cue 3 reuses slot 3 cleanly.
  TEST_ASSERT_EQUAL(TrickResult::Ok,
                    tricks.defineTrick(3, ActionId::Curious, s));
  TEST_ASSERT_EQUAL_UINT8(3, s);
  TEST_ASSERT_EQUAL(TrickStatus::Practicing, tricks.slot(3).status);
  TEST_ASSERT_EQUAL(ActionId::Curious, tricks.slot(3).targetAction);
  TEST_ASSERT_EQUAL_UINT32(0u, tricks.weightRawQ16(3, ActionId::Happy));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_positive_reinforcement_and_selection);
  RUN_TEST(test_action_gate_and_bounds_guards);
  RUN_TEST(test_gate_rejected_when_unconfirmed);
  RUN_TEST(test_acquisition_boundaries);
  RUN_TEST(test_fsrs_decay_and_recovery_preserving_evidence);
  RUN_TEST(test_forget_and_capacity_limit);
  return UNITY_END();
}
