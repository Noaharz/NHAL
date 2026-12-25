# CMake-Toolchain für Xernel (Userland, mit xlibc), x86_64 oder AArch64.
#
# Übernimmt die Regeln des Xernel-Userland-Targets (wie xtask sie für
# C-Programme setzt):
#   x86_64:  kein SSE/MMX (nur Ganzzahl-Register), keine Red Zone
#   AArch64: armv8-a mit Hardware-FP (AAPCS64), keine Outline-Atomics
# Beide statisch und nicht positionsunabhängig.
# Programme werden mit rust-lld, dem Linkerskript des Xernel-Userlands und
# libxlibc.a zu ELF-Dateien gelinkt, die Xernel direkt starten kann.
#
# Gebraucht werden:
#   XERNEL_ROOT    Wurzel des Xernel-Workspace (enthält libs/xlibc), als
#                  CMake-Variable oder Umgebungsvariable
#   XERNEL_PROFILE debug oder release (Standard: debug) – welches libxlibc.a
#   XERNEL_ARCH    x86_64 oder aarch64 (Standard: x86_64), als CMake-Variable
#                  oder Umgebungsvariable; xernel-x86_64.cmake und
#                  xernel-aarch64.cmake setzen sie fest
#   clang, llvm-ar, rust-lld (llvm-ar und rust-lld kommen aus der Rust-Toolchain)

if(NOT XERNEL_ARCH AND DEFINED ENV{XERNEL_ARCH})
    set(XERNEL_ARCH "$ENV{XERNEL_ARCH}")
endif()
if(NOT XERNEL_ARCH)
    set(XERNEL_ARCH x86_64)
endif()
if(XERNEL_ARCH STREQUAL "x86_64")
    set(_xernel_target x86_64-unknown-none-elf)
    set(_xernel_arch_flags "-mno-red-zone -mgeneral-regs-only")
elseif(XERNEL_ARCH STREQUAL "aarch64")
    set(_xernel_target aarch64-unknown-none-elf)
    set(_xernel_arch_flags "-march=armv8-a -mno-outline-atomics")
else()
    message(FATAL_ERROR "Xernel: XERNEL_ARCH muss x86_64 oder aarch64 sein, nicht '${XERNEL_ARCH}'")
endif()

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR ${XERNEL_ARCH})

# ── Xernel-Workspace ─────────────────────────────────────────────────────────
if(NOT XERNEL_ROOT AND DEFINED ENV{XERNEL_ROOT})
    set(XERNEL_ROOT "$ENV{XERNEL_ROOT}")
endif()
if(NOT XERNEL_ROOT OR NOT EXISTS "${XERNEL_ROOT}/libs/xlibc/include/stdlib.h")
    message(FATAL_ERROR
        "Xernel: XERNEL_ROOT zeigt nicht auf den Xernel-Workspace (libs/xlibc/include fehlt).\n"
        "Setzen mit: export XERNEL_ROOT=<pfad>/Xernel/Xernel")
endif()
set(XERNEL_ROOT "${XERNEL_ROOT}" CACHE PATH "Xernel-Workspace" FORCE)
if(NOT XERNEL_PROFILE)
    set(XERNEL_PROFILE "$ENV{XERNEL_PROFILE}")
endif()
if(NOT XERNEL_PROFILE)
    set(XERNEL_PROFILE debug)
endif()
set(XERNEL_ARCH "${XERNEL_ARCH}" CACHE STRING "Xernel-Architektur" FORCE)
set(XERNEL_LIBC "${XERNEL_ROOT}/target/${XERNEL_ARCH}-xernel-user/${XERNEL_PROFILE}/libxlibc.a")
set(XERNEL_LINKER_SCRIPT "${XERNEL_ROOT}/userland/init/linker.ld")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES XERNEL_ROOT XERNEL_PROFILE XERNEL_ARCH)

# ── Werkzeuge ────────────────────────────────────────────────────────────────
file(GLOB _xernel_rust_bins "$ENV{HOME}/.rustup/toolchains/*/lib/rustlib/*/bin")
find_program(XERNEL_CLANG NAMES clang clang-20 clang-19 clang-18 clang-17 clang-16 REQUIRED)
find_program(XERNEL_AR NAMES llvm-ar llvm-ar-20 llvm-ar-19 llvm-ar-18 llvm-ar-17 llvm-ar-16
             HINTS ${_xernel_rust_bins} REQUIRED)
find_program(XERNEL_LLD NAMES rust-lld HINTS ${_xernel_rust_bins} REQUIRED)

set(CMAKE_C_COMPILER "${XERNEL_CLANG}")
set(CMAKE_C_COMPILER_TARGET ${_xernel_target})
set(CMAKE_C_FLAGS_INIT
    "-ffreestanding -fno-builtin -nostdlib ${_xernel_arch_flags} -fno-pic -fno-stack-protector \
-isystem ${XERNEL_ROOT}/libs/xlibc/include")

set(CMAKE_AR "${XERNEL_AR}" CACHE FILEPATH "" FORCE)
set(CMAKE_C_ARCHIVE_CREATE "<CMAKE_AR> qcs <TARGET> <OBJECTS>")
set(CMAKE_C_ARCHIVE_APPEND "<CMAKE_AR> qs <TARGET> <OBJECTS>")
set(CMAKE_C_ARCHIVE_FINISH "")

# Programme: statisch, Linkerskript des Xernel-Userlands, xlibc (mit crt0) zuletzt.
set(CMAKE_C_LINK_EXECUTABLE
    "${XERNEL_LLD} -flavor gnu -static -nostdlib --gc-sections -zmax-page-size=0x1000 -T ${XERNEL_LINKER_SCRIPT} \
<OBJECTS> <LINK_LIBRARIES> ${XERNEL_LIBC} -o <TARGET>")
# Der Compiler-Test von CMake linkt kein Programm (crt0 und xlibc fehlen dort noch).
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
