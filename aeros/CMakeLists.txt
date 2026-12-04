# Aeros Engine — CMake сборка v1.19.0 Vulkan + OpenGL + Linux/Windows
# Требуется: CMake >= 3.18, Visual Studio 2022 или GCC/Clang, Vulkan SDK опционально
# Windows: cmake -B build -G "Visual Studio 17 2022" -A x64 && cmake --build build --config Release
# Linux: cmake -B build && cmake --build build
# CPU-only: cmake -B build -DAEROS_CPU_ONLY=ON
# Vulkan: cmake -B build -DAEROS_ENABLE_VULKAN=ON
# OpenGL: cmake -B build -DAEROS_ENABLE_VULKAN=OFF

cmake_minimum_required(VERSION 3.18)

# Читаем версию из ../VERSION если есть
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
 file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" APP_VERSION_RAW)
 string(STRIP "${APP_VERSION_RAW}" APP_VERSION)
else()
 set(APP_VERSION "1.19.0")
endif()

option(AEROS_CPU_ONLY "Build without CUDA (CPU fallback only)" OFF)
option(AEROS_ENABLE_VULKAN "Enable Vulkan renderer" ON)
option(AEROS_ENABLE_OPENGL "Enable OpenGL renderer" ON)
option(AEROS_DOWNLOAD_DEPS "Auto-download missing dependencies (GLM, GLAD, ImGui)" ON)
option(AEROS_LITE "Build Lite version for weak devices i3-3xxx / HD 4000 / No CUDA" OFF)
option(AEROS_AVX2 "Use AVX2/-march=native (только для CPU Haswell+ / своего железа)" OFF)

if(AEROS_CPU_ONLY)
 project(AerosEngine VERSION ${APP_VERSION} LANGUAGES C CXX)
 message(STATUS "Aeros Engine v${APP_VERSION} CPU-ONLY mode")
else()
 project(AerosEngine VERSION ${APP_VERSION} LANGUAGES C CXX CUDA)
 message(STATUS "Aeros Engine v${APP_VERSION} CUDA mode")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT AEROS_CPU_ONLY)
 set(CMAKE_CUDA_STANDARD 17)
 set(CMAKE_CUDA_ARCHITECTURES 75)
endif()

# OpenMP
find_package(OpenMP)
if(OpenMP_CXX_FOUND)
 message(STATUS "OpenMP found: ${OpenMP_CXX_VERSION}")
else()
 message(STATUS "OpenMP not found — building without")
endif()

# Compiler flags
# Lite vs Full flags
if(AEROS_LITE)
 message(STATUS "LITE MODE — for weak devices i3-3xxx / HD 4000 / 4GB RAM / No CUDA")
 if(MSVC)
 # Lite: O1, SSE2 only (no AVX2), precise math, no LTCG for small binary
 add_compile_options(/O1 /arch:SSE2 /fp:precise /openmp)
 # No LTCG
 else()
 # Lite: O1, SSE2, no AVX2, no fast-math
 add_compile_options(-O1 -msse2 -mfpmath=sse -ffast-math -fopenmp -fPIC)
 add_link_options(-fopenmp)
 endif()
 add_compile_definitions(AEROS_LITE LITE_MODE CPU_ONLY)
else()
 # Базовый набор инструкций: релизный бинарь должен запускаться на любом CPU.
 # AVX2 (Haswell, 2013+) и -march=native включаются только через -DAEROS_AVX2=ON,
 # иначе процесс падает с STATUS_ILLEGAL_INSTRUCTION на старом железе.
 if(MSVC)
 if(AEROS_AVX2)
 set(AEROS_ARCH_FLAGS /arch:AVX2)
 else()
 set(AEROS_ARCH_FLAGS /arch:SSE2)
 endif()
 if(MSVC_VERSION GREATER_EQUAL 1929)
 add_compile_options(/O2 /Ot ${AEROS_ARCH_FLAGS} /fp:fast /openmp:llvm)
 else()
 add_compile_options(/O2 /Ot ${AEROS_ARCH_FLAGS} /fp:fast /openmp)
 endif()
 add_link_options(/LTCG)
 else()
 if(AEROS_AVX2)
 add_compile_options(-O3 -march=native -ffast-math -fopenmp -fPIC)
 else()
 add_compile_options(-O3 -ffast-math -fopenmp -fPIC)
 endif()
 add_link_options(-fopenmp)
 endif()
endif()

