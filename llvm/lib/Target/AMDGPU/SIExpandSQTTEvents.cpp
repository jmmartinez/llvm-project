//===- SIExpandSQTTEvents.cpp - Expand the SQTT event pseudos -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
/// \file
/// Expand SQTT_EVENT and SQTT_EVENT_IMM into an s_ttracedata or an
/// s_ttracedata_imm that is pointed by a block label "sqtt_event.{event_id}",
/// so that its address can be recovered.
///
/// The event is conditional: it uses SCC, and the s_ttracedata is moved to its
/// own block and skipped when SCC is not set:
///
///   s_cbranch_scc0 .Lcont
///   .Lsqtt_event.N:
///   s_ttracedata
///   .Lcont:
///
/// SCC is not modified, so consecutive events can share the same condition.
///
/// This runs after register allocation and before the passes that depend on
/// the final control flow and on the final instruction sequence (waitcnt
/// insertion, hazard recognizer, branch relaxation).
//
//===----------------------------------------------------------------------===//

#include "AMDGPU.h"
#include "GCNSubtarget.h"
#include "SIInstrInfo.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/MCContext.h"
#include "llvm/Target/AMDGPU/SQTTEvent.h"

using namespace llvm;

#define DEBUG_TYPE "si-expand-sqtt-events"

static bool isSQTTEvent(const MachineInstr &MI) {
  return MI.getOpcode() == AMDGPU::SQTT_EVENT ||
         MI.getOpcode() == AMDGPU::SQTT_EVENT_IMM;
}

static MachineInstr *buildSTTraceData(MachineInstr &MI,
                                      MachineBasicBlock &InsertMBB,
                                      MachineBasicBlock::iterator InsertPt,
                                      const SIInstrInfo &TII) {

  MachineFunction &MF = *MI.getMF();
  bool IsImm = MI.getOpcode() == AMDGPU::SQTT_EVENT_IMM;
  int64_t EventID = MI.getOperand(0).getImm();
  const DebugLoc &DL = MI.getDebugLoc();

  MachineInstr *TraceData;
  if (IsImm) {
    TraceData =
        BuildMI(InsertMBB, InsertPt, DL, TII.get(AMDGPU::S_TTRACEDATA_IMM))
            .addImm(MI.getOperand(1).getImm());
  } else {
    // m0 is implicitly used by s_ttracedata. s_ttracedata_imm encodes the
    // logged value instead.
    TraceData = BuildMI(InsertMBB, InsertPt, DL, TII.get(AMDGPU::S_TTRACEDATA));
  }
  MCSymbol *Label = MF.getContext().createBlockSymbol(
      "sqtt_event." + Twine(EventID), /*AlwaysEmit=*/true);
  TraceData->setPreInstrSymbol(MF, Label);
  return TraceData;
}

static void expandSQTTEvent(MachineInstr &MI, const SIInstrInfo &TII) {
  MachineBasicBlock &MBB = *MI.getParent();
  MachineFunction &MF = *MBB.getParent();
  const DebugLoc &DL = MI.getDebugLoc();

  const MachineOperand *SCCUse =
      MI.findRegisterUseOperand(AMDGPU::SCC, /*TRI=*/nullptr);
  bool KillsSCC = SCCUse->isKill();

  // Split the block after the event:
  //   MBB:      ...; branch over the event
  //   TraceBB:  s_ttracedata
  //   ContBB:   the instructions after the event
  MachineBasicBlock *TraceBB = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
  MachineBasicBlock *ContBB = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
  MachineFunction::iterator InsertPos = std::next(MBB.getIterator());
  MF.insert(InsertPos, TraceBB);
  MF.insert(InsertPos, ContBB);

  ContBB->splice(ContBB->begin(), &MBB, std::next(MI.getIterator()), MBB.end());
  ContBB->transferSuccessorsAndUpdatePHIs(&MBB);
  MBB.addSuccessor(TraceBB);
  MBB.addSuccessor(ContBB);
  TraceBB->addSuccessor(ContBB);

  MachineInstr *Branch =
      BuildMI(MBB, MI, DL, TII.get(AMDGPU::S_CBRANCH_SCC0)).addMBB(ContBB);
  if (KillsSCC)
    Branch->findRegisterUseOperand(AMDGPU::SCC, /*TRI=*/nullptr)->setIsKill();

  buildSTTraceData(MI, *TraceBB, TraceBB->end(), TII);

  MI.eraseFromParent();

  const SIRegisterInfo &TRI = TII.getRegisterInfo();
  LivePhysRegs LiveRegs(TRI);
  computeAndAddLiveIns(LiveRegs, *ContBB);
  computeAndAddLiveIns(LiveRegs, *TraceBB);
}

static bool expandSQTTEvents(MachineFunction &MF) {
  const Module *M = MF.getFunction().getParent();
  if (!M->getNamedMetadata(sqtt::EventsTableMetadata))
    return false;

  SmallVector<MachineInstr *, 8> Events;
  for (MachineBasicBlock &MBB : MF)
    for (MachineInstr &MI : MBB)
      if (isSQTTEvent(MI))
        Events.push_back(&MI);

  if (Events.empty())
    return false;

  const SIInstrInfo &TII = *MF.getSubtarget<GCNSubtarget>().getInstrInfo();
  for (MachineInstr *MI : Events)
    expandSQTTEvent(*MI, TII);
  return true;
}

namespace {
class SIExpandSQTTEventsLegacy : public MachineFunctionPass {
public:
  static char ID;

  SIExpandSQTTEventsLegacy() : MachineFunctionPass(ID) {}

  bool runOnMachineFunction(MachineFunction &MF) override {
    return expandSQTTEvents(MF);
  }
};
} // namespace

INITIALIZE_PASS(SIExpandSQTTEventsLegacy, DEBUG_TYPE, "SI expand SQTT events",
                false, false)

char SIExpandSQTTEventsLegacy::ID = 0;

FunctionPass *llvm::createSIExpandSQTTEventsPass() {
  return new SIExpandSQTTEventsLegacy();
}

PreservedAnalyses
SIExpandSQTTEventsPass::run(MachineFunction &MF,
                            MachineFunctionAnalysisManager &) {
  if (!expandSQTTEvents(MF))
    return PreservedAnalyses::all();
  return getMachineFunctionPassPreservedAnalyses();
}
