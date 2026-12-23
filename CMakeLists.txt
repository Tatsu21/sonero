cmake_minimum_required(VERSION 3.21)

# --- Release version ---------------------------------------------------------
# The canonical version is the latest release tag, so cutting a release is one
# `git tag` rather than a tag plus an edit here that someone forgets.
#
# The fallback is what a build uses when no tag is readable: a source tarball, a
# shallow CI clone (actions/checkout fetches no tags unless asked), or this
# repository before its first release. Keep it at or below the newest tag.
#
# It is a cache variable so a packager building from a release tarball — which
# carries no .git, and would otherwise ship a binary calling itself 0.0.0 — can
# pass the version the package is named after:
#
#     cmake -S . -B build -DSONERO_FALLBACK_VERSION=0.1.2
#
# That is what packaging/aur does. It overrides nothing: a readable release tag
# still wins, so this only fills in where the old hard-coded 0.0.0 would have.
#
# Plain `git` rather than find_package(Git): this has to run before project(),
# and find_package before project() is not supported.
set(SONERO_FALLBACK_VERSION 0.0.0 CACHE STRING
    "Version to build as when no release tag is readable (tarball builds)")
set(SONERO_VERSION "${SONERO_FALLBACK_VERSION}")
if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    # -c safe.directory: inside a container the checkout is owned by a different
    # uid than the build user, and git then refuses to read the repository at
    # all. That is how a 0.1.0 release once got 0.0.0 packages — the Arch and
    # Fedora jobs build in containers, their tag lookup failed, and the fallback
    # went out under a release name.
    execute_process(COMMAND git -c "safe.directory=${CMAKE_CURRENT_SOURCE_DIR}"
                            describe --tags --abbrev=0
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE SONERO_RELEASE_TAG
                    ERROR_VARIABLE SONERO_GIT_ERROR
                    RESULT_VARIABLE SONERO_GIT_RESULT
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_STRIP_TRAILING_WHITESPACE)
    # v1.2.3 and 1.2.3 both count. Anything else is not a release tag, and is
    # ignored rather than handed to project(), which would fail the configure.
    if(SONERO_RELEASE_TAG MATCHES "^v?([0-9]+\\.[0-9]+\\.[0-9]+)$")
        set(SONERO_VERSION "${CMAKE_MATCH_1}")
    elseif(SONERO_RELEASE_TAG)
        message(WARNING "Sonero: tag '${SONERO_RELEASE_TAG}' is not x.y.z — "
                        "building as ${SONERO_FALLBACK_VERSION}")
    else()
        # Loud on purpose. The previous version swallowed git's error, so a
        # container that could not read the repository looked exactly like a
        # tarball with no tags, and the mislabelling only surfaced at publish.
        message(WARNING "Sonero: no release tag readable — building as "
                        "${SONERO_FALLBACK_VERSION}. git exited "
                        "${SONERO_GIT_RESULT}: ${SONERO_GIT_ERROR}")
    endif()
endif()

project(Sonero
    VERSION ${SONERO_VERSION}
    DESCRIPTION "Per-application audio mixer, router and equalizer for PipeWire"
    HOMEPAGE_URL "https://github.com/Tatsu21/sonero"
    LANGUAGES CXX)

# Packaging scripts must not re-derive the version — parsing this file stopped
# working the moment the number came from a tag. They read what this configure
# resolved.
file(WRITE "${CMAKE_BINARY_DIR}/sonero-version.txt" "${PROJECT_VERSION}\n")

