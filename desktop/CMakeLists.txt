# Desktop test harness: renders screenshots of the world without a window
# (works with software Vulkan such as lavapipe). Used to check the engine on a PC/CI.
cmake_minimum_required(VERSION 3.16)
project(rpg_desktop CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Vulkan REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)
set(ENGINE ${CMAKE_CURRENT_SOURCE_DIR}/../engine)
add_executable(rpg_screenshot headless.cpp
    ${ENGINE}/vk_context.cpp ${ENGINE}/world_pack.cpp ${ENGINE}/terrain.cpp ${ENGINE}/renderer.cpp ${ENGINE}/game.cpp
    ${ENGINE}/biome.cpp ${ENGINE}/textures.cpp ${ENGINE}/vegetation.cpp
    ${ENGINE}/prop_meshes.cpp ${ENGINE}/alchemy.cpp ${ENGINE}/ui.cpp ${ENGINE}/game_ui.cpp)
target_include_directories(rpg_screenshot PRIVATE ${ENGINE})
target_link_libraries(rpg_screenshot PRIVATE Vulkan::Vulkan ZLIB::ZLIB Threads::Threads)
target_compile_options(rpg_screenshot PRIVATE -Wall -Wextra -Wno-missing-field-initializers -O2)
