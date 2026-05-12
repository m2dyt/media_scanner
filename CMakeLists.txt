cmake_minimum_required(VERSION 3.14)

project(media_scanner
    VERSION 1.0.0
    DESCRIPTION "Periodic home-directory multimedia scanner with HTTP JSON API"
    LANGUAGES CXX
)

# Require C++17 for std::filesystem
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Build type defaults to Release
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ── Executable ──────────────────────────────────────────────────────────────
add_executable(media_scanner main.cpp)

# Compiler warnings
target_compile_options(media_scanner PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
)

# Link std::filesystem (required by GCC < 9 and some Clang versions)
target_link_libraries(media_scanner PRIVATE
    $<$<CXX_COMPILER_ID:GNU>:stdc++fs>
    Threads::Threads
)

find_package(Threads REQUIRED)
target_link_libraries(media_scanner PRIVATE Threads::Threads)

# ── Install ─────────────────────────────────────────────────────────────────
install(TARGETS media_scanner RUNTIME DESTINATION bin)
