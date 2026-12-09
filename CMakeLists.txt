cmake_minimum_required(VERSION 3.24)
project(Colosseum VERSION 1.2.0 LANGUAGES C)
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_compile_definitions(COLOSSEUM_VERSION="${PROJECT_VERSION}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_compile_definitions(_POSIX_C_SOURCE=200809L _XOPEN_SOURCE=700)
elseif(APPLE)
  add_compile_definitions(_DARWIN_C_SOURCE)
elseif(WIN32)
  add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()

if(NOT MSVC)
  add_compile_options(-Wall -Wextra -Wpedantic -Wformat=2)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0>=2.72)
pkg_check_modules(SQLITE REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
pkg_check_modules(JSON_GLIB REQUIRED IMPORTED_TARGET json-glib-1.0)

add_library(arena_core
  src/config.c
  src/profile.c
  src/prompt.c
  src/protocol.c
  src/workspace.c
  src/snapshot.c
  src/tools.c
  src/gladius.c
  src/llm.c
  src/session.c
  src/agent.c)
target_include_directories(arena_core PUBLIC src)
target_link_libraries(arena_core PUBLIC
  PkgConfig::GLIB
  PkgConfig::SQLITE
  PkgConfig::CURL
  PkgConfig::JSON_GLIB)
if(WIN32)
  target_link_libraries(arena_core PUBLIC bcrypt)
endif()

include(cmake/OpenTUI.cmake)
pkg_check_modules(CMARK REQUIRED IMPORTED_TARGET libcmark)
add_executable(colo
  src/main.c
  tui/terminal.c
  tui/view.c
  tui/chat.c
  tui/art.c
  tui/theme.c
  tui/commands.c
  tui/diff.c
  tui/selection.c
  tui/rich.c
  tui/image.c)
target_include_directories(colo PRIVATE tui)
target_link_libraries(colo PRIVATE arena_core OpenTUI PkgConfig::CMARK)
if(NOT MSVC)
  target_link_libraries(colo PRIVATE m)
endif()

if(APPLE)
  set_target_properties(colo PROPERTIES
    BUILD_RPATH "@executable_path;@executable_path/lib;${OPENTUI_ROOT}"
    INSTALL_RPATH "@executable_path;@executable_path/lib")
elseif(UNIX)
  set_target_properties(colo PROPERTIES
    BUILD_RPATH "\$ORIGIN;${OPENTUI_ROOT}"
    INSTALL_RPATH "\$ORIGIN")
endif()

add_custom_command(TARGET colo POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${OPENTUI_RUNTIME_LIB}"
    "$<TARGET_FILE_DIR:colo>"
  COMMENT "Copying OpenTUI runtime library next to colo")

install(TARGETS colo RUNTIME DESTINATION .)
install(FILES "${OPENTUI_RUNTIME_LIB}" DESTINATION .)

include(CTest)
if(BUILD_TESTING)
  add_executable(core_tests tests/core.c)
  target_link_libraries(core_tests PRIVATE arena_core)
  if(WIN32)
    target_link_libraries(core_tests PRIVATE ws2_32)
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
