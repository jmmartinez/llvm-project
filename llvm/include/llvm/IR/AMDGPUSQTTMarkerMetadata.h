//===- AMDGPUSQTTMarkerMetadata.h - SQTT marker metadata --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The encoding of an SQTT event record as the metadata operand of
/// llvm.amdgcn.sqtt.event: an event is the node {i32 type, payload}, where the
/// payload is a string, or an integer for SetEventTableBase. A record with one
/// event is that node itself, otherwise it is a node with one event node per
/// operand.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_IR_AMDGPUSQTTMARKERMETADATA_H
#define LLVM_IR_AMDGPUSQTTMARKERMETADATA_H

#include "llvm/Support/AMDGPUSQTTMarkerDefs.h"
#include <optional>
#include <string>

namespace llvm {
class LLVMContext;
class MDNode;
class Metadata;

namespace AMDGPU {
namespace SQTT {

LLVM_ABI MDNode *toMetadata(const EventRecord &R, LLVMContext &Ctx);

/// Returns a description of the first problem of \p MD as an event record, or
/// std::nullopt if it is well formed.
LLVM_ABI std::optional<std::string>
verifyEventRecordMetadata(const Metadata *MD);

/// Decodes a record. \p MD must be well formed.
LLVM_ABI EventRecord eventRecordFromMetadata(const Metadata *MD);

} // namespace SQTT
} // namespace AMDGPU
} // namespace llvm

#endif
