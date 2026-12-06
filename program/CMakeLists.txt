cmake_minimum_required(VERSION 3.21)
project(PenguinExplosion VERSION 0.2.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Repository layout: external code in ../libs (SDL3 and TinyCC submodules, from the next milestone);
# the built programs go to ../builds (not committed: releases ship them).
set(PEN_LIBS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../libs")
set(PEN_BUILDS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../builds")
option(PEN_BUILD_TESTS "Build unit tests" ON)
option(PEN_COPY_TO_SOURCE "Copy the built executables to ../builds" ON)

# ---- warnings -----------------------------------------------------------------
option(PEN_WERROR "Treat warnings in our own code as errors (CI)" OFF)
if(MSVC)
  set(PEN_WARNINGS /W4 /utf-8 /wd4996)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
  if(PEN_WERROR)
    list(APPEND PEN_WARNINGS /WX)
  endif()
else()
  set(PEN_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wno-unused-parameter)
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # GCC 11 at -O2 flags every snprintf whose buffers *could* overflow by their declared sizes (20
    # places). Truncating is what snprintf is for here: messages, and Maxwell expressions built
    # from short operands, far below their 200-600 byte buffers. GCC 13 doesn't report them.
    list(APPEND PEN_WARNINGS -Wno-format-truncation)
  endif()
  # the interpreter's VFP must round each multiply and add separately, like the hardware
  add_compile_options(-ffp-contract=off)
  if(MINGW)
    # MinGW's default printf is the old Windows one (no %zu, %lld): use its C99 one, as Linux has
    add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)
  endif()
  if(PEN_WERROR)
    list(APPEND PEN_WARNINGS -Werror)
  endif()
endif()

# ---- core library (no SDL) ------------------------------------------------------
add_library(pen_core STATIC
  src/core/fs.c
  src/core/log.c
  src/core/paths.c
  src/core/config.c
  src/core/json.c
  src/core/zip.c
  src/core/proc.c
  src/core/thread.c
  src/crypto/aes.c
  src/crypto/sha256.c
  src/crypto/keys.c
  src/nx/storage.c
  src/nx/pfs.c
  src/nx/nca.c
  src/nx/romfs.c
  src/nx/nso.c
  src/nx/meta.c
  src/nx/container.c
  src/games/versions.c
  src/games/library.c
  src/games/vfs.c
  src/formats/zstd.c
  src/formats/inflate.c
  src/formats/jpeg.c
  src/games/install.c
  src/recomp/codegen.c
  src/recomp/recomp.c
  src/recomp/tcc_build.c
  src/hos/memory.c
  src/hos/loader.c
  src/hos/kernel.c
  src/hos/ipc.c
  src/hos/services.c
  src/hos/hle.c
  src/hos/hle_gfx.c
  src/gpu/nvn.c
  src/gpu/glsl.c
  src/gpu/maxwell.c
  src/gpu/maxwell_glsl.c
  src/gpu/buttons.c
  src/hos/services/lm.c
  src/hos/services/misc.c
  src/hos/services/applet.c
  src/hos/web_choices.c
  src/hos/services/fs.c
  src/hos/services/hid.c
  src/hos/services/audio.c
  src/cpu/a32.c
  src/cpu/a32_neon.c
)
target_include_directories(pen_core PUBLIC src)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(pen_core PUBLIC m Threads::Threads ${CMAKE_DL_LIBS})
endif()
target_compile_options(pen_core PRIVATE ${PEN_WARNINGS})
target_compile_definitions(pen_core PUBLIC PEN_VERSION_STRING="${PROJECT_VERSION}")
if(NOT WIN32)
  target_compile_definitions(pen_core PUBLIC _FILE_OFFSET_BITS=64 _POSIX_C_SOURCE=200809L)
endif()

# ---- the overlay and the UI drawing (no SDL): canvas, text, prompts, the F1 overlay ---------------
add_library(pen_ui STATIC
  src/ui/ui_canvas.c
  src/ui/ui_path.c
  src/ui/ui_text.c
  src/ui/ui_prompts.c
  src/ui/overlay_def.c
  src/ui/overlay.c
  src/ui/overlay_draw.c
  src/ui/ui_image.c
)
target_include_directories(pen_ui PUBLIC src PRIVATE ${PEN_LIBS_DIR})   # fonts/ui_fonts.h, kenney/prompts.h
target_link_libraries(pen_ui PUBLIC pen_core)
target_compile_options(pen_ui PRIVATE ${PEN_WARNINGS})

# penguin-ovtool checks program/overlay.json and embeds it (a mistake in it fails the build), and
# keeps packaging/recomplauncher.json's "settings" in step with it. A build tool only: never shipped.
add_executable(penguin_ovtool src/tools/ovtool.c)
set_target_properties(penguin_ovtool PROPERTIES OUTPUT_NAME penguin-ovtool)
target_link_libraries(penguin_ovtool PRIVATE pen_ui)
target_compile_options(penguin_ovtool PRIVATE ${PEN_WARNINGS})

# Embeds an overlay definition into a target as <symbol>[] and <symbol>_len.
function(pen_embed_overlay target json symbol)
  set(_out "${CMAKE_CURRENT_BINARY_DIR}/${symbol}_${target}.c")
  add_custom_command(OUTPUT "${_out}"
    COMMAND penguin_ovtool embed "${json}" "${_out}" ${symbol}
    DEPENDS "${json}" penguin_ovtool
    COMMENT "Checking and embedding ${json}"
    VERBATIM)
  target_sources(${target} PRIVATE "${_out}")
endfunction()

set(PEN_OVERLAY_JSON "${CMAKE_CURRENT_SOURCE_DIR}/overlay.json")
set(PEN_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/recomplauncher.json")
# RecompLauncher's settings are written from overlay.json at every build
add_custom_target(pen_manifest ALL
  COMMAND penguin_ovtool manifest "${PEN_OVERLAY_JSON}" "${PEN_MANIFEST}"
  DEPENDS "${PEN_OVERLAY_JSON}"
  VERBATIM)

# ---- penguin executable -----------------------------------------------------------
# ---- SDL3 (libs/SDL, a submodule), built statically --------------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../libs/SDL/CMakeLists.txt)
  message(FATAL_ERROR "libs/SDL is missing: run program/scripts/bootstrap (it adds the SDL3 submodule)")
endif()
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../libs/SDL ${CMAKE_CURRENT_BINARY_DIR}/sdl EXCLUDE_FROM_ALL)

# ---- TinyCC (penguin-tcc) ----------------------------------------------------------------
# The recompiler compiles its generated C into one library per module with TinyCC. It is built here
# as its own program (penguin-tcc), so the LGPL code stays a separate executable (as in SBPC).
set(PEN_TCC_DIR "${PEN_LIBS_DIR}/tinycc")
if(EXISTS "${PEN_TCC_DIR}/tcc.c")
  file(STRINGS "${PEN_TCC_DIR}/VERSION" _tcc_version LIMIT_COUNT 1)
  set(_tcc_cfg "${CMAKE_CURRENT_BINARY_DIR}/tcc_config")
  file(WRITE "${_tcc_cfg}/config.h" "#define TCC_VERSION \"${_tcc_version}\"\n#define CONFIG_TCC_PREDEFS 0\n")
  add_executable(penguin_tcc "${PEN_TCC_DIR}/tcc.c")
  set_target_properties(penguin_tcc PROPERTIES OUTPUT_NAME penguin-tcc)
  target_include_directories(penguin_tcc PRIVATE "${_tcc_cfg}" "${PEN_TCC_DIR}")
  target_compile_definitions(penguin_tcc PRIVATE ONE_SOURCE=1)
  if(WIN32)
    target_compile_definitions(penguin_tcc PRIVATE TCC_TARGET_PE TCC_TARGET_X86_64 _CRT_SECURE_NO_WARNINGS)
  else()
    target_link_libraries(penguin_tcc PRIVATE m ${CMAKE_DL_LIBS} pthread)
  endif()
  if(MSVC)
    target_compile_options(penguin_tcc PRIVATE /W0)
  else()
    target_compile_options(penguin_tcc PRIVATE -w)
  endif()
  # Next to the compiler: tcc/include (TinyCC's own headers and our small stdint.h) and tcc/pen
  # (the headers generated code includes).
  set(PEN_TCC_FILES
    "${PEN_TCC_DIR}/include/tccdefs.h" "${PEN_TCC_DIR}/include/stddef.h" "${PEN_TCC_DIR}/include/stdarg.h"
    "${PEN_TCC_DIR}/include/stdbool.h" "${PEN_TCC_DIR}/include/float.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/tcc_include/stdint.h")
  set(PEN_SDK_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/a32.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/neon_ops.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/a32_ops.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/pen_rt.h")
  set(_tcc_dests "$<TARGET_FILE_DIR:penguin_tcc>/tcc")
  if(PEN_COPY_TO_SOURCE)
    list(APPEND _tcc_dests "${PEN_BUILDS_DIR}/tcc")
  endif()
  foreach(_d ${_tcc_dests})
    add_custom_command(TARGET penguin_tcc POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_d}/include" "${_d}/pen" "${_d}/lib"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PEN_TCC_FILES} "${_d}/include/"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PEN_SDK_FILES} "${_d}/pen/"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PEN_TCC_DIR}/win32/lib/chkstk.S" "${_d}/lib/")
  endforeach()
  if(PEN_COPY_TO_SOURCE)
    add_custom_command(TARGET penguin_tcc POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${PEN_BUILDS_DIR}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:penguin_tcc> "${PEN_BUILDS_DIR}/")
  endif()
else()
  message(WARNING "libs/tinycc is missing: the games run on the interpreter only")
endif()

# ---- the window and the OpenGL renderer -------------------------------------------------------
add_library(pen_gfx STATIC
  src/platform/window.c
  src/platform/sound.c
  src/platform/input.c
  src/platform/overlay_host.c
  src/platform/overlay_present.c
  src/platform/overlay_shot.c
  src/gpu/gl.c
  src/gpu/renderer.c
)
target_link_libraries(pen_gfx PUBLIC pen_core pen_ui SDL3::SDL3-static)
target_compile_options(pen_gfx PRIVATE ${PEN_WARNINGS})

# the launcher is the template's (launcher_ui, launcher_draw, launcher_gui ...); launcher_project.c is
# Penguin Explosion's provider: its versions, prepare and play
set(PEN_EXE_SOURCES src/main.c src/launcher/launcher_cli.c src/launcher/settings.c src/launcher/choice_page.c
  src/launcher/launcher_gui.c src/launcher/launcher_ui.c src/launcher/launcher_draw.c src/launcher/launcher_provider.c
  src/launcher/launcher_demo.c src/launcher/launcher_shot.c src/launcher/launcher_project.c)
if(WIN32)
  list(APPEND PEN_EXE_SOURCES src/platform/penguin.rc)   # the executable's icon (resources/penguin.ico)
  add_executable(penguin WIN32 ${PEN_EXE_SOURCES})       # no console window behind the launcher
else()
  add_executable(penguin ${PEN_EXE_SOURCES})
endif()
target_link_libraries(penguin PRIVATE pen_core pen_gfx)
target_include_directories(penguin PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../libs)   # fonts/ui_fonts.h, kenney/prompts.h
target_compile_options(penguin PRIVATE ${PEN_WARNINGS})
pen_embed_overlay(penguin "${PEN_OVERLAY_JSON}" pen_overlay_json)
add_dependencies(penguin pen_manifest)   # copied to builds/ below, as written from overlay.json
if(MSVC)   # the incremental linker sometimes fails on these large images (LNK1000)
  target_link_options(penguin PRIVATE /INCREMENTAL:NO)
endif()

# On Windows the launcher uses the WINDOWS subsystem, so a shell doesn't wait for it and its output
# arrives after the prompt. penguin-cli.exe is the same program as a console app (as in SBPC).
if(WIN32)
  add_executable(penguin_cli ${PEN_EXE_SOURCES})
  set_target_properties(penguin_cli PROPERTIES OUTPUT_NAME penguin-cli)
  target_link_libraries(penguin_cli PRIVATE pen_core pen_gfx)
  target_include_directories(penguin_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../libs)
  target_compile_options(penguin_cli PRIVATE ${PEN_WARNINGS})
  target_compile_definitions(penguin_cli PRIVATE PEN_CONSOLE=1)
  pen_embed_overlay(penguin_cli "${PEN_OVERLAY_JSON}" pen_overlay_json)
  if(MSVC)
    target_link_options(penguin_cli PRIVATE /INCREMENTAL:NO)
  endif()
  set(PEN_CLI_TARGET penguin_cli)
else()
  set(PEN_CLI_TARGET penguin)
endif()

# From ../builds the program scans ../games by default and keeps built games, settings, saves and logs
# in ../recompiled (see core/paths.c).
if(PEN_COPY_TO_SOURCE)
  add_custom_command(TARGET penguin POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${PEN_BUILDS_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:penguin> "${PEN_BUILDS_DIR}/"
    # RecompLauncher reads it beside the program: builds/ can be added there as a local build
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/packaging/recomplauncher.json" "${PEN_BUILDS_DIR}/"
    COMMENT "Copying penguin to ${PEN_BUILDS_DIR}")
  if(WIN32)
    add_custom_command(TARGET penguin_cli POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${PEN_BUILDS_DIR}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:penguin_cli> "${PEN_BUILDS_DIR}/")
  endif()
endif()

# ---- tests --------------------------------------------------------------------------
if(PEN_BUILD_TESTS)
  enable_testing()
  foreach(t crypto formats cpu glsl zstd jpeg buttons inflate versions)
    add_executable(test_${t} tests/test_${t}.c)
    target_link_libraries(test_${t} PRIVATE pen_core)
    target_compile_options(test_${t} PRIVATE ${PEN_WARNINGS})
    add_test(NAME ${t} COMMAND test_${t} WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  endforeach()

  # the recompiler against the interpreter, built with the real penguin-tcc
  if(TARGET penguin_tcc)
    add_executable(test_recomp tests/test_recomp.c)
    target_link_libraries(test_recomp PRIVATE pen_core)
    target_compile_options(test_recomp PRIVATE ${PEN_WARNINGS})
    add_dependencies(test_recomp penguin_tcc)
    add_test(NAME recomp COMMAND test_recomp WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  endif()

  # the in-game overlay: its definition, logic and drawing at every size (no SDL), and the
  # launcher's settings and save-slot page
  add_executable(test_overlay tests/test_overlay.c src/launcher/settings.c src/launcher/choice_page.c)
  target_include_directories(test_overlay PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../libs)
  target_link_libraries(test_overlay PRIVATE pen_ui)
  target_compile_options(test_overlay PRIVATE ${PEN_WARNINGS})
  pen_embed_overlay(test_overlay "${PEN_OVERLAY_JSON}" pen_overlay_json)
  add_test(NAME overlay COMMAND test_overlay WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  # the template's own overlay tests, on its fixture
  add_executable(test_overlay_shared tests/test_overlay_shared.c)
  target_link_libraries(test_overlay_shared PRIVATE pen_ui)
  target_compile_options(test_overlay_shared PRIVATE ${PEN_WARNINGS})
  pen_embed_overlay(test_overlay_shared "${CMAKE_CURRENT_SOURCE_DIR}/tests/overlay_demo.json" pen_overlay_demo_json)
  add_test(NAME overlay_shared COMMAND test_overlay_shared WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

  # the template's launcher (no SDL): cartridges, actions, navigation, the mouse, the generic
  # cartridge, drawing at several sizes
  add_executable(test_launcher tests/test_launcher.c src/launcher/launcher_ui.c src/launcher/launcher_draw.c)
  target_include_directories(test_launcher PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../libs)
  target_link_libraries(test_launcher PRIVATE pen_ui)
  target_compile_options(test_launcher PRIVATE ${PEN_WARNINGS})
  add_test(NAME launcher COMMAND test_launcher WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  add_test(NAME overlay_json COMMAND penguin_ovtool check "${PEN_OVERLAY_JSON}")
  # fails when recomplauncher.json's settings no longer match overlay.json
  add_test(NAME overlay_manifest COMMAND penguin_ovtool manifest "${PEN_OVERLAY_JSON}" "${PEN_MANIFEST}" --check)

  # Smoke tests of the real executable, no game needed.
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/smoke_empty_games)
  add_test(NAME cli_help COMMAND ${PEN_CLI_TARGET} --portable --cli help)
  add_test(NAME cli_scan_empty COMMAND ${PEN_CLI_TARGET} --portable --cli scan ${CMAKE_CURRENT_BINARY_DIR}/smoke_empty_games
           --keys ${CMAKE_CURRENT_SOURCE_DIR}/tests/fake.keys)
  set_tests_properties(cli_scan_empty PROPERTIES PASS_REGULAR_EXPRESSION "no dumps found")
endif()

# ---- the release package (cpack) -------------------------------------------------------
# The programs, the files penguin-tcc needs next to it, and the licences: a zip on Windows, a
# .tar.gz on Linux. Never game data: users bring their own dumps and keys.
#   cmake --build --preset windows-msvc && cpack --config build/windows-msvc/CPackConfig.cmake -C RelWithDebInfo
install(TARGETS penguin RUNTIME DESTINATION .)
if(WIN32)
  install(TARGETS penguin_cli RUNTIME DESTINATION .)
endif()
if(TARGET penguin_tcc)
  install(TARGETS penguin_tcc RUNTIME DESTINATION .)
  install(FILES ${PEN_TCC_FILES} DESTINATION tcc/include)
  install(FILES ${PEN_SDK_FILES} DESTINATION tcc/pen)
  if(WIN32)
    install(FILES "${PEN_TCC_DIR}/win32/lib/chkstk.S" DESTINATION tcc/lib)
  endif()
endif()
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../README.md" DESTINATION .)
# RecompLauncher reads its setup and settings for Penguin Explosion beside the program
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/packaging/recomplauncher.json" DESTINATION .)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE" DESTINATION licenses RENAME Penguin-Explosion-MIT.txt)
install(FILES "${PEN_LIBS_DIR}/SDL/LICENSE.txt" DESTINATION licenses RENAME SDL3-zlib.txt)
install(FILES "${PEN_LIBS_DIR}/fonts/OFL-InterTight.txt" "${PEN_LIBS_DIR}/fonts/OFL-SpaceGrotesk.txt"
              "${PEN_LIBS_DIR}/fonts/OFL-JetBrainsMono.txt" DESTINATION licenses)
install(FILES "${PEN_LIBS_DIR}/kenney/License.txt" DESTINATION licenses RENAME Kenney-Input-Prompts-CC0.txt)
if(TARGET penguin_tcc)
  install(FILES "${PEN_TCC_DIR}/COPYING" DESTINATION licenses RENAME TinyCC-LGPL-2.1.txt)
endif()

# Which versions of SDL3 and TinyCC went in, and where TinyCC's source is (LGPL: penguin-tcc is
# TinyCC unchanged, built as its own program; its source must stay available to users).
find_package(Git QUIET)
set(_sdl_ver "see libs/SDL")
set(_tcc_rev "see libs/tinycc")
if(GIT_FOUND)
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PEN_LIBS_DIR}/SDL" describe --tags OUTPUT_VARIABLE _v
                  OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _r)
  if(_r EQUAL 0)
    set(_sdl_ver "${_v}")
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PEN_TCC_DIR}" rev-parse HEAD OUTPUT_VARIABLE _v
                  OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _r)
  if(_r EQUAL 0)
    set(_tcc_rev "${_v}")
  endif()
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/THIRD-PARTY.txt"
"Penguin Explosion ${PROJECT_VERSION} uses:

- SDL3 (${_sdl_ver}), zlib licence (SDL3-zlib.txt), built into the program.
  https://github.com/libsdl-org/SDL
- TinyCC (commit ${_tcc_rev}), GNU LGPL 2.1 (TinyCC-LGPL-2.1.txt), unchanged, as the
  separate program penguin-tcc. Its source: https://github.com/TinyCC/tinycc at that commit,
  also the libs/tinycc submodule of the Penguin Explosion repository.
- Inter Tight, Space Grotesk and JetBrains Mono, SIL Open Font Licence 1.1 (OFL-*.txt), built
  into the program (the launcher and the in-game overlay).
- Kenney Input Prompts, CC0 (Kenney-Input-Prompts-CC0.txt): the overlay's button pictures.

No game data is included: Penguin Explosion runs your own dumps with your own keys.
")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/THIRD-PARTY.txt" DESTINATION licenses)

set(CPACK_PACKAGE_NAME "penguin-explosion")
set(CPACK_PACKAGE_VENDOR "Penguin Explosion contributors")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
if(WIN32)
  set(CPACK_GENERATOR ZIP)
  set(_pkg_os windows)
else()
  set(CPACK_GENERATOR TGZ)
  string(TOLOWER "${CMAKE_SYSTEM_NAME}" _pkg_os)
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _pkg_cpu)
if(_pkg_cpu MATCHES "amd64|x86_64")
  set(_pkg_cpu x64)
endif()
set(CPACK_PACKAGE_FILE_NAME "penguin-explosion-${PROJECT_VERSION}-${_pkg_os}-${_pkg_cpu}")
set(CPACK_PACKAGE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/package")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
include(CPack)
