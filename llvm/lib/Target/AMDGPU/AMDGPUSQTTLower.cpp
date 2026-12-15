//===- AMDGPUSQTTLower.cpp ------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Optimize llvm.amdgcn.sqtt.event uses and allocate unique event IDs.
//
//===----------------------------------------------------------------------===//

#include "AMDGPU.h"
#include "AMDGPUTargetMachine.h"
#include "GCNSubtarget.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/IR/AMDGPUSQTTMarkerMetadata.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/IntrinsicsAMDGPU.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/Casting.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include <algorithm>

#define DEBUG_TYPE "amdgpu-sqtt-lower"

using namespace llvm;

namespace {

auto intrinsic_users(Function &F) {
  return map_range(F.users(), CastTo<IntrinsicInst>);
}

static bool isEvent(const Instruction &I) {
  const IntrinsicInst *II = dyn_cast<IntrinsicInst>(&I);
  return II && II->getIntrinsicID() == Intrinsic::amdgcn_sqtt_event;
}

// Do not move events across these kinds of instructions.
static bool isEventFence(const Instruction &I) {
  return I.mayHaveSideEffects();
}

static MDNode *getEventMetadata(const Instruction &I) {
  assert(isEvent(I));
  const IntrinsicInst *II = cast<IntrinsicInst>(&I);
  return cast<MDNode>(
      cast<MetadataAsValue>(II->getArgOperand(0))->getMetadata());
}

// Place GV in the section \p Name as a non-allocatable section (no SHF_ALLOC,
// SHF_WRITE, ...): !metadata_section_kind makes the section kind 'metadata'.
static void setMetadataSection(GlobalVariable &GV, Twine Name) {
  GV.setSection(Name.str());
  GV.setMetadata(LLVMContext::MD_metadata_section_kind,
                 MDNode::get(GV.getContext(), {}));
}

static SmallVector<AMDGPU::SQTT::EventRecord>
assignEventIDs(Module &M, Function &SQTTEventFun) {
  FunctionType *FT = SQTTEventFun.getFunctionType();
  Type *IdTy = FT->getParamType(1);

  SmallVector<AMDGPU::SQTT::EventRecord> Records;

  for (IntrinsicInst *II : intrinsic_users(SQTTEventFun)) {
    Use &EventIdOperand = II->getArgOperandUse(1);
    EventIdOperand.set(ConstantInt::get(IdTy, Records.size()));
    Records.push_back(
        AMDGPU::SQTT::eventRecordFromMetadata(getEventMetadata(*II)));

    // Later transforms must not create copies of the event, which would
    // break the event ID uniqueness.
    II->setCannotDuplicate();
  }

  return Records;
}

static bool needsEventTableSection(
    const SmallVectorImpl<AMDGPU::SQTT::EventRecord> &Records) {
  for (const AMDGPU::SQTT::EventRecord &Record : Records)
    for (const AMDGPU::SQTT::Event &Event : Record.events())
      if (Event.isSetEventTableBase() &&
          Event.getIndex() == AMDGPU::SQTT::SectionBase)
        return true;
  return false;
}

static void materializeEventTable(
    Module &M, const SmallVectorImpl<AMDGPU::SQTT::EventRecord> &Records) {
  LLVMContext &C = M.getContext();
  const DataLayout &DL = M.getDataLayout();

  Type *I16 = IntegerType::get(C, 16);
  Type *I32 = IntegerType::get(C, 32);
  Type *Pointer = PointerType::get(C, 0);

  unsigned PointerSize = DL.getTypeAllocSize(Pointer).getFixedValue();

  SmallVector<Constant *> RecordGVs;
  StringMap<GlobalVariable *> Strings;

  const std::string DataSectionName = (AMDGPU::SQTT::DataTableSectionPrefix +
                                       Twine(AMDGPU::SQTT::FormatVersion))
                                          .str();

  ArrayType *TableTy = ArrayType::get(Pointer, Records.size());
  GlobalVariable *EventTable = new GlobalVariable(
      M, TableTy, true, GlobalValue::PrivateLinkage, PoisonValue::get(TableTy),
      AMDGPU::SQTT::EventsTableCUStart, nullptr,
      llvm::GlobalValue::NotThreadLocal, 0);
  EventTable->setAlignment(Align(1));
  setMetadataSection(*EventTable, AMDGPU::SQTT::EventsTableSection);
  appendToUsed(M, {EventTable});

  // Declaration of the linker-defined symbol that marks the start of the
  // AMDGPU::SQTT::EventsTableSection section.
  GlobalVariable *SectionBaseGV = nullptr;
  if (needsEventTableSection(Records)) {
    SectionBaseGV = new GlobalVariable(
        M, Pointer, /*isConstant=*/false, GlobalValue::ExternalLinkage, nullptr,
        Twine("__start_") + AMDGPU::SQTT::EventsTableSection, nullptr,
        GlobalValue::NotThreadLocal, 0);
    SectionBaseGV->setVisibility(GlobalValue::HiddenVisibility);
    setMetadataSection(*SectionBaseGV, AMDGPU::SQTT::EventsTableSection);
  }

  for (auto [Id, Record] : enumerate(Records)) {
    // emit {ptr to label, i16 count, [type, payload_string]+}

    // Label is a pointer to the start of the event record. This is emitted by
    // the backend.
    GlobalVariable *Label = new GlobalVariable(
        M, Pointer, true, GlobalValue::AvailableExternallyLinkage,
        PoisonValue::get(Pointer), AMDGPU::SQTT::EventLabelPrefix + Twine(Id),
        nullptr, llvm::GlobalValue::NotThreadLocal, 0);

    Constant *Count = ConstantInt::get(I16, Record.size());

    SmallVector<Constant *> Fields = {Label, Count};
    for (const AMDGPU::SQTT::Event &Event : Record.events()) {
      Constant *EventType =
          ConstantInt::get(I16, static_cast<uint16_t>(Event.getType()));
      Fields.push_back(EventType);

      if (Event.isSetEventTableBase()) {
        if (Event.getIndex() == AMDGPU::SQTT::SectionBase) {
          // The start of the whole (linked) event table section: the linker
          // defines __start_<section> for sections with a C identifier name.
          Fields.push_back(SectionBaseGV);
        } else {
          Fields.push_back(ConstantExpr::getPtrAdd(
              EventTable,
              ConstantInt::get(I32, PointerSize * Event.getIndex())));
        }
      } else {
        auto [It, Inserted] = Strings.try_emplace(Event.getPayload(), nullptr);
        if (Inserted) {
          Constant *StrConst = ConstantDataArray::getString(
              M.getContext(), Event.getPayload(), true);
          GlobalVariable *PayloadGV = new GlobalVariable(
              M, StrConst->getType(), true, GlobalValue::PrivateLinkage,
              StrConst, "sqtt.str" + Twine(Strings.size()), nullptr,
              llvm::GlobalValue::NotThreadLocal, 0);
          PayloadGV->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
          setMetadataSection(*PayloadGV, DataSectionName);
          It->second = PayloadGV;
        }

        GlobalVariable *Payload = It->second;
        Fields.push_back(Payload);
      }
    }

    Constant *RecordInit = ConstantStruct::getAnon(Fields, true);
    GlobalVariable *RecordGV = new GlobalVariable(
        M, RecordInit->getType(), true, GlobalValue::PrivateLinkage, RecordInit,
        "sqtt.record." + Twine(Id), nullptr, llvm::GlobalValue::NotThreadLocal,
        0);
    setMetadataSection(*RecordGV, DataSectionName);
    RecordGVs.push_back(RecordGV);
  }

  Constant *Init = ConstantArray::get(TableTy, RecordGVs);
  EventTable->setInitializer(Init);
}

static bool isStartAndEndEvents(const AMDGPU::SQTT::Event &Start,
                                const AMDGPU::SQTT::Event &End) {
  switch (Start.getType()) {
  case AMDGPU::SQTT::EventType::FunctionEntry:
    return End.getType() == AMDGPU::SQTT::EventType::FunctionExit &&
           End.getPayload() == Start.getPayload();
  case AMDGPU::SQTT::EventType::UserEntry:
    return End.getType() == AMDGPU::SQTT::EventType::UserExit &&
           End.getPayload() == Start.getPayload();
  default:
    return false;
  }
}

// Drop the set table base events that do not change the table base in effect
// (\p IncomingBase) and the entry events that are immediately followed by their
// exit.
static void simplifyEvents(SmallVectorImpl<AMDGPU::SQTT::Event> &Events,
                           uint32_t IncomingBase) {
  if (Events.size() < 1)
    return;

  std::optional<uint32_t> OutIndex = std::nullopt;
  auto LastSet = find_if(
      reverse(Events), std::mem_fn(&AMDGPU::SQTT::Event::isSetEventTableBase));
  if (LastSet != Events.rend() && LastSet->getIndex() != IncomingBase) {
    OutIndex = LastSet->getIndex();
  }

  // Keep a single set event table base event in the last position
  Events.erase(
      remove_if(Events, std::mem_fn(&AMDGPU::SQTT::Event::isSetEventTableBase)),
      Events.end());
  if (OutIndex)
    Events.push_back(AMDGPU::SQTT::Event(
        AMDGPU::SQTT::EventType::SetEventTableBase, *OutIndex));

  unsigned I = 0;
  unsigned Size = Events.size();
  while (I + 1 < Size) {
    if (isStartAndEndEvents(Events[I], Events[I + 1])) {
      Events.erase(Events.begin() + I, Events.begin() + I + 2);
      Size -= 2;
      if (I > 0)
        --I;
    } else {
      ++I;
    }
  }
}

static void
removeRedundantEvents(const IntrinsicInst &First,
                      SmallVectorImpl<AMDGPU::SQTT::Event> &Events) {
  // The table base of the first event is the offset in effect when the merged
  // event starts. AMDGPU::SQTT::SectionBase means the event is not CU-local.
  uint32_t IncomingIndex =
      cast<ConstantInt>(First.getArgOperand(2))->getZExtValue();

  simplifyEvents(Events, IncomingIndex);
}

static void combineEvents(const AMDGPUTargetMachine &TM,
                          Function &SQTTEventFun) {
  // The option is in units of TCC_Basic; convert it to the cost domain.
  const InstructionCost CombineEventsThreshold =
      TM.getCLOpts().sqtt_combine_events_threshold *
      TargetTransformInfo::TCC_Basic;
  LLVMContext &C = SQTTEventFun.getContext();
  MapVector<BasicBlock *, unsigned> IntrinsicBlocks;
  for (IntrinsicInst *II : intrinsic_users(SQTTEventFun))
    ++IntrinsicBlocks[II->getParent()];

  for (auto &[BB, IntrinsicCount] : IntrinsicBlocks) {
    if (IntrinsicCount < 2)
      continue;

    const TargetTransformInfo &TTI =
        TM.getTargetTransformInfo(*BB->getParent());

    Instruction *First = &*find_if(*BB, isEvent);
    SmallVector<Instruction *> ToMerge = {First};

    auto DoMerge = [&]() {
      if (ToMerge.size() < 2)
        return;

      IntrinsicInst &First = cast<IntrinsicInst>(*ToMerge.front());

      SmallVector<AMDGPU::SQTT::Event> Events;
      Events.reserve(ToMerge.size());
      for (Instruction *I : ToMerge) {
        MDNode *MD = getEventMetadata(*I);
        append_range(Events,
                     AMDGPU::SQTT::eventRecordFromMetadata(MD).events());
      }

      removeRedundantEvents(First, Events);

      if (Events.empty()) {
        for_each(ToMerge, std::mem_fn(&Instruction::eraseFromParent));
        return;
      }

      AMDGPU::SQTT::EventRecord Record(Events);
      First.setArgOperand(
          0, MetadataAsValue::get(C, AMDGPU::SQTT::toMetadata(Record, C)));
      for_each(drop_begin(ToMerge), std::mem_fn(&Instruction::eraseFromParent));
    };

    unsigned IntrinsicsAfterCur = IntrinsicCount - 1;
    while (IntrinsicsAfterCur > 0) {
      Instruction *LastSeen = ToMerge.back();
      Instruction *Next = &*std::find_if(LastSeen->getNextNode()->getIterator(),
                                         BB->end(), isEvent);

      InstructionCost Latency = 0;
      for (auto It = LastSeen->getNextNode()->getIterator(),
                End = Next->getIterator();
           Latency < CombineEventsThreshold && It != End; ++It) {
        const Instruction &I = *It;
        if (isEventFence(I))
          Latency = CombineEventsThreshold;
        else
          Latency +=
              TTI.getInstructionCost(&*It, TargetTransformInfo::TCK_Latency);
      }

      if (Latency < CombineEventsThreshold) {
        ToMerge.push_back(Next);
      } else {
        DoMerge();
        ToMerge = {Next};
      }
      --IntrinsicsAfterCur;
    }
    DoMerge();
  }
}

static bool canBeCalledFromOutsideTheCU(const Function &F) {
  return !F.hasLocalLinkage() ||
         F.hasAddressTaken(nullptr, /*IgnoreCallbackUses=*/true,
                           /*IgnoreAssumeLikeCalls=*/true,
                           /*IgnoreLLVMUsed=*/true);
}

static CallInst *insertSetEventTableBase(Instruction &InsertBefore,
                                         uint32_t Index, bool IsCULocal) {
  IRBuilder<> Builder(&InsertBefore);
  LLVMContext &C = Builder.getContext();
  AMDGPU::SQTT::EventRecord Record(
      AMDGPU::SQTT::Event(AMDGPU::SQTT::EventType::SetEventTableBase, Index));
  Metadata *EventMD = AMDGPU::SQTT::toMetadata(Record, C);
  // AMDGPU::SQTT::SectionBase means non-CU-local, otherwise the table base is
  // 0.
  Value *Base = Builder.getInt32(IsCULocal ? 0 : AMDGPU::SQTT::SectionBase);
  Value *Args[] = {MetadataAsValue::get(C, EventMD),
                   /*ID=*/Builder.getInt32(0), Base, Builder.getTrue()};
  return Builder.CreateIntrinsicWithoutFolding(Intrinsic::amdgcn_sqtt_event,
                                               Args);
}

static CallInst *setEventTableToCUBase(Instruction &InsertBefore) {
  return insertSetEventTableBase(InsertBefore, /*Index=*/0,
                                 /*IsCULocal=*/false);
}

static CallInst *setEventTableToSectionBase(Instruction &InsertBefore) {
  return insertSetEventTableBase(InsertBefore, AMDGPU::SQTT::SectionBase,
                                 /*IsCULocal=*/true);
}

static void insertCUBoundaryEventForFunction(Function &F) {
  BasicBlock &EntryBB = F.getEntryBlock();
  BasicBlock::iterator InsertBeforeEntry = EntryBB.getFirstNonPHIOrAlloca();
  setEventTableToCUBase(*InsertBeforeEntry);

  bool ReturnsToHost = AMDGPU::isKernel(F);
  if (ReturnsToHost)
    return;

  for (BasicBlock &BB : F) {
    ReturnInst *RI = dyn_cast<ReturnInst>(BB.getTerminator());
    if (!RI)
      continue;
    setEventTableToSectionBase(*RI);
  }
}

static void insertCUBoundaryEventForCallSite(CallInst &CI) {
  setEventTableToSectionBase(CI);
  setEventTableToCUBase(*CI.getNextNode());
}

static void insertCUBoundaryEvents(Module &M) {
  for (Function &F : M) {
    if (F.isDeclaration())
      continue;
    if (!canBeCalledFromOutsideTheCU(F))
      continue;
    insertCUBoundaryEventForFunction(F);
  }

  for (Function &F : M) {
    for (Instruction &I : make_early_inc_range(instructions(F))) {
      CallInst *CI = dyn_cast<CallInst>(&I);
      if (!CI)
        continue;
      Function *CalledFunction = CI->getCalledFunction();
      if (CalledFunction && (CalledFunction->isIntrinsic() ||
                             !canBeCalledFromOutsideTheCU(*CalledFunction)))
        continue;
      insertCUBoundaryEventForCallSite(*CI);
    }
  }
}

static Value *createHWMask(IRBuilder<> &Builder, unsigned HWRegEncoding,
                           uint32_t Mask) {
  // Computes (e.g. for SIMD_ID):
  //   %simd = call i32 @llvm.amdgcn.s.getreg(<SIMD_ID field>)
  //   %mask = lshr <SIMD mask>, %simd  (the lowest bit contains the condition)
  auto [HwregId, Offset, Width] =
      AMDGPU::Hwreg::HwregEncoding::decode(HWRegEncoding);
  unsigned MaxHWReg = 1u << Width;
  uint32_t AllEanbledMask = maskTrailingOnes<uint32_t>(MaxHWReg);
  Mask &= AllEanbledMask;

  if (Mask == AllEanbledMask)
    return Builder.getInt32(-1);

  CallInst *SIMDId = Builder.CreateIntrinsicWithoutFolding(
      Intrinsic::amdgcn_s_getreg, {}, {Builder.getInt32(HWRegEncoding)});
  // The field is MaxHWReg values wide, tell the optimizers.
  SIMDId->addRangeRetAttr(ConstantRange(APInt(32, 0), APInt(32, MaxHWReg)));

  return Builder.CreateLShr(Builder.getInt32(Mask), SIMDId);
}

static Value *createCondition(IRBuilder<> &Builder, const GCNSubtarget &ST) {
  const AMDGPUOptions &CLOpts = ST.getCLOpts();
  const std::pair<unsigned, uint32_t> Filters[] = {
      {ST.getSIMDIdHwregEncoding(), CLOpts.sqtt_simd_mask},
      {ST.getWaveIdHwregEncoding(), CLOpts.sqtt_wave_mask},
      {ST.getCUIdHwregEncoding(), CLOpts.sqtt_cu_mask},
      {ST.getWGIdHwregEncoding(), CLOpts.sqtt_wg_mask},
      {ST.getSAIdHwregEncoding(), CLOpts.sqtt_sa_mask},
  };

  Value *Bit = Builder.getInt32(1);
  for (const auto &[HWRegEncoding, Mask] : Filters) {
    Value *FilterBit = createHWMask(Builder, HWRegEncoding, Mask);
    ConstantInt *FilterBitConst = dyn_cast<ConstantInt>(FilterBit);
    if (FilterBitConst && FilterBitConst->isAllOnesValue())
      continue;
    Bit = Builder.CreateAnd(Bit, FilterBit);
  }

  return Builder.CreateICmpNE(Bit, Builder.getInt32(0), "sqtt.enabled");
}

static void addFilterConditions(const AMDGPUTargetMachine &TM,
                                Function &Intrinsic) {
  DenseMap<Function *, Value *> Conditions;
  for (IntrinsicInst *II : intrinsic_users(Intrinsic)) {
    Function *F = II->getFunction();
    auto [It, Inserted] = Conditions.try_emplace(F, nullptr);
    if (Inserted) {
      IRBuilder<> Builder(&*F->getEntryBlock().getFirstNonPHIOrAlloca());
      const GCNSubtarget &ST =
          *static_cast<const GCNSubtarget *>(TM.getSubtargetImpl(*F));
      It->second = createCondition(Builder, ST);
    }
    Value *Condition = It->second;
    II->setArgOperand(3, Condition);
  }
}

static bool run(Module &M, const AMDGPUTargetMachine &TM) {
  Function *Intrinsic =
      M.getFunction(Intrinsic::getName(Intrinsic::amdgcn_sqtt_event));

  if (!Intrinsic || Intrinsic->user_empty())
    return false;

  if (AMDGPUTargetMachine::EnableObjectLinking)
    insertCUBoundaryEvents(M);

  if (TM.getCLOpts().sqtt_combine_events_threshold > 0)
    combineEvents(TM, *Intrinsic);
  SmallVector<AMDGPU::SQTT::EventRecord> Records =
      assignEventIDs(M, *Intrinsic);
  materializeEventTable(M, Records);
  addFilterConditions(TM, *Intrinsic);
  return true;
}

class AMDGPUSQTTLowerLegacy : public ModulePass {
public:
  static char ID;

  AMDGPUSQTTLowerLegacy() : ModulePass(ID) {}

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<TargetPassConfig>();
  }

  bool runOnModule(Module &M) override;
};

} // namespace

bool AMDGPUSQTTLowerLegacy::runOnModule(Module &M) {
  auto &TPC = getAnalysis<TargetPassConfig>();
  return ::run(M, TPC.getTM<AMDGPUTargetMachine>());
}

PreservedAnalyses AMDGPUSQTTLowerPass::run(Module &M, ModuleAnalysisManager &) {
  if (!::run(M, TM))
    return PreservedAnalyses::all();
  return PreservedAnalyses::none();
}

INITIALIZE_PASS_BEGIN(AMDGPUSQTTLowerLegacy, DEBUG_TYPE, "AMDGPU SQTT lower",
                      false, false)
INITIALIZE_PASS_DEPENDENCY(TargetPassConfig)
INITIALIZE_PASS_END(AMDGPUSQTTLowerLegacy, DEBUG_TYPE, "AMDGPU SQTT lower",
                    false, false)

char AMDGPUSQTTLowerLegacy::ID = 0;

ModulePass *llvm::createAMDGPUSQTTLowerLegacyPass() {
  return new AMDGPUSQTTLowerLegacy;
}