# Vulkan
set(VULKAN_FOUND FALSE)
if(AEROS_ENABLE_VULKAN)
 find_package(Vulkan QUIET)
 if(Vulkan_FOUND)
  message(STATUS "Vulkan found: ${Vulkan_VERSION} — enabling Vulkan renderer")
  set(VULKAN_FOUND TRUE)
 else()
  message(STATUS "Vulkan not found — Vulkan renderer will be stub (runtime check will fallback to OpenGL)")
  message(STATUS " Install Vulkan SDK: https://vulkan.lunarg.com/ or sudo apt install libvulkan-dev")
 endif()
endif()

# GLFW
set(LIBDIR ${CMAKE_CURRENT_SOURCE_DIR}/../libs)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
 pkg_check_modules(GLFW3 QUIET glfw3)
 if(GLFW3_FOUND)
 message(STATUS "GLFW3 found via pkg-config: ${GLFW3_VERSION}")
 endif()
endif()

# Определяем архитектуру
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
 set(AEROS_ARCH "x64")
 set(GLFW_LIB_DIR "lib-vc2022")
else()
 set(AEROS_ARCH "x86")
 set(GLFW_LIB_DIR "lib-vc2022-x86")
 if(NOT EXISTS "${LIBDIR}/glfw/${GLFW_LIB_DIR}")
 set(GLFW_LIB_DIR "lib-vc2022")
 message(WARNING "GLFW x86 lib not found, using x64 lib as fallback — run tools/get-glfw-x86.ps1")
 endif()
endif()

message(STATUS "Aeros Engine v${APP_VERSION} Arch: ${AEROS_ARCH} GLFW: ${GLFW_LIB_DIR} Vulkan: ${VULKAN_FOUND}")

# Auto-download deps if enabled
if(AEROS_DOWNLOAD_DEPS)
 if(NOT EXISTS "${LIBDIR}/glm/glm/glm.hpp")
 message(STATUS "GLM not found, attempting to download...")
 # Try to find git
 find_package(Git QUIET)
 if(Git_FOUND)
 execute_process(COMMAND ${GIT_EXECUTABLE} clone --depth 1 https://github.com/g-truc/glm.git ${CMAKE_BINARY_DIR}/glm_tmp
 RESULT_VARIABLE GIT_RESULT
 OUTPUT_QUIET ERROR_QUIET)
 if(GIT_RESULT EQUAL 0 AND EXISTS "${CMAKE_BINARY_DIR}/glm_tmp/glm")
 file(COPY ${CMAKE_BINARY_DIR}/glm_tmp/glm DESTINATION ${LIBDIR}/glm)
 message(STATUS "GLM downloaded via git")
 endif()
 endif()
 endif()
 if(NOT EXISTS "${LIBDIR}/glad/include/glad/glad.h")
 message(STATUS "GLAD not found — will try system OpenGL or download at build time")
 endif()
endif()

# =====================================================
# Послойная модульная сборка (Фаза 1 -> Фаза 3):
#   aeros_core -> aeros_geom -> aeros_physics -> aeros_viz -> aeros_render -> aeros_ui -> aeros-engine
#   + отдельные статические библиотеки вендоринга (Lua, GLAD, ImGui, aeros_ui_lua)
# =====================================================