# --- Build identity ----------------------------------------------------------
# project(VERSION) above is the release number and drives packaging. This adds
# *which code* a binary was built from — the tag, or the branch and commit — so a
# bug report from a nightly says something more useful than "0.1.2".
#
# Empty when the source is not a git checkout (a release tarball, say); the app
# then shows the plain version, which is correct rather than made up.
set(SONERO_BUILD_ID "")
find_package(Git QUIET)
if(GIT_FOUND AND IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    set(SONERO_GIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.git")

    # Without these, the id is frozen at whichever branch was checked out when the
    # build tree was first configured. HEAD changes on checkout, the branch's ref
    # file changes on commit; either must re-run CMake.
    if(EXISTS "${SONERO_GIT_DIR}/HEAD")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                     "${SONERO_GIT_DIR}/HEAD")
        file(READ "${SONERO_GIT_DIR}/HEAD" SONERO_GIT_HEAD)
        string(STRIP "${SONERO_GIT_HEAD}" SONERO_GIT_HEAD)
        if(SONERO_GIT_HEAD MATCHES "^ref: (.+)$" AND
           EXISTS "${SONERO_GIT_DIR}/${CMAKE_MATCH_1}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                         "${SONERO_GIT_DIR}/${CMAKE_MATCH_1}")
        endif()
    endif()

    macro(sonero_git output)
        # safe.directory for the same reason as the tag lookup above.
        execute_process(COMMAND "${GIT_EXECUTABLE}"
                                -c "safe.directory=${CMAKE_CURRENT_SOURCE_DIR}" ${ARGN}
                        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                        OUTPUT_VARIABLE ${output}
                        ERROR_QUIET
                        OUTPUT_STRIP_TRAILING_WHITESPACE)
    endmacro()

    sonero_git(SONERO_GIT_TAG describe --tags --exact-match)
    sonero_git(SONERO_GIT_BRANCH rev-parse --abbrev-ref HEAD)
    sonero_git(SONERO_GIT_HASH rev-parse --short HEAD)
    # Tracked changes only: build/ and dist/ are untracked, and counting those
    # would mark every working tree dirty forever.
    sonero_git(SONERO_GIT_DIRTY status --porcelain --untracked-files=no)

    if(SONERO_GIT_TAG)
        set(SONERO_BUILD_ID "${SONERO_GIT_TAG}")  # sitting exactly on a release
    elseif(SONERO_GIT_HASH AND SONERO_GIT_BRANCH AND NOT SONERO_GIT_BRANCH STREQUAL "HEAD")
        set(SONERO_BUILD_ID "${SONERO_GIT_BRANCH}@${SONERO_GIT_HASH}")
    elseif(SONERO_GIT_HASH)
        set(SONERO_BUILD_ID "${SONERO_GIT_HASH}")  # detached HEAD: no branch to name
    endif()
    if(SONERO_BUILD_ID AND SONERO_GIT_DIRTY)
        string(APPEND SONERO_BUILD_ID "-dirty")
    endif()
endif()
message(STATUS "Sonero: version ${PROJECT_VERSION}, build '${SONERO_BUILD_ID}'")

# --- Global C++ settings -----------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Default to an optimized-with-symbols build when the user does not pick one.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
    set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
        Debug Release RelWithDebInfo MinSizeRel)
endif()

# Export a compile database for clangd / tooling.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The sources are UTF-8 (comments and a few UI strings carry dashes and arrows);
# MSVC otherwise reads them in the system code page.
add_compile_options($<$<CXX_COMPILER_ID:MSVC>:/utf-8>)

# Qt meta-object handling. Only moc: the project has no .ui or .qrc files, and
# AUTOUIC / AUTORCC would scan every source for them on every build.
set(CMAKE_AUTOMOC ON)

# Let a target's sources compile while the libraries it links are still being
# built: they need the headers, not the archives.
set(CMAKE_OPTIMIZE_DEPENDENCIES ON)
# moc reads each target's own sources only, so it need not wait for the targets
# it links either.
set(CMAKE_AUTOGEN_ORIGIN_DEPENDS OFF)

# --- Dependencies ------------------------------------------------------------
# Network provides QLocalServer/QLocalSocket, used for the single-instance guard.
find_package(Qt6 REQUIRED COMPONENTS Widgets DBus Network)

# The audio backend is the one part that differs by platform: PipeWire on Linux,
# WASAPI and the Windows audio session API on Windows (no driver - see
# audio/IDirectRouting.h for what that means for routing).
if(WIN32)
    find_package(PkgConfig QUIET)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)
