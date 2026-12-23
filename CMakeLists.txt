# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
project(bandsight LANGUAGES CXX C VERSION 0.8.0)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Werror)

# Hardening, spelled out: Ubuntu's compiler turns these on by itself, Debian's
# and Fedora's do not outside their own packaging tools, and the released
# packages are built there. The daemon runs as root. tests/release_binaries.sh
# checks the result.
include(CheckPIESupported)
check_pie_supported()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-fstack-protector-strong -fstack-clash-protection)
add_compile_definitions(_GLIBCXX_ASSERTIONS)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  add_compile_options(-fcf-protection)
endif()
# Only with optimisation, which it needs. Level 3 is GCC 12 and later.
set(_fortify 3)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 12)
  set(_fortify 2)
endif()
add_compile_options("$<$<CONFIG:Release,RelWithDebInfo,MinSizeRel>:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=${_fortify}>")
add_link_options(-Wl,-z,relro,-z,now)
# Leaves out functions nothing calls.
add_compile_options(-ffunction-sections -fdata-sections)
add_link_options(-Wl,--gc-sections)

# Version and build type for the daemon's --version and hello frame and the
# GUI's About page, from project() above and never written anywhere else.
configure_file(cmake/build_info.h.in ${CMAKE_BINARY_DIR}/generated/build_info.h @ONLY)

# The commit hash changes without cmake re-running, so it is written at build
# time instead (and only rewritten when it changes).
add_custom_target(bandsight_git_commit
    BYPRODUCTS ${CMAKE_BINARY_DIR}/generated/git_commit.h
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR}
            -DOUTPUT=${CMAKE_BINARY_DIR}/generated/git_commit.h
            -P ${CMAKE_SOURCE_DIR}/cmake/GitCommit.cmake
    COMMENT "Reading the git commit"
    VERBATIM)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(LIBBPF REQUIRED IMPORTED_TARGET libbpf)

# Everything a reader of the daemon's database and socket needs, with no Qt and
# no BPF: the history queries, the cycle arithmetic, unit formatting, service
# names, the Unattributed and LAN/WAN rules, and the live-frame decoder. The GUI
# and bandsight-cli are both built on it, so the two cannot disagree.
add_library(bandsight_common STATIC
    core/cycle.cpp
    core/units.cpp
    core/service_names.cpp
    core/unattributed.cpp
    core/host_zone.cpp
    core/app_labels.cpp
    core/history_db.cpp
    core/tiers.cpp
    core/frames.cpp
    daemon/time_buckets.cpp
    daemon/json_value.cpp
)
target_include_directories(bandsight_common PUBLIC ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/daemon)
target_link_libraries(bandsight_common PUBLIC PkgConfig::SQLITE3)

