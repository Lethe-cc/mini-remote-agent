cmake_minimum_required(VERSION 3.22)
project(MiniRemoteClient VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Without a build type CMake passes no -O flag at all, which makes the unoptimized
# Dear ImGui, GLFW and libvterm objects dominate the frame cost. Only default this
# for single-config generators that were given nothing; presets still decide.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
# macOS marks the whole OpenGL 3.2 API we use as deprecated since 10.14; this is
# Apple's documented switch for silencing that, not a way to hide real warnings.
if(APPLE)
  add_compile_definitions(GL_SILENCE_DEPRECATION)
endif()
# A FetchContent subproject that calls export(PACKAGE) registers its build tree
# in the user package registry, which would let a later find_package() resolve
# against another build directory. Keep the registry out of both directions.
set(CMAKE_EXPORT_NO_PACKAGE_REGISTRY ON)
set(CMAKE_FIND_PACKAGE_NO_PACKAGE_REGISTRY ON)
set(CMAKE_FIND_PACKAGE_NO_SYSTEM_PACKAGE_REGISTRY ON)
option(MRC_BUILD_APP "Build the desktop client" ON)
option(MRC_SSH_INTEGRATION_TESTS "Run a temporary local OpenSSH server for integration tests" OFF)
option(MRC_BUNDLED_VTERM "Build the pinned libvterm source instead of using a system library" OFF)
include(CTest)
find_package(Threads REQUIRED)
include(cmake/PinnedSource.cmake)
include(cmake/Warnings.cmake)
include(cmake/VTerm.cmake)

function(mrc_stage_mingw_runtime target)
  if(NOT MINGW)
    return()
  endif()

  get_filename_component(_mingw_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  set(_runtime_dlls
    "${_mingw_bin}/libgcc_s_seh-1.dll"
    "${_mingw_bin}/libstdc++-6.dll"
    "${_mingw_bin}/libwinpthread-1.dll")

  if(OPENSSL_CRYPTO_LIBRARY MATCHES "\\.dll\\.a$")
    get_filename_component(_openssl_lib_dir "${OPENSSL_CRYPTO_LIBRARY}" DIRECTORY)
    get_filename_component(_openssl_root "${_openssl_lib_dir}" DIRECTORY)
    file(GLOB _openssl_dlls "${_openssl_root}/bin/libcrypto-*.dll")
    list(APPEND _runtime_dlls ${_openssl_dlls})
  endif()

  foreach(_dll IN LISTS _runtime_dlls)
    if(EXISTS "${_dll}")
      add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    endif()
  endforeach()
endfunction()

add_library(mrc_terminal src/terminal.cpp)
target_include_directories(mrc_terminal PUBLIC src)
target_link_libraries(mrc_terminal PUBLIC mrc_vterm)
mrc_target_warnings(mrc_terminal)

if(BUILD_TESTING)
  add_executable(terminal_test tests/terminal_test.cpp)
  target_link_libraries(terminal_test PRIVATE mrc_terminal)
  mrc_stage_mingw_runtime(terminal_test)
  mrc_target_warnings(terminal_test)
  add_test(NAME terminal COMMAND terminal_test)
endif()

if(MRC_BUILD_APP)
  find_package(OpenGL REQUIRED)
  include(cmake/Glfw.cmake)
  include(cmake/Imgui.cmake)
  include(cmake/Ssh2.cmake)
  add_library(mrc_remote src/remote.cpp)
  target_include_directories(mrc_remote PUBLIC src ${MRC_SSH2_INCLUDE_DIR})
  target_link_libraries(mrc_remote PUBLIC ${MRC_SSH2_TARGET} Threads::Threads)
  add_executable(mini-remote-client src/main.cpp src/app.cpp src/font_catalog.cpp src/local_terminal.cpp)
  target_link_libraries(mini-remote-client PRIVATE mrc_terminal mrc_remote imgui::imgui glfw OpenGL::GL)
  if(WIN32)
    enable_language(RC)
    target_sources(mini-remote-client PRIVATE src/app.rc)
    target_include_directories(mini-remote-client PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/assets")
    set_property(SOURCE src/app.rc APPEND PROPERTY OBJECT_DEPENDS
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/app.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/window-icon.rgba")
    set_target_properties(mini-remote-client PROPERTIES WIN32_EXECUTABLE TRUE)
    target_link_libraries(mini-remote-client PRIVATE advapi32)
  endif()
  mrc_stage_mingw_runtime(mini-remote-client)
  if(BUILD_TESTING)
    add_executable(app_test tests/app_test.cpp src/app.cpp src/font_catalog.cpp src/local_terminal.cpp)
    target_link_libraries(app_test PRIVATE mrc_terminal mrc_remote imgui::imgui glfw OpenGL::GL)
    if(WIN32)
      target_link_libraries(app_test PRIVATE advapi32)
    endif()
    mrc_stage_mingw_runtime(app_test)
    add_test(NAME app COMMAND app_test)
    if(WIN32)
      add_executable(local_terminal_test tests/local_terminal_test.cpp src/local_terminal.cpp)
      target_include_directories(local_terminal_test PRIVATE src)
      target_link_libraries(local_terminal_test PRIVATE Threads::Threads)
      target_link_libraries(local_terminal_test PRIVATE advapi32)
      mrc_stage_mingw_runtime(local_terminal_test)
      mrc_target_warnings(local_terminal_test)
      add_test(NAME local_terminal COMMAND local_terminal_test)
      set_tests_properties(local_terminal PROPERTIES TIMEOUT 90)
    endif()
    add_executable(remote_test tests/remote_test.cpp)
    target_link_libraries(remote_test PRIVATE mrc_remote)
    mrc_stage_mingw_runtime(remote_test)
    mrc_target_warnings(mrc_remote mini-remote-client app_test remote_test)
    if(MRC_SSH_INTEGRATION_TESTS)
      find_package(Python3 REQUIRED COMPONENTS Interpreter)
      add_test(NAME ssh_sftp COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_ssh_test.py $<TARGET_FILE:remote_test>)
      set_tests_properties(ssh_sftp PROPERTIES TIMEOUT 100)
    endif()
  endif()
  install(TARGETS mini-remote-client RUNTIME DESTINATION bin)
  if(UNIX AND NOT APPLE)
    # Wayland compositors and X11 taskbars resolve the window icon through the
    # desktop entry whose id matches GLFW_WAYLAND_APP_ID / WM_CLASS.
    install(FILES assets/mini-remote-client.desktop
      DESTINATION share/applications)
    install(FILES assets/mini-remote-client.png
      DESTINATION share/icons/hicolor/256x256/apps)
  endif()
endif()