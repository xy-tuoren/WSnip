cmake_minimum_required(VERSION 3.24)
project(WSnipOfflineTranslator LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "The WSnip offline translation component requires a Windows toolchain.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64")
    set(CMAKE_SYSTEM_PROCESSOR aarch64)
elseif(CMAKE_GENERATOR_PLATFORM STREQUAL "x64")
    set(CMAKE_SYSTEM_PROCESSOR x86_64)
endif()

# Build the translator separately. The WSnip tray application never loads its libraries.
include(FetchContent)
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_CLI OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WITH_MKL OFF CACHE BOOL "" FORCE)
set(WITH_RUY ON CACHE BOOL "" FORCE)
set(OPENMP_RUNTIME NONE CACHE STRING "" FORCE)
set(RUY_MINIMAL_BUILD ON CACHE BOOL "" FORCE)
set(SPM_ENABLE_SHARED OFF CACHE BOOL "" FORCE)
set(SPM_ENABLE_TCMALLOC OFF CACHE BOOL "" FORCE)
set(SPM_ENABLE_MSVC_MT_BUILD ON CACHE BOOL "" FORCE)
# The ruy submodule predates Windows Arm64 support in cpuinfo.
set(CPUINFO_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(CPUINFO_BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(CPUINFO_BUILD_MOCK_TESTS OFF CACHE BOOL "" FORCE)
set(CPUINFO_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(CpuInfo
    URL https://codeload.github.com/pytorch/cpuinfo/tar.gz/0d9e8c783663a96e299a6d9ee5ae5bb5ed96e07a
    URL_HASH SHA256=5df2d76b52acb005e5b8df27fccbf7e4848a45f14bb21d1f85c2f77e4684038c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_Declare(CTranslate2
    GIT_REPOSITORY https://github.com/OpenNMT/CTranslate2.git
    GIT_TAG 270f605ba80d3c4dc5a73e6a40351420b3deab25
    GIT_SUBMODULES third_party/cpu_features third_party/spdlog third_party/ruy
)
FetchContent_Declare(SentencePiece
    URL https://codeload.github.com/google/sentencepiece/tar.gz/31646a467d2051eb904e0b45de3a73e91fe1c1e3
    URL_HASH SHA256=b4eb17e6bea5c9380ddd79d04d01d6aa5e280be8f3e3cef1f745a80e6d9451ce
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(CpuInfo CTranslate2 SentencePiece)

add_executable(WSnipOfflineTranslator main.cpp ../../src/win/worker_process.cpp)
target_include_directories(WSnipOfflineTranslator PRIVATE ../../src "${sentencepiece_SOURCE_DIR}/src")
target_compile_definitions(WSnipOfflineTranslator PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE WINVER=0x0A00 _WIN32_WINNT=0x0A00)
target_link_libraries(WSnipOfflineTranslator PRIVATE ctranslate2 sentencepiece-static)
if(MINGW)
    target_link_options(WSnipOfflineTranslator PRIVATE -municode -static)
endif()

set(component_dir OfflineTranslation)
install(TARGETS WSnipOfflineTranslator RUNTIME DESTINATION ${component_dir} COMPONENT WSnipOffline)
install(FILES InstallModels.ps1 THIRD_PARTY.md DESTINATION ${component_dir} COMPONENT WSnipOffline)
function(install_offline_license file name)
    install(FILES "${file}" DESTINATION ${component_dir}/licenses RENAME "${name}.txt" COMPONENT WSnipOffline)
endfunction()
install_offline_license("${ctranslate2_SOURCE_DIR}/LICENSE" CTranslate2)
install_offline_license("${ctranslate2_SOURCE_DIR}/third_party/ruy/LICENSE" ruy)
install_offline_license("${ctranslate2_SOURCE_DIR}/third_party/cpu_features/LICENSE" cpu_features)
install_offline_license("${ctranslate2_SOURCE_DIR}/third_party/spdlog/LICENSE" spdlog)
install_offline_license("${cpuinfo_SOURCE_DIR}/LICENSE" cpuinfo)
install_offline_license("${sentencepiece_SOURCE_DIR}/LICENSE" SentencePiece)
foreach(dependency absl darts_clone esaxx protobuf-lite)
    install_offline_license("${sentencepiece_SOURCE_DIR}/third_party/${dependency}/LICENSE" ${dependency})
endforeach()
