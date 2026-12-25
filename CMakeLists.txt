cmake_minimum_required(VERSION 3.21)
project(win11-toggle-rounded-corners VERSION 1.5.0 LANGUAGES CXX RC)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "An x64 Windows toolchain is required")
endif()

option(ENABLE_WARP "Build the Zydis-based --no-patching mode" ON)
if(MSVC)
    option(MSVC_USE_STATIC_CRT "Link the static MSVC runtime" OFF)
    if(MSVC_USE_STATIC_CRT)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
endif()

configure_file(cmake/version.h.in version.h @ONLY)
add_executable(${PROJECT_NAME} WIN32 main.cpp uac.rc)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_20)
target_compile_definitions(${PROJECT_NAME} PRIVATE NOMINMAX)
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(${PROJECT_NAME} PRIVATE advapi32 user32)

if(ENABLE_WARP)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/deps/zydis/dependencies/zycore/CMakeLists.txt")
        message(FATAL_ERROR "Run git submodule update --init --recursive or configure with -DENABLE_WARP=OFF")
    endif()
    enable_language(C)
    option(ZYDIS_BUILD_TOOLS "Build Zydis tools" OFF)
    option(ZYDIS_BUILD_EXAMPLES "Build Zydis examples" OFF)
    option(ZYDIS_BUILD_DOXYGEN "Build Zydis documentation" OFF)
    add_subdirectory(deps/zydis EXCLUDE_FROM_ALL)
    target_sources(${PROJECT_NAME} PRIVATE warp.cpp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE ENABLE_WARP)
    target_link_libraries(${PROJECT_NAME} PRIVATE Zydis)
endif()

if(MSVC)
    target_compile_options(${PROJECT_NAME} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
    # Use main in a GUI executable. The application supplies its own UAC manifest.
    target_link_options(${PROJECT_NAME} PRIVATE /ENTRY:mainCRTStartup /MANIFEST:NO)
elseif(MINGW)
    target_link_options(${PROJECT_NAME} PRIVATE -static)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # Recent MinGW GCC appends default-manifest.o even when uac.rc supplies resource 1.
        set(manifest_filter "${CMAKE_CURRENT_SOURCE_DIR}/cmake/mingw-manifest.ld")
        target_link_options(${PROJECT_NAME} PRIVATE "-Wl,-T,${manifest_filter}")
        set_property(TARGET ${PROJECT_NAME} APPEND PROPERTY LINK_DEPENDS "${manifest_filter}")
    endif()
endif()

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/output/${CMAKE_CXX_COMPILER_ID}-x64-${CMAKE_BUILD_TYPE}"
        CACHE PATH "Install path prefix" FORCE)
endif()

# A Linux host cannot resolve Windows runtime imports during cross-installation.
if(NOT CMAKE_CROSSCOMPILING)
    set(runtime_deps RUNTIME_DEPENDENCIES
        PRE_EXCLUDE_REGEXES "^(api-ms-|ext-ms-)"
        POST_EXCLUDE_REGEXES "[Ss][Yy][Ss][Tt][Ee][Mm]32/")
endif()
install(TARGETS ${PROJECT_NAME} ${runtime_deps} RUNTIME DESTINATION bin)
