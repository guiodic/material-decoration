find_package (KDecoration3 REQUIRED)

if (KDecoration3_VERSION VERSION_GREATER_EQUAL "6.6.0")
    set(HAVE_EXCLUDE_FROM_CAPTURE ON)
else()
    set(HAVE_EXCLUDE_FROM_CAPTURE OFF)
endif()

if (KDecoration3_VERSION VERSION_GREATER_EQUAL "6.8.0")
    set(HAVE_KDEC_STYLES ON)
else()
    set(HAVE_KDEC_STYLES OFF)
endif()

find_package (Qt6 REQUIRED COMPONENTS
    Core
    Gui
    QmlIntegration
    # GuiTools
)

find_package (KF6 REQUIRED COMPONENTS
    Config
    ConfigWidgets
    CoreAddons
    GuiAddons
    I18n
    IconThemes
    WindowSystem
    WidgetsAddons
    #KCMUtils
)

# The tag API landed during the 6.8.80 development cycle.
include(CheckCXXSourceCompiles)
include(CMakePushCheckState)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_LIBRARIES KDecoration3::KDecoration)
unset(HAVE_KDEC_TAG CACHE)
check_cxx_source_compiles([=[
    #include <KDecoration3/DecoratedWindow>
    int main()
    {
        using Window = KDecoration3::DecoratedWindow;
        auto tag = &Window::tag;
        auto changed = &Window::tagChanged;
        (void)tag;
        (void)changed;
    }
]=] HAVE_KDEC_TAG)
cmake_pop_check_state()

if(FORCE_X11)
    set(HAVE_WAYLAND OFF)
    find_package(X11 REQUIRED)
    find_package(XCB MODULE REQUIRED COMPONENTS XCB)
    set(HAVE_X11 ON)
    set(X11_LIBRARIES XCB::XCB)
    message(STATUS "Forcing X11 support, disabling Wayland")
else()
    set(HAVE_WAYLAND ON)
    find_package(X11 QUIET)
    find_package(XCB MODULE QUIET COMPONENTS XCB)

    if(X11_FOUND AND XCB_FOUND)
        set(HAVE_X11 ON)
        set(X11_LIBRARIES XCB::XCB)
        message(STATUS "Building with X11 support")
    else()
        set(HAVE_X11 OFF)
        message(STATUS "Building without X11 support")
    endif()
endif()

set(HAVE_WAYLAND_KEYSTATE OFF)
if(HAVE_WAYLAND)
    find_package(Wayland QUIET COMPONENTS Client)
    find_package(WaylandScanner QUIET)
    find_package(PlasmaWaylandProtocols 1.15 CONFIG QUIET)
    if(Wayland_FOUND AND WaylandScanner_FOUND AND PlasmaWaylandProtocols_FOUND)
        set(HAVE_WAYLAND_KEYSTATE ON)
    else()
        message(STATUS "Wayland Alt key monitoring disabled: optional dependencies unavailable")
    endif()
endif()

#set(HAVE_KDecoration3_5_25 ON)


configure_file(BuildConfig.h.cmake ${CMAKE_CURRENT_BINARY_DIR}/BuildConfig.h)

set (decoration_SRCS
    AltKeyMonitor.cc
    AppMenuModel.cc
    MenuMnemonics.cc
    AppMenuSearch.cc
    AppMenuSearchMatching.cc
    NavigableMenu.cc
    AppMenuButton.cc
    AppMenuButtonGroup.cc
    BoxShadowHelper.cc
    Button.cc
    ButtonBackground.cc
    Decoration.cc
    WindowInfoService.h
    MenuOverflowButton.cc
    PixelSnapper.cc
    SearchButton.cc
    TextButton.cc
    SubpixelTextRenderer.cc
    DrawHelper.cc
    TilingPopup.cc
    TilingZoneButton.cc
    LongPressAction.cc
    TilingController.cc
    WindowState.cc
    WindowStateScope.cc
    plugin.cc
)

if(HAVE_WAYLAND_KEYSTATE)
    ecm_add_wayland_client_protocol(keystate_SRCS
        PROTOCOL ${PLASMA_WAYLAND_PROTOCOLS_DIR}/keystate.xml
        BASENAME material-keystate
        PRIVATE_CODE)
    add_library(material_keystate OBJECT ${keystate_SRCS})
    set_target_properties(material_keystate PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(material_keystate PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(material_keystate PUBLIC Wayland::Client)
endif()

kconfig_add_kcfg_files(decoration_SRCS
    InternalSettings.kcfgc
)

add_library (materialdecoration MODULE
    ${decoration_SRCS}
)

set_target_properties(materialdecoration PROPERTIES AUTOMOC ON)
if(HAVE_WAYLAND_KEYSTATE)
    target_link_libraries(materialdecoration PRIVATE material_keystate)
endif()

target_include_directories(materialdecoration PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

target_link_libraries (materialdecoration
    PUBLIC
        dbusmenuqt
        materialdecoration_core
        Qt6::Core
        Qt6::Gui
        Qt6::DBus
        Qt6::Qml
        # Qt6::GuiPrivate
        # Qt${QT_VERSION_MAJOR}::X11Extras
        KF6::ConfigCore
        KF6::ConfigGui
        KF6::ConfigWidgets
        KF6::CoreAddons
        KF6::I18n
        KF6::GuiAddons
        KF6::IconThemes
        KF6::WindowSystem
        KF6::WidgetsAddons
        # KF6::KCMUtils
        ${X11_LIBRARIES}     
#        ${Wayland_LIBRARIES}

    PRIVATE
        KDecoration3::KDecoration
)

# Core library with shared code (e.g., settings)
set(core_SRCS
    ExceptionList.cc
    SettingsProvider.cc
)
kconfig_add_kcfg_files(core_SRCS InternalSettings.kcfgc)
add_library(materialdecoration_core STATIC ${core_SRCS})
target_include_directories(materialdecoration_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(materialdecoration_core PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::DBus
    KF6::ConfigCore
    KF6::ConfigGui
    KF6::ConfigWidgets
    KDecoration3::KDecoration
)

set_property(TARGET materialdecoration_core PROPERTY POSITION_INDEPENDENT_CODE ON)

include(KDEInstallDirs)
install(TARGETS materialdecoration
        DESTINATION ${KDE_INSTALL_PLUGINDIR}/org.kde.kdecoration3)
        
add_subdirectory(kcm)

