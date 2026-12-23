cmake_minimum_required(VERSION 3.20)
project(GameNet LANGUAGES C CXX)

set(LUA_ARCHIVE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua-5.4.7.tar.gz")
file(SHA256 "${LUA_ARCHIVE}" LUA_HASH)
if(NOT LUA_HASH STREQUAL "9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30")
  message(FATAL_ERROR "Lua archive mismatch")
endif()
file(ARCHIVE_EXTRACT INPUT "${LUA_ARCHIVE}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
set(LUA_SRC "${CMAKE_CURRENT_BINARY_DIR}/lua-5.4.7/src")
file(GLOB LUA_FILES "${LUA_SRC}/*.c")
list(REMOVE_ITEM LUA_FILES "${LUA_SRC}/lua.c" "${LUA_SRC}/luac.c")
add_library(game_lua STATIC ${LUA_FILES})
target_include_directories(game_lua PUBLIC "${LUA_SRC}")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT MSVC)
  set(GN_WARNINGS -Wall -Wextra -Wpedantic)
endif()

# ---- 网络层（第一阶段已有） -------------------------------------------------
add_library(gamenet src/server.cpp)
target_include_directories(gamenet PUBLIC include)
target_compile_features(gamenet PUBLIC cxx_std_17)
if(WIN32)
  target_link_libraries(gamenet PUBLIC ws2_32)
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "GameNet supports Linux and Windows")
endif()
if(NOT MSVC)
  target_compile_options(gamenet PRIVATE ${GN_WARNINGS})
endif()

# ---- AOI 库 -----------------------------------------------------------------
add_library(aoi
  src/aoi/aoi.cpp
  src/aoi/uniform_grid.cpp
  src/aoi/quadtree.cpp
  src/aoi/bruteforce.cpp
  src/aoi/bench.cpp)
target_include_directories(aoi PUBLIC include)
target_compile_options(aoi PRIVATE ${GN_WARNINGS})

# ---- 场景服内核（AOI + 命令语义） --------------------------------------------
add_library(scene
  src/scene/scene.cpp
  src/scene/gameplay.cpp
  src/scene/snapshot.cpp
  src/scene/protocol.cpp
  src/scene/server.cpp)
target_include_directories(scene PUBLIC include)
find_package(Threads REQUIRED)
target_link_libraries(scene PUBLIC aoi Threads::Threads game_lua)
target_compile_options(scene PRIVATE ${GN_WARNINGS})

# ---- 可执行文件 --------------------------------------------------------------
add_executable(echo_server examples/echo.cpp)
target_link_libraries(echo_server PRIVATE gamenet)
if(NOT MSVC)
  target_compile_options(echo_server PRIVATE ${GN_WARNINGS})
endif()

add_executable(aoi_bench tools/aoi_bench.cpp)
target_link_libraries(aoi_bench PRIVATE aoi)
if(NOT MSVC)
  target_compile_options(aoi_bench PRIVATE ${GN_WARNINGS})
endif()

add_executable(replay tools/replay.cpp)
target_link_libraries(replay PRIVATE scene)
add_executable(scene_server tools/scene_server.cpp)
target_link_libraries(scene_server PRIVATE scene)
if(MINGW)
  target_link_options(scene_server PRIVATE -static)
  target_link_options(replay PRIVATE -static)
endif()
if(WIN32)
  target_link_libraries(scene PUBLIC ws2_32 bcrypt)
endif()
if(NOT MSVC)
  target_compile_options(scene_server PRIVATE ${GN_WARNINGS})
endif()
if(NOT MSVC)
  target_compile_options(aoi_bench PRIVATE ${GN_WARNINGS})
endif()

# ---- 测试 -------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_executable(scene_rules tests/scene_rules.cpp)
  target_link_libraries(scene_rules PRIVATE scene)
  add_test(NAME career COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/career.py $<TARGET_FILE:scene_server> $<TARGET_FILE:replay>)
  set_tests_properties(career PROPERTIES TIMEOUT 35)
  add_test(NAME scene_rules COMMAND scene_rules)
  add_test(NAME scene_integration COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scene_server.py $<TARGET_FILE:scene_server>)
  set_tests_properties(scene_integration PROPERTIES TIMEOUT 35)
  add_test(NAME integration COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/check.py $<TARGET_FILE:echo_server>)
  set_tests_properties(integration PROPERTIES TIMEOUT 25)

  add_test(NAME aoi_equivalence COMMAND aoi_bench --ticks 0)
  set_tests_properties(aoi_equivalence PROPERTIES TIMEOUT 120)
endif()
