cmake_minimum_required(VERSION 3.21)
project(RemoteDesktop LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if (MSVC)
  add_compile_options(/utf-8 /W4)
endif()

add_library(common STATIC
  common/config.cpp
  common/protocol.cpp
  common/net_util.cpp
  common/relay_session.cpp
  common/invitation.cpp
  common/log.cpp
  common/ui_theme.cpp
  common/json.cpp
  common/channel_codec.cpp
  common/command.cpp
  common/crypto.cpp
  common/app_config.cpp
  common/autostart.cpp
  common/shell_commands.cpp
  common/transfer_protocol.cpp
  common/r4_protocol.cpp
  common/backup_archive.cpp
  common/monitor_info.cpp
)
target_include_directories(common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(common PUBLIC _WIN32_WINNT=0x0601 WINVER=0x0601 UNICODE _UNICODE)
target_link_libraries(common PUBLIC ws2_32 ole32 oleaut32 gdiplus delayimp bcrypt crypt32 advapi32 shell32 winhttp comdlg32 iphlpapi version psapi)
target_link_options(common PUBLIC /DELAYLOAD:gdiplus.dll)

add_executable(server WIN32 server/server_main.cpp server/server_ui.cpp server/server_controller.cpp
  server/sharing_session.cpp server/command_server.cpp server/downloader.cpp server/tool_manager.cpp
  server/elevation.cpp server/transfer_server.cpp server/shell_runner.cpp server/debug_helper.cpp
  server/snapshot.cpp server/backup.cpp)
target_sources(server PRIVATE common/app.manifest)
target_link_libraries(server PRIVATE common)

add_executable(client WIN32 client/client_main.cpp client/client_ui.cpp client/client_controller.cpp
  client/viewer_host.cpp client/command_client.cpp client/transfer_client.cpp
  client/r3_tools_window.cpp)
target_sources(client PRIVATE common/app.manifest)
target_link_libraries(client PRIVATE common)

add_executable(tests tests/common_tests.cpp server/tool_manager.cpp server/downloader.cpp
  server/command_server.cpp server/shell_runner.cpp server/transfer_server.cpp
  server/debug_helper.cpp server/snapshot.cpp server/backup.cpp server/elevation.cpp client/command_client.cpp)
target_link_libraries(tests PRIVATE common)

# 仅用于 R2 下载/执行验收的标记程序
add_executable(r2_marker tests/helper_marker.cpp)
