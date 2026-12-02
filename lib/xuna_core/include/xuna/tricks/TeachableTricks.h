#pragma once

#include <cstddef>
#include <cstdint>
#include <xuna/base/Fixed.h>
#include <xuna/life/ActionRegistry.h>

namespace xuna {

constexpr uint8_t kMaxTrickCues = 8;
constexpr uint8_t kMaxTrickActions = 8;
constexpr uint8_t kMaxTrickSlots = 8;
constexpr uint8_t kTrickTrialWindow = 10;
constexpr uint8_t kMinTrialsForAcquisition = 5;
constexpr uint8_t kAcquisitionAccuracyPct = 80;
constexpr uint16_t kFadingReadinessQ16 = 32768;
constexpr uint16_t kMaxStabilityDays = 3650;

enum class TrickResult : uint8_t { Ok = 0, InvalidArg, Full, Duplicate, NotFound, GateRejected };
enum class TrickStatus : uint8_t { Empty = 0, Practicing = 1, Learned = 2, Fading = 3 };

struct TrickRetention {
  uint16_t stabilityDays = 1;
  uint16_t readinessQ16 = 65535;
  uint16_t totalTrials = 0;
  uint16_t positiveTrials = 0;
  uint16_t recentMask = 0;
  uint8_t recentCount = 0;
  uint16_t lastPracticedDay = 0;
};

struct TrickSlot {
  TrickStatus status = TrickStatus::Empty;
  uint8_t cueId = 0;
  ActionId targetAction = ActionId::Idle;
  TrickRetention retention;
  uint64_t learnedEvidenceId = 0;
};

class TeachableTricks {
 public:
  TeachableTricks() = default;

  TrickResult defineTrick(uint8_t cueId, ActionId targetAction, uint8_t& outSlot) {
    if (cueId >= kMaxTrickCues ||
        static_cast<uint8_t>(targetAction) >= kMaxTrickActions) {
      return TrickResult::InvalidArg;
    }
    int8_t emptyIdx = -1;
    for (uint8_t i = 0; i < kMaxTrickSlots; ++i) {
      if (slots_[i].status == TrickStatus::Empty) {
        emptyIdx = static_cast<int8_t>(i);
        break;
      }
    }
    if (emptyIdx < 0) return TrickResult::Full;
    if (findSlotByCue(cueId) >= 0) return TrickResult::Duplicate;
    const uint8_t idx = static_cast<uint8_t>(emptyIdx);
    slots_[idx] = TrickSlot();
    slots_[idx].status = TrickStatus::Practicing;
    slots_[idx].cueId = cueId;
    slots_[idx].targetAction = targetAction;
    resetCueWeights(cueId);
    outSlot = idx;
    return TrickResult::Ok;
  }

  bool selectActionForCue(uint8_t cueId, const ActionId* allowed,
                          size_t allowedCount, ActionId& outAction) const {
    if (cueId >= kMaxTrickCues || findSlotByCue(cueId) < 0 ||
        allowed == 0 || allowedCount == 0) {
      return false;
    }
    bool found = false;
    uint32_t bestWeight = 0;
    ActionId bestAction = ActionId::Idle;
    for (size_t i = 0; i < allowedCount; ++i) {
      const uint8_t aIdx = static_cast<uint8_t>(allowed[i]);
      if (aIdx >= kMaxTrickActions) continue;
      const uint32_t w = weights_[cueId][aIdx];
      if (!found || w > bestWeight) {
        found = true;
        bestWeight = w;
        bestAction = allowed[i];
      }
    }
    if (!found) return false;
    outAction = bestAction;
    return true;
  }

  TrickResult recordExplicitTrial(uint8_t cueId, ActionId performedAction,
                                  bool explicitReward, bool ownerConfirmed,
                                  uint16_t trustedDay,
                                  uint64_t evidenceEventId) {
    if (!ownerConfirmed) return TrickResult::GateRejected;
    const uint8_t aIdx = static_cast<uint8_t>(performedAction);
    if (cueId >= kMaxTrickCues || aIdx >= kMaxTrickActions) return TrickResult::InvalidArg;
    const int8_t slotIdx = findSlotByCue(cueId);
    if (slotIdx < 0) return TrickResult::NotFound;

    updateWeight(cueId, aIdx, explicitReward);

    TrickSlot& s = slots_[slotIdx];
    const bool hit = explicitReward && (performedAction == s.targetAction);
    updateRetention(s.retention, hit, trustedDay);

    if (hit && canAcquire(s.retention)) {
      s.status = TrickStatus::Learned;
      s.learnedEvidenceId = evidenceEventId;
    }
    return TrickResult::Ok;
  }

