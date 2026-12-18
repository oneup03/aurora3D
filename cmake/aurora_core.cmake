add_library(aurora_core STATIC
        lib/aurora.cpp
        lib/device.cpp
        lib/device.hpp
        lib/frame_motion.cpp
        lib/frame_motion.hpp
        lib/input.cpp
        lib/io.cpp
        lib/io.hpp
        lib/logging.cpp
        lib/system_info.cpp
        lib/system_info.hpp
        lib/thread.cpp
        lib/thread.hpp
        lib/time.cpp
        lib/time_internal.hpp
        lib/window.cpp
)
add_library(aurora::core ALIAS aurora_core)
set_target_properties(aurora_core PROPERTIES FOLDER "aurora")

target_compile_definitions(aurora_core PUBLIC AURORA TARGET_PC=1)
target_include_directories(aurora_core PUBLIC include)
target_link_libraries(aurora_core PUBLIC fmt::fmt ${AURORA_SDL3_TARGET} xxHash::xxhash)
target_link_libraries(aurora_core PRIVATE absl::btree absl::flat_hash_map sqlite3 Tracy::TracyClient)
if (AURORA_ENABLE_GX AND AURORA_CACHE_USE_ZSTD)
    target_compile_definitions(aurora_core PRIVATE AURORA_CACHE_USE_ZSTD)
    target_link_libraries(aurora_core PRIVATE zstd::libzstd)
endif ()

if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(aurora_core PUBLIC
            /Zc:__cplusplus # Enable updated `__cplusplus` macro
    )
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL Windows)
    # stuff for fetching system info.
    target_link_libraries(aurora_core PRIVATE wbemuuid.lib comsuppw.lib ntdll.lib DXGI.lib)
elseif (APPLE)
    target_sources(aurora_core PRIVATE lib/system_info_mac.mm)
endif ()

if (IOS)
    find_library(COREHAPTICS_FRAMEWORK CoreHaptics REQUIRED)
    target_sources(aurora_core PRIVATE lib/device_ios.mm)
    set_source_files_properties(lib/device_ios.mm PROPERTIES COMPILE_FLAGS -fobjc-arc)
    target_link_libraries(aurora_core PUBLIC ${COREHAPTICS_FRAMEWORK})
endif ()

if (AURORA_ENABLE_GX)
    target_sources(aurora_core PRIVATE lib/imgui.cpp)
    target_link_libraries(aurora_core PUBLIC imgui)
endif ()

if (AURORA_ENABLE_RMLUI)
    target_compile_definitions(aurora_core PUBLIC AURORA_ENABLE_RMLUI)

    target_sources(aurora_core PRIVATE
            lib/rmlui.cpp
            lib/rmlui/RuntimeTextureProvider.cpp
            lib/rmlui/RmlUi_Backend_Aurora.cpp
            lib/rmlui/WebGPURenderInterface.cpp
            lib/rmlui/SystemInterface_Aurora.cpp
            lib/rmlui/FileInterface_SDL.cpp
            lib/rmlui/GlassFilter.cpp
            lib/rmlui/ImageEffects.cpp
    )
    target_link_libraries(aurora_core PUBLIC rmlui)

    target_link_libraries(aurora_core PUBLIC rmlui_backends)
endif ()

if (AURORA_ENABLE_GX)
    target_compile_definitions(aurora_core PUBLIC AURORA_ENABLE_GX WEBGPU_DAWN)
    target_sources(aurora_core PRIVATE
            lib/webgpu/gpu.cpp
            lib/webgpu/gpu_cache.cpp
            lib/webgpu/gpu_prof.cpp
            lib/dawn/BackendBinding.cpp
            lib/dawn/TracyPlatform.cpp
    )
    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
        set_source_files_properties(lib/dawn/TracyPlatform.cpp PROPERTIES COMPILE_FLAGS -fno-rtti)
    endif ()
    target_link_libraries(aurora_core PRIVATE dawn::webgpu_dawn)
    if (AURORA_ENABLE_LEIASR)
        # SRLib::SR carries the SDK include dirs, every import library, and
        # SR.cpp's SRInterfaceDX12 wrapper -- which owns the SRContext/weaver
        # lifecycle (create -> CreateDX12Weaver -> initialize, in that order) and
        # the delay-load DLL probing. See extern/SR-lib and the LeiaSR block in
        # the top-level CMakeLists. Delay-load is applied to the final executable
        # by the consumer via srlib_apply_delayload(), not here: /DELAYLOAD
        # cannot be baked into a static library.
        target_compile_definitions(aurora_core PRIVATE AURORA_ENABLE_LEIASR)
        target_sources(aurora_core PRIVATE lib/webgpu/leiasr.cpp lib/webgpu/leiasr.hpp)
        target_link_libraries(aurora_core PRIVATE SRLib::SR d3d12.lib dxgi.lib)
    endif ()
    # Steam Frame output: the consumer adds Frame-3D-Lib (frame3d::frame3d) before
    # aurora; it needs Linux and Dawn's Vulkan backend for the dma-buf import. The
    # same definition turns on lib/frame_motion.cpp's controller motion.
    if (TARGET frame3d::frame3d AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND DAWN_ENABLE_VULKAN)
        target_compile_definitions(aurora_core PRIVATE AURORA_ENABLE_STEAM_FRAME)
        target_sources(aurora_core PRIVATE lib/webgpu/steam_frame.cpp lib/webgpu/steam_frame.hpp)
        target_link_libraries(aurora_core PRIVATE frame3d::frame3d)
        message(STATUS "aurora: Steam Frame output enabled")
    endif ()
    # Katanga output: a D3D11 shared texture for external stereo viewers, bridged
    # from Dawn's D3D12 device with D3D11On12.
    if (CMAKE_SYSTEM_NAME STREQUAL "Windows" AND DAWN_ENABLE_D3D12)
        target_compile_definitions(aurora_core PRIVATE AURORA_ENABLE_KATANGA)
        target_sources(aurora_core PRIVATE lib/webgpu/katanga.cpp lib/webgpu/katanga.hpp)
        target_link_libraries(aurora_core PRIVATE d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib)
    endif ()
    if (DAWN_ENABLE_VULKAN)
        target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_VULKAN)
    endif ()
    if (DAWN_ENABLE_METAL)
        target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_METAL)
        target_sources(aurora_core PRIVATE lib/dawn/MetalBinding.mm)
        set_source_files_properties(lib/dawn/MetalBinding.mm PROPERTIES COMPILE_FLAGS -fobjc-arc)
        target_link_options(aurora_core PUBLIC "LINKER:-weak_framework,Metal")
    endif ()
    if (DAWN_ENABLE_D3D11)
        target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_D3D11)
    endif ()
    if (DAWN_ENABLE_D3D12)
        target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_D3D12)
    endif ()
    if (DAWN_ENABLE_DESKTOP_GL OR DAWN_ENABLE_OPENGLES)
        target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_OPENGL)
        if (DAWN_ENABLE_DESKTOP_GL)
            target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_DESKTOP_GL)
        endif ()
        if (DAWN_ENABLE_OPENGLES)
            target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_OPENGLES)
        endif ()
    endif ()
    if (DAWN_ENABLE_NULL)
        target_compile_definitions(aurora_core PRIVATE DAWN_ENABLE_BACKEND_NULL)
    endif ()
endif ()
