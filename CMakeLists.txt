cmake_minimum_required(VERSION 3.21)

project(khat VERSION 0.1.32 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
include(GNUInstallDirs)

option(KHAT_BUILD_CLI "Build the khat command-line frontend" ON)
option(KHAT_BUILD_GUI "Build the khat-settings graphical frontend" ON)
set(KHAT_DEFAULT_RELAY_URL "" CACHE STRING "Optional built-in production push relay base URL (HTTPS)")
set(KHAT_DEFAULT_PUBSUB_TOPIC "" CACHE STRING "Optional built-in production Gmail watch Pub/Sub topic")
set(KHAT_DEFAULT_PUBSUB_PROJECT_ID "" CACHE STRING "Optional built-in default GCP project ID for BYOK Pub/Sub derivation")

if(NOT KHAT_BUILD_CLI AND NOT KHAT_BUILD_GUI)
    message(FATAL_ERROR "At least one of KHAT_BUILD_CLI or KHAT_BUILD_GUI must be ON.")
endif()

set(KHAT_QT_COMPONENTS Core Network Sql DBus)
if(KHAT_BUILD_GUI)
    list(APPEND KHAT_QT_COMPONENTS Gui Widgets)
endif()
find_package(Qt6 6.5 REQUIRED COMPONENTS ${KHAT_QT_COMPONENTS})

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
target_compile_definitions(khat_config PUBLIC
    KHAT_DEFAULT_RELAY_URL="${KHAT_DEFAULT_RELAY_URL}"
    KHAT_DEFAULT_PUBSUB_TOPIC="${KHAT_DEFAULT_PUBSUB_TOPIC}"
    KHAT_DEFAULT_PUBSUB_PROJECT_ID="${KHAT_DEFAULT_PUBSUB_PROJECT_ID}"
)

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
target_compile_definitions(khat_ipc PRIVATE
    KHAT_DAEMON_PATH="${CMAKE_INSTALL_FULL_LIBEXECDIR}/khat/khatd"
    KHAT_SETTINGS_PATH="${CMAKE_INSTALL_FULL_BINDIR}/khat-settings"
)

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
    src/gmail/PushListener.h
    src/gmail/GmailPush.cpp
    src/gmail/GmailPush.h
    src/gmail/RelayPush.cpp
    src/gmail/RelayPush.h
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
    src/app/UiSession.cpp
    src/app/UiSession.h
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

if(KHAT_BUILD_CLI)
    set(KHAT_HAS_CLI_VALUE 1)
else()
    set(KHAT_HAS_CLI_VALUE 0)
endif()
if(KHAT_BUILD_GUI)
    set(KHAT_HAS_GUI_VALUE 1)
else()
    set(KHAT_HAS_GUI_VALUE 0)
endif()

qt_add_executable(khatd
    src/daemon/DaemonCommandRouter.cpp
    src/daemon/DaemonCommandRouter.h
    src/daemon/daemon_main.cpp
)
target_compile_definitions(khatd PRIVATE
    KHAT_VERSION="${PROJECT_VERSION}"
    KHAT_HAS_CLI=${KHAT_HAS_CLI_VALUE}
    KHAT_HAS_GUI=${KHAT_HAS_GUI_VALUE}
)
target_link_libraries(khatd PRIVATE
    khat_core
    Qt6::Core
    Qt6::Network
    Qt6::Sql
    Qt6::DBus
)

set(KHAT_OPT_TARGETS khat_config khat_ipc khat_core khatd)

if(KHAT_BUILD_CLI)
    qt_add_executable(khat
        src/cli/CliCommands.cpp
        src/cli/CliCommands.h
        src/cli/CliOutput.cpp
        src/cli/CliOutput.h
        src/cli/cli_main.cpp
    )
    target_compile_definitions(khat PRIVATE
        KHAT_VERSION="${PROJECT_VERSION}"
        KHAT_HAS_CLI=${KHAT_HAS_CLI_VALUE}
        KHAT_HAS_GUI=${KHAT_HAS_GUI_VALUE}
    )
    target_link_libraries(khat PRIVATE
        khat_config
        khat_ipc
        Qt6::Core
        Qt6::Network
    )
    list(APPEND KHAT_OPT_TARGETS khat)
endif()

if(KHAT_BUILD_GUI)
    add_library(khat_ui STATIC
        src/ui/AccountDelegate.cpp src/ui/AccountDelegate.h
        src/ui/AccountDialogs.cpp src/ui/AccountDialogs.h
        src/ui/SettingsWindow.cpp src/ui/SettingsWindow.h
        src/ui/SettingsStyle.cpp src/ui/SettingsStyle.h
    )
    target_link_libraries(khat_ui PUBLIC khat_config Qt6::Widgets)
    target_compile_definitions(khat_ui PRIVATE KHAT_VERSION="${PROJECT_VERSION}")

    qt_add_executable(khat-settings src/ui/settings_main.cpp)
    target_compile_definitions(khat-settings PRIVATE
        KHAT_VERSION="${PROJECT_VERSION}"
        KHAT_HAS_CLI=${KHAT_HAS_CLI_VALUE}
        KHAT_HAS_GUI=${KHAT_HAS_GUI_VALUE}
    )
    target_link_libraries(khat-settings PRIVATE khat_ui khat_ipc Qt6::Network)

    qt_add_resources(khat-settings "application-icons"
        PREFIX "/icons"
        BASE "assets/icons"
        FILES
            assets/icons/khat-16.png
            assets/icons/khat-22.png
            assets/icons/khat-24.png
            assets/icons/khat-32.png
            assets/icons/khat-48.png
            assets/icons/khat-64.png
            assets/icons/khat-128.png
            assets/icons/khat-256.png
            assets/icons/khat-512.png
    )
    list(APPEND KHAT_OPT_TARGETS khat_ui khat-settings)
endif()

option(KHAT_OPTIMIZE_RELEASE "Optimize Release binaries for size and enable supported LTO" ON)
if(KHAT_OPTIMIZE_RELEASE)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT KHAT_HAS_IPO OUTPUT KHAT_IPO_ERROR LANGUAGES CXX)
    if(NOT KHAT_HAS_IPO)
        message(STATUS "Release LTO unavailable: ${KHAT_IPO_ERROR}")
    endif()
    foreach(target IN LISTS KHAT_OPT_TARGETS)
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

