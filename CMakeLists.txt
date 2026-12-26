cmake_minimum_required(VERSION 3.25)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
project(PASSO16 VERSION 0.1.0 LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJC OBJCXX)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(PASSO_BUILD_PLUGIN "Build the VST3 plug-in (needs the VST3 SDK)" ON)
option(PASSO_BUILD_TESTS "Build the test programs" ON)

# ---------------------------------------------------------------- core (no SDK)
set(PAGE_HTML ${CMAKE_CURRENT_SOURCE_DIR}/resources/passo16.html)
set(PAGE_CPP ${CMAKE_CURRENT_BINARY_DIR}/page_data.cpp)
add_custom_command(
    OUTPUT ${PAGE_CPP}
    COMMAND ${CMAKE_COMMAND} -DIN=${PAGE_HTML} -DOUT=${PAGE_CPP} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_page.cmake
    DEPENDS ${PAGE_HTML} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_page.cmake
    COMMENT "Embedding passo16.html"
)
add_library(passo_core STATIC
    core/engine.cpp core/model.cpp core/sounds.cpp core/wav.cpp core/hub.cpp core/leds.cpp core/launchpad.cpp core/sampler.cpp ${PAGE_CPP})
target_include_directories(passo_core PUBLIC core third_party/httplib)
set_target_properties(passo_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(WIN32)
    target_link_libraries(passo_core PUBLIC ws2_32 shell32 ole32 winmm)
    target_compile_definitions(passo_core PUBLIC _WIN32_WINNT=0x0A00 NOMINMAX)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(passo_core PUBLIC Threads::Threads)
endif()
if(MSVC)
    target_compile_options(passo_core PRIVATE /utf-8 /bigobj)
endif()

# ---------------------------------------------------------------- tests
if(PASSO_BUILD_TESTS)
    add_executable(render tests/render.cpp)
    target_link_libraries(render PRIVATE passo_core)
    add_executable(hub_test tests/hub_test.cpp)
    target_link_libraries(hub_test PRIVATE passo_core)
    target_compile_definitions(hub_test PRIVATE PASSO_REAL_PAGE=1)
endif()

# ---------------------------------------------------------------- VST3 plug-in
if(PASSO_BUILD_PLUGIN)
    set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES ON CACHE BOOL "" FORCE)   # the validator
    set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
    set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)

    set(vst3sdk_SOURCE_DIR "" CACHE PATH "Folder of the VST3 SDK (empty = download it)")
    if(vst3sdk_SOURCE_DIR)
        add_subdirectory(${vst3sdk_SOURCE_DIR} ${PROJECT_BINARY_DIR}/vst3sdk)
    else()
        include(FetchContent)
        FetchContent_Declare(vst3sdk
            GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
            GIT_TAG v3.8.0_build_66
            GIT_SHALLOW TRUE
            GIT_SUBMODULES base cmake pluginterfaces public.sdk
            GIT_PROGRESS TRUE
        )
        FetchContent_MakeAvailable(vst3sdk)
    endif()
    smtg_enable_vst3_sdk()

    smtg_add_vst3plugin(PASSO-16 plugin/plugin.cpp plugin/version.h)
    target_include_directories(PASSO-16 PRIVATE core)
    smtg_target_set_bundle(PASSO-16
        BUNDLE_IDENTIFIER "it.azws.passo16.vst3"
        COMPANY_NAME "Antonio Zuccon Ghiotto"
    )
    target_link_libraries(PASSO-16 PRIVATE sdk passo_core)
    if(SMTG_LINUX)
        target_link_options(PASSO-16 PRIVATE -Wl,--no-undefined)
    endif()
    if(MSVC)
        target_compile_options(PASSO-16 PRIVATE /utf-8)
    endif()
    if(SMTG_WIN)
        target_sources(PASSO-16 PRIVATE plugin/win32resource.rc)
    endif()
endif()

# a fake host to try the page without a DAW (tests/serve.cpp)
if(PASSO_BUILD_TESTS)
    add_executable(serve tests/serve.cpp)
    target_link_libraries(serve PRIVATE passo_core)
endif()
