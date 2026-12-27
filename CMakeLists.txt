cmake_minimum_required(VERSION 3.24)
project(Colosseum VERSION 1.10.7 LANGUAGES C)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(COLO_CORE_SHARED "Build colo-core as a shared library (OFF for static)" ON)
option(COLO_CORE_WITH_LLM "Include built-in OpenAI/Anthropic/Gemini HTTP/SSE client and models DB in colo-core" ON)
option(COLO_ONLY_CORE "Build ONLY standalone colo-core library and its tests" OFF)
option(COLOSSEUM_BUILD_SERVER "Build lightweight headless colo-server binary (no WebUI, no TUI)" ON)
option(COLOSSEUM_ONLY_SERVER "Build ONLY colo-server without OpenTUI, libcmark, or embedded WebUI" OFF)

if(NOT COLO_CORE_WITH_LLM AND NOT COLO_ONLY_CORE)
  message(FATAL_ERROR "COLO_CORE_WITH_LLM=OFF requires COLO_ONLY_CORE=ON (colo and colo-server require built-in LLM networking).")
endif()

# Scope COLOSSEUM_VERSION only to translation units that reference it so version bumps
# preserve ccache hits across the rest of the codebase.
set_source_files_properties(
  src/colo_core_api.c
  src/main.c
  src/mcp.c
  src/server.c
  src/updater.c
  tui/commands.c
  tui/view.c
  PROPERTIES COMPILE_DEFINITIONS "COLOSSEUM_VERSION=\"${PROJECT_VERSION}\"")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_POSIX_C_SOURCE=200809L _XOPEN_SOURCE=700)
elseif(APPLE)
  add_compile_definitions(_DARWIN_C_SOURCE)
elseif(WIN32)
  add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()

if(NOT MSVC)
  add_compile_options(-Wall -Wextra -Wpedantic -Wformat=2
    $<$<CONFIG:Release,MinSizeRel>:-ffunction-sections>
    $<$<CONFIG:Release,MinSizeRel>:-fdata-sections>)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0>=2.72)
if(COLO_CORE_WITH_LLM OR NOT COLO_ONLY_CORE)
  pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
  pkg_check_modules(JSON_GLIB REQUIRED IMPORTED_TARGET json-glib-1.0)
endif()
if(NOT COLO_ONLY_CORE)
  pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)
  pkg_check_modules(LUAJIT REQUIRED IMPORTED_TARGET luajit)
endif()

# Bare protocol + profile + prompt + core agent loop (+ optional LLM/models HTTP client).
# Zero dependencies on SQLite, LuaJIT, C packs, MCP, browser, Gladius, snapshot, or workspace.
set(COLO_CORE_SOURCES
  src/protocol.c
  src/profile.c
  src/prompt.c
  src/llm_types.c
  src/core_loop.c
  src/colo_core_api.c)
set(COLO_CORE_PC_REQUIRES "glib-2.0 >= 2.72")
if(COLO_CORE_WITH_LLM)
  list(APPEND COLO_CORE_SOURCES
    src/config.c
    src/llm.c
    src/models_db_live.c)
  string(APPEND COLO_CORE_PC_REQUIRES ", libcurl, json-glib-1.0")
endif()

if(COLO_CORE_SHARED)
  add_library(colo-core SHARED ${COLO_CORE_SOURCES})
else()
  add_library(colo-core STATIC ${COLO_CORE_SOURCES})
  target_compile_definitions(colo-core PUBLIC COLO_CORE_STATIC=1)
endif()
add_library(colo::core ALIAS colo-core)

target_include_directories(colo-core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
  $<INSTALL_INTERFACE:include>)
target_compile_definitions(colo-core
  PRIVATE COLO_CORE_BUILDING=1
  PUBLIC COLO_CORE_WITH_LLM=$<IF:$<BOOL:${COLO_CORE_WITH_LLM}>,1,0>)
target_link_libraries(colo-core PUBLIC PkgConfig::GLIB)
if(COLO_CORE_WITH_LLM)
  target_link_libraries(colo-core PUBLIC PkgConfig::CURL PkgConfig::JSON_GLIB)
  if(WIN32)
    target_link_libraries(colo-core PUBLIC bcrypt ws2_32)
  endif()
endif()
if(WIN32 AND NOT MSVC AND COLO_CORE_SHARED)
  target_link_options(colo-core PRIVATE "-Wl,--export-all-symbols")
endif()
set_target_properties(colo-core PROPERTIES
  OUTPUT_NAME colocore
  VERSION ${PROJECT_VERSION}
  SOVERSION 1)
if(COLO_CORE_SHARED)
  if(APPLE)
    set_target_properties(colo-core PROPERTIES
      BUILD_RPATH "@loader_path"
      INSTALL_RPATH "@loader_path")
  elseif(UNIX)
    set_target_properties(colo-core PROPERTIES
      BUILD_RPATH "\$ORIGIN"
      INSTALL_RPATH "\$ORIGIN")
  endif()
endif()

if(COLO_CORE_WITH_LLM)
  set(COLO_CORE_PC_EXTRA_CFLAGS " -DCOLO_CORE_WITH_LLM=1")
