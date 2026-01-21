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

set(ARCHIVEDB_HEADERS
  include/case.hpp
  include/date.hpp
  include/parser.hpp
  include/storage.hpp
  include/Token.hpp
  include/user.hpp
)

add_executable(server
  src/http_server.cpp
  src/user.cpp
  src/case.cpp
  src/date.cpp
  ${ARCHIVEDB_HEADERS}
)

target_include_directories(server
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/web
)

if (UNIX)
  target_link_libraries(server PRIVATE pthread)
endif()

# On Windows, build the HTTP server as a GUI subsystem app (no console window).
# http_server.cpp provides a WinMain wrapper that forwards to the normal server entry.
if (WIN32)
  set_target_properties(server PROPERTIES WIN32_EXECUTABLE TRUE)
  # Embed the application icon for Windows builds.
  # server.rc references ChatGPTImage.ico at project root.
  target_sources(server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/server.rc)
endif()

# Copy static web assets next to the server binary for easy Release packaging
add_custom_command(TARGET server POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          ${CMAKE_CURRENT_SOURCE_DIR}/web
          $<TARGET_FILE_DIR:server>/web
  COMMENT "Copying web assets to server output directory"
)

# Copy the application icon next to the server binary (useful for Release packaging)
add_custom_command(TARGET server POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${CMAKE_CURRENT_SOURCE_DIR}/ChatGPTImage.ico
          $<TARGET_FILE_DIR:server>/ChatGPTImage.ico
  COMMENT "Copying ChatGPTImage.ico to server output directory"
)

# Reasonable warnings (kept minimal to avoid breaking OJ builds)
if (MSVC)
  target_compile_options(server PRIVATE /W4 /utf-8)
else()
  target_compile_options(server PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Convenience target: run the repo verification script
add_custom_target(verify
  COMMAND ${CMAKE_COMMAND} -E env bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_full_verify.sh
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
  USES_TERMINAL
)
