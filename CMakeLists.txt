cmake_minimum_required(VERSION 3.10)

project(ArchiveDB
  VERSION 1.0
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Helpful for VS Code tooling
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_executable(code
  src/main.cpp
  src/user.cpp
  src/case.cpp
  src/date.cpp
  src/parser.cpp
  src/Token.cpp
)

target_include_directories(code
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(server
  src/http_server.cpp
  src/user.cpp
  src/case.cpp
  src/date.cpp
)

target_include_directories(server
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/web
)

if (NOT MSVC)
  target_link_libraries(server PRIVATE pthread)
endif()

# Reasonable warnings (kept minimal to avoid breaking OJ builds)
if (MSVC)
  target_compile_options(code PRIVATE /W4)
else()
  target_compile_options(code PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Convenience target: run the repo verification script
add_custom_target(verify
  COMMAND ${CMAKE_COMMAND} -E env bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_full_verify.sh
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  USES_TERMINAL
)
