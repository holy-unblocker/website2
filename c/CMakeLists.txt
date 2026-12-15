cmake_minimum_required(VERSION 3.16)
project(hw_website2 C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(WEBSITE2_SANITIZE "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
set(HOLYWISP_ROOT "/home/dev/src/holyWisp" CACHE PATH "Path to holyWisp repository")

find_package(OpenSSL REQUIRED)

add_compile_options(-Wall -Wextra -Werror -Wshadow -Wformat=2)

if(WEBSITE2_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g)
    add_link_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
else()
    add_compile_options(-O2)
endif()

set(WEBSITE2_SOURCES
    src/util.c
    src/proxy_routes.c
    src/routes_theatre.c
    src/routes_cdn.c
    src/routes_site.c
    src/hw_module.c
)

add_library(hw_website2_obj OBJECT ${WEBSITE2_SOURCES})
set_target_properties(hw_website2_obj PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    C_VISIBILITY_PRESET hidden
)
target_include_directories(hw_website2_obj PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${HOLYWISP_ROOT}/include
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_definitions(hw_website2_obj PRIVATE _POSIX_C_SOURCE=200809L _DEFAULT_SOURCE)
target_link_libraries(hw_website2_obj PUBLIC OpenSSL::SSL OpenSSL::Crypto)

add_library(hw_website2 SHARED $<TARGET_OBJECTS:hw_website2_obj>)
set_target_properties(hw_website2 PROPERTIES
    OUTPUT_NAME "hw_website2"
    PREFIX "lib"
    C_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(hw_website2 PRIVATE OpenSSL::SSL OpenSSL::Crypto dl pthread)

add_library(hw_website2_static STATIC $<TARGET_OBJECTS:hw_website2_obj>)
set_target_properties(hw_website2_static PROPERTIES OUTPUT_NAME "hw_website2")
target_link_libraries(hw_website2_static PUBLIC OpenSSL::SSL OpenSSL::Crypto)

enable_testing()

add_executable(test_hw_website2
    tests/test_hw_website2.c
    ${HOLYWISP_ROOT}/src/server/app_registry.c
)
target_include_directories(test_hw_website2 PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${HOLYWISP_ROOT}/include
)
target_compile_definitions(test_hw_website2 PRIVATE
    _POSIX_C_SOURCE=200809L
    WEBSITE2_MODULE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(test_hw_website2 PRIVATE hw_website2_static OpenSSL::SSL OpenSSL::Crypto dl pthread)
add_dependencies(test_hw_website2 hw_website2)

add_test(NAME hw_website2_suite COMMAND test_hw_website2)
