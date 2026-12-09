# The public C header and native library must come from the very same release.
set(OPENTUI_VERSION "v0.9.9")
set(OPENTUI_ROOT "" CACHE PATH "Directory containing opentui.h and the OpenTUI shared library (${OPENTUI_VERSION})")

if(APPLE AND CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES MATCHES ";")
  set(_ot_proc "${CMAKE_OSX_ARCHITECTURES}")
else()
  set(_ot_proc "${CMAKE_SYSTEM_PROCESSOR}")
endif()

if(NOT OPENTUI_ROOT)
  include(FetchContent)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_ot_os "linux")
    if(_ot_proc MATCHES "^(x86_64|amd64|AMD64)$")
      set(_ot_arch "x64")
      set(_ot_sha "abd03e0d1fd8ad79948f133cae9cc97421a9116802b81929465deb7bc0365660")
    elseif(_ot_proc MATCHES "^(aarch64|arm64|ARM64)$")
      set(_ot_arch "arm64")
      set(_ot_sha "629e3c5777578da3cc743de5bdbd22f594163b56a326b03e43d6ed8c831d46ad")
    else()
      message(FATAL_ERROR "Set OPENTUI_ROOT for Linux architecture '${_ot_proc}'.")
    endif()
  elseif(APPLE)
    set(_ot_os "darwin")
    if(_ot_proc MATCHES "^(aarch64|arm64|ARM64)$")
      set(_ot_arch "arm64")
      set(_ot_sha "c576d7ac40dfa0d9a50343c338da0936e5f89cf4c3f1132f6a830a5873c382b5")
    elseif(_ot_proc MATCHES "^(x86_64|amd64|AMD64)$")
      set(_ot_arch "x64")
      set(_ot_sha "f25ef248dad776a85f5fdc497c904e35f2e299a67fed6d724141b0ae24d5399b")
    else()
      message(FATAL_ERROR "Set OPENTUI_ROOT for macOS architecture '${_ot_proc}'.")
    endif()
  elseif(WIN32)
    set(_ot_os "windows")
    if(_ot_proc MATCHES "^(x86_64|amd64|AMD64)$")
      set(_ot_arch "x64")
      set(_ot_sha "0fe8e5eacb66baceb9f8114c4bad37e640693a13f42387c98ac71a7b75e71502")
    elseif(_ot_proc MATCHES "^(aarch64|arm64|ARM64)$")
      set(_ot_arch "arm64")
      set(_ot_sha "8dc973b223756b5a2bbdb08bd6c52caff469a3c02b03b033481d8b2f8adf205a")
    else()
      message(FATAL_ERROR "Set OPENTUI_ROOT for Windows architecture '${_ot_proc}'.")
    endif()
  else()
    message(FATAL_ERROR "Unsupported platform '${CMAKE_SYSTEM_NAME}'; set OPENTUI_ROOT manually.")
  endif()

  FetchContent_Declare(opentui_native
    URL "https://github.com/anomalyco/opentui/releases/download/${OPENTUI_VERSION}/opentui-native-${OPENTUI_VERSION}-${_ot_os}-${_ot_arch}.zip"
    URL_HASH SHA256=${_ot_sha}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(opentui_native)
  set(OPENTUI_ROOT "${opentui_native_SOURCE_DIR}")
endif()

add_library(OpenTUI SHARED IMPORTED)
if(WIN32)
  set(OPENTUI_RUNTIME_LIB "${OPENTUI_ROOT}/opentui.dll")
  set_target_properties(OpenTUI PROPERTIES
    IMPORTED_LOCATION "${OPENTUI_ROOT}/opentui.dll"
    IMPORTED_IMPLIB "${OPENTUI_ROOT}/opentui.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${OPENTUI_ROOT}")
elseif(APPLE)
  set(OPENTUI_RUNTIME_LIB "${OPENTUI_ROOT}/libopentui.dylib")
  set_target_properties(OpenTUI PROPERTIES
    IMPORTED_LOCATION "${OPENTUI_ROOT}/libopentui.dylib"
    INTERFACE_INCLUDE_DIRECTORIES "${OPENTUI_ROOT}")
else()
  set(OPENTUI_RUNTIME_LIB "${OPENTUI_ROOT}/libopentui.so")
  set_target_properties(OpenTUI PROPERTIES
    IMPORTED_LOCATION "${OPENTUI_ROOT}/libopentui.so"
    INTERFACE_INCLUDE_DIRECTORIES "${OPENTUI_ROOT}")
endif()
