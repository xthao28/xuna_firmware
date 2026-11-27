# XUNA firmware — coding rules

> **Mandatory before writing or changing any code in this repository.** Applies to every coding agent (Claude Code, Codex, Cursor, Copilot, Antigravity) and engineer.
>
> - Product intent, approved decisions and hardware/voice gates: parent [AGENTS.md](../AGENTS.md) (canonical), [PROCESS.md](../PROCESS.md), and the active ADR (e.g., [ADR-0020](../docs/decisions/ADR-0020-pet-cryptographic-cosigning-and-signed-estop.md)).
> - Mandatory companion rules: [XUNA Honest-Code Rules](../docs/architecture/XUNA_HONEST_CODE_RULES.md) (`H1–H10`), [XUNA Code Standards](../docs/architecture/XUNA_CODE_STANDARDS.md), and [XUNA Security & Teamwork Rules](../docs/architecture/XUNA_SECURITY_AND_TEAMWORK_RULES.md) (`S1–S7`, `T1–T6`).
> - If a request conflicts with parent rules or an approved ADR, stop and ask the owner. Changing these rules requires owner approval.
>
> Stack: **C++11** (`lib/xuna_core/`), **PlatformIO + Arduino/ESP-IDF** (`LILYGO T-Display-S3`), native host tests (`pio test -e native`).

## 0. Workflow before writing firmware code

1. Read parent `AGENTS.md`, `XUNA_HONEST_CODE_RULES.md`, `XUNA_CODE_STANDARDS.md`, `XUNA_SECURITY_AND_TEAMWORK_RULES.md`, and this file.
2. Confirm the work item is approved by its gate (e.g., voice hardware stays gated by VOICE-01–04 / D18; no unapproved sensor/wiring assumptions).
3. Before coding, explain purpose, scope, files affected, and whether a board flash/live test is needed in Vietnamese.
4. Implement pure logic in `lib/xuna_core/` first with native unit tests and golden vectors, then integrate thin Arduino/BLE/LCD glue in `include/` and `src/`.
5. **Mandatory NVS backup rule:** NEVER upload/flash a real board without verifying a current NVS backup first and obtaining explicit owner confirmation (`AGENTS.md` §3).

## 1. Honest code & modularity guardrails (mandatory)

- **Honest code (`H1–H8`):** report `ok` only after real hardware/NVS/crypto side effects succeed; fail closed on invalid proof, replay, storage error, or disconnected link; never fabricate sensor/time/battery values; preserve error codes end-to-end; never weaken tests; always report what ran natively vs on the physical board (`H8`).
- **Code budgets (`XUNA_CODE_STANDARDS.md`):** enforced by `tools/check_core_purity.py` and `tools/check_code_budget.py` (`tools/code_budget_baseline.json`):
  - File ≤ **450 LOC**, Class/Struct ≤ **350 LOC**, Function/Method ≤ **75 LOC**, Cyclomatic Complexity ≤ **12**.
  - Legacy entries in `tools/code_budget_baseline.json` may only shrink, never grow (+0 tolerance).
  - Exempt only static pixel/font tables (`src/assets/Xuna*.cpp`) and vendored `lib/qrcodegen/`.

## 2. Architecture & embedded invariants (non-negotiable)

1. **`lib/xuna_core/` purity (D12):** strict **C++11**, zero Arduino/ESP-IDF/FreeRTOS/TFT/BLE headers, zero dynamic heap churn in hot paths, compiles cleanly with `-Wall -Wextra -Werror`. Verified by `tools/check_core_purity.py`.
2. **Device authority:** the board is the sole authority for `PetId`, identity, life state, learning evidence, personality, growth, and device cryptographic key (`DeviceKey`). Cloud/app inputs are untrusted until validated by firmware codecs and `ActionGate`.
3. **Cryptographic proof & co-signing safety (ADR-0020):**
   - Device P-256 private key never leaves NVS / hardware context and is never logged over Serial.
   - `ProofPurpose::Approve` and `ProofPurpose::Stop` MUST require explicit physical confirmation (`AwaitingConfirm` -> `GPIO0`), bind to exact nonce/code, reject replays, and expose **0 signature bytes** on `Rejected` (`GPIO14`) or timeout.
   - Never share `DeviceKey` across FreeRTOS cores without explicit synchronization (`main.cpp` signs on the main loop core).
4. **Flash wear, NVS & power safety:**
   - Use bounded A/B snapshots (`life0/life1`) and checkpoint pacing; never write NVS on every frame or button bounce.
   - Additive snapshot sections must remain backward-compatible and skip invalid optional sections safely rather than corrupting core identity.
   - Respect RAM/PSRAM/Flash budgets and non-blocking main loop pacing; avoid blocking I/O inside BLE/GAP/GATTS callbacks (copy into lock-free/FreeRTOS queues).
5. **Privacy & clean logs:** never print private keys, Wi-Fi passwords, or user secrets to Serial.

## 3. Toolchain & Definition of Done checks

Run sequentially before reporting:

```sh
python tools/check_core_purity.py
python tools/check_code_budget.py --check
pio test -e native
pio run -e xuna_t_display_s3
pio run -e xuna_ams
```

Definition of Done checklist:
- [ ] `lib/xuna_core/` remains 100% hardware-free C++11 (`check_core_purity.py` PASS).
- [ ] `check_code_budget.py --check` passes with zero growth on baseline.
- [ ] All native tests pass (`pio test -e native`), including negative/fail-closed cases (`H7`).
- [ ] Both `xuna_t_display_s3` and `xuna_ams` targets compile cleanly with 0 new warnings.
- [ ] Cross-repo `scripts/check_code_health.py --check` passes.
- [ ] Report in Vietnamese explicitly separates host-native build/test results from physical-board validation (`H8`).
