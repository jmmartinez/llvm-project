; RUN: llc -mtriple=amdgpu9.00-amd-amdhsa -mcpu=gfx900 --start-after=amdgpu-sqtt-lower -filetype=obj < %s -o /dev/null

; The module is the output of amdgpu-sqtt-lower: the event table is built and
; each event has its record ID. The llvm.amdgcn.sqtt.event call with ID 1 does not exist,
; so its label is not emitted in the backend. Check that the object still can be emitted.

@sqtt_events_cu_base = private constant [2 x ptr] [ptr @sqtt.record.0, ptr @sqtt.record.1], section "__sqtt_events"
@.Lsqtt_event.0 = available_externally constant ptr poison
@sqtt.record.0 = private constant <{ ptr, i16, i16 }> <{ ptr @.Lsqtt_event.0, i16 0, i16 0 }>, section "__sqtt_data_v1"
@.Lsqtt_event.1 = available_externally constant ptr poison
@sqtt.record.1 = private constant <{ ptr, i16, i16 }> <{ ptr @.Lsqtt_event.1, i16 0, i16 0 }>, section "__sqtt_data_v1"

define amdgpu_kernel void @k() {
  call void @llvm.amdgcn.sqtt.event(metadata !{i32 2, !"a"}, i32 0, i32 0, i1 true)
  ret void
}
