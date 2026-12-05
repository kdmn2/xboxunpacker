cmake_minimum_required(VERSION 3.20)
project(xboxunpacker LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(XBOXUNPACKER_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer (non-static)" OFF)
option(XBOXUNPACKER_STATIC "Link the final executable statically" ON)

# Force static system libraries for the vendored libarchive build.
set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ENABLE_OPENSSL OFF CACHE BOOL "" FORCE)
set(ENABLE_MBEDTLS OFF CACHE BOOL "" FORCE)
set(ENABLE_NETTLE OFF CACHE BOOL "" FORCE)
set(ENABLE_MD OFF CACHE BOOL "" FORCE)
set(ENABLE_LIBB2 OFF CACHE BOOL "" FORCE)
set(ENABLE_LZO OFF CACHE BOOL "" FORCE)
set(ENABLE_LIBXML2 OFF CACHE BOOL "" FORCE)
set(ENABLE_BSDXML OFF CACHE BOOL "" FORCE)
set(ENABLE_EXPAT OFF CACHE BOOL "" FORCE)
set(ENABLE_WIN32_XMLLITE OFF CACHE BOOL "" FORCE)
set(ENABLE_PCREPOSIX OFF CACHE BOOL "" FORCE)
set(ENABLE_PCRE2POSIX OFF CACHE BOOL "" FORCE)
set(ENABLE_ICONV OFF CACHE BOOL "" FORCE)
set(ENABLE_XATTR OFF CACHE BOOL "" FORCE)
set(ENABLE_ACL OFF CACHE BOOL "" FORCE)
set(ENABLE_TEST OFF CACHE BOOL "" FORCE)
set(ENABLE_COVERAGE OFF CACHE BOOL "" FORCE)
set(ENABLE_TAR OFF CACHE BOOL "" FORCE)
set(ENABLE_CPIO OFF CACHE BOOL "" FORCE)
set(ENABLE_CAT OFF CACHE BOOL "" FORCE)
set(ENABLE_UNZIP OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_CLANG_TIDY OFF CACHE BOOL "" FORCE)

add_subdirectory(third_party/libarchive EXCLUDE_FROM_ALL)

set(XU_WARNINGS
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wformat=2
    -Wstrict-prototypes
    -Wmissing-prototypes
    -Wpointer-arith
    -Wwrite-strings
    -Wvla
    -Wstack-protector
    -fstack-protector-strong
    -ffunction-sections
    -fdata-sections)

add_library(xu_core STATIC
    src/util.c
    src/name.c
    src/safefs.c
    src/xdvdfs.c
    src/extract.c
    src/archive.c
    src/scan.c
    src/ui.c)

target_include_directories(xu_core PUBLIC src)
target_compile_definitions(xu_core PUBLIC _GNU_SOURCE _FILE_OFFSET_BITS=64)
target_compile_options(xu_core PRIVATE ${XU_WARNINGS})
target_link_libraries(xu_core PUBLIC archive_static)

add_executable(xboxunpacker src/main.c)
target_compile_options(xboxunpacker PRIVATE ${XU_WARNINGS})
target_link_libraries(xboxunpacker PRIVATE xu_core)

add_executable(mkarchive tests/mkarchive.c)
target_compile_options(mkarchive PRIVATE ${XU_WARNINGS})
target_link_libraries(mkarchive PRIVATE archive_static)

if(XBOXUNPACKER_SANITIZE)
    foreach(t xu_core xboxunpacker mkarchive)
        target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
        target_link_options(${t} PRIVATE -fsanitize=address,undefined)
    endforeach()
elseif(XBOXUNPACKER_STATIC)
    target_link_options(xboxunpacker PRIVATE -static -Wl,--gc-sections)
    target_link_options(mkarchive PRIVATE -static)
endif()

enable_testing()
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME cli
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.py
                 --binary $<TARGET_FILE:xboxunpacker>
                 --mkarchive $<TARGET_FILE:mkarchive>)
add_test(NAME scan
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scan.py
                 --binary $<TARGET_FILE:xboxunpacker>
                 --mkarchive $<TARGET_FILE:mkarchive>)
add_test(NAME ui_pty
         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ui_pty.py
                 --binary $<TARGET_FILE:xboxunpacker>)
if(XBOXUNPACKER_SANITIZE OR NOT XBOXUNPACKER_STATIC)
    add_test(NAME binary_elf
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_binary.py
                     --binary $<TARGET_FILE:xboxunpacker> --allow-dynamic)
else()
    add_test(NAME binary_elf
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_binary.py
                     --binary $<TARGET_FILE:xboxunpacker>)
endif()
set_tests_properties(cli scan ui_pty PROPERTIES TIMEOUT 600)
set_tests_properties(binary_elf PROPERTIES TIMEOUT 120)