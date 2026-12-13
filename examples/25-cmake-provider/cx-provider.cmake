# Written by `cx init --cmake-preset`. The `cx` preset of CMakePresets.json passes this file as
# CMAKE_PROJECT_TOP_LEVEL_INCLUDES, so find_package() of the dependencies in cx.toml is answered by
# cx. A fresh clone has no target/cx/provider/ yet: run `cx cmake-provider` (cx must be in PATH).
set(_cx_provider "${CMAKE_CURRENT_LIST_DIR}/target/cx/provider/provider.cmake")
if(NOT EXISTS "${_cx_provider}")
  find_program(CX_EXECUTABLE cx REQUIRED)
  execute_process(COMMAND "${CX_EXECUTABLE}" cmake-provider WORKING_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}"
                  OUTPUT_QUIET RESULT_VARIABLE _cx_result)
  if(NOT _cx_result EQUAL 0)
    message(FATAL_ERROR "cx: `cx cmake-provider` failed; run it in ${CMAKE_CURRENT_LIST_DIR} to see why")
  endif()
endif()
include("${_cx_provider}")
