cmake_minimum_required(VERSION 3.10)
project(phoenix C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(PHOENIX_LIB_SRC
    src/util.c src/crc32.c src/huffman.c src/context.c src/block.c
    src/heal.c src/container.c src/explain.c)

if(MSVC)
  add_compile_options(/W3)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()
if(MINGW)
  add_compile_definitions(__USE_MINGW_ANSI_STDIO=1)
endif()

add_executable(phoenix ${PHOENIX_LIB_SRC} src/main.c)
add_executable(phoenix_unit_tests ${PHOENIX_LIB_SRC} tests/unit.c)
add_executable(phoenix_selfheal_tests ${PHOENIX_LIB_SRC} tests/selfheal.c)

if(NOT MSVC)
  target_link_libraries(phoenix m)
  target_link_libraries(phoenix_unit_tests m)
  target_link_libraries(phoenix_selfheal_tests m)
endif()

enable_testing()
add_test(NAME unit COMMAND phoenix_unit_tests)