endif()

# RNNoise is optional, and the microphone's noise suppression is the only thing
# that needs it. Without it the stage reports itself unavailable and the audio
# passes through untouched — a packaged build on a distribution that does not
# carry rnnoise still works, it just cannot remove a keyboard.
#
# pkg-config first (which is how Arch and Debian ship it); the manual search is
# for a build against a copy that was installed by hand.
option(SONAR_USE_RNNOISE "Use RNNoise for microphone noise suppression when available" ON)
set(SONERO_HAVE_RNNOISE OFF)
if(SONAR_USE_RNNOISE)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(RNNOISE IMPORTED_TARGET rnnoise)
    endif()
    if(NOT RNNOISE_FOUND)
        find_path(RNNOISE_INCLUDE_DIR rnnoise.h)
        find_library(RNNOISE_LIBRARY rnnoise)
        if(RNNOISE_INCLUDE_DIR AND RNNOISE_LIBRARY)
            add_library(sonero_rnnoise INTERFACE)
            target_include_directories(sonero_rnnoise INTERFACE ${RNNOISE_INCLUDE_DIR})
            target_link_libraries(sonero_rnnoise INTERFACE ${RNNOISE_LIBRARY})
            set(SONERO_HAVE_RNNOISE ON)
        endif()
    else()
        add_library(sonero_rnnoise INTERFACE)
        target_link_libraries(sonero_rnnoise INTERFACE PkgConfig::RNNOISE)
        set(SONERO_HAVE_RNNOISE ON)
    endif()
endif()
if(SONERO_HAVE_RNNOISE)
    message(STATUS "Sonero: microphone noise suppression via RNNoise")
else()
    message(STATUS "Sonero: no RNNoise — the microphone's noise suppression is off")
endif()

# spdlog is optional: when present we use it, otherwise the logging facade falls
# back to a small stderr/stdout writer (see core/Log.cpp).
#
# Packaged builds turn it OFF: libspdlog's package name embeds both its own and
# libfmt's ABI version (libspdlog1.15-fmt10), which differs on every distribution
# and makes a .deb refuse to install elsewhere. The built-in logger costs nothing.
option(SONAR_USE_SPDLOG "Use spdlog for logging when it is available" ON)
if(SONAR_USE_SPDLOG)
    find_package(spdlog QUIET)
endif()

# --- Core library (Qt-free): audio backend + cross-cutting utilities ---------
add_library(sonero_core STATIC
    core/Format.h
    core/Format.cpp
    core/Version.h
    core/Log.h
    core/Log.cpp
    audio/IAudioBackend.h
    audio/IAppRouter.h
    audio/IChannelController.h
    audio/IDirectRouting.h
    audio/IEqualizerController.h
    audio/MicLevels.h
    audio/FrameRing.h
    audio/Handoff.h
    audio/DeviceFormat.h
    audio/DeviceFormat.cpp
    audio/Channel.h
    audio/IMixer.h
    audio/Mixer.h
    audio/Mixer.cpp
    dsp/Equalizer.h
    dsp/Equalizer.cpp
    dsp/AutoGain.h
    dsp/AutoGain.cpp
    dsp/Biquad.h
    dsp/DspMath.h
    dsp/MicChain.h
    dsp/MicChain.cpp
    dsp/BassStage.h
    dsp/HarmonicBass.h
    dsp/HarmonicBass.cpp
    dsp/Limiter.h
    dsp/Limiter.cpp
    dsp/ChannelChain.h
    dsp/ChannelChain.cpp
    dsp/NoiseSuppressor.h
    dsp/NoiseSuppressor.cpp
    hid/BatterySource.h
    hid/BatterySource.cpp)

