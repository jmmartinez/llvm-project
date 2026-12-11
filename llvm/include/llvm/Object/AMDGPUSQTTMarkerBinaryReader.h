//===- AMDGPUSQTTMarkerBinaryReader.h - Read SQTT markers -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Decode the SQTT marker tables of an AMDGPU object file or linked image.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_OBJECT_AMDGPUSQTTMARKERBINARYREADER_H
#define LLVM_OBJECT_AMDGPUSQTTMARKERBINARYREADER_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/AMDGPUSQTTMarkerDefs.h"
#include "llvm/Support/Error.h"
#include <cstdint>
#include <vector>

namespace llvm {
namespace object {
class ObjectFile;
} // namespace object

namespace AMDGPU {
namespace SQTT {

/// A record decoded from a binary, with the address of its s_ttracedata.
class BinarySQTTRecord : public EventRecord {
  uint64_t TTraceDataAddress;

public:
  BinarySQTTRecord(ArrayRef<Event> Events, uint64_t TTraceDataAddress)
      : EventRecord(Events), TTraceDataAddress(TTraceDataAddress) {}
  uint64_t getTTraceDataAddress() const { return TTraceDataAddress; }
};

LLVM_ABI Expected<std::vector<BinarySQTTRecord>>
parseBinarySQTTRecords(const object::ObjectFile &O);

} // namespace SQTT
} // namespace AMDGPU
} // namespace llvm

#endif
