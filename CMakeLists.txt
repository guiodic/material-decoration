cmake_minimum_required (VERSION 3.16.0)
project (material-decoration)

# Set the default before KDECompilerSettings selects Debug for Git checkouts.
if(NOT CMAKE_CONFIGURATION_TYPES AND "${CMAKE_BUILD_TYPE}" STREQUAL "")
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(BUILD_TESTING "Build tests" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_definitions (-Wall -Werror -DQT_USE_QSTRINGBUILDER)

option(FORCE_X11 "Force compilation for X11 only" OFF)

include (FeatureSummary)
find_package (ECM 0.0.9 REQUIRED NO_MODULE)

set (CMAKE_MODULE_PATH
    ${CMAKE_MODULE_PATH}
    ${ECM_MODULE_PATH}
)

set(KDE_INSTALL_USE_QT_SYS_PATHS ON CACHE BOOL "Install to Qt system paths")
set(QT_MAJOR_VERSION 6)

include (ECMInstallIcons)
include (KDEInstallDirs)
include (KDECMakeSettings)
include (KDECompilerSettings NO_POLICY_SCOPE)

find_package(Qt6 CONFIG REQUIRED COMPONENTS
    Widgets
    DBus
    QmlIntegration
    Qml
)
find_package(KF6 REQUIRED COMPONENTS I18n)

include(ECMQtDeclareLoggingCategory)

ki18n_install(po)

add_subdirectory (src/libdbusmenuqt)
add_subdirectory (src)
add_subdirectory(po)

install(DIRECTORY scripts/material-tiling DESTINATION ${KDE_INSTALL_DATADIR}/kwin/scripts)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

feature_summary(WHAT ALL)

# CPack Debian packaging
set(CPACK_GENERATOR "DEB")
set(CPACK_PACKAGE_NAME "material-decoration")
set(CPACK_PACKAGE_VENDOR "Guido Iodice")
set(CPACK_PACKAGE_CONTACT "guido.iodice@gmail.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Material-ish window decoration theme for KWin")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Guido Iodice <guido.iodice@gmail.com>")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
include(CPack)
