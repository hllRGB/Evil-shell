cmake_minimum_required(VERSION 3.20)
project(evil C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
  set(EVIL_ENABLE_DEBUG_DEFAULT OFF)
else()
  set(EVIL_ENABLE_DEBUG_DEFAULT ON)
endif()
option(EVIL_ENABLE_DEBUG "Include internal debug helpers" ${EVIL_ENABLE_DEBUG_DEFAULT})

# POSIX/system header availability checks (advisory; sources are not guarded yet).
include(CheckIncludeFile)
set(EVIL_HEADERS
  assert.h ctype.h dirent.h errno.h fcntl.h fnmatch.h glob.h grp.h
  inttypes.h limits.h locale.h math.h poll.h pwd.h regex.h setjmp.h
  signal.h stdarg.h stdbool.h stddef.h stdint.h stdio.h stdlib.h
  string.h strings.h sys/mman.h sys/resource.h sys/stat.h sys/time.h
  sys/times.h sys/types.h sys/wait.h termios.h time.h unistd.h
  wchar.h wctype.h)
foreach(hdr IN LISTS EVIL_HEADERS)
  string(MAKE_C_IDENTIFIER "HAVE_${hdr}" var)
  string(TOUPPER "${var}" var)
  check_include_file("${hdr}" ${var})
endforeach()

file(GLOB EVIL_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)
if(NOT EVIL_ENABLE_DEBUG)
  list(REMOVE_ITEM EVIL_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/astdump.c)
endif()

add_executable(evil ${EVIL_SOURCES})
target_include_directories(evil PRIVATE src)
target_compile_options(evil PRIVATE
  -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
  -Wnullability -Wno-nullability-completeness
  -fno-omit-frame-pointer)
target_link_libraries(evil PRIVATE m)
if(EVIL_ENABLE_DEBUG)
  target_compile_definitions(evil PRIVATE EVIL_ENABLE_DEBUG=1)
else()
  target_compile_definitions(evil PRIVATE EVIL_ENABLE_DEBUG=0)
endif()

option(EVIL_ENABLE_HELP "Include the help builtin and builtin help texts" ON)
if(EVIL_ENABLE_HELP)
  target_compile_definitions(evil PRIVATE EVIL_ENABLE_HELP=1)
else()
  target_compile_definitions(evil PRIVATE EVIL_ENABLE_HELP=0)
endif()

option(EVIL_STATIC "Link the shell statically (disables readline)" OFF)
if(EVIL_STATIC)
  target_link_options(evil PRIVATE -static)
endif()

option(EVIL_NULLABILITY_COMPLETENESS "Warn about missing nullability annotations" OFF)
if(EVIL_NULLABILITY_COMPLETENESS)
  target_compile_options(evil PRIVATE -Wnullability-completeness)
endif()

# static analysis: clang --analyze over all sources.
# The checker list is kept in sync with tests/run_scanbuild.sh.
set(EVIL_ANALYZER_CHECKERS
  core.BitwiseShift
  deadcode.DeadStores
  optin.core.EnumCastOutOfRange
  optin.core.FixedAddressDereference
  optin.core.UnconditionalVAArg
  optin.portability.UnixAPI
  optin.taint.GenericTaint
  optin.taint.TaintedAlloc
  optin.taint.TaintedDiv
  security.insecureAPI.UncheckedReturn
  unix.Errno
  unix.StdCLibraryFunctions
  unix.Stream
  unix.cstring.BadSizeArg
  unix.cstring.NotNullTerminated
  unix.cstring.NullArg
)
set(EVIL_ANALYZER_ARGS -Xanalyzer -analyzer-config -Xanalyzer mode=deep)
foreach(chk ${EVIL_ANALYZER_CHECKERS})
  list(APPEND EVIL_ANALYZER_ARGS -Xanalyzer -analyzer-checker=${chk})
endforeach()
add_custom_target(analyze
  COMMAND ${CMAKE_C_COMPILER} --analyze -Xanalyzer -analyzer-output=text
          ${EVIL_ANALYZER_ARGS} -std=gnu23
          -DEVIL_ENABLE_HELP=$<BOOL:${EVIL_ENABLE_HELP}>
          -DEVIL_ENABLE_DEBUG=$<BOOL:${EVIL_ENABLE_DEBUG}> -Isrc ${EVIL_SOURCES}
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  COMMENT "Running clang static analyzer"
  VERBATIM)

# bash differential regression tests: one target per test file so ninja
# can run them in parallel (each run gets its own TMPDIR)
file(GLOB EVIL_TESTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/t_*.sh)
set(EVIL_CHECK_TARGETS)
foreach(t ${EVIL_TESTS})
  get_filename_component(name ${t} NAME)
  add_custom_target(check_${name}
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_diff.sh $<TARGET_FILE:evil> ${t}
    DEPENDS evil
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running bash differential test ${name}"
    VERBATIM)
  list(APPEND EVIL_CHECK_TARGETS check_${name})
endforeach()
add_custom_target(check DEPENDS ${EVIL_CHECK_TARGETS})

# bash's own test suite (vendored under tests/bash/)
add_custom_target(check-bash
  COMMAND ${CMAKE_COMMAND} -E env
          BASH_SUITE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/bash
          BASH_SUITE_SUPPORT=${CMAKE_CURRENT_SOURCE_DIR}/tests/bash/support
          bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_bash_suite.sh $<TARGET_FILE:evil>
  DEPENDS evil
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  COMMENT "Running bash's own test suite against evil"
  VERBATIM)

# oils spec suite (differential against bash, report only)
set(OILS_DIR "/mnt/data/git/oils" CACHE PATH "oils source tree")
find_program(PYTHON3_EXECUTABLE python3)
if(PYTHON3_EXECUTABLE AND EXISTS ${OILS_DIR}/spec)
  add_custom_target(check-oils
    COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_oils_spec.py $<TARGET_FILE:evil> ${OILS_DIR}
    DEPENDS evil
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running the oils spec suite against evil"
    VERBATIM)
endif()

# clang-format over the sources (help_docs.h is generated: leave it alone)
find_program(CLANG_FORMAT_EXECUTABLE clang-format)
file(GLOB EVIL_HEADERS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h)
list(REMOVE_ITEM EVIL_HEADERS ${CMAKE_CURRENT_SOURCE_DIR}/src/help_docs.h)
if(CLANG_FORMAT_EXECUTABLE)
  add_custom_target(format
    COMMAND ${CLANG_FORMAT_EXECUTABLE} -i ${EVIL_SOURCES} ${EVIL_HEADERS}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Formatting sources with clang-format"
    VERBATIM)
endif()

# scan-build static analysis (HTML report under design/findings/scan-build)
find_program(SCAN_BUILD_EXECUTABLE scan-build)
if(SCAN_BUILD_EXECUTABLE)
  add_custom_target(scan-build
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_scanbuild.sh
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running scan-build static analysis"
    VERBATIM)
endif()

# GNU readline for the interactive REPL (optional but expected here).
# Not linked in static builds: only the shared object is commonly installed.
if(NOT EVIL_STATIC)
  find_path(READLINE_INCLUDE_DIR readline/readline.h)
  find_library(READLINE_LIBRARY readline)
  if(READLINE_INCLUDE_DIR AND READLINE_LIBRARY)
    target_include_directories(evil PRIVATE ${READLINE_INCLUDE_DIR})
    target_link_libraries(evil PRIVATE ${READLINE_LIBRARY})
    target_compile_definitions(evil PRIVATE HAVE_READLINE=1)
  endif()
endif()
