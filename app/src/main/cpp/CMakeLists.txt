cmake_minimum_required(VERSION 3.22.1)
project(rpg CXX C)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ENGINE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../engine)

add_library(native_app_glue STATIC
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC ${ANDROID_NDK}/sources/android/native_app_glue)

add_library(rpg SHARED
    android_main.cpp
    ${ENGINE}/vk_context.cpp
    ${ENGINE}/world_pack.cpp
    ${ENGINE}/terrain.cpp
    ${ENGINE}/renderer.cpp
    ${ENGINE}/game.cpp
    ${ENGINE}/biome.cpp ${ENGINE}/textures.cpp ${ENGINE}/vegetation.cpp
    ${ENGINE}/prop_meshes.cpp ${ENGINE}/alchemy.cpp ${ENGINE}/ui.cpp ${ENGINE}/game_ui.cpp)
target_include_directories(rpg PRIVATE ${ENGINE})
target_compile_definitions(rpg PRIVATE VK_USE_PLATFORM_ANDROID_KHR)
target_compile_options(rpg PRIVATE -Wall -Wno-missing-field-initializers -O2)
# Keep ANativeActivity_onCreate exported from the glue library.
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -u ANativeActivity_onCreate")
target_link_libraries(rpg native_app_glue android log vulkan z)
