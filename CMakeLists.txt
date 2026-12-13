cmake_minimum_required(VERSION 3.22)
project(TecladoEnVivo VERSION 3.4.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Windows: runtime de C++ estático (no hace falta instalar el redistribuible de Visual C++)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# JUCE: usa la carpeta JUCE/ si existe; si no, la descarga (versión fija)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/JUCE/CMakeLists.txt")
    add_subdirectory(JUCE)
else()
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 8.0.10
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

set(TEV_WEBVIEW2 FALSE)
if(WIN32)
    set(TEV_WEBVIEW2 TRUE)
endif()

# Marca: "selah" (Selah Keys, para la iglesia) o "sonuskey" (Sonuskey, proyectos personales).
# Misma app; cambian nombre, íconos, interfaz y carpeta de datos (los presets de capa se comparten).
set(TEV_BRAND "selah" CACHE STRING "Marca a compilar: selah o sonuskey")
if(TEV_BRAND STREQUAL "sonuskey")
    set(TEV_PRODUCT "Sonuskey")
    set(TEV_BUNDLE "org.luis.sonuskey")
    set(TEV_VERSION "1.0.0")
    set(TEV_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/sonuskey-512.png")
    set(TEV_UI_DIR "ui/sonuskey")
else()
    set(TEV_PRODUCT "Selah Keys")
    set(TEV_BUNDLE "org.esenciaband.selahkeys")
    set(TEV_VERSION ${PROJECT_VERSION})
    set(TEV_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/icon-512.png")
    set(TEV_UI_DIR "ui")
endif()
message(STATUS "Marca: ${TEV_PRODUCT} ${TEV_VERSION}")

juce_add_gui_app(TecladoEnVivo
    PRODUCT_NAME "${TEV_PRODUCT}"
    COMPANY_NAME "Luis"
    BUNDLE_ID "${TEV_BUNDLE}"
    VERSION ${TEV_VERSION}
    ICON_BIG "${TEV_ICON}"
    NEEDS_WEB_BROWSER TRUE
    NEEDS_WEBVIEW2 ${TEV_WEBVIEW2})

juce_generate_juce_header(TecladoEnVivo)

juce_add_binary_data(TevUi SOURCES
    ${TEV_UI_DIR}/index.html
    ${TEV_UI_DIR}/icon.svg)

if(TEV_BRAND STREQUAL "sonuskey")
    target_compile_definitions(TecladoEnVivo PRIVATE TEV_SONUSKEY=1)
endif()

target_sources(TecladoEnVivo PRIVATE
    Source/Main.cpp
    Source/AudioEngine.cpp
    Source/MainComponent.cpp)

target_compile_definitions(TecladoEnVivo PRIVATE
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_PLUGINHOST_AU=0
    JUCE_PLUGINHOST_LADSPA=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:TecladoEnVivo,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:TecladoEnVivo,JUCE_VERSION>")

if(WIN32)
    target_compile_definitions(TecladoEnVivo PRIVATE JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1 JUCE_WASAPI=1 JUCE_DIRECTSOUND=1)
    # ASIO: pasa -DASIO_SDK_DIR=ruta/al/asiosdk (la carpeta que contiene common/iasiodrv.h)
    if(ASIO_SDK_DIR)
        target_include_directories(TecladoEnVivo PRIVATE "${ASIO_SDK_DIR}/common")
        target_compile_definitions(TecladoEnVivo PRIVATE JUCE_ASIO=1)
        message(STATUS "ASIO activado: ${ASIO_SDK_DIR}")
    else()
        message(WARNING "ASIO_SDK_DIR no definido: la app se compila sin ASIO (solo WASAPI/DirectSound)")
    endif()
endif()

target_link_libraries(TecladoEnVivo
    PRIVATE
        TevUi
        juce::juce_audio_utils
        juce::juce_audio_processors
        juce::juce_dsp
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
