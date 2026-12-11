add_llvm_component_library(LLVMAMDGPUSQTT
  Event.cpp

  LINK_COMPONENTS
  Support
  Object

  ADD_TO_COMPONENT
  AMDGPU
  )
