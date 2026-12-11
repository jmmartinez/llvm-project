//===- AMDGPUSQTTMarkerDefs.h - AMDGPU SQTT marker definitions --*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Definitions shared between the AMDGPU backend, the IR verifier, clang and
/// the tools that read the SQTT event table of a binary: the event kinds of the
/// \c llvm.amdgcn.sqtt.event intrinsic (part of the IR operand format) and the
/// names of the sections and symbols that make up the table.
///
//===----------------------------------------------------------------------===//

#ifndef LLVM_SUPPORT_AMDGPUSQTTMARKERDEFS_H
#define LLVM_SUPPORT_AMDGPUSQTTMARKERDEFS_H

#include "llvm/ADT/StringRef.h"
#include <cstdint>

namespace llvm {
namespace sqtt {

enum class EventType {
  FunctionEntry,
  FunctionExit,
  UserEntry,
  UserExit,
  SetEventTableBase,
  End,
  Begin = FunctionEntry,
};

inline constexpr StringLiteral EventsTableSection = "__sqtt_events";
inline constexpr StringLiteral DataTableSectionPrefix = "__sqtt_data_v";
inline constexpr StringLiteral EventsTableCUStart = "sqtt_events_cu_base";

constexpr uint32_t SectionBase = 0xffffffff;

constexpr uint32_t FormatVersion = 1;

} // namespace sqtt
} // namespace llvm

#endif
