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
  -fno-omit-frame-pointer)
target_link_libraries(evsh PRIVATE m)

# GNU readline for the interactive REPL (optional but expected here)
find_path(READLINE_INCLUDE_DIR readline/readline.h)
find_library(READLINE_LIBRARY readline)
if(READLINE_INCLUDE_DIR AND READLINE_LIBRARY)
  target_include_directories(evsh PRIVATE ${READLINE_INCLUDE_DIR})
  target_link_libraries(evsh PRIVATE ${READLINE_LIBRARY})
  target_compile_definitions(evsh PRIVATE HAVE_READLINE=1)
endif()