add_library(aeros_common_opts INTERFACE)
target_include_directories(aeros_common_opts INTERFACE
 ${LIBDIR}/glm
 ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(aeros_common_opts INTERFACE
 VERSION="${APP_VERSION}"
)
if(AEROS_CPU_ONLY)
 target_compile_definitions(aeros_common_opts INTERFACE CPU_ONLY)
endif()
if(UNIX AND NOT APPLE)
 target_compile_definitions(aeros_common_opts INTERFACE LINUX GLFW_INCLUDE_NONE LUA_USE_POSIX)
endif()
if(OpenMP_CXX_FOUND)
 target_link_libraries(aeros_common_opts INTERFACE OpenMP::OpenMP_CXX)
endif()

add_library(aeros_gfx_opts INTERFACE)
target_link_libraries(aeros_gfx_opts INTERFACE aeros_common_opts)
target_include_directories(aeros_gfx_opts INTERFACE
 ${LIBDIR}/glfw/include
 ${LIBDIR}/vulkan/include
 ${LIBDIR}/glad/include
 ${CMAKE_CURRENT_SOURCE_DIR}/src/imgui
)
# v1.33.0 — Vulkan-бэкенд включён: заголовки есть в репозитории.
target_compile_definitions(aeros_gfx_opts INTERFACE AEROS_HAS_VULKAN)
if(GLFW3_FOUND)
 target_include_directories(aeros_gfx_opts INTERFACE ${GLFW3_INCLUDE_DIRS})
endif()
if(VULKAN_FOUND)
 target_include_directories(aeros_gfx_opts INTERFACE ${Vulkan_INCLUDE_DIRS})
 target_compile_definitions(aeros_gfx_opts INTERFACE HAS_VULKAN_H VULKAN_SUPPORTED)
endif()

# --- Вендоринг и Lua-движок интерфейса ---
add_library(aeros_lua STATIC
 ${LIBDIR}/lua/lapi.c
 ${LIBDIR}/lua/lauxlib.c
 ${LIBDIR}/lua/lbaselib.c
 ${LIBDIR}/lua/lcode.c
 ${LIBDIR}/lua/lcorolib.c
 ${LIBDIR}/lua/lctype.c
 ${LIBDIR}/lua/ldblib.c
 ${LIBDIR}/lua/ldebug.c
 ${LIBDIR}/lua/ldo.c
 ${LIBDIR}/lua/ldump.c
 ${LIBDIR}/lua/lfunc.c
 ${LIBDIR}/lua/lgc.c
 ${LIBDIR}/lua/linit.c
 ${LIBDIR}/lua/liolib.c
 ${LIBDIR}/lua/llex.c
 ${LIBDIR}/lua/lmathlib.c
 ${LIBDIR}/lua/lmem.c
 ${LIBDIR}/lua/loadlib.c
 ${LIBDIR}/lua/lobject.c
 ${LIBDIR}/lua/lopcodes.c
 ${LIBDIR}/lua/loslib.c
 ${LIBDIR}/lua/lparser.c
 ${LIBDIR}/lua/lstate.c
 ${LIBDIR}/lua/lstring.c
 ${LIBDIR}/lua/lstrlib.c
 ${LIBDIR}/lua/ltable.c
 ${LIBDIR}/lua/ltablib.c
 ${LIBDIR}/lua/ltm.c
 ${LIBDIR}/lua/lundump.c
 ${LIBDIR}/lua/lutf8lib.c
 ${LIBDIR}/lua/lvm.c
 ${LIBDIR}/lua/lzio.c
)
target_link_libraries(aeros_lua PRIVATE aeros_common_opts)

add_library(aeros_glad STATIC
 src/glad.c
)
target_link_libraries(aeros_glad PRIVATE aeros_gfx_opts)

add_library(aeros_imgui STATIC
 src/imgui/imgui.cpp
 src/imgui/imgui_draw.cpp
 src/imgui/imgui_tables.cpp
 src/imgui/imgui_widgets.cpp
 src/imgui/imgui_impl_glfw.cpp
 src/imgui/imgui_impl_opengl3.cpp
 src/imgui/imgui_impl_vulkan.cpp
)
target_link_libraries(aeros_imgui PRIVATE aeros_gfx_opts)

add_library(aeros_ui_lua STATIC
 src/aeros_ui/aeros_ui.cpp
 src/aeros_ui/aeros_ui_lua.cpp
)
target_link_libraries(aeros_ui_lua PUBLIC aeros_lua PRIVATE aeros_common_opts)

# --- Слой 1: Ядро (состояние, лог, атмосфера, Lite-конфиг) ---
add_library(aeros_core STATIC
 src/debug_log.cpp
 src/atmosphere.cpp
 src/globals.cpp
 src/lite_config.cpp
)
target_link_libraries(aeros_core PRIVATE aeros_common_opts)

# --- Слой 2: Геометрия (STL, BVH, демо-тела) ---
add_library(aeros_geom STATIC
 src/stl_loader.cpp
)
target_link_libraries(aeros_geom PUBLIC aeros_core PRIVATE aeros_common_opts)

# --- Слой 3: Физика (LBM CPU/CUDA, теплоперенос, МКЭ, вокселизация, поле, предсимуляция) ---
set(AEROS_PHYSICS_SOURCES
 src/voxel_grid.cpp
 src/flow_field.cpp
 src/lbm/lbm_colormaps.cpp
 src/lbm/lbm_sampling.cpp
 src/lbm/lbm_forces.cpp
 src/lbm/lbm_worker.cpp
 src/lbm/lbm_solver.cpp
 src/fem/fem_assembly.cpp
 src/fem/fem_solver.cpp
 src/thermal_lbm.cpp
 src/phys_sim.cpp
 src/timelapse.cpp
 src/benchmark.cpp
)
if(AEROS_CPU_ONLY)
 list(APPEND AEROS_PHYSICS_SOURCES src/cuda_stub.cpp)
else()
 list(APPEND AEROS_PHYSICS_SOURCES
  src/cuda/cuda_runtime.cu
  src/cuda/cuda_particles.cu
  src/cuda/cuda_lbm.cu
 )
endif()

add_library(aeros_physics STATIC ${AEROS_PHYSICS_SOURCES})
target_link_libraries(aeros_physics PUBLIC aeros_geom aeros_core PRIVATE aeros_common_opts)

# --- Слой 3.5: Постобработка и визуализация (без GL/GLFW/Vulkan/ImGui — Фаза 3) ---
add_library(aeros_viz STATIC
 src/interesting.cpp
 src/forces.cpp
 src/streamlines.cpp
 src/model.cpp
)
target_link_libraries(aeros_viz PUBLIC aeros_physics aeros_geom aeros_core PRIVATE aeros_common_opts)

# --- Слой 4: Графика и сцена (OpenGL, Vulkan, FSR, FrameGen) ---
add_library(aeros_render STATIC
 src/gl_utils.cpp
 src/fsr.cpp
 src/framegen.cpp
 src/vulkan_renderer.cpp
 src/vulkan_scene.cpp
 src/app/app_export.cpp
)
target_link_libraries(aeros_render
 PUBLIC aeros_viz aeros_physics aeros_geom aeros_core aeros_glad aeros_imgui
 PRIVATE aeros_gfx_opts
)
# Цикл статических библиотек aeros_viz <-> aeros_render (render_backend.h)
set_target_properties(aeros_render PROPERTIES LINK_INTERFACE_MULTIPLICITY 2)
if(VULKAN_FOUND)
 target_link_libraries(aeros_render PRIVATE ${Vulkan_LIBRARIES})
endif()

# --- Слой 5: Интерфейс, локализация и встроенный тест-режим ---
add_library(aeros_ui STATIC
 src/lang.cpp
 src/ui.cpp
 src/ui/cae_project_ops.cpp
 src/ui/cae_study_panel.cpp
 src/ui/cae_results_panel.cpp
 src/ui/cae_menu.cpp
 src/ui/ui_lua_bridge.cpp
 src/ui/ui_timelapse.cpp
 src/ui/ui_panels_setup.cpp
 src/ui/ui_panels_viz.cpp
 src/ui/ui_panels_solver.cpp
 src/test_mode.cpp
)
target_link_libraries(aeros_ui
 PUBLIC aeros_render aeros_viz aeros_physics aeros_geom aeros_core aeros_imgui aeros_ui_lua
 PRIVATE aeros_gfx_opts
)

# --- Слой 6: Исполняемый файл приложения ---
set(APP_SOURCES
 src/main.cpp
 src/input.cpp
 src/app/app_debug.cpp
 src/app/app_presim.cpp
)
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/app_icon.rc")
 list(APPEND APP_SOURCES src/app_icon.rc)
 message(STATUS "Including app icon resource: src/app_icon.rc")
endif()

# Executable name per platform
if(WIN32)
 add_executable(aeros-engine ${APP_SOURCES})
 set_target_properties(aeros-engine PROPERTIES OUTPUT_NAME "main-${AEROS_ARCH}")
else()
 add_executable(aeros-engine ${APP_SOURCES})
 set_target_properties(aeros-engine PROPERTIES OUTPUT_NAME "aeros-engine-linux-${CMAKE_SYSTEM_PROCESSOR}")
endif()

target_link_libraries(aeros-engine PRIVATE
 aeros_ui
 aeros_render
 aeros_viz
 aeros_physics
 aeros_geom
 aeros_core
 aeros_ui_lua
 aeros_lua
 aeros_imgui
 aeros_glad
 aeros_gfx_opts
)

if(GLFW3_FOUND)
 target_link_directories(aeros-engine PRIVATE ${GLFW3_LIBRARY_DIRS})
endif()
if(VULKAN_FOUND)
 target_link_libraries(aeros-engine PRIVATE ${Vulkan_LIBRARIES})
endif()

if(WIN32)
 target_link_directories(aeros-engine PRIVATE ${LIBDIR}/glfw/${GLFW_LIB_DIR})
 target_link_libraries(aeros-engine PRIVATE glfw3 opengl32 user32 gdi32 shell32 comdlg32)
 if(MSVC)
 target_link_options(aeros-engine PRIVATE "/SUBSYSTEM:WINDOWS" "/ENTRY:mainCRTStartup")
 endif()
 add_custom_command(TARGET aeros-engine POST_BUILD
 COMMAND ${CMAKE_COMMAND} -E copy_if_different
 "${LIBDIR}/glfw/${GLFW_LIB_DIR}/glfw3.dll"
 $<TARGET_FILE_DIR:aeros-engine>
 COMMENT "Copying glfw3.dll..."
 )
else()
 # Linux
 if(GLFW3_FOUND)
 target_link_libraries(aeros-engine PRIVATE ${GLFW3_LIBRARIES})
 else()
 target_link_libraries(aeros-engine PRIVATE glfw)
 endif()
 target_link_libraries(aeros-engine PRIVATE GL X11 Xrandr Xinerama Xcursor Xi dl pthread)
 if(VULKAN_FOUND)
 target_link_libraries(aeros-engine PRIVATE vulkan)
 endif()
 # For file dialogs on Linux, we use zenity/kdialog via popen — no extra lib needed
 message(STATUS "Linux build — using system GLFW, OpenGL, X11, Vulkan (if found)")
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/ui")
 add_custom_command(TARGET aeros-engine POST_BUILD
 COMMAND ${CMAKE_COMMAND} -E copy_directory
 "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/ui"
 "$<TARGET_FILE_DIR:aeros-engine>/scripts/ui"
 COMMENT "Copying Lua UI scripts..."
 )
endif()

# Install
install(TARGETS aeros-engine DESTINATION .)
if(WIN32)
 install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/bin/glfw3.dll DESTINATION . OPTIONAL)
 # v1.36.0 — sl.{dlss,interposer,common}.dll удалены из репозитория: код их
 # никогда не загружал (в коде нет LoadLibrary/Streamline), а лицензии NVIDIA
 # на них в проекте не было, то есть распространять их было нельзя. Установщики
 # и portable-скрипт уже были написаны без них — противоречие устранено здесь.
