cmake_minimum_required(VERSION 3.16)

project(alarmd
    VERSION 0.1.2
    DESCRIPTION "Wall-clock alarm scheduler for Android containers"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

include(GNUInstallDirs)

option(ALARMD_BUILD_TESTS   "Build unit tests"                  ON)
option(ALARMD_STATIC        "Link executables statically"       OFF)
option(ALARMD_INSTALL_SYSTEMD "Install systemd unit file"       OFF)

add_compile_definitions(_GNU_SOURCE)
add_compile_options(
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wformat=2
    -Wundef)

# All daemon modules live in src/.  main.c is the executable entry point and is
# excluded from the reusable core library.  New src/*.c files are picked up
# automatically (CONFIGURE_DEPENDS), which keeps the early milestones cheap.
file(GLOB ALARMD_CORE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c")
list(REMOVE_ITEM ALARMD_CORE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/main.c")

add_library(alarmd_core STATIC ${ALARMD_CORE_SOURCES})
target_include_directories(alarmd_core
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_executable(alarmd src/main.c)
target_link_libraries(alarmd PRIVATE alarmd_core)

add_executable(alarmctl client/alarmctl.c)
target_link_libraries(alarmctl PRIVATE alarmd_core)

if(ALARMD_STATIC)
    target_link_options(alarmd PRIVATE -static)
    target_link_options(alarmctl PRIVATE -static)
endif()

install(TARGETS alarmd alarmctl
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(PROGRAMS tools/uninstall.sh
    DESTINATION "${CMAKE_INSTALL_SBINDIR}"
    RENAME alarmd-uninstall)
install(FILES etc/alarmd.conf
    DESTINATION "${CMAKE_INSTALL_SYSCONFDIR}")
install(FILES README.md README.zh-CN.md TODO.md LICENSE
    DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(DIRECTORY skills/alarmd
    DESTINATION "${CMAKE_INSTALL_DOCDIR}/skills")
if(ALARMD_INSTALL_SYSTEMD)
    install(FILES systemd/alarmd.service
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/systemd/system")
endif()

if(ALARMD_BUILD_TESTS)
    enable_testing()
    add_executable(test_util tests/test_util.c)
    target_link_libraries(test_util PRIVATE alarmd_core)
    add_test(NAME util COMMAND test_util)

    add_executable(test_time tests/test_time.c)
    target_link_libraries(test_time PRIVATE alarmd_core)
    add_test(NAME time COMMAND test_time)
endif()

# `cmake --build build --target uninstall` removes the files listed in the
# install manifest.  Use the installed `alarmd-uninstall` for the full cleanup
# (service stop/disable, runtime sockets, optional --purge of config/data).
if(NOT TARGET uninstall)
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cmake_uninstall.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
        @ONLY)
    add_custom_target(uninstall
        COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
        COMMENT "Removing files installed by alarmd")
endif()