  void onDayElapsed(uint16_t currentTrustedDay) {
    if (currentTrustedDay == 0) return;
    for (uint8_t i = 0; i < kMaxTrickSlots; ++i) {
      TrickSlot& s = slots_[i];
      if (s.status == TrickStatus::Empty || s.retention.lastPracticedDay == 0 ||
          currentTrustedDay <= s.retention.lastPracticedDay) {
        continue;
      }
      const uint32_t elapsed =
          static_cast<uint32_t>(currentTrustedDay - s.retention.lastPracticedDay);
      const uint32_t denom =
          elapsed + 9u * static_cast<uint32_t>(s.retention.stabilityDays);
      const uint32_t decay = (elapsed * 65535u) / denom;
      s.retention.readinessQ16 = static_cast<uint16_t>(65535u - decay);
      if (s.status == TrickStatus::Learned &&
          s.retention.readinessQ16 < kFadingReadinessQ16) {
        s.status = TrickStatus::Fading;
      }
    }
  }

  TrickResult forgetTrick(uint8_t cueId) {
    if (cueId >= kMaxTrickCues) return TrickResult::InvalidArg;
    const int8_t slotIdx = findSlotByCue(cueId);
    if (slotIdx < 0) return TrickResult::NotFound;
    slots_[slotIdx] = TrickSlot();
    resetCueWeights(cueId);
    return TrickResult::Ok;
  }

  const TrickSlot& slot(uint8_t index) const {
    return slots_[index < kMaxTrickSlots ? index : 0];
  }

  int8_t findSlotByCue(uint8_t cueId) const {
    if (cueId >= kMaxTrickCues) return -1;
    for (uint8_t i = 0; i < kMaxTrickSlots; ++i) {
      if (slots_[i].status != TrickStatus::Empty && slots_[i].cueId == cueId) {
        return static_cast<int8_t>(i);
      }
    }
    return -1;
  }

  uint32_t weightRawQ16(uint8_t cueId, ActionId action) const {
    const uint8_t aIdx = static_cast<uint8_t>(action);
    if (cueId >= kMaxTrickCues || aIdx >= kMaxTrickActions) return 0u;
    return weights_[cueId][aIdx];
  }

  static uint8_t accuracyPct(const TrickRetention& r) {
    if (r.recentCount == 0) return 0;
    const uint8_t n =
        r.recentCount < kTrickTrialWindow ? r.recentCount : kTrickTrialWindow;
    uint8_t hits = 0;
    for (uint8_t i = 0; i < n; ++i) {
      if ((r.recentMask & static_cast<uint16_t>(1u << i)) != 0u) {
        ++hits;
      }
    }
    return static_cast<uint8_t>((static_cast<uint16_t>(hits) * 100u) / n);
  }

 private:
  void resetCueWeights(uint8_t cueId) {
    for (uint8_t a = 0; a < kMaxTrickActions; ++a) {
      weights_[cueId][a] = 0u;
    }
    cueUpdates_[cueId] = 0u;
  }

  void updateWeight(uint8_t cueId, uint8_t actionIdx, bool explicitReward) {
    const Q16_16 alpha =
        Q16_16::fromRatio(1u, 2u + static_cast<uint32_t>(cueUpdates_[cueId]))
            .clamp(Q16_16::fromRaw(4096u), Q16_16::fromRaw(32768u));
    const Q16_16 target =
        explicitReward ? Q16_16::fromInteger(1u) : Q16_16::fromRaw(0u);
    Q16_16 w = Q16_16::fromRaw(weights_[cueId][actionIdx]);
    if (target.raw() >= w.raw()) {
      w = w.add(alpha.multiply(target.subtract(w)));
    } else {
      w = w.subtract(alpha.multiply(w.subtract(target)));
    }
    weights_[cueId][actionIdx] = w.raw();
    if (cueUpdates_[cueId] < 65535u) {
      ++cueUpdates_[cueId];
    }
  }

  static void growStability(TrickRetention& r, uint16_t trustedDay) {
    uint32_t next = r.stabilityDays;
    if (r.lastPracticedDay != 0u && trustedDay > r.lastPracticedDay) {
      next = (r.stabilityDays == 1u) ? 3u : (next * 2u);
    } else {
      next = next + 1u;
    }
    r.stabilityDays = static_cast<uint16_t>(
        next > kMaxStabilityDays ? kMaxStabilityDays : next);
  }

  static void updateRetention(TrickRetention& r, bool hit, uint16_t trustedDay) {
    if (r.totalTrials < 65535u) {
      ++r.totalTrials;
    }
    r.recentMask = static_cast<uint16_t>(
        ((r.recentMask << 1u) | (hit ? 1u : 0u)) & 0x03FFu);
    if (r.recentCount < kTrickTrialWindow) {
      ++r.recentCount;
    }
    if (!hit) {
      return;
    }
    if (r.positiveTrials < 65535u) {
      ++r.positiveTrials;
    }
    growStability(r, trustedDay);
    r.readinessQ16 = 65535u;
    if (trustedDay != 0u) {
      r.lastPracticedDay = trustedDay;
    }
  }

  static bool canAcquire(const TrickRetention& r) {
    return r.recentCount >= kMinTrialsForAcquisition &&
           accuracyPct(r) >= kAcquisitionAccuracyPct;
  }

  uint32_t weights_[kMaxTrickCues][kMaxTrickActions] = {};
  uint16_t cueUpdates_[kMaxTrickCues] = {};
  TrickSlot slots_[kMaxTrickSlots];
};

}  // namespace xuna