else()
  set(COLO_CORE_PC_EXTRA_CFLAGS " -DCOLO_CORE_WITH_LLM=0")
endif()
if(COLO_CORE_SHARED)
  set(COLO_CORE_PC_REQUIRES_LINE "")
else()
  set(COLO_CORE_PC_REQUIRES_LINE "Requires.private: ${COLO_CORE_PC_REQUIRES}\n")
  string(APPEND COLO_CORE_PC_EXTRA_CFLAGS " -DCOLO_CORE_STATIC=1")
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/colo-core.pc.in"
  "${CMAKE_CURRENT_BINARY_DIR}/colo-core.pc"
  @ONLY)

install(TARGETS colo-core
  COMPONENT core
  LIBRARY DESTINATION lib
  ARCHIVE DESTINATION lib
  RUNTIME DESTINATION bin)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/colo-core.h"
  DESTINATION include
  COMPONENT core)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/colo-core.pc"
  DESTINATION lib/pkgconfig
  COMPONENT core)
if(COLO_CORE_SHARED)
  if(WIN32)
    install(TARGETS colo-core COMPONENT full RUNTIME DESTINATION .)
    install(TARGETS colo-core COMPONENT server RUNTIME DESTINATION .)
  else()
    install(TARGETS colo-core COMPONENT full LIBRARY DESTINATION lib)
    install(TARGETS colo-core COMPONENT server LIBRARY DESTINATION lib)
  endif()
endif()

