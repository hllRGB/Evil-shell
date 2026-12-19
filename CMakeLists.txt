cmake_minimum_required(VERSION 3.20)
project(evsh C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

file(GLOB EVSH_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)

add_executable(evsh ${EVSH_SOURCES})
target_include_directories(evsh PRIVATE src)
target_compile_options(evsh PRIVATE
  -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
  -Wnullability -Wno-nullability-completeness
  -fno-omit-frame-pointer)
target_link_libraries(evsh PRIVATE m)

option(EVSH_NULLABILITY_COMPLETENESS "Warn about missing nullability annotations" OFF)
if(EVSH_NULLABILITY_COMPLETENESS)
  target_compile_options(evsh PRIVATE -Wnullability-completeness)
endif()

# static analysis: clang --analyze over all sources
add_custom_target(analyze
  COMMAND ${CMAKE_C_COMPILER} --analyze -Xanalyzer -analyzer-output=text
          -std=gnu23 -Isrc ${EVSH_SOURCES}
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  COMMENT "Running clang static analyzer"
  VERBATIM)

# bash differential regression tests
file(GLOB EVSH_TESTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/t_*.sh)
add_custom_target(check
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_diff.sh $<TARGET_FILE:evsh> ${EVSH_TESTS}
  DEPENDS evsh
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  COMMENT "Running bash differential tests"
  VERBATIM)

# bash's own test suite (needs the unpacked bash source in ref/)
add_custom_target(check-bash
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_bash_suite.sh $<TARGET_FILE:evsh>
  DEPENDS evsh
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  COMMENT "Running bash's own test suite against evsh"
  VERBATIM)

# scan-build static analysis (HTML report under design/findings/scan-build)
find_program(SCAN_BUILD_EXECUTABLE scan-build)
if(SCAN_BUILD_EXECUTABLE)
  add_custom_target(scan-build
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_scanbuild.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running scan-build static analysis"
    VERBATIM)
endif()

# GNU readline for the interactive REPL (optional but expected here)
find_path(READLINE_INCLUDE_DIR readline/readline.h)
find_library(READLINE_LIBRARY readline)
if(READLINE_INCLUDE_DIR AND READLINE_LIBRARY)
  target_include_directories(evsh PRIVATE ${READLINE_INCLUDE_DIR})
  target_link_libraries(evsh PRIVATE ${READLINE_LIBRARY})
  target_compile_definitions(evsh PRIVATE HAVE_READLINE=1)
endif()