install(TARGETS khatd
    RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/khat
)
if(KHAT_BUILD_CLI)
    install(TARGETS khat
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()
if(KHAT_BUILD_GUI)
    install(TARGETS khat-settings
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()

set(KHAT_DATA_DIR ${CMAKE_CURRENT_BINARY_DIR}/data)

function(khat_escape_systemd_exec out_var raw_path)
    set(val "${raw_path}")
    set(needs_quotes FALSE)
    if(val MATCHES "[ \t\"'\\\\;#()&<>|*?`$%]")
        set(needs_quotes TRUE)
    endif()
    string(REPLACE "%" "%%" val "${val}")
    string(REPLACE "$" "$$" val "${val}")
    if(needs_quotes)
        string(REPLACE "\\" "\\\\" val "${val}")
        string(REPLACE "\"" "\\\"" val "${val}")
        set(val "\"${val}\"")
    endif()
    set(${out_var} "${val}" PARENT_SCOPE)
endfunction()

function(khat_escape_desktop_exec out_var raw_path)
    set(val "${raw_path}")
    set(needs_quotes FALSE)
    if(val MATCHES "[ \t\"'\\\\><~|&$*?#()`]")
        set(needs_quotes TRUE)
    endif()
    string(REPLACE "%" "%%" val "${val}")
    if(needs_quotes)
        # Apply Exec quoting escapes first, then desktop-entry string escapes.
        string(REPLACE "\\" "\\\\" val "${val}")
        string(REPLACE "\"" "\\\"" val "${val}")
        string(REPLACE "`" "\\`" val "${val}")
        string(REPLACE "$" "\\$" val "${val}")
        string(REPLACE "\\" "\\\\" val "${val}")
        set(val "\"${val}\"")
    endif()
    set(${out_var} "${val}" PARENT_SCOPE)
endfunction()

function(khat_escape_desktop_string out_var raw_path)
    set(val "${raw_path}")
    string(REPLACE "\\" "\\\\" val "${val}")
    set(${out_var} "${val}" PARENT_SCOPE)
endfunction()

khat_escape_systemd_exec(KHAT_SYSTEMD_DAEMON_EXEC "${CMAKE_INSTALL_FULL_LIBEXECDIR}/khat/khatd")
khat_escape_desktop_exec(KHAT_DESKTOP_GUI_EXEC "${CMAKE_INSTALL_FULL_BINDIR}/khat-settings")
khat_escape_desktop_string(KHAT_DESKTOP_GUI_TRYEXEC "${CMAKE_INSTALL_FULL_BINDIR}/khat-settings")
khat_escape_desktop_exec(KHAT_DESKTOP_CLI_EXEC "${CMAKE_INSTALL_FULL_BINDIR}/khat")
khat_escape_desktop_string(KHAT_DESKTOP_CLI_TRYEXEC "${CMAKE_INSTALL_FULL_BINDIR}/khat")

configure_file(
    data/khat.service.in
    ${KHAT_DATA_DIR}/khat.service
    @ONLY
)
install(FILES ${KHAT_DATA_DIR}/khat.service
    DESTINATION ${CMAKE_INSTALL_DATADIR}/systemd/user
)

if(KHAT_BUILD_GUI)
    configure_file(
        data/khat.desktop.in
        ${KHAT_DATA_DIR}/khat.desktop
        @ONLY
    )
    install(FILES ${KHAT_DATA_DIR}/khat.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    )
    set(KHAT_DESKTOP_PRIORITY_EXEC "${KHAT_DESKTOP_GUI_EXEC}")
    set(KHAT_DESKTOP_PRIORITY_TRYEXEC "${KHAT_DESKTOP_GUI_TRYEXEC}")
elseif(KHAT_BUILD_CLI)
    configure_file(
        data/khat-notify.desktop.in
        ${KHAT_DATA_DIR}/khat.desktop
        @ONLY
    )
    install(FILES ${KHAT_DATA_DIR}/khat.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    )
    set(KHAT_DESKTOP_PRIORITY_EXEC "${KHAT_DESKTOP_CLI_EXEC} --check-now")
    set(KHAT_DESKTOP_PRIORITY_TRYEXEC "${KHAT_DESKTOP_CLI_TRYEXEC}")
endif()

if(KHAT_BUILD_GUI OR KHAT_BUILD_CLI)
    configure_file(
        data/khat-priority.desktop.in
        ${KHAT_DATA_DIR}/khat-priority.desktop
        @ONLY
    )
    install(FILES ${KHAT_DATA_DIR}/khat-priority.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
    )
endif()

if(KHAT_BUILD_CLI)
    # Manual page: ${CMAKE_INSTALL_MANDIR}/man1 resolves to share/man/man1 within
    # the per-user prefix, so the page lands in ~/.local/share/man/man1.
    install(FILES data/khat.1
        DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
    )
endif()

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
