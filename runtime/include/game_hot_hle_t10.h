// Native C HLE implementations of Tier-9B / Tier-10 ACNH v1.0.0 Master Loop & Dispatch Framework hotspots.
// Wraps >60% of Island frame inclusive time:
//   - 0x01028cb0: Actor::executePhase (with weak acnh_perf_should_skip_actor_phase hook)
//   - 0x01032970: ActorComponentList::exec (zero guest stack spill, skips 0x010019c0 no-ops)
//   - 0x029b6550: sead::FixedSizeJQ::run (single cached TLS/core lookup, native spinlock + loop)
//   - 0x029b7460: sead::Worker::proc_ (native dequeue/dispatch loop + direct LightEvent HLEs)
//   - 0x0297a220: sead::MethodTreeNode::callRec (native PPC recursion, skips 0x010019c0 no-ops)
//   - 0x0297a1d0: sead::MethodTreeNode::call (direct hle_sead_cs_lock/unlock + native callRec)
//   - 0x02a26100: agl::lyr::RenderStep::execute (native draw-method loop, skips 0x010019c0 no-ops)
//   - 0x02f06900: lp::Utl::StateMachine::execute (native state transition & step)
//
// 100% Big-Endian PPC32 (Wii U Espresso) safe, ZERO lwarx/stwcx. with rA != 0,
// and Unicorn AArch64 differential verified across all 8 functions.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "cpu.h"
#include "game_hot_hle.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAME_HOT_HLE_T10_ADDRS \
    0x01028cb0u, 0x01032970u, 0x029b6550u, 0x029b7460u, \
    0x0297a220u, 0x0297a1d0u, 0x02a26100u, 0x02f06900u

// Returns static table of all Tier-10 native Master Loop & Dispatch HLE entries.
const GameHotHleEntry *game_hot_hle_t10_entries(uint32_t *out_count);

// Registers all Tier-10 native Master Loop & Dispatch HLEs via hle_override().
void game_hot_hle_t10_register(void);

// Weak hook called at the start of Actor::executePhase (0x01028cb0) before executing components.
// Overridden with a strong definition in acnh_perf_hooks.c for actor phase throttling.
bool acnh_perf_should_skip_actor_phase(const uint8_t *mem, uint64_t actor_va, uint32_t phase);

// ---- 1. Actor::executePhase (0x01028cb0) & ActorComponentList::exec (0x01032970)
void hle_game_01028cb0(Cpu *c);
void hle_game_01032970(Cpu *c);

// ---- 2. sead::FixedSizeJQ::run (0x029b6550) & sead::Worker::proc_ (0x029b7460)
void hle_game_029b6550(Cpu *c);
void hle_game_029b7460(Cpu *c);

// ---- 3. sead::MethodTreeNode::callRec (0x0297a220) & call (0x0297a1d0)
void hle_game_0297a220(Cpu *c);
void hle_game_0297a1d0(Cpu *c);

// ---- 4. agl::lyr::RenderStep::execute (0x02a26100)
void hle_game_02a26100(Cpu *c);

// ---- 5. lp::Utl::StateMachine::execute (0x02f06900)
void hle_game_02f06900(Cpu *c);

#ifdef __cplusplus
}
#endif