if(WIN32)
    target_sources(sonero_core PRIVATE
        audio/win/WinUtil.h
        audio/win/WasapiStream.h
        audio/win/WasapiStream.cpp
        audio/win/WinChannel.h
        audio/win/WinChannel.cpp
        audio/win/WinMic.h
        audio/win/WinMic.cpp
        audio/win/WasapiManager.h
        audio/win/WasapiManager.cpp
        hid/SteelSeriesDevice.h
        hid/SteelSeriesDeviceStub.cpp)
    # mmdevapi: application loopback; runtimeobject: the per-application output API;
    # avrt: MMCSS for the audio threads; version: application names.
    target_link_libraries(sonero_core PUBLIC
        ole32 uuid avrt mmdevapi runtimeobject version shell32)
    target_compile_definitions(sonero_core PRIVATE NOMINMAX UNICODE _UNICODE)
else()
    target_sources(sonero_core PRIVATE
        audio/PipeWireManager.h
        audio/CardProfiles.cpp
        audio/PipeWireManager.cpp
        audio/MicProcessor.h
        audio/MicProcessor.cpp
        audio/ChannelProcessor.h
        audio/ChannelProcessor.cpp
        audio/PwStream.h
        hid/SteelSeriesDevice.h
        hid/SteelSeriesDevice.cpp
        hid/SysfsBattery.h
        hid/SysfsBattery.cpp
        hid/SteelSeriesBattery.h
        hid/SteelSeriesBattery.cpp)
    target_link_libraries(sonero_core PUBLIC PkgConfig::PIPEWIRE)
endif()

