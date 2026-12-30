cmake_minimum_required(VERSION 3.21)

project(clipboard-linux
    VERSION 0.4.0
    DESCRIPTION "Clipboard history manager for Linux, inspired by Windows Win+V"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_AUTOMOC ON)

option(BUILD_TESTING "Build the unit tests" ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Sql DBus Network)
find_package(PkgConfig REQUIRED)
pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb)

add_executable(clipboard-linux
    include/ClipboardWatcher.h
    include/Daemon.h
    include/HistoryFilterModel.h
    include/HistoryModel.h
    include/HistoryStore.h
    include/ItemDelegate.h
    include/Paster.h
    include/PopupWindow.h
    include/Release.h
    include/SettingsWindow.h
    include/SystemColorScheme.h
    include/Theme.h
    include/UpdateChecker.h
    include/UpdateInstaller.h
    include/X11Activation.h
    src/ClipboardWatcher.cpp
    src/Daemon.cpp
    src/HistoryFilterModel.cpp
    src/HistoryModel.cpp
    src/HistoryStore.cpp
    src/ItemDelegate.cpp
    src/Paster.cpp
    src/PopupWindow.cpp
    src/Release.cpp
    src/SettingsWindow.cpp
    src/SystemColorScheme.cpp
    src/Theme.cpp
    src/UpdateChecker.cpp
    src/UpdateInstaller.cpp
    src/X11Activation.cpp
    src/main.cpp
)

target_include_directories(clipboard-linux PRIVATE include)

target_compile_definitions(clipboard-linux PRIVATE
    APP_VERSION="${PROJECT_VERSION}")

target_compile_options(clipboard-linux PRIVATE -Wall -Wextra -Wpedantic)

target_link_libraries(clipboard-linux PRIVATE Qt6::Widgets Qt6::Sql Qt6::DBus Qt6::Network PkgConfig::XCB)

