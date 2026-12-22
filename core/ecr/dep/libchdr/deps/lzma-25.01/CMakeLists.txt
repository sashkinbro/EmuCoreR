add_library(chdr-lzma STATIC
  include/LzmaDec.h
  src/LzmaDec.c
)

set_target_properties(chdr-lzma PROPERTIES POSITION_INDEPENDENT_CODE ON)