target_include_directories(sonero_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(sonero_core PUBLIC
    SONAR_VERSION="${PROJECT_VERSION}"
    SONERO_BUILD_ID="${SONERO_BUILD_ID}")
target_compile_features(sonero_core PUBLIC cxx_std_20)

if(SONERO_HAVE_RNNOISE)
    target_link_libraries(sonero_core PRIVATE sonero_rnnoise)
    target_compile_definitions(sonero_core PRIVATE SONAR_HAVE_RNNOISE=1)
endif()

if(SONAR_USE_SPDLOG AND spdlog_FOUND)
    target_link_libraries(sonero_core PRIVATE spdlog::spdlog)
    target_compile_definitions(sonero_core PRIVATE SONAR_HAVE_SPDLOG=1)
    message(STATUS "Sonero: logging via spdlog")
else()
    message(STATUS "Sonero: using the built-in logger (no spdlog dependency)")
endif()

# --- Application library (Qt UI) ---------------------------------------------
# Everything but main(), as a library, so the executable and the tests compile
# these sources once instead of each test rebuilding the ones it needs.
add_library(sonero_app STATIC
    app/Application.h
    app/Application.cpp
    app/SingleInstance.h
    app/SingleInstance.cpp
    app/AutoStart.h
    app/AutoStart.cpp
    app/SystemSetup.h
    app/SystemSetup.cpp
    app/Updater.h
    app/Updater.cpp
    config/SettingsStore.h
    config/SettingsStore.cpp
    ui/Theme.h
    ui/Theme.cpp
    ui/UiKit.h
    ui/UiKit.cpp
    ui/MainWindow.h
    ui/MainWindow.cpp
    ui/MixerPage.h
    ui/MixerPage.cpp
    ui/EqualizerPage.h
    ui/EqualizerPage.cpp
    ui/MicrophonePage.h
    ui/MicrophonePage.cpp
    ui/DevicesPage.h
    ui/DevicesPage.cpp
    ui/SettingsPage.h
    ui/ProfilesPage.h
    ui/ProfilesPage.cpp
    ui/SettingsPage.cpp
    ui/TrayMixer.h
    ui/TrayMixer.cpp
    ui/Notifier.h
    ui/Notifier.cpp
    ui/EqPresetStore.h
    ui/EqPresetStore.cpp
    ui/widgets/EqCurve.h
    ui/widgets/EqCurve.cpp
    ui/widgets/VuMeter.h
    ui/widgets/VuMeter.cpp
    ui/widgets/ChannelStrip.h
    ui/widgets/ChannelStrip.cpp
    ui/widgets/AppChip.h
    ui/widgets/AppChip.cpp
    ui/widgets/FlowLayout.h
    ui/widgets/FlowLayout.cpp)

# Widgets, DBus and Network stay private: a test linking this library must not
# inherit QT_WIDGETS_LIB, or QTEST_MAIN would demand a display.
target_link_libraries(sonero_app
    PUBLIC sonero_core Qt6::Core
    PRIVATE Qt6::Widgets Qt6::DBus Qt6::Network)

# Lets a build-tree run find packaged resources (icons, udev rule) without being
# installed; packaged builds locate them under the install prefix instead.
target_compile_definitions(sonero_app PRIVATE
    SONAR_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# Qt's headers are most of every UI file's compile time; parse them once.
target_precompile_headers(sonero_app PRIVATE
    <QApplication> <QCheckBox> <QComboBox> <QDir> <QFile> <QFileInfo> <QFrame>
    <QHBoxLayout> <QJsonDocument> <QJsonObject> <QLabel> <QPushButton>
    <QSignalBlocker> <QSlider> <QTimer> <QVBoxLayout> <QWidget>)

# --- Application executable --------------------------------------------------
qt_add_executable(Sonero app/main.cpp)
target_link_libraries(Sonero PRIVATE sonero_app Qt6::Widgets)
if(WIN32)
    # A window application (no console behind it), with the icon Explorer shows.
    set_target_properties(Sonero PROPERTIES WIN32_EXECUTABLE ON)
    target_sources(Sonero PRIVATE packaging/windows/sonero.rc)

    # Put the Qt DLLs and plugins next to the freshly built Sonero.exe, so it starts
    # straight from the build folder (Windows has no rpath; without this it stops with
    # "Qt6Widgets.dll was not found"). The installed folder gets the same from the
    # deploy script below.
    if(TARGET Qt6::windeployqt)
        set(SONERO_WINDEPLOYQT "$<TARGET_FILE:Qt6::windeployqt>")
    else()
        find_program(SONERO_WINDEPLOYQT windeployqt HINTS "${QT6_INSTALL_PREFIX}/bin")
    endif()
    if(SONERO_WINDEPLOYQT)
        add_custom_command(TARGET Sonero POST_BUILD
            COMMAND "${SONERO_WINDEPLOYQT}" --no-translations --no-compiler-runtime
                    --no-system-d3d-compiler --no-opengl-sw "$<TARGET_FILE:Sonero>"
            COMMENT "Copying the Qt runtime next to Sonero.exe"
            VERBATIM)
    endif()
endif()

include(GNUInstallDirs)

# --- HID probe (dev tool for the SteelSeries base station) -------------------
if(NOT WIN32)
    add_executable(hidprobe hid/probe_main.cpp)
    target_link_libraries(hidprobe PRIVATE sonero_core)
endif()

# --- Installation (also what the AppImage AppDir is built from) ---------------
# GNUInstallDirs is included further up.

install(TARGETS Sonero RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(WIN32)
    # A self-contained folder: the executable, the Qt it needs (windeployqt), and
    # share/sonero next to bin/ - the layout setup::resourcePath() looks in.
    # Nothing a widgets app does not load: translations (the UI is English), the
    # software OpenGL fallback, and the D3D compiler Windows 10+ already carries. The
    # compiler runtime is left to InstallRequiredSystemLibraries below, because
    # windeployqt would ship vc_redist.x64.exe, which nothing in an MSI runs.
    qt_generate_deploy_app_script(TARGET Sonero
        OUTPUT_SCRIPT SONERO_DEPLOY_SCRIPT
        NO_UNSUPPORTED_PLATFORM_ERROR
        NO_TRANSLATIONS
        DEPLOY_TOOL_OPTIONS --no-compiler-runtime --no-opengl-sw --no-system-d3d-compiler)
    # Qt 6.8's deploy step refuses a relative install prefix ("Given qt.conf path is
    # not an absolute path"), and `cmake --install build --prefix dist/Sonero` passes
    # one. Resolve it against the directory the install was started from first.
    install(CODE [[
        if(NOT IS_ABSOLUTE "${CMAKE_INSTALL_PREFIX}")
            file(REAL_PATH "${CMAKE_INSTALL_PREFIX}" CMAKE_INSTALL_PREFIX)
            message(STATUS "Install prefix resolved to ${CMAKE_INSTALL_PREFIX}")
        endif()
    ]])
    install(SCRIPT ${SONERO_DEPLOY_SCRIPT})

    # msvcp140.dll, vcruntime140.dll and friends next to Sonero.exe (app-local, as
    # Microsoft allows), so a PC without the Visual C++ Redistributable runs it too.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ${CMAKE_INSTALL_BINDIR})
    set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)  # the UCRT is part of Windows 10 and later
    include(InstallRequiredSystemLibraries)
endif()

# Example themes, offered in Profiles alongside whatever the user has imported
# into ~/.config/Sonero/themes. Read-only: importing one copies it to the user's
# directory first.
# Globbed rather than listed: the list was written when two of these existed and
# silently stopped shipping the four added after it, so an installed build offered
# a third of the examples the repository carries. CONFIGURE_DEPENDS so that adding
# a theme re-runs the glob on the next build — a plain GLOB is evaluated once, at
# configure time, which would reintroduce the same bug in a slower form.
file(GLOB SONERO_THEME_FILES CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/themes/*.json")
install(FILES ${SONERO_THEME_FILES} themes/README.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/sonero/themes)

if(NOT WIN32)
    install(FILES packaging/Sonero.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()

foreach(icon_size 32 48 64 128 256)
    if(NOT WIN32)
        install(FILES packaging/icons/sonero-${icon_size}.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${icon_size}x${icon_size}/apps
            RENAME Sonero.png)
    endif()
    # Second copy kept under a stable name so the running app can install icons
    # into the user's home for desktop integration (portable AppImage builds).
    install(FILES packaging/icons/sonero-${icon_size}.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/sonero/icons)
endforeach()

# Panel icon for system trays (Cinnamon, KDE, XFCE). Separate from the app icon:
# it is drawn at 16-24px over an unknown panel colour, so it drops the background
# tile and uses heavier strokes.
foreach(icon_size 16 22 24 32 48)
    if(NOT WIN32)
        install(FILES packaging/icons/sonero-tray-${icon_size}.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${icon_size}x${icon_size}/apps
            RENAME Sonero-tray.png)
    endif()
    install(FILES packaging/icons/sonero-tray-${icon_size}.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/sonero/icons)
endforeach()

# The GitHub mark shown in the footer, and the combo box arrow the stylesheet
# points at — Qt draws no arrow of its own once a stylesheet touches the widget.
install(FILES packaging/icons/github.png
              packaging/icons/combo-arrow.png
              packaging/icons/combo-arrow-disabled.png
    DESTINATION ${CMAKE_INSTALL_DATADIR}/sonero/icons)

# Licensing, in the two places a user looks for it: the Debian convention
# (/usr/share/doc/<package>/copyright, machine-readable DEP-5) and the plain
# MIT text next to it for anyone unpacking an AppImage or a tarball.
install(FILES packaging/deb/copyright
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/sonero)
install(FILES LICENSE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/sonero)

if(NOT WIN32)
# Two copies of the udev rule, for the two ways Sonero is delivered:
#  - /lib/udev/rules.d is where a package's rules live, so installing the .deb
#    grants SteelSeries HID access immediately (postinst reloads udev).
#  - the share/ copy is a payload the portable AppImage can offer to install
#    itself, since it cannot write outside the user's home.
install(FILES packaging/udev/70-sonero-steelseries.rules
    DESTINATION lib/udev/rules.d)
install(FILES packaging/udev/70-sonero-steelseries.rules
    DESTINATION ${CMAKE_INSTALL_DATADIR}/sonero/udev)
endif()

# --- Debian package (cpack -G DEB) -------------------------------------------
set(CPACK_PACKAGE_NAME "sonero")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Per-application audio mixer, router and equalizer for PipeWire")
set(CPACK_PACKAGE_HOMEPAGE_URL "${PROJECT_HOMEPAGE_URL}")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_STRIP_FILES ON)

set(SONAR_DEB_MAINTAINER "Sonero <noreply@localhost>"
    CACHE STRING "Maintainer field of the .deb package")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${SONAR_DEB_MAINTAINER}")
set(CPACK_DEBIAN_PACKAGE_SECTION "sound")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)

# Derive the exact library dependencies from the linked binary rather than
# guessing version ranges by hand.
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
# Not linked against, so shlibdeps cannot see them: the Qt platform plugins are
# dlopen()ed, and PipeWire is a running service rather than a library call.
set(CPACK_DEBIAN_PACKAGE_DEPENDS "qt6-qpa-plugins")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "pipewire (>= 0.3), wireplumber, qt6-wayland")
set(CPACK_DEBIAN_PACKAGE_SUGGESTS "pipewire-audio")

# The project used to be called LinuxSonar. Conflicts+Replaces makes apt remove
# that package as part of installing this one, instead of leaving two copies with
# duplicate menu entries, udev rules and autostart files fighting each other.
set(CPACK_DEBIAN_PACKAGE_CONFLICTS "linuxsonar")
set(CPACK_DEBIAN_PACKAGE_REPLACES "linuxsonar")
set(CPACK_DEBIAN_PACKAGE_PROVIDES "linuxsonar")

set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postinst;${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postrm")

# --- Windows installer (cpack -G WIX) -------------------------------------------
# An .msi built with the WiX Toolset 4 or later (`dotnet tool install --global wix`,
# plus `wix extension add -g WixToolset.UI.wixext`). Installs per machine into
# Program Files\Sonero with a Start menu entry, and shows in Apps & features.
if(WIN32)
    set(CPACK_GENERATOR WIX)
    set(CPACK_PACKAGING_INSTALL_PREFIX "")  # not the .deb's /usr: bin\ straight under the folder
    set(CPACK_WIX_VERSION 4)
    set(CPACK_WIX_ARCHITECTURE x64)
    # Never change this: it is what makes a newer .msi replace an installed one
    # instead of installing beside it.
    set(CPACK_WIX_UPGRADE_GUID "6F3B2C1E-8A4D-4E7B-9C25-3D1F0A6B8E42")
    set(CPACK_PACKAGE_VENDOR "Sonero")
    set(CPACK_PACKAGE_NAME "Sonero")
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "Sonero")
    set(CPACK_PACKAGE_FILE_NAME "Sonero-${PROJECT_VERSION}-windows-x64")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Per-application audio mixer, router and equalizer")
    # Start menu entry, straight in the menu rather than in a folder of its own.
    set(CPACK_PACKAGE_EXECUTABLES "Sonero;Sonero")
    set(CPACK_WIX_PROGRAM_MENU_FOLDER ".")
    set(CPACK_WIX_PRODUCT_ICON "${CMAKE_CURRENT_SOURCE_DIR}/packaging/windows/sonero.ico")
    set(CPACK_WIX_PROPERTY_ARPURLINFOABOUT "${PROJECT_HOMEPAGE_URL}")
    set(CPACK_WIX_PROPERTY_ARPHELPLINK "${PROJECT_HOMEPAGE_URL}/issues")
    # The licence page needs a .txt or .rtf; the repository's file has no extension.
    configure_file(LICENSE "${CMAKE_BINARY_DIR}/LICENSE.txt" COPYONLY)
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_BINARY_DIR}/LICENSE.txt")
endif()

include(CPack)

# --- Tests -------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