if(BUILD_TESTING)
    enable_testing()
    find_package(Qt6 REQUIRED COMPONENTS Test)

    add_executable(test_history_store
        tests/test_history_store.cpp
        include/HistoryStore.h
        src/HistoryStore.cpp
    )
    target_include_directories(test_history_store PRIVATE include)
    # HistoryStore encodes images and makes thumbnails with QImage (Qt6::Gui).
    target_link_libraries(test_history_store PRIVATE Qt6::Gui Qt6::Sql Qt6::Test)
    target_compile_options(test_history_store PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_history_store COMMAND test_history_store)

    add_executable(test_theme
        tests/test_theme.cpp
        include/SystemColorScheme.h
        include/Theme.h
        src/SystemColorScheme.cpp
        src/Theme.cpp
    )
    target_include_directories(test_theme PRIVATE include)
    target_link_libraries(test_theme PRIVATE Qt6::Gui Qt6::DBus Qt6::Test)
    target_compile_options(test_theme PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_theme COMMAND test_theme)

    # Windows are tested without a display, on Qt's offscreen platform.
    add_executable(test_settings_window
        tests/test_settings_window.cpp
        include/ItemDelegate.h
        include/SettingsWindow.h
        include/Theme.h
        include/X11Activation.h
        src/ItemDelegate.cpp
        src/SettingsWindow.cpp
        src/Theme.cpp
        src/X11Activation.cpp
    )
    target_include_directories(test_settings_window PRIVATE include)
    target_link_libraries(test_settings_window PRIVATE Qt6::Widgets Qt6::Test PkgConfig::XCB)
    target_compile_options(test_settings_window PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_settings_window COMMAND test_settings_window)

    add_executable(test_popup_window
        tests/test_popup_window.cpp
        include/HistoryFilterModel.h
        include/HistoryModel.h
        include/HistoryStore.h
        include/ItemDelegate.h
        include/PopupWindow.h
        include/Theme.h
        include/X11Activation.h
        src/HistoryFilterModel.cpp
        src/HistoryModel.cpp
        src/HistoryStore.cpp
        src/ItemDelegate.cpp
        src/PopupWindow.cpp
        src/Theme.cpp
        src/X11Activation.cpp
    )
    target_include_directories(test_popup_window PRIVATE include)
    target_link_libraries(test_popup_window PRIVATE Qt6::Widgets Qt6::Sql Qt6::Test PkgConfig::XCB)
    target_compile_options(test_popup_window PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME test_popup_window COMMAND test_popup_window)

    set_tests_properties(test_settings_window test_popup_window PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Uses a stand-in for gsettings, never the real GNOME settings.
    find_program(PYTHON3 python3)
    if(PYTHON3)
        add_test(NAME test_shortcuts COMMAND ${PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_shortcuts.py)
    endif()

    # The daemon claims its D-Bus name, so it is tested on a bus of its own:
    # on the session's bus the installed app may be running.
    find_program(DBUS_RUN_SESSION dbus-run-session)
    if(DBUS_RUN_SESSION)
        get_target_property(APP_SOURCES clipboard-linux SOURCES)
        list(REMOVE_ITEM APP_SOURCES src/main.cpp)
        add_executable(test_daemon tests/test_daemon.cpp ${APP_SOURCES})
        target_include_directories(test_daemon PRIVATE include)
        target_link_libraries(test_daemon PRIVATE Qt6::Widgets Qt6::Sql Qt6::DBus Qt6::Network Qt6::Test PkgConfig::XCB)
        target_compile_options(test_daemon PRIVATE -Wall -Wextra -Wpedantic)
        add_test(NAME test_daemon COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:test_daemon>)
        set_tests_properties(test_daemon PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

        # With a server and a PackageKit of its own; never goes online.
        add_executable(test_updates
            tests/test_updates.cpp
            include/Release.h
            include/UpdateChecker.h
            include/UpdateInstaller.h
            src/Release.cpp
            src/UpdateChecker.cpp
            src/UpdateInstaller.cpp
        )
        target_include_directories(test_updates PRIVATE include)
        target_link_libraries(test_updates PRIVATE Qt6::DBus Qt6::Network Qt6::Test)
        target_compile_options(test_updates PRIVATE -Wall -Wextra -Wpedantic)
        add_test(NAME test_updates COMMAND ${DBUS_RUN_SESSION} -- $<TARGET_FILE:test_updates>)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS clipboard-linux RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# The app runs this on first start to add the GNOME shortcuts.
install(PROGRAMS packaging/gnome-shortcuts.py
    DESTINATION ${CMAKE_INSTALL_BINDIR}
    RENAME clipboard-linux-shortcuts)
# "Clipboard Settings" in the app grid.
set(BINARY ${CMAKE_INSTALL_FULL_BINDIR}/clipboard-linux)
configure_file(packaging/clipboard-linux-settings.desktop clipboard-linux-settings.desktop @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/clipboard-linux-settings.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

# System-wide files for a .deb package (packaging/build-deb.sh turns this on).
# install.sh installs per user instead, so it leaves this off.
option(INSTALL_SYSTEM_FILES "Install udev rule, uinput autoload and system-wide autostart" OFF)
if(INSTALL_SYSTEM_FILES)
    configure_file(packaging/clipboard-linux.desktop clipboard-linux.desktop @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/clipboard-linux.desktop
        DESTINATION ${CMAKE_INSTALL_FULL_SYSCONFDIR}/xdg/autostart)
    install(FILES packaging/60-clipboard-linux-uinput.rules
        DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/udev/rules.d)
    install(FILES packaging/modules-load.conf
        DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/modules-load.d
        RENAME clipboard-linux.conf)
endif()

set(CPACK_PACKAGE_NAME clipboard-linux)
set(CPACK_PACKAGE_VENDOR "AfsarTanvir")
set(CPACK_PACKAGE_CONTACT "AfsarTanvir <afsartanvir805@gmail.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Clipboard history for GNOME (Super+V, like Windows)")
set(CPACK_PACKAGE_DESCRIPTION
    "Keeps your clipboard history, text and images, across reboots. Super+V opens the list,
Enter or a click pastes, Ctrl+Alt+1..9 paste items directly. Items can be filtered,
pinned, removed or cleared.")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/AfsarTanvir/ClipBoard-for-Linux")
set(CPACK_DEBIAN_PACKAGE_SECTION utils)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
# Library dependencies are found automatically; these are needed at run time
# but not linked: the SQLite plugin, gdbus for the shortcuts, python3 for the
# shortcut script, and for the update check the TLS library, which Qt loads
# itself (not a dependency of 24.04's Qt), with the certificates.
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libqt6sql6-sqlite, libglib2.0-bin, python3, libssl3t64 | libssl3, ca-certificates")
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postinst
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/prerm
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/deb/postrm)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)
include(CPack)
