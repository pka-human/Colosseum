# The public C header and native library must come from the very same release.
set(OPENTUI_ROOT "" CACHE PATH "Directory containing opentui.h and libopentui.so (v0.9.9)")
if(NOT OPENTUI_ROOT)
  include(FetchContent)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "This terminal host currently supports Linux.")
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(ot_arch x64)
    set(ot_sha abd03e0d1fd8ad79948f133cae9cc97421a9116802b81929465deb7bc0365660)
  elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(ot_arch arm64)
    set(ot_sha 629e3c5777578da3cc743de5bdbd22f594163b56a326b03e43d6ed8c831d46ad)
  else()
    message(FATAL_ERROR "Set OPENTUI_ROOT for this architecture.")
  endif()
  FetchContent_Declare(opentui_native
    URL "https://github.com/anomalyco/opentui/releases/download/v0.9.9/opentui-native-v0.9.9-linux-${ot_arch}.zip"
    URL_HASH SHA256=${ot_sha} DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(opentui_native)
  set(OPENTUI_ROOT "${opentui_native_SOURCE_DIR}")
endif()
add_library(OpenTUI SHARED IMPORTED)
set_target_properties(OpenTUI PROPERTIES IMPORTED_LOCATION "${OPENTUI_ROOT}/libopentui.so"
  INTERFACE_INCLUDE_DIRECTORIES "${OPENTUI_ROOT}")
