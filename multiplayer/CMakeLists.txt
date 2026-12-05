cmake_minimum_required(VERSION 3.20)
project(spore_multiplayer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "spore-multiplayer must be built as 32-bit x86 (CMAKE_SIZEOF_VOID_P=${CMAKE_SIZEOF_VOID_P}). Use vcvarsamd64_x86.bat.")
endif()

add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)

# ---- MinHook ----
add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde32.c
)
target_include_directories(minhook PUBLIC third_party/minhook/include)

# ---- ENet ----
add_library(enet STATIC
    third_party/enet/callbacks.c
    third_party/enet/compress.c
    third_party/enet/host.c
    third_party/enet/list.c
    third_party/enet/packet.c
    third_party/enet/peer.c
    third_party/enet/protocol.c
    third_party/enet/win32.c
)
target_include_directories(enet PUBLIC third_party/enet/include)
target_link_libraries(enet PUBLIC ws2_32 winmm)

# ---- Dear ImGui (Win32 + DX9) ----
add_library(imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_dx9.cpp
)
target_include_directories(imgui PUBLIC
    third_party/imgui
    third_party/imgui/backends
)
target_link_libraries(imgui PUBLIC d3d9)

# ---- Mod DLL: spore_mp.dll ----
add_library(spore_mp SHARED
    src/dllmain.cpp
    src/core/log.cpp
    src/core/hooks.cpp
    src/net/net_manager.cpp
    src/net/galaxy_template.cpp
    src/game/cell_inspector.cpp
    src/game/cell_asset_cache.cpp
    src/game/cell_sync.cpp
    src/ui/overlay_dx9.cpp
)
target_include_directories(spore_mp PRIVATE src)
target_link_libraries(spore_mp PRIVATE minhook enet imgui d3d9 ws2_32 winmm user32)
target_compile_options(spore_mp PRIVATE /utf-8 /W4 /wd4100 /wd4201)

# ---- Safe Launcher / Injector: spore_mp_launcher.exe ----
add_executable(spore_mp_launcher
    src/launcher/main.cpp
    src/net/galaxy_template.cpp
)
target_include_directories(spore_mp_launcher PRIVATE src third_party/enet/include)
target_link_libraries(spore_mp_launcher PRIVATE enet ws2_32 winmm user32 advapi32 psapi)
target_compile_options(spore_mp_launcher PRIVATE /utf-8 /W4 /wd4100 /wd4201)

# ---- Dedicated Planet-Room Server: spore_mp_server.exe ----
add_executable(spore_mp_server
    src/server/main.cpp
    src/net/dedicated_server.cpp
    src/net/galaxy_template.cpp
    src/core/log.cpp
)
target_include_directories(spore_mp_server PRIVATE src)
target_link_libraries(spore_mp_server PRIVATE enet ws2_32 winmm)
target_compile_options(spore_mp_server PRIVATE /utf-8 /W4 /wd4100 /wd4201)

# ---- Loopback Network & ABI Self-Test: net_selftest.exe ----
add_executable(net_selftest
    tests/net_selftest.cpp
    src/net/net_manager.cpp
    src/net/dedicated_server.cpp
    src/net/galaxy_template.cpp
    src/core/log.cpp
)
target_include_directories(net_selftest PRIVATE src)
target_link_libraries(net_selftest PRIVATE enet ws2_32 winmm)
target_compile_options(net_selftest PRIVATE /utf-8 /W4 /wd4100 /wd4201)
