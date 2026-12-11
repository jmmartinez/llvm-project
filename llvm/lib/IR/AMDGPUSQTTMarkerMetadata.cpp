//===- AMDGPUSQTTMarkerMetadata.cpp - SQTT marker metadata ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/IR/AMDGPUSQTTMarkerMetadata.h"
#include "llvm/ADT/Twine.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Metadata.h"

using namespace llvm;
using namespace llvm::sqtt;

static MDNode *eventToMetadata(const Event &E, LLVMContext &Ctx) {
  auto *IntTy = Type::getInt32Ty(Ctx);
  Metadata *TypeMD = ConstantAsMetadata::get(
      ConstantInt::get(IntTy, static_cast<uint32_t>(E.getType())));
  Metadata *PayloadMD;
  if (E.isSetEventTableBase())
    PayloadMD = ConstantAsMetadata::get(ConstantInt::get(IntTy, E.getIndex()));
  else
    PayloadMD = MDString::get(Ctx, E.getPayload());
  return MDNode::get(Ctx, {TypeMD, PayloadMD});
}

static Event eventFromMetadata(const MDNode *Node) {
  auto *TypeCI = mdconst::extract<ConstantInt>(Node->getOperand(0));
  EventType Type = static_cast<EventType>(TypeCI->getZExtValue());

  if (Type == EventType::SetEventTableBase) {
    auto *Index = mdconst::extract<ConstantInt>(Node->getOperand(1));
    return {Type, static_cast<uint32_t>(Index->getZExtValue())};
  }

  StringRef Payload = cast<MDString>(Node->getOperand(1))->getString();
  return {Type, Payload};
}

static std::optional<std::string> verifyEventMetadata(const MDNode *Node) {
  if (!Node || Node->getNumOperands() != 2)
    return "SQTT event metadata must be a 2-operand node";

  auto *TypeCI = mdconst::dyn_extract<ConstantInt>(Node->getOperand(0));
  if (!TypeCI)
    return "SQTT event type must be an integer";

  uint64_t TypeVal = TypeCI->getZExtValue();
  if (TypeVal < static_cast<uint64_t>(EventType::Begin) ||
      TypeVal >= static_cast<uint64_t>(EventType::End))
    return ("unknown SQTT event type " + Twine(TypeVal)).str();

  if (TypeVal == static_cast<uint64_t>(EventType::SetEventTableBase)) {
    if (!mdconst::dyn_extract<ConstantInt>(Node->getOperand(1)))
      return "SQTT SetEventTableBase payload must be an integer";
  } else if (!isa<MDString>(Node->getOperand(1))) {
    return "SQTT event payload must be a string";
  }
  return std::nullopt;
}

std::optional<std::string> sqtt::verifyEventRecordMetadata(const Metadata *MD) {
  auto *Node = dyn_cast<MDNode>(MD);
  if (!Node)
    return "SQTT event metadata must be a node";
  if (Node->getNumOperands() == 0)
    return "SQTT event metadata must not be empty";

  // A record with one event is just that event, which holds its type in the
  // first operand.
  if (!isa<MDNode>(Node->getOperand(0)))
    return verifyEventMetadata(Node);

  for (const MDOperand &Op : Node->operands())
    if (std::optional<std::string> Err =
            verifyEventMetadata(dyn_cast<MDNode>(Op)))
      return Err;
  return std::nullopt;
}

EventRecord sqtt::eventRecordFromMetadata(const Metadata *MD) {
  assert(!verifyEventRecordMetadata(MD) && "malformed SQTT event metadata");
  auto *Node = cast<MDNode>(MD);
  if (!isa<MDNode>(Node->getOperand(0)))
    return {{eventFromMetadata(Node)}};

  SmallVector<Event, 4> Events;
  for (const MDOperand &Op : Node->operands())
    Events.push_back(eventFromMetadata(cast<MDNode>(Op)));
  return {Events};
}

MDNode *sqtt::toMetadata(const EventRecord &R, LLVMContext &Ctx) {
  if (R.size() == 1)
    return eventToMetadata(R.events().front(), Ctx);

  SmallVector<Metadata *, 4> Ops;
  for (const Event &Ev : R.events())
    Ops.push_back(eventToMetadata(Ev, Ctx));

  return MDNode::get(Ctx, Ops);
}
