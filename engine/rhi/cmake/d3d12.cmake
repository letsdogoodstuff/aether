# The backend for Direct3D 12. src/shared is compiled with the internal.h of the backend, which adds what is its own.
include(${CMAKE_CURRENT_LIST_DIR}/../../../cmake/package.cmake)

# Microsoft's D3D12 runtime in the version that we are written for, which every program brings along: Windows 10 has an older one.
aether_package(AETHER_AGILITY_DIR NAME agility-sdk VERSION 1.621.0 HAS build/native/include/d3d12.h
  URL https://www.nuget.org/api/v2/package/Microsoft.Direct3D.D3D12/1.621.0
  SHA256 560fb6b1904812529fb505a71840674ec1f34bbe48fba47729170370cdaf0141)
aether_beside_programs(${AETHER_AGILITY_DIR}/build/native/bin/x64/D3D12Core.dll ${AETHER_AGILITY_DIR}/build/native/bin/x64/d3d12SDKLayers.dll IN D3D12)

add_library(aether_d3d12 INTERFACE)
target_include_directories(aether_d3d12 SYSTEM INTERFACE ${AETHER_AGILITY_DIR}/build/native/include)
target_compile_definitions(aether_d3d12 INTERFACE AETHER_AGILITY_SDK=621)
target_link_libraries(aether_d3d12 INTERFACE d3d12 dxgi dxguid mincore)  # mincore: QueryUnbiasedInterruptTimePrecise

add_library(aether_rhi STATIC
  src/types.cpp src/shared/commands.cpp src/shared/device.cpp src/shared/feedback.cpp src/shared/pipelines.cpp src/shared/swapchain.cpp
  src/d3d12/commands.cpp src/d3d12/device.cpp src/d3d12/pipelines.cpp src/d3d12/resources.cpp
  src/d3d12/swapchain.cpp)
target_include_directories(aether_rhi PUBLIC include PRIVATE src/d3d12)
target_link_libraries(aether_rhi PUBLIC aether_core PRIVATE aether_d3d12 aether_warnings)

# For tests only: devices that fail or stand still.
add_library(aether_rhi_testing STATIC EXCLUDE_FROM_ALL src/shared/testing.cpp src/d3d12/testing.cpp)
target_include_directories(aether_rhi_testing PUBLIC src PRIVATE src/d3d12)
target_link_libraries(aether_rhi_testing PUBLIC aether_rhi PRIVATE aether_d3d12 aether_warnings)