# Sources are appended by later tasks.
add_library(bandsight_core STATIC
    daemon/iface_class.cpp
    daemon/app_name.cpp
    daemon/config_policy.cpp
    daemon/netlink_stats.cpp
    daemon/store.cpp
    daemon/rollup.cpp
    daemon/daemon_loop.cpp
    daemon/resolver.cpp
    daemon/collector.cpp
    daemon/json_frame.cpp
    daemon/dns_names.cpp
    daemon/resolved_monitor.cpp
    daemon/unix_socket_control.cpp
    daemon/host_accounting.cpp
    daemon/traffic_type.cpp
    daemon/cli.cpp
)
target_include_directories(bandsight_core PUBLIC ${CMAKE_SOURCE_DIR}/daemon
                           ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(bandsight_core PUBLIC bandsight_common PkgConfig::SQLITE3 PkgConfig::LIBBPF)

add_executable(bandsightd daemon/main.cpp)
target_link_libraries(bandsightd PRIVATE bandsight_core)

include(GNUInstallDirs)

# The command-line client. bandsight_common only: no Qt, no BPF, so it builds
# and runs on a headless machine (-DBANDSIGHT_BUILD_GUI=OFF).
add_library(bandsight_cli STATIC cli/args.cpp cli/output.cpp cli/daemon_socket.cpp
            cli/commands.cpp cli/terminal.cpp cli/top_input.cpp cli/top_view.cpp cli/top.cpp)
target_include_directories(bandsight_cli PUBLIC ${CMAKE_SOURCE_DIR}/cli
                           ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(bandsight_cli PUBLIC bandsight_common)
add_executable(bandsight-cli cli/main.cpp)
target_link_libraries(bandsight-cli PRIVATE bandsight_cli)

# Substitutes @BANDSIGHT_BINDIR@ in TEMPLATE and installs the result as NAME
# under DEST, doing both at install time so the path reflects the prefix the
# install is actually using rather than the one configure saw. DEST may be
# absolute (systemd's directory is not under the prefix) or relative to it.
function(bandsight_install_configured TEMPLATE NAME DEST)
  install(CODE "
    set(BANDSIGHT_BINDIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")

    # A relative destination would resolve against the working directory rather
    # than the prefix, which wrote share/applications into the source tree.
    set(_dest \"${DEST}\")
    if(NOT IS_ABSOLUTE \"\${_dest}\")
      set(_dest \"\${CMAKE_INSTALL_PREFIX}/\${_dest}\")
    endif()
    set(_dest \"\$ENV{DESTDIR}\${_dest}\")

    # Substituted straight into place, with no copy staged in the build tree.
    # Staging there meant a `sudo cmake --install` left root-owned files in a
    # user's build directory, after which every later non-root install died with
    # 'configure_file: Operation not permitted' - the build tree is the user's,
    # and an install must not write to it.
    file(MAKE_DIRECTORY \"\${_dest}\")
    configure_file(\"${CMAKE_SOURCE_DIR}/${TEMPLATE}\" \"\${_dest}/${NAME}\" @ONLY)
    message(STATUS \"Installing: \${_dest}/${NAME}\")
  ")
endfunction()

install(TARGETS bandsightd bandsight-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# ExecStart must point wherever the binary actually lands, so the unit is
# generated from the install prefix rather than hardcoding /usr/bin. Installing
# with the default /usr/local prefix previously produced a unit that crash-looped
# on 203/EXEC because the two paths disagreed.
#
# It is generated at INSTALL time, not configure time, and that distinction is
# the whole point. configure_file() would bake in whatever CMAKE_INSTALL_PREFIX
# was when cmake last ran, so the documented `cmake --install build --prefix
# /usr` put the binary in /usr/bin and left the unit pointing at
# /usr/local/bin - reintroducing the exact 203/EXEC loop this comment describes,
# while the README claimed it could not happen. Inside install(CODE),
# CMAKE_INSTALL_PREFIX is the prefix actually being installed to.
bandsight_install_configured(packaging/bandsightd.service.in
                             bandsightd.service
                             /usr/lib/systemd/system)

include(cmake/BuildBPF.cmake)
bandsight_add_bpf(bandsight_bpf bpf/bandsight.bpf.c)

# bandsight_core includes the generated skeleton (bandsight.skel.h) via
# collector.cpp, so it must be built after bandsight_bpf generates it, and
# needs the build directory on its include path to find it.
target_include_directories(bandsight_core PUBLIC ${CMAKE_BINARY_DIR})
add_dependencies(bandsight_core bandsight_bpf)

# ---- GUI -------------------------------------------------------------------
option(BANDSIGHT_BUILD_GUI "Build the Qt6 GUI" ON)
if(BANDSIGHT_BUILD_GUI)
  find_package(Qt6 6.4 QUIET COMPONENTS Widgets Network)
  if(NOT Qt6_FOUND)
    message(STATUS "bandsight: Qt6 Widgets/Network not found - GUI disabled, daemon-only build")
    set(BANDSIGHT_BUILD_GUI OFF)
  endif()
endif()

if(BANDSIGHT_BUILD_GUI)
  add_executable(bandsight
      gui/main.cpp
      gui/frame_codec.cpp
      gui/units.cpp
      gui/app_labels.cpp
      gui/host_class.cpp
      gui/smooth.cpp
      gui/service_names.cpp
      gui/quota_bar.cpp
      gui/settings_dialog.cpp
      gui/failure.cpp
      gui/live_client.cpp
      gui/single_instance.cpp
      gui/history_store.cpp
      gui/live_ring.cpp
      gui/models/iface_model.cpp
      gui/period.cpp
      gui/period_combo.cpp
      gui/range_pick.cpp
      gui/date_range_dialog.cpp
      gui/tabs/graph_tab.cpp
      gui/tabs/iface_tab.cpp
      gui/tabs/usage_tab.cpp
      gui/theme.cpp
      gui/colour_checks.cpp
      gui/appearance.cpp
      gui/about.cpp
      gui/widgets/card.cpp
      gui/widgets/donut_chart.cpp
      gui/widgets/identity_chip.cpp
      gui/widgets/ranked_list.cpp
      gui/widgets/stat_pair.cpp
      gui/widgets/timeline_strip.cpp
      gui/widgets/totals_card.cpp
      gui/widgets/traffic_chart.cpp
      gui/tray_icon.cpp
      gui/main_window.cpp
      gui/resources/bandsight.qrc
  )
  target_include_directories(bandsight PRIVATE ${CMAKE_SOURCE_DIR}/gui ${CMAKE_SOURCE_DIR}/daemon
                             ${CMAKE_BINARY_DIR}/generated)
  # bandsight_common, not bandsight_core: the latter would drag libbpf and the
  # BPF skeleton into the GUI. bandsight_common's only dependency is sqlite3,
  # which the daemon in the same package already needs.
  target_link_libraries(bandsight PRIVATE bandsight_common
                        Qt6::Widgets Qt6::Network)
  add_dependencies(bandsight bandsight_git_commit)
  install(TARGETS bandsight RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

  # Exec must point wherever the binary actually lands, for the same reason the
  # systemd unit is generated rather than hardcoded: a default /usr/local build
  # plus a hardcoded /usr/bin Exec is a launcher entry that silently does
  # nothing. Autostart is deliberately NOT installed - spec §4.7 makes the GUI a
  # viewer, and monitoring does not depend on it, so starting at login is a
  # setting the user opts into rather than a package default.
  bandsight_install_configured(packaging/bandsight.desktop.in
                               bandsight.desktop
                               ${CMAKE_INSTALL_DATADIR}/applications)
  set_target_properties(bandsight PROPERTIES AUTOMOC ON AUTORCC ON)

  # The app icon, rendered by docs/branding/generate.py as a dark rounded tile
  # (the transparent marks vanish on one panel colour or the other), with
  # simplified artwork at 16-32 px. Named "bandsight" in hicolor so the launcher entry, the
  # Wayland window (matched via the desktop file name) and the tray all resolve
  # it from the theme; the qrc copy covers running from the build tree.
  foreach(size 16 22 24 32 48 64 128 256 512)
    install(FILES packaging/icons/hicolor/${size}x${size}/apps/bandsight.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps)
  endforeach()
  install(FILES packaging/icons/hicolor/scalable/apps/bandsight.svg
          DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

endif()

install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/bandsight)

# ---- Tests (ctest) -----------------------------------------------------------
# Plain executables, no test framework. They never load BPF: only the pure
# attribution logic, the store, and the GUI's history queries are exercised.
option(BANDSIGHT_BUILD_TESTS "Build the unit tests" ON)
if(BANDSIGHT_BUILD_TESTS)
  enable_testing()
  add_executable(test_attribution tests/test_attribution.cpp)
  target_include_directories(test_attribution PRIVATE ${CMAKE_SOURCE_DIR}/gui)
  target_link_libraries(test_attribution PRIVATE bandsight_core)
  add_test(NAME attribution COMMAND test_attribution)

  add_executable(test_traffic_type tests/test_traffic_type.cpp)
  target_link_libraries(test_traffic_type PRIVATE bandsight_core)
  add_test(NAME traffic_type COMMAND test_traffic_type)

  add_executable(test_store tests/test_store.cpp)
  target_link_libraries(test_store PRIVATE bandsight_core)
  add_test(NAME store COMMAND test_store)

  add_executable(test_identity tests/test_identity.cpp)
  target_link_libraries(test_identity PRIVATE bandsight_core)
  add_test(NAME identity COMMAND test_identity)

  add_executable(test_parsers tests/test_parsers.cpp)
  target_link_libraries(test_parsers PRIVATE bandsight_core)
  add_test(NAME parsers COMMAND test_parsers)

  add_executable(test_control tests/test_control.cpp)
  target_link_libraries(test_control PRIVATE bandsight_core)
  add_test(NAME control COMMAND test_control)

  add_executable(test_time tests/test_time.cpp)
  target_link_libraries(test_time PRIVATE bandsight_core)
  add_test(NAME time COMMAND test_time)

  # The shared history reader, no Qt, against a database the daemon's own
  # Store and rollup wrote (tests/fixture_db.h).
  add_executable(test_history_db tests/test_history_db.cpp)
  target_link_libraries(test_history_db PRIVATE bandsight_core)
  add_test(NAME history_db COMMAND test_history_db)

  # The real bandsight-cli binary against the fixture and a fake daemon socket:
  # golden text (tests/cli_golden.txt), parsed --json, exit codes, errors.
  add_executable(test_bandsight_cli tests/test_bandsight_cli.cpp)
  target_link_libraries(test_bandsight_cli PRIVATE bandsight_cli bandsight_core util)
  target_compile_definitions(test_bandsight_cli PRIVATE
      BANDSIGHT_TEST_PROJECT_VERSION="${PROJECT_VERSION}")
  add_dependencies(test_bandsight_cli bandsight-cli)
  add_test(NAME bandsight_cli COMMAND test_bandsight_cli $<TARGET_FILE:bandsight-cli>
           ${CMAKE_SOURCE_DIR}/tests/cli_golden.txt)

  # `bandsight-cli top`: the terminal guard on a pseudo-terminal.
  add_executable(test_top_terminal tests/test_top_terminal.cpp)
  target_link_libraries(test_top_terminal PRIVATE bandsight_cli util)
  target_include_directories(test_top_terminal PRIVATE ${CMAKE_SOURCE_DIR}/tests)
  add_test(NAME top_terminal COMMAND test_top_terminal)

  # `bandsight-cli top` without a terminal: keys, state, periods, and the
  # screen rendered from the fixture into fixed-size buffers (golden text,
  # tests/top_golden.txt).
  add_executable(test_top tests/test_top.cpp)
  target_link_libraries(test_top PRIVATE bandsight_cli bandsight_core)
  target_include_directories(test_top PRIVATE ${CMAKE_SOURCE_DIR}/tests)
  add_test(NAME top COMMAND test_top ${CMAKE_SOURCE_DIR}/tests/top_golden.txt
           ${CMAKE_BINARY_DIR}/test-top)

  # A fresh -DBANDSIGHT_BUILD_GUI=OFF configure and build in a scratch
  # directory, with Qt hidden from CMake: the CLI and its tests must build and
  # pass there, and the binary must not link Qt. Slower than the rest (it
  # rebuilds the core and the BPF object), so it is labelled.
  find_program(BANDSIGHT_SH sh)
  add_test(NAME cli_without_qt
           COMMAND ${BANDSIGHT_SH} ${CMAKE_SOURCE_DIR}/tests/cli_without_qt.sh
                   ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR}/cli-without-qt)
  set_tests_properties(cli_without_qt PROPERTIES LABELS slow TIMEOUT 900)

  # The binaries as they would ship: hardening, no BPF debug information, no
  # unused Qt module.
  add_test(NAME release_binaries
           COMMAND ${BANDSIGHT_SH} ${CMAKE_SOURCE_DIR}/tests/release_binaries.sh
                   ${CMAKE_BINARY_DIR} "$<CONFIG>")

  # Runs the real bandsightd binary: --version and --help must exit before
  # anything is opened, and a bad flag must not start the daemon.
  add_executable(test_cli tests/test_cli.cpp)
  target_link_libraries(test_cli PRIVATE bandsight_core)
  target_compile_definitions(test_cli PRIVATE
      BANDSIGHT_TEST_PROJECT_VERSION="${PROJECT_VERSION}")
  add_dependencies(test_cli bandsightd)
  add_test(NAME cli COMMAND test_cli $<TARGET_FILE:bandsightd>)

  if(BANDSIGHT_BUILD_GUI)
    add_executable(test_history_query tests/test_history_query.cpp
        gui/history_store.cpp gui/period.cpp)
    set_target_properties(test_history_query PROPERTIES AUTOMOC ON)
    target_include_directories(test_history_query PRIVATE ${CMAKE_SOURCE_DIR}/gui)
    target_link_libraries(test_history_query PRIVATE bandsight_core Qt6::Core)
    add_test(NAME history_query COMMAND test_history_query)

    # The QtSql HistoryStore and the Qt formatting as they were before moving
    # onto core/ (tests/legacy/), against the current ones on the same inputs;
    # and bandsight-cli's periods against the GUI's windows. The old store is the
    # only thing here that still needs Qt Sql.
    find_package(Qt6 QUIET COMPONENTS Sql)
    if(TARGET Qt6::Sql)
    add_executable(test_query_parity tests/test_query_parity.cpp
        tests/legacy/legacy_history_store.cpp tests/legacy/legacy_logic.cpp
        gui/history_store.cpp gui/period.cpp gui/units.cpp gui/service_names.cpp gui/host_class.cpp
        gui/app_labels.cpp)
    set_target_properties(test_query_parity PROPERTIES AUTOMOC ON)
    target_include_directories(test_query_parity PRIVATE ${CMAKE_SOURCE_DIR}/gui
                               ${CMAKE_SOURCE_DIR}/tests)
    target_link_libraries(test_query_parity PRIVATE bandsight_core bandsight_cli
                          Qt6::Core Qt6::Sql Qt6::Network)
    add_test(NAME query_parity COMMAND test_query_parity)
    else()
      message(STATUS "bandsight: Qt6 Sql not found - query_parity test skipped")
    endif()

    add_executable(test_service_names tests/test_service_names.cpp gui/service_names.cpp)
    target_include_directories(test_service_names PRIVATE ${CMAKE_SOURCE_DIR}/gui)
    target_link_libraries(test_service_names PRIVATE bandsight_core Qt6::Core)
    add_test(NAME service_names COMMAND test_service_names)

    add_executable(test_gui_logic tests/test_gui_logic.cpp gui/history_store.cpp
        gui/frame_codec.cpp gui/host_class.cpp gui/period.cpp gui/range_pick.cpp)
    set_target_properties(test_gui_logic PROPERTIES AUTOMOC ON)
    target_include_directories(test_gui_logic PRIVATE ${CMAKE_SOURCE_DIR}/gui)
    target_link_libraries(test_gui_logic PRIVATE bandsight_core Qt6::Core Qt6::Network)
    add_test(NAME gui_logic COMMAND test_gui_logic)

    # Every palette in the theme table against the contrast and colour-vision
    # checks theme.h lists, so a theme that fails them cannot ship.
    add_executable(test_theme tests/test_theme.cpp gui/theme.cpp gui/colour_checks.cpp)
    target_include_directories(test_theme PRIVATE ${CMAKE_SOURCE_DIR}/gui)
    target_link_libraries(test_theme PRIVATE Qt6::Widgets)
    add_test(NAME theme COMMAND test_theme)

    # The GUI's own sources minus main(), so the tests drive the real widgets.
    get_target_property(_gui_sources bandsight SOURCES)
    list(REMOVE_ITEM _gui_sources gui/main.cpp)
    foreach(_t usage_tab settings traffic_chart date_range_dialog main_window)
      add_executable(test_${_t} tests/test_${_t}.cpp ${_gui_sources})
      set_target_properties(test_${_t} PROPERTIES AUTOMOC ON AUTORCC ON)
      target_include_directories(test_${_t} PRIVATE
          ${CMAKE_SOURCE_DIR}/gui ${CMAKE_SOURCE_DIR}/daemon ${CMAKE_BINARY_DIR}/generated)
      target_link_libraries(test_${_t} PRIVATE bandsight_common
          Qt6::Widgets Qt6::Network)
      add_dependencies(test_${_t} bandsight_git_commit)
      add_test(NAME ${_t} COMMAND test_${_t})
    endforeach()
    target_link_libraries(test_main_window PRIVATE bandsight_core)   # writes a real database
    target_compile_definitions(test_settings PRIVATE
        BANDSIGHT_TEST_PROJECT_VERSION="${PROJECT_VERSION}")
    set_tests_properties(usage_tab settings traffic_chart date_range_dialog main_window theme PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  endif()
endif()

# ---- Packaging (cpack -G DEB / cpack -G RPM) ---------------------------------
set(CPACK_PACKAGE_NAME "bandsight")
set(CPACK_PACKAGE_VENDOR "Isuru Ranaweera")
set(CPACK_PACKAGE_CONTACT "Isuru Ranaweera <isururanaweera20@gmail.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Per-application network usage monitor for Linux (eBPF daemon + Qt6 GUI)")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/Isuru-rana/bandsight")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
set(CPACK_STRIP_FILES ON)

set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION "net")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${CMAKE_SOURCE_DIR}/packaging/deb/postinst;${CMAKE_SOURCE_DIR}/packaging/deb/prerm;${CMAKE_SOURCE_DIR}/packaging/deb/postrm")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)

set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-or-later")
set(CPACK_RPM_PACKAGE_GROUP "Applications/Internet")
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
set(CPACK_RPM_POST_INSTALL_SCRIPT_FILE "${CMAKE_SOURCE_DIR}/packaging/rpm/post.sh")
set(CPACK_RPM_PRE_UNINSTALL_SCRIPT_FILE "${CMAKE_SOURCE_DIR}/packaging/rpm/preun.sh")
set(CPACK_RPM_POST_UNINSTALL_SCRIPT_FILE "${CMAKE_SOURCE_DIR}/packaging/rpm/postun.sh")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
    /usr/lib/systemd /usr/lib/systemd/system /usr/share/applications
    /usr/share/icons /usr/share/icons/hicolor /usr/share/licenses)

include(CPack)