if(NOT COLO_ONLY_CORE)
  # Built-in 9 C packs + tool implementations, LuaJIT addon loader, MCP, browser, workspace, snapshot.
  add_library(colo-packs STATIC
    src/tools.c
    src/win_spawn.c
    src/lua_pack.c
    src/mcp.c
    src/browser.c
    src/workspace.c
    src/snapshot.c
    src/packs/packs_registry.c
    src/packs/pack_dialog.c
    src/packs/pack_fs.c
    src/packs/pack_exec.c
    src/packs/pack_web.c
    src/packs/pack_vision.c
    src/packs/pack_skills.c
    src/packs/pack_mcp.c
    src/packs/pack_browser.c
    src/packs/pack_swarm.c
    src/packs/pack_install.c)
  target_include_directories(colo-packs PUBLIC src src/packs)
  target_link_libraries(colo-packs PUBLIC
    colo-core
    PkgConfig::LUAJIT)
  if(NOT MSVC)
    target_link_libraries(colo-packs PUBLIC m)
  endif()

  # Headless Colosseum runtime (SQLite session store, Gladius backend, full Agent orchestrator).
  add_library(colo-runtime STATIC
    src/session.c
    src/gladius.c
    src/agent.c)
  target_include_directories(colo-runtime PUBLIC src)
  target_link_libraries(colo-runtime PUBLIC
    colo-packs
    PkgConfig::SQLITE)

  if(NOT COLOSSEUM_ONLY_SERVER)
    set(WEB_ASSETS_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/web_assets.h")
    add_custom_command(
      OUTPUT "${WEB_ASSETS_HEADER}"
      COMMAND ${CMAKE_COMMAND}
        -DWEB_DIR=${CMAKE_CURRENT_SOURCE_DIR}/web
        -DDOCS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/docs
        -DOUT_HEADER=${WEB_ASSETS_HEADER}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedWebAssets.cmake
      DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedWebAssets.cmake
        ${CMAKE_CURRENT_SOURCE_DIR}/web/index.html
        ${CMAKE_CURRENT_SOURCE_DIR}/web/styles.css
        ${CMAKE_CURRENT_SOURCE_DIR}/web/app.js
        ${CMAKE_CURRENT_SOURCE_DIR}/web/mark.svg
        ${CMAKE_CURRENT_SOURCE_DIR}/docs/addons.md
        ${CMAKE_CURRENT_SOURCE_DIR}/docs/skills.md
      COMMENT "Embedding web UI assets and addon/skill reference docs into web_assets.h")

    add_library(colo-runtime-ui STATIC
      src/builder.c
      src/themes.c
      src/updater.c
      src/server.c
      "${WEB_ASSETS_HEADER}")
    target_include_directories(colo-runtime-ui PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(colo-runtime-ui PUBLIC colo-runtime)
    if(WIN32)
      target_link_libraries(colo-runtime-ui PUBLIC shell32)
    endif()

    include(cmake/OpenTUI.cmake)
    pkg_check_modules(CMARK REQUIRED IMPORTED_TARGET libcmark)
    set(COLO_SOURCES
      src/main.c
      tui/terminal.c
      tui/view.c
      tui/chat.c
      tui/art.c
      tui/commands.c
      tui/diff.c
      tui/selection.c
      tui/rich.c
      tui/image.c
      tui/studio.c)
    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/colosseum.rc")
      list(APPEND COLO_SOURCES packaging/windows/colosseum.rc)
    endif()
    add_executable(colo ${COLO_SOURCES})
    target_include_directories(colo PRIVATE tui)
    target_link_libraries(colo PRIVATE colo-runtime-ui OpenTUI PkgConfig::CMARK)
    if(NOT MSVC)
      target_link_libraries(colo PRIVATE m)
      if(APPLE)
        target_link_options(colo PRIVATE $<$<CONFIG:Release,MinSizeRel>:-Wl,-dead_strip>)
      else()
        target_link_options(colo PRIVATE $<$<CONFIG:Release,MinSizeRel>:-Wl,--gc-sections,-s>)
      endif()
    endif()

    if(APPLE)
      set_target_properties(colo PROPERTIES
        BUILD_RPATH "@executable_path;@executable_path/lib;${OPENTUI_ROOT}"
        INSTALL_RPATH "@executable_path;@executable_path/lib")
    elseif(UNIX)
      set_target_properties(colo PROPERTIES
        BUILD_RPATH "\$ORIGIN;\$ORIGIN/lib;${OPENTUI_ROOT}"
        INSTALL_RPATH "\$ORIGIN/lib;\$ORIGIN")
      target_link_options(colo PRIVATE "LINKER:--disable-new-dtags")
    endif()

    add_custom_command(TARGET colo POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${OPENTUI_RUNTIME_LIB}"
        "$<TARGET_FILE_DIR:colo>"
      COMMENT "Copying OpenTUI runtime library next to colo")

    install(TARGETS colo RUNTIME DESTINATION . COMPONENT full)
    install(FILES "${OPENTUI_RUNTIME_LIB}" DESTINATION . COMPONENT full)
  endif()

  if(COLOSSEUM_BUILD_SERVER OR COLOSSEUM_ONLY_SERVER)
    set(COLO_SERVER_SOURCES
      src/main.c
      src/server.c
      src/updater.c)
    add_executable(colo-server ${COLO_SERVER_SOURCES})
    target_compile_definitions(colo-server PRIVATE COLOSSEUM_SERVER_ONLY=1)
    target_link_libraries(colo-server PRIVATE colo-runtime)
    if(NOT MSVC)
      target_link_libraries(colo-server PRIVATE m)
      if(APPLE)
        target_link_options(colo-server PRIVATE $<$<CONFIG:Release,MinSizeRel>:-Wl,-dead_strip>)
      else()
        target_link_options(colo-server PRIVATE $<$<CONFIG:Release,MinSizeRel>:-Wl,--gc-sections,-s>)
      endif()
    endif()
    if(APPLE)
      set_target_properties(colo-server PROPERTIES
        BUILD_RPATH "@executable_path;@executable_path/lib"
        INSTALL_RPATH "@executable_path;@executable_path/lib")
    elseif(UNIX)
      set_target_properties(colo-server PROPERTIES
        BUILD_RPATH "\$ORIGIN/lib;\$ORIGIN"
        INSTALL_RPATH "\$ORIGIN/lib;\$ORIGIN")
      target_link_options(colo-server PRIVATE "LINKER:--disable-new-dtags")
    endif()
    install(TARGETS colo-server RUNTIME DESTINATION . COMPONENT server)
  endif()
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(colo_core_c_api tests/colo_core_c_api.c)
  target_link_libraries(colo_core_c_api PRIVATE colo::core)
  add_test(NAME colo_core_c_api COMMAND colo_core_c_api)

  add_executable(core_isolated tests/core_isolated.c)
  target_link_libraries(core_isolated PRIVATE colo-core)
  add_test(NAME core_isolated COMMAND core_isolated)

  if(APPLE)
    set_target_properties(colo_core_c_api core_isolated PROPERTIES BUILD_RPATH "@executable_path")
  elseif(UNIX)
    set_target_properties(colo_core_c_api core_isolated PROPERTIES BUILD_RPATH "\$ORIGIN")
  endif()

  if(NOT COLO_ONLY_CORE AND NOT COLOSSEUM_ONLY_SERVER)
    add_executable(core_tests tests/core.c)
    target_link_libraries(core_tests PRIVATE colo-runtime-ui)
    if(WIN32)
      target_link_libraries(core_tests PRIVATE ws2_32)
    endif()
    if(APPLE)
      set_target_properties(core_tests PROPERTIES BUILD_RPATH "@executable_path")
    elseif(UNIX)
      set_target_properties(core_tests PROPERTIES BUILD_RPATH "\$ORIGIN")
    endif()
    add_test(NAME core COMMAND core_tests)
    if(NOT WIN32)
      find_package(Python3 COMPONENTS Interpreter REQUIRED)
      add_test(NAME terminal COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/terminal.py $<TARGET_FILE:colo>)
      set_tests_properties(terminal PROPERTIES TIMEOUT 90)
      find_program(XVFB_RUN xvfb-run)
      if(XVFB_RUN)
        get_filename_component(XVFB_BIN_DIR "${XVFB_RUN}" DIRECTORY)
        add_test(NAME clipboard COMMAND ${XVFB_RUN} -a ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/clipboard.py $<TARGET_FILE:colo>)
        set_tests_properties(clipboard PROPERTIES TIMEOUT 15 SKIP_RETURN_CODE 77
          ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${XVFB_BIN_DIR}")
      endif()
    endif()
  endif()
endif()
