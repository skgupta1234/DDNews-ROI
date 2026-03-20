cmake_minimum_required(VERSION 3.20)
project(video_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(
    DECKLINK_SDK_DIR
    "C:/Users/DD NEWS/Downloads/Blackmagic_DeckLink_SDK_15.3/Blackmagic DeckLink SDK 15.3/Win/include"
    CACHE PATH
    "Path to Blackmagic DeckLink SDK Win/include directory"
)

set(
    NVIDIA_GPUDIRECT_DIR
    "C:/Users/DD NEWS/Downloads/Blackmagic_DeckLink_SDK_15.3/Blackmagic DeckLink SDK 15.3/Win/Samples/NVIDIA_GPUDirect"
    CACHE PATH
    "Path to NVIDIA GPUDirect sample support directory"
)

set(DECKLINK_IDL "${DECKLINK_SDK_DIR}/DeckLinkAPI.idl")
set(DECKLINK_GENERATED_HEADER "${CMAKE_CURRENT_BINARY_DIR}/DeckLinkAPI.h")
set(DECKLINK_GENERATED_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/DeckLinkAPI_i.c")

if(NOT EXISTS "${DECKLINK_IDL}")
    message(FATAL_ERROR "DeckLink SDK IDL not found: ${DECKLINK_IDL}")
endif()

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(DECKLINK_MIDL_MACHINE amd64)
else()
    set(DECKLINK_MIDL_MACHINE win32)
endif()

add_custom_command(
    OUTPUT "${DECKLINK_GENERATED_HEADER}" "${DECKLINK_GENERATED_SOURCE}"
    COMMAND midl /nologo /env ${DECKLINK_MIDL_MACHINE} /header "${DECKLINK_GENERATED_HEADER}" "${DECKLINK_IDL}"
    DEPENDS "${DECKLINK_IDL}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    COMMENT "Generating DeckLink API headers from DeckLinkAPI.idl"
)

add_library(video_engine SHARED
    screen_capture.cpp
    video_engine.cpp
    nvidia_fast_transfer.cpp
    "${DECKLINK_GENERATED_SOURCE}"
)

target_include_directories(video_engine PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

if(MSVC AND EXISTS "${NVIDIA_GPUDIRECT_DIR}/include/DVPAPI.h")
    target_compile_definitions(video_engine PRIVATE HAVE_NVIDIA_GPUDIRECT=1)
    target_include_directories(video_engine PRIVATE
        "${NVIDIA_GPUDIRECT_DIR}/include"
    )

    if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND EXISTS "${NVIDIA_GPUDIRECT_DIR}/lib/x64/dvp_static.lib")
        target_link_libraries(video_engine PRIVATE "${NVIDIA_GPUDIRECT_DIR}/lib/x64/dvp_static.lib")
    elseif(EXISTS "${NVIDIA_GPUDIRECT_DIR}/lib/win32/dvp_static.lib")
        target_link_libraries(video_engine PRIVATE "${NVIDIA_GPUDIRECT_DIR}/lib/win32/dvp_static.lib")
    endif()
endif()

target_link_libraries(video_engine PRIVATE
    d3d11
    dxgi
    dxguid
    ole32
    oleaut32
)

set_target_properties(video_engine PROPERTIES
    PREFIX ""
    OUTPUT_NAME "video_engine"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../python_bindings"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/../python_bindings"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/../python_bindings"
)

if(WIN32)
    target_compile_definitions(video_engine PRIVATE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
    )
endif()
