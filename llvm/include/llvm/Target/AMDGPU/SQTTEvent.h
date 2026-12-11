//===- SQTTEvent.h - AMDGPU SQTT event metadata -----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// SQTT event metadata shared by the AMDGPU backend.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_TARGET_AMDGPU_SQTTEVENT_H
#define LLVM_TARGET_AMDGPU_SQTTEVENT_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/AMDGPUSQTTMarkerDefs.h"
#include "llvm/Support/Error.h"
#include <cstdint>
#include <vector>

namespace llvm {
class LLVMContext;
class Metadata;
class MDNode;
namespace object {
class ObjectFile;
} // namespace object

namespace sqtt {

class BinarySQTTRecord;

/// A record decoded from a binary, with the address of its s_ttracedata.
class BinarySQTTRecord : public EventRecord {
  uint64_t TTraceDataAddress;

public:
  BinarySQTTRecord(ArrayRef<Event> Events, uint64_t TTraceDataAddress)
      : EventRecord(Events), TTraceDataAddress(TTraceDataAddress) {}
  uint64_t getTTraceDataAddress() const { return TTraceDataAddress; }
};

/// Conversion to and from the metadata operand of llvm.amdgcn.sqtt.event.
LLVM_ABI MDNode *toMetadata(const EventRecord &R, LLVMContext &Ctx);
LLVM_ABI EventRecord eventRecordFromMetadata(Metadata *MD);

LLVM_ABI Expected<std::vector<BinarySQTTRecord>>
parseBinarySQTTRecords(const object::ObjectFile &O);

} // namespace sqtt
} // namespace llvm

#endif
