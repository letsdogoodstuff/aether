# ozz-animation 0.17.0, MIT: samples and blends skeletal animation. Pinned like cmake/dependencies.cmake. Only what turns raw keys
# into runtime clips and plays them is built; its importers, tools, samples and bundled libraries are not.
aether_fetch(ozz guillaumeblanc/ozz-animation 744eb9d99f606eda849acb0b1204f7a3dc20bca1
  a29a8a014b571487d9a6dabebeed57627fc19bf1f0ebf531b0c76384840c3b74)
set(ozz_src ${ozz_SOURCE_DIR}/src)
add_library(aether_ozz STATIC
  ${ozz_src}/base/memory/allocator.cc ${ozz_src}/base/platform.cc ${ozz_src}/base/log.cc ${ozz_src}/base/containers/string_archive.cc
  ${ozz_src}/base/encode/group_varint.cc ${ozz_src}/base/io/archive.cc ${ozz_src}/base/io/stream.cc ${ozz_src}/base/maths/simd_math.cc
  ${ozz_src}/base/maths/math_archive.cc ${ozz_src}/base/maths/soa_math_archive.cc ${ozz_src}/base/maths/simd_math_archive.cc
  ${ozz_src}/animation/runtime/animation.cc ${ozz_src}/animation/runtime/blending_job.cc ${ozz_src}/animation/runtime/local_to_model_job.cc
  ${ozz_src}/animation/runtime/sampling_job.cc ${ozz_src}/animation/runtime/skeleton.cc
  ${ozz_src}/animation/offline/raw_animation.cc ${ozz_src}/animation/offline/raw_animation_utils.cc ${ozz_src}/animation/offline/animation_builder.cc
  ${ozz_src}/animation/offline/raw_skeleton.cc ${ozz_src}/animation/offline/skeleton_builder.cc)
target_include_directories(aether_ozz SYSTEM PUBLIC ${ozz_SOURCE_DIR}/include PRIVATE ${ozz_src})
# Optimised in every build: its vector maths is written out in scalars for ARM and is some ten times slower without.
target_compile_options(aether_ozz PRIVATE -w $<$<CONFIG:Debug>:-O2>)
# On x64 the library would take the processor's estimate of 1/x, good to 12 bits, where it divides on ARM: a stepped key came out as
# 1.99976 instead of 2, and turns up to 0.0012 beside those of the Mac. With its own exact maths, 740,352 numbers of a probe were the
# same on both, bit for bit. It costs about half a microsecond for a figure of 64 joints in two clips (4.0 to 4.3 us, not 3.2 to 3.8).
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64|ARM64")
  target_compile_definitions(aether_ozz PUBLIC OZZ_BUILD_SIMD_REF)
endif()
