cmake_minimum_required(VERSION 3.14)
project(ice_haven LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Platform libs
if(WIN32)
    set(PLATFORM_LIBS ws2_32)
else()
    set(PLATFORM_LIBS pthread)
endif()

# Framework 静态库
add_library(ice_framework STATIC
    framework/core/actor_scheduler.cpp
    framework/core/framework.cpp
)
target_include_directories(ice_framework PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ice_framework PUBLIC ${PLATFORM_LIBS})

# user_linker
add_executable(user_linker services/user_linker/main.cpp)
target_link_libraries(user_linker PRIVATE ice_framework)

# login_center
add_executable(login_center services/login_center/main.cpp)
target_link_libraries(login_center PRIVATE ice_framework)

# ds_player
add_executable(ds_player services/ds_player/main.cpp)
target_link_libraries(ds_player PRIVATE ice_framework)

# debug_client
add_executable(debug_client services/debug_client/main.cpp)
target_link_libraries(debug_client PRIVATE ice_framework)

# game_server
add_executable(game_server services/game_server/main.cpp)
target_link_libraries(game_server PRIVATE ice_framework)
