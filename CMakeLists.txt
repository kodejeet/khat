cmake_minimum_required(VERSION 3.21)

project(khat VERSION 0.1.32 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
include(GNUInstallDirs)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Network Sql Widgets DBus)

qt_standard_project_setup()

# The settings helper and CLI only need the JSON model and paths, never the mail engine.
add_library(khat_config STATIC
    src/config/AppConfig.cpp
    src/config/AppConfig.h
    src/config/AppPaths.cpp
    src/config/AppPaths.h
    src/config/ConfigStore.cpp
    src/config/ConfigStore.h
    src/config/JsonFile.cpp
    src/config/JsonFile.h
)
target_include_directories(khat_config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(khat_config PUBLIC Qt6::Core)

# Shared Qt IPC client, daemon launcher, systemd helper, and /proc matching.
add_library(khat_ipc STATIC
    src/ipc/DaemonLauncher.cpp
    src/ipc/DaemonLauncher.h
    src/ipc/IpcClient.cpp
    src/ipc/IpcClient.h
    src/ipc/IpcProtocol.cpp
    src/ipc/IpcProtocol.h
    src/ipc/ProcessMatch.cpp
    src/ipc/ProcessMatch.h
    src/ipc/ServiceControl.cpp
    src/ipc/ServiceControl.h
)
target_include_directories(khat_ipc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(khat_ipc PUBLIC khat_config Qt6::Core Qt6::Network)

add_library(khat_core STATIC
    src/app/AppController.cpp
    src/app/AppController.h
    src/app/PowerMonitor.cpp
    src/app/PowerMonitor.h
    src/app/SingleInstance.cpp
    src/app/SingleInstance.h
    src/app/UnixSignalHandler.cpp
    src/app/UnixSignalHandler.h
    src/auth/AccessTokenProvider.h
    src/auth/OAuthLoopbackServer.cpp
    src/auth/OAuthLoopbackServer.h
    src/auth/OAuthManager.cpp
    src/auth/OAuthManager.h
    src/auth/OAuthPkce.cpp
    src/auth/OAuthPkce.h
    src/auth/OAuthToken.cpp
    src/auth/OAuthToken.h
    src/auth/OAuthTokenClient.cpp
    src/auth/OAuthTokenClient.h
    src/auth/OAuthTokenStore.h
    src/auth/SecretServiceTokenStore.cpp
    src/auth/SecretServiceTokenStore.h
    src/auth/SecretServiceTypes.cpp
    src/auth/SecretServiceTypes.h
    src/config/OAuthClientConfig.cpp
    src/config/OAuthClientConfig.h
    src/config/OAuthClientStore.cpp
    src/config/OAuthClientStore.h
    src/connectivity/ConnectivityMonitor.cpp
    src/connectivity/ConnectivityMonitor.h
    src/gmail/GmailPush.cpp
    src/gmail/GmailPush.h
    src/gmail/GmailClient.cpp
    src/gmail/GmailClient.h
    src/gmail/GmailError.h
    src/gmail/GmailQuery.cpp
    src/gmail/GmailQuery.h
    src/model/MessageSummary.h
    src/notify/FreedesktopNotificationBackend.cpp
    src/notify/FreedesktopNotificationBackend.h
    src/notify/NotificationBackend.h
    src/notify/NotificationContent.cpp
    src/notify/NotificationContent.h
    src/notify/NotificationDispatcher.cpp
    src/notify/NotificationDispatcher.h
    src/notify/NotificationService.cpp
    src/notify/NotificationService.h
    src/state/StateDatabase.cpp
    src/state/StateDatabase.h
    src/sync/BackoffPolicy.cpp
    src/sync/BackoffPolicy.h
    src/sync/SyncScheduler.cpp
    src/sync/SyncScheduler.h
    src/sync/SyncService.cpp
    src/sync/SyncService.h
    src/app/SettingsProcess.cpp
    src/app/SettingsProcess.h
)

target_include_directories(khat_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(khat_core PUBLIC
    khat_config
    khat_ipc
    Qt6::Core
    Qt6::DBus
    Qt6::Network
    Qt6::Sql
)

qt_add_executable(khat
    src/main.cpp
)

add_library(khat_ui STATIC
    src/ui/AccountDelegate.cpp src/ui/AccountDelegate.h
    src/ui/SettingsWindow.cpp src/ui/SettingsWindow.h
    src/ui/SettingsStyle.cpp src/ui/SettingsStyle.h
)
target_link_libraries(khat_ui PUBLIC khat_config Qt6::Widgets)

qt_add_executable(khat-settings src/ui/settings_main.cpp)
target_link_libraries(khat-settings PRIVATE khat_ui)
add_dependencies(khat khat-settings)

qt_add_resources(khat-settings "application-icons"
    PREFIX "/icons"
    BASE "assets/icons"
    FILES
        assets/icons/khat-16.png
        assets/icons/khat-24.png
        assets/icons/khat-32.png
        assets/icons/khat-48.png
        assets/icons/khat-64.png
        assets/icons/khat-128.png
        assets/icons/khat-256.png
        assets/icons/khat-512.png
)

target_compile_definitions(khat PRIVATE
    KHAT_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(khat PRIVATE
    khat_core
    Qt6::Core
    Qt6::Network
    Qt6::Sql
    Qt6::DBus
)

option(KHAT_OPTIMIZE_RELEASE "Optimize Release binaries for size and enable supported LTO" ON)
if(KHAT_OPTIMIZE_RELEASE)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT KHAT_HAS_IPO OUTPUT KHAT_IPO_ERROR LANGUAGES CXX)
    if(NOT KHAT_HAS_IPO)
        message(STATUS "Release LTO unavailable: ${KHAT_IPO_ERROR}")
    endif()
    foreach(target IN ITEMS khat_config khat_ipc khat_core khat_ui khat khat-settings)
        if(KHAT_HAS_IPO)
            set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
        endif()
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${target} PRIVATE
                "$<$<CONFIG:Release>:-Os;-ffunction-sections;-fdata-sections>")
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                target_link_options(${target} PRIVATE "$<$<CONFIG:Release>:-Wl,--gc-sections>")
            endif()
        endif()
    endforeach()
endif()

install(TARGETS khat khat-settings
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

set(KHAT_DATA_DIR ${CMAKE_CURRENT_BINARY_DIR}/data)
configure_file(
    data/khat.desktop.in
    ${KHAT_DATA_DIR}/khat.desktop
    @ONLY
)
configure_file(
    data/khat.service.in
    ${KHAT_DATA_DIR}/khat.service
    @ONLY
)

install(FILES ${KHAT_DATA_DIR}/khat.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)
install(FILES ${KHAT_DATA_DIR}/khat.service
    DESTINATION ${CMAKE_INSTALL_DATADIR}/systemd/user
)

# Manual page: ${CMAKE_INSTALL_MANDIR}/man1 resolves to share/man/man1 within
# the per-user prefix, so the page lands in ~/.local/share/man/man1.
install(FILES data/khat.1
    DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
)

set(KHAT_ICON_SIZES 16 22 24 32 48 64 128 256 512)
foreach(icon_size IN LISTS KHAT_ICON_SIZES)
    install(FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/khat-${icon_size}.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${icon_size}x${icon_size}/apps
        RENAME khat.png
    )
endforeach()

if(BUILD_TESTING)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()
