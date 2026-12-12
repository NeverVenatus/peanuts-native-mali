# [MALI-EXT] The fork's native side for the stock Mali driver (dm/mali_ext): software and GPU BCn decode, GPU ASTC encode, the colour grade, crumbs, ZeroFG frame generation.
# Included once by CMakeLists.txt after GFX_C is made; the upstream file only names MALI_EXT_INCLUDES and the NX_ZEROFG definition / library where it builds a target.
set(MALI_EXT ${ROOT}/dm/mali_ext)
set(BC_DECODER_DIR ${ROOT}/dm/peanuts/third_party/bc_decoder)
set(MALI_EXT_INCLUDES ${MALI_EXT} ${BC_DECODER_DIR} ${GFX}/vk_android)

# Software BCn decoder for Mali staging (vka_bc_dec.cpp, dm/peanuts/third_party/bc_decoder) and the C sources of dm/mali_ext
file(GLOB MALI_EXT_C CONFIGURE_DEPENDS ${MALI_EXT}/*.c)
list(APPEND GFX_C ${MALI_EXT_C} ${BC_DECODER_DIR}/bc_decoder.cpp ${MALI_EXT}/vka_bc_dec.cpp)
set_source_files_properties(${MALI_EXT_C} PROPERTIES COMPILE_OPTIONS -O2)   # the replay's own files are -O2 too (CMakeLists.txt VKA_C)

option(NX_ZEROFG "ZeroFG frame generation (Apache-2.0 OR GPL-2.0-or-later)" ON)
if(NX_ZEROFG)
  set(ZEROFG_PREBUILT_SHADERS ON CACHE BOOL "" FORCE)
  set(ZEROFG_VULKAN_HEADERS_DIR "${TP}/vulkan-headers/include" CACHE PATH "" FORCE)
  add_subdirectory(${ROOT}/dm/peanuts/third_party/zerofg ${CMAKE_CURRENT_BINARY_DIR}/zerofg_build)
  target_compile_options(zerofg PRIVATE -O2 -w -fvisibility=hidden)
  list(APPEND GFX_C ${MALI_EXT}/vka_zerofg.cpp)
endif()
