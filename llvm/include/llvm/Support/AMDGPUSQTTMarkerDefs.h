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

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace llvm {
namespace AMDGPU {
namespace SQTT {

enum class EventType {
  FunctionEntry,
  FunctionExit,
  UserEntry,
  UserExit,
  SetEventTableBase,
  End,
  Begin = FunctionEntry,
};

/// The event type encoded by \p Raw, or nullopt if it is not a valid one.
constexpr std::optional<EventType> toEventType(uint64_t Raw) {
  if (Raw >= static_cast<uint64_t>(EventType::Begin) &&
      Raw < static_cast<uint64_t>(EventType::End))
    return static_cast<EventType>(Raw);
  return std::nullopt;
}

inline constexpr StringLiteral EventsTableSection = "__sqtt_events";
inline constexpr StringLiteral DataTableSectionPrefix = "__sqtt_data_v";
inline constexpr StringLiteral EventsTableCUStart = "sqtt_events_cu_base";
inline constexpr StringLiteral EventLabelPrefix = ".Lsqtt_event.";

constexpr uint32_t SectionBase = 0xffffffff;

constexpr uint32_t FormatVersion = 1;

/// One event of a record. The payload is a name for the entry and exit events
/// and an index of the event table for SetEventTableBase.
class Event {
  EventType Type;
  union {
    StringRef StringPayload;
    uint32_t IntPayload;
  };

public:
  static constexpr bool hasStringPayload(EventType Type) {
    switch (Type) {
    case EventType::FunctionEntry:
    case EventType::FunctionExit:
    case EventType::UserEntry:
    case EventType::UserExit:
      return true;
    default:
      return false;
    }
  }

  Event(EventType Type, StringRef Payload)
      : Type(Type), StringPayload(Payload) {
    assert(hasStringPayload(Type));
  }
  Event(EventType Type, uint32_t Payload) : Type(Type), IntPayload(Payload) {
    assert(!hasStringPayload(Type));
  }

  EventType getType() const { return Type; }
  bool isSetEventTableBase() const {
    return Type == EventType::SetEventTableBase;
  }
  StringRef getPayload() const { return StringPayload; }
  uint32_t getIndex() const { return IntPayload; }
};

/// The events emitted together by one s_ttracedata.
class EventRecord {
  SmallVector<Event, 4> Events;

public:
  EventRecord(ArrayRef<Event> Events) : Events(Events) {}
  ArrayRef<Event> events() const { return Events; }
  size_t size() const { return Events.size(); }
};

} // namespace SQTT
} // namespace AMDGPU
} // namespace llvm

#endif
