cmake_minimum_required(VERSION 3.21)

project(Sonora VERSION 1.0.3 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(JUCE_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
set(JUCE_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

# Windows/MSVC + Visual Studio generator: compile a target's translation units in PARALLEL (/MP),
# since the VS generator otherwise compiles each target single-threaded (slow on Windows CI).
# Gated to the VS generator: the CI's Ninja+sccache path parallelizes via ninja and must NOT use
# /MP (sccache can't cache /MP invocations). macOS/Linux use -j and are unaffected.
if(MSVC AND CMAKE_GENERATOR MATCHES "Visual Studio")
    add_compile_options(/MP)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/modules/juce/CMakeLists.txt")
    add_subdirectory(modules/juce JUCE)
elseif(DEFINED JUCE_DIR AND EXISTS "${JUCE_DIR}/CMakeLists.txt")
    add_subdirectory("${JUCE_DIR}" JUCE)
else()
    message(FATAL_ERROR "JUCE not found. Expected modules/juce or a valid JUCE_DIR.")
endif()

find_package(PkgConfig)
if(PkgConfig_FOUND)
    pkg_check_modules(PORTAUDIO IMPORTED_TARGET portaudio-2.0)
endif()

if(PORTAUDIO_FOUND)
    set(PORTAUDIO_TARGET PkgConfig::PORTAUDIO)
else()
    find_library(PORTAUDIO_LIB NAMES portaudio portaudio_x64 portaudio_static_x64)
    find_path(PORTAUDIO_INCLUDE NAMES portaudio.h)
    if(NOT PORTAUDIO_LIB OR NOT PORTAUDIO_INCLUDE)
        message(FATAL_ERROR "PortAudio not found via pkg-config or find_library/find_path.")
    endif()
    add_library(SonoraPortAudio INTERFACE)
    target_link_libraries(SonoraPortAudio INTERFACE ${PORTAUDIO_LIB})
    target_include_directories(SonoraPortAudio INTERFACE ${PORTAUDIO_INCLUDE})
    set(PORTAUDIO_TARGET SonoraPortAudio)
endif()

set(SIGNALSMITH_DSP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/modules/signalsmith-dsp")
set(SIGNALSMITH_STRETCH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/modules/signalsmith-stretch")

if(NOT EXISTS "${SIGNALSMITH_DSP_DIR}")
    message(FATAL_ERROR "signalsmith-dsp not found at ${SIGNALSMITH_DSP_DIR}")
endif()

if(NOT EXISTS "${SIGNALSMITH_STRETCH_DIR}")
    message(FATAL_ERROR "signalsmith-stretch not found at ${SIGNALSMITH_STRETCH_DIR}")
endif()

# Glob ONLY src/frontend — src/backend holds the Python pipeline (and its .venv,
# whose site-packages ship stray .cpp files that must never enter this target).
file(GLOB_RECURSE SONORA_SOURCES CONFIGURE_DEPENDS
    src/frontend/*.cpp
)

# Objective-C++ (.mm) only compiles under Apple's clang. On Apple, add the .mm
# files (e.g. MicrophonePermission.mm, the AVFoundation mic-permission prompt) and
# drop the plain-C++ stub that stands in for it elsewhere. On Windows/Linux the .mm
# files are excluded and MicrophonePermission_stub.cpp (globbed above) provides
# MicrophonePermission::requestAccess().
if(APPLE)
    file(GLOB_RECURSE SONORA_OBJCXX_SOURCES CONFIGURE_DEPENDS
        src/frontend/*.mm
    )
    list(APPEND SONORA_SOURCES ${SONORA_OBJCXX_SOURCES})
    list(REMOVE_ITEM SONORA_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/app/MicrophonePermission_stub.cpp"
    )
endif()

list(REMOVE_ITEM SONORA_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend/GUI.cpp"
)

# On Windows there is no .app bundle, so the taskbar/Explorer/shortcut icon has to be
# embedded in Sonora.exe. Feed JUCE the committed app-icon PNGs (the same art the macOS
# .icns is rendered from — see tools/generate_app_icon.cpp); JUCE builds the .ico and
# links it as the exe icon. Windows-gated so macOS keeps getting its icon from
# resources/Sonora.icns + Info.plist (byte-identical, no ICON_* → no JUCE-generated icns).
set(SONORA_ICON_ARGS "")
if(WIN32)
    set(SONORA_ICON_ARGS
        ICON_BIG   "${CMAKE_CURRENT_SOURCE_DIR}/resources/appicon/Sonora.iconset/icon_512x512.png"
        ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/resources/appicon/Sonora.iconset/icon_128x128.png"
    )
endif()

juce_add_gui_app(Sonora
    PRODUCT_NAME "Sonora"
    BUNDLE_ID com.sonora.app
    ${SONORA_ICON_ARGS}
)

target_sources(Sonora PRIVATE
    ${SONORA_SOURCES}
)

# NOTE: use signalsmith-dsp's namespaced include/ dir, NOT its root. The root
# contains a bare `windows.h` (the DSP windowing header) that, when on the include
# path, shadows the Windows SDK's <windows.h> — JUCE's `#include <windows.h>` then
# picks up the wrong header and every Win32 type (HDROP/EXTERN_C/…) is undeclared,
# breaking the whole Windows build. The include/ layout exposes only
# <signalsmith-dsp/...> (headers are thin shims to the same root files), so <windows.h>
# resolves to the system header. macOS is unaffected either way (it never includes
# <windows.h>) and compiles the identical underlying headers.
target_include_directories(Sonora PRIVATE
    src/frontend
    src/frontend/fx
    "${SIGNALSMITH_DSP_DIR}/include"
    "${SIGNALSMITH_STRETCH_DIR}"
)

target_compile_definitions(Sonora PRIVATE
    JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
)

target_link_libraries(Sonora PRIVATE
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_core
    juce::juce_dsp
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
    ${PORTAUDIO_TARGET}
)

if(APPLE)
    target_link_libraries(Sonora PRIVATE "-framework AVFoundation")
endif()

if(APPLE)
    set_target_properties(Sonora PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist
        MACOSX_BUNDLE_BUNDLE_IDENTIFIER com.sonora.app
        MACOSX_BUNDLE_GUI_IDENTIFIER com.sonora.app
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    )
endif()

# -----------------------------------------------------------------------------
# Bundle the resources/ tree (fonts + built-in FX clips) into the .app so the
# shipped app finds them at Contents/Resources/... (see resolveResourceFile /
# IconButton::getFontAwesomeFont). Mirrors the vst_render POST_BUILD copy idiom.
# Development runs (launched from the project root) use the cwd fallback instead.
# -----------------------------------------------------------------------------
if(APPLE AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources")
    # An always-run target (not POST_BUILD, which only fires on relink) so that
    # dropping a WAV into resources/fxclips/ and re-running the build refreshes
    # the bundle even with no code changes.
    #
    # SELECTIVE copies, not a whole-directory copy: resources/ also holds the multi-GB
    # instrument/soundfont/plugin libraries (gitignored; provisioned by scripts/mac/setup_*.sh),
    # which must NOT ship inside the .app — the app reaches them on disk relative to the resolved
    # backend dir. Only the small always-bundled items are copied: fxclips/, appicon/, Sonora.icns.
    add_custom_target(SonoraResources ALL
        # Remove any existing fxclips copy first so deleted/renamed clips don't
        # linger in the bundle (copy_directory merges, it doesn't mirror).
        COMMAND ${CMAKE_COMMAND} -E rm -rf
            "$<TARGET_BUNDLE_CONTENT_DIR:Sonora>/Resources/fxclips"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/fxclips"
            "$<TARGET_BUNDLE_CONTENT_DIR:Sonora>/Resources/fxclips"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/appicon"
            "$<TARGET_BUNDLE_CONTENT_DIR:Sonora>/Resources/appicon"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/Sonora.icns"
            "$<TARGET_BUNDLE_CONTENT_DIR:Sonora>/Resources/Sonora.icns"
        COMMAND /usr/bin/codesign --force --sign - --deep
            "$<TARGET_BUNDLE_DIR:Sonora>"
        VERBATIM
    )
    add_dependencies(SonoraResources Sonora)
endif()

# -----------------------------------------------------------------------------
# Windows equivalent of SonoraResources: there is no .app bundle, so stage the
# always-bundled FX clips next to Sonora.exe. The runtime resolver's Windows branch
# (resolveResourceFile/resolveResourceDir) looks under <exe dir>/resources/. Only
# fxclips is read at runtime on Windows (fonts/ isn't in the repo; appicon isn't
# read by the app). Heavy content (soundfonts/instruments/plugins) is provisioned
# post-install under %APPDATA%\Sonora, not staged here. No codesign on Windows.
# -----------------------------------------------------------------------------
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/fxclips")
    add_custom_target(SonoraResources ALL
        COMMAND ${CMAKE_COMMAND} -E rm -rf
            "$<TARGET_FILE_DIR:Sonora>/resources/fxclips"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/fxclips"
            "$<TARGET_FILE_DIR:Sonora>/resources/fxclips"
        VERBATIM
    )
    add_dependencies(SonoraResources Sonora)
endif()

# -----------------------------------------------------------------------------
# vst_render — headless VST3 host CLI (the "vst" synth engine). Built alongside
# the app from the same vendored JUCE; the POST_BUILD copy drops it next to
# bin/sfizz_render where synthesizer.py looks for it. The Sonora app itself does
# NOT link the plugin-hosting module — this CLI is the only thing that needs it,
# keeping the app lean (same arm's-length pattern as sfizz_render).
# -----------------------------------------------------------------------------
juce_add_console_app(vst_render
    PRODUCT_NAME "vst_render"
)

target_sources(vst_render PRIVATE
    tools/vst_render/Main.cpp
)

target_compile_definitions(vst_render PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_AU=0
    JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
)

target_link_libraries(vst_render PRIVATE
    juce::juce_audio_processors_headless
    juce::juce_audio_basics
    juce::juce_audio_formats
    juce::juce_audio_devices
    juce::juce_core
    juce::juce_dsp
    juce::juce_events
)

# Place the built binary next to sfizz_render (src/backend/bin/). Use the target's
# real filename so it lands as vst_render.exe on Windows and vst_render on macOS —
# synthesizer.py resolves the platform-correct name (see VST_RENDER_BIN).
add_custom_command(TARGET vst_render POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/bin"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:vst_render>"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/bin/$<TARGET_FILE_NAME:vst_render>"
    VERBATIM
)

# -----------------------------------------------------------------------------
# generate_app_icon — offline tool that renders the macOS app icon (.icns) so it
# matches the home sidebar's recent-project glyph: the gray document mark on a
# dark rounded tile (see tools/generate_app_icon.cpp, which reuses the exact same
# glyph bytes as HomeSidebar). Not part of the normal app build — run it once to
# (re)produce resources/Sonora.icns, which is the committed asset the bundle ships
# (copied into Contents/Resources by the Sonora POST_BUILD above and referenced by
# Info.plist's CFBundleIconFile). Same arm's-length tool pattern as vst_render.
# -----------------------------------------------------------------------------
juce_add_console_app(generate_app_icon
    PRODUCT_NAME "generate_app_icon"
)

target_sources(generate_app_icon PRIVATE
    tools/generate_app_icon.cpp
)

target_compile_definitions(generate_app_icon PRIVATE
    JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_USE_CURL=0
    JUCE_WEB_BROWSER=0
)

target_link_libraries(generate_app_icon PRIVATE
    juce::juce_gui_basics
    juce::juce_graphics
    juce::juce_core
    juce::juce_events
)