endif()
# OPTIONAL обязан стоять ДО FILES_MATCHING/PATTERN — иначе CMake 4.x
# останавливает конфигурацию («install DIRECTORY does not allow OPTIONAL after
# PATTERN»). Именно это и валило job сборки, начиная с коммита с удалением sl.*.
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/bin/ DESTINATION . OPTIONAL
 FILES_MATCHING PATTERN "*.stl")
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/ui DESTINATION scripts OPTIONAL)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE DESTINATION . RENAME LICENSE.txt OPTIONAL)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/../README.md DESTINATION . RENAME README.txt OPTIONAL)

# For Linux, also install desktop file
if(UNIX AND NOT APPLE)
 # configure_file не принимает OPTIONAL: проверяем наличие файла сами.
 if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../packaging/aeros-engine.desktop.in)
 configure_file(${CMAKE_CURRENT_SOURCE_DIR}/../packaging/aeros-engine.desktop.in
 ${CMAKE_BINARY_DIR}/aeros-engine.desktop @ONLY)
 install(FILES ${CMAKE_BINARY_DIR}/aeros-engine.desktop DESTINATION share/applications OPTIONAL)
 endif()
endif()

set(CPACK_PACKAGE_NAME "Aeros-Engine")
set(CPACK_PACKAGE_VERSION ${APP_VERSION})
set(CPACK_PACKAGE_VENDOR "GoGonam AoS.")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Aeros Engine - Airflow visualization with Vulkan and OpenGL")
set(CPACK_GENERATOR "ZIP;TGZ")
if(WIN32)
 if(AEROS_CPU_ONLY)
 set(CPACK_PACKAGE_FILE_NAME "Aeros-Engine-Portable-${AEROS_ARCH}-v${APP_VERSION}-CPU")
 else()
 set(CPACK_PACKAGE_FILE_NAME "Aeros-Engine-Portable-${AEROS_ARCH}-v${APP_VERSION}-Vulkan-OpenGL")
 endif()
else()
 set(CPACK_PACKAGE_FILE_NAME "Aeros-Engine-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}-v${APP_VERSION}-Vulkan-OpenGL")
endif()
include(CPack)

# Summary
message(STATUS "=== Aeros Engine v${APP_VERSION} Build Summary ===")
message(STATUS " Arch: ${AEROS_ARCH}")
message(STATUS " CPU_ONLY: ${AEROS_CPU_ONLY}")
message(STATUS " Vulkan: ${VULKAN_FOUND} (enable: ${AEROS_ENABLE_VULKAN})")
message(STATUS " OpenGL: ${AEROS_ENABLE_OPENGL}")
message(STATUS " GLFW: ${GLFW3_FOUND}")
message(STATUS " OpenMP: ${OpenMP_CXX_FOUND}")
message(STATUS " System: ${CMAKE_SYSTEM_NAME}")
message(STATUS " Download deps: ${AEROS_DOWNLOAD_DEPS}")
message(STATUS "==========================================")
