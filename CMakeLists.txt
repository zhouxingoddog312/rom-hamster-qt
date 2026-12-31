cmake_minimum_required(VERSION 3.22)

project(rom-hamster
    VERSION 0.1.1
    DESCRIPTION "Windows 11 / Linux 双端 ROM 库管理器"
    LANGUAGES C CXX
)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ---------------------------------------------------------------------------
# 选项（与 ARCHITECTURE.md §8.4 对齐）
# ---------------------------------------------------------------------------
option(RH_GUI        "构建 Qt 6 GUI（rom-hamster-gui）"        ON)
option(RH_MULTIMEDIA "启用 Qt Multimedia 内嵌视频（未装 Qt6 Multimedia 时自动退回外部播放器）" ON)
option(RH_DAT_FETCH  "启用 DAT 自动下载（libcurl）"             ON)
set(RH_UPDATE_CHECK_URL "" CACHE STRING "GUI 版本检查 JSON 地址（留空则不检查）")
set(RH_SANITIZE "" CACHE STRING "Sanitizer 列表，如 address,undefined（留空为关闭）")

# Windows 上 Qt 6.12 的 moc 无法在含非 ASCII 字符的绝对输出路径下创建文件
# （读取非 ASCII 输入路径正常，相对输出也正常）。构建目录一旦含中文，AUTOMOC
# 会报 "moc: Cannot create ... No such file or directory"。这里提前给出可操作的
# 错误，而不是等到 moc 阶段。源码目录含中文不受影响。
if(WIN32 AND RH_GUI)
    string(REGEX MATCH "[^ -~]" RH_NON_ASCII_BINARY_DIR "${CMAKE_BINARY_DIR}")
    if(RH_NON_ASCII_BINARY_DIR)
        message(FATAL_ERROR
            "Windows GUI 构建目录含非 ASCII 字符，Qt 的 moc 无法在其中创建输出：\n"
            "  ${CMAKE_BINARY_DIR}\n"
            "请改用纯 ASCII 构建目录（源码目录可以含中文），例如：\n"
            "  cmake --preset windows-gui -B C:/rhbuild/windows-gui\n"
            "  cmake --build C:/rhbuild/windows-gui")
    endif()
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "构建类型" FORCE)
endif()

include(CTest)

if(RH_SANITIZE)
    add_compile_options(-fsanitize=${RH_SANITIZE} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${RH_SANITIZE})
endif()

# ---------------------------------------------------------------------------
# 依赖（§8.2 核心五库）
# ---------------------------------------------------------------------------
find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB2 REQUIRED IMPORTED_TARGET glib-2.0>=2.66 gio-2.0>=2.66)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3>=3.35)
pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive>=3.4)
pkg_check_modules(LIBXML2 REQUIRED IMPORTED_TARGET libxml-2.0>=2.9)
find_package(ZLIB REQUIRED)

if(RH_DAT_FETCH)
    pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.74)
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/rh-version.h.in"
    "${CMAKE_BINARY_DIR}/generated/rh-version.h"
    @ONLY
)

# ---------------------------------------------------------------------------
# libromham（C11，禁止链接任何 GUI 工具包）
# ---------------------------------------------------------------------------
add_library(romham SHARED
    src/core/rh-err.c
    src/core/rh-ctx.c
    src/core/rh-path.c
    src/core/rh-fname.c
    src/core/rh-hash.c
    src/core/rh-str.c
    src/core/rh-records.c
    src/core/platform.c
    src/core/library.c
    src/core/classify.c
    src/core/rh-archive.c
    src/core/dat.c
    src/core/dat-source.c
    src/core/dat-fetch.c
    src/core/import.c
    src/core/query.c
    src/core/detail.c
    src/core/manage.c
    src/core/export.c
    src/core/store.c
    src/core/store-schema.c
    src/core/trash.c
    src/core/dedup.c
)

target_include_directories(romham
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core>
        $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/generated>
        $<INSTALL_INTERFACE:include/rom-hamster>
)

target_link_libraries(romham
    PRIVATE
        PkgConfig::GLIB2
        PkgConfig::SQLITE3
        PkgConfig::LIBARCHIVE
        PkgConfig::LIBXML2
        ZLIB::ZLIB
)

set_target_properties(romham PROPERTIES
    OUTPUT_NAME romham
    VERSION 1.0.0
    SOVERSION 1
)

# 数据目录兜底：开发构建直接命中源码树 data/；安装布局仍优先（见 rh-path.c）。
target_compile_definitions(romham PRIVATE
    RH_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")

if(RH_DAT_FETCH)
    target_link_libraries(romham PRIVATE PkgConfig::CURL)
    target_compile_definitions(romham PRIVATE RH_DAT_FETCH=1)
endif()

if(MSVC)
    target_compile_options(romham PRIVATE /W4 /utf-8)
else()
    target_compile_options(romham PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
add_executable(rom-hamster
    src/cli/main.c
    src/cli/i18n.c
    src/cli/cli-common.c
    src/cli/cmd-query.c
    src/cli/cmd-detail.c
    src/cli/cmd-manage.c
    src/cli/cmd-export.c
    src/cli/cmd-dat.c
    src/cli/cmd-dedup.c
)
target_link_libraries(rom-hamster PRIVATE romham PkgConfig::GLIB2)

if(WIN32)
    # CommandLineToArgvW（重建 UTF-8 argv，修复中文路径参数）
    target_link_libraries(rom-hamster PRIVATE shell32)
endif()

if(MSVC)
    target_compile_options(rom-hamster PRIVATE /W4 /utf-8)
else()
    target_compile_options(rom-hamster PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# GUI（Qt 6 Widgets）
# ---------------------------------------------------------------------------
if(RH_GUI)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Network)
    if(RH_MULTIMEDIA)
        # 可选依赖：装了就编译内嵌播放，没装就自动退回系统缩略图/外部播放器，
        # 不让 CI 或精简环境因为缺少 Qt6 Multimedia 而构建失败。
        find_package(Qt6 6.8 QUIET COMPONENTS Multimedia MultimediaWidgets)
        if(NOT Qt6Multimedia_FOUND OR NOT Qt6MultimediaWidgets_FOUND)
            message(STATUS "未找到 Qt6 Multimedia/MultimediaWidgets：内嵌视频预览关闭")
            set(RH_MULTIMEDIA OFF)
        endif()
    endif()

    qt_standard_project_setup()
    # qt_add_executable 不会自动打开 AUTORCC；不打开时 .qrc 只是普通源文件，
    # 图标与翻译资源都不会被编译进二进制。
    set(CMAKE_AUTORCC ON)

    # Qt 翻译（§11）：i18n/*.ts → .qm → 资源 :/i18n/*.qm。
    # lrelease 不在 PATH 时跳过，GUI 保持源码里的字符串；装上 Qt 工具后自动生效。
    set(RH_QM_FILES)
    set(RH_TRANSLATIONS_QRC "${CMAKE_BINARY_DIR}/i18n/translations.qrc")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/i18n")
    set(RH_QRC_CONTENT "<RCC>\n  <qresource prefix=\"/i18n\">\n")
    find_program(RH_LRELEASE NAMES lrelease lrelease-qt6)
    if(RH_LRELEASE)
        file(GLOB RH_TS_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/i18n/*.ts")
        foreach(ts_file ${RH_TS_FILES})
            get_filename_component(ts_name "${ts_file}" NAME_WE)
            set(qm_file "${CMAKE_BINARY_DIR}/i18n/${ts_name}.qm")
            add_custom_command(
                OUTPUT "${qm_file}"
                COMMAND "${RH_LRELEASE}" "${ts_file}" -qm "${qm_file}"
                DEPENDS "${ts_file}"
                COMMENT "lrelease ${ts_name}.ts"
                VERBATIM
            )
            list(APPEND RH_QM_FILES "${qm_file}")
            string(APPEND RH_QRC_CONTENT
                "    <file alias=\"${ts_name}.qm\">${qm_file}</file>\n")
        endforeach()
        if(RH_QM_FILES)
            add_custom_target(rom-hamster-qm ALL DEPENDS ${RH_QM_FILES})
        endif()
    else()
        message(STATUS "未找到 lrelease：跳过 GUI 翻译编译")
    endif()
    string(APPEND RH_QRC_CONTENT "  </qresource>\n</RCC>\n")
    file(WRITE "${RH_TRANSLATIONS_QRC}" "${RH_QRC_CONTENT}")

    qt_add_executable(rom-hamster-gui
        src/gui/main.cpp
        src/gui/ui-qt.cpp
        src/gui/model-games.cpp
        src/gui/window-main.cpp
        src/gui/window-detail.cpp
        src/gui/import-job.cpp
        src/gui/dat-dialog.cpp
        src/gui/dedup-dialog.cpp
        src/gui/trash-dialog.cpp
        src/gui/export-dialog.cpp
        src/gui/progress-dialog.cpp
        src/gui/import-dups-dialog.cpp
        src/gui/import-confirm-dialog.cpp
        src/gui/config-editor-dialog.cpp
        src/gui/settings-dialog.cpp
        src/gui/version-check.cpp
        resources/resources.qrc
        ${RH_TRANSLATIONS_QRC}
        ${RH_QM_FILES}
    )
    if(TARGET rom-hamster-qm)
        add_dependencies(rom-hamster-gui rom-hamster-qm)
    endif()

    target_compile_definitions(rom-hamster-gui PRIVATE
        RH_UPDATE_CHECK_URL="${RH_UPDATE_CHECK_URL}"
    )

    # GUI 直接使用 GLib 容器（GPtrArray 等）与核心头文件，因此也链接 GLib
    target_link_libraries(rom-hamster-gui PRIVATE
        romham
        PkgConfig::GLIB2
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
    )

    if(RH_MULTIMEDIA)
        target_link_libraries(rom-hamster-gui PRIVATE
            Qt6::Multimedia Qt6::MultimediaWidgets)
        target_compile_definitions(rom-hamster-gui PRIVATE RH_MULTIMEDIA=1)
        message(STATUS "内嵌视频预览：启用（Qt6 Multimedia）")
    else()
        # 没有 Qt Multimedia 时，Windows 端用系统缩略图在预览框里显示视频首帧。
        if(WIN32)
            target_link_libraries(rom-hamster-gui PRIVATE shell32 ole32 uuid)
        endif()
    endif()

    set_target_properties(rom-hamster-gui PROPERTIES
        WIN32_EXECUTABLE TRUE
        MACOSX_BUNDLE FALSE
    )
endif()

# ---------------------------------------------------------------------------
# 开发工具：多张 PNG 合成 Windows ICO（纯 C，无外部依赖）
# ---------------------------------------------------------------------------
add_executable(make-ico tools/make-ico.c)
set(RH_ICO_OUT "${CMAKE_BINARY_DIR}/rom-hamster.ico")
# 16/32/48/256 各写一帧：单帧 256 会让任务栏（32）与资源管理器（48）去缩放，
# 缩小后的边缘发虚。
set(RH_ICO_FRAMES
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-16.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-32.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-48.png"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-256.png")
add_custom_command(
    OUTPUT "${RH_ICO_OUT}"
    COMMAND make-ico "${RH_ICO_OUT}" ${RH_ICO_FRAMES}
    DEPENDS make-ico ${RH_ICO_FRAMES}
    COMMENT "生成 rom-hamster.ico（16/32/48/256 四帧）"
    VERBATIM
)
add_custom_target(icon ALL DEPENDS "${RH_ICO_OUT}")

# Windows 的任务栏、资源管理器、固定到任务栏、任务管理器都读可执行文件的资源段；
# 运行期的 QApplication::setWindowIcon 只影响窗口标题栏与 Alt-Tab。没编资源段时
# 这些位置全是通用图标（GUI 的标题栏却是对的），所以把生成的 .ico 编进 exe。
if(WIN32 AND RH_GUI AND TARGET rom-hamster-gui)
    enable_language(RC)
    file(TO_CMAKE_PATH "${RH_ICO_OUT}" RH_ICO_CMAKE_PATH)
    set(RH_GUI_RC "${CMAKE_BINARY_DIR}/rom-hamster-gui.rc")
    file(WRITE "${RH_GUI_RC}" "IDI_APPICON ICON \"${RH_ICO_CMAKE_PATH}\"\n")
    set_source_files_properties("${RH_GUI_RC}" PROPERTIES
        OBJECT_DEPENDS "${RH_ICO_OUT}")
    target_sources(rom-hamster-gui PRIVATE "${RH_GUI_RC}")
endif()

# ---------------------------------------------------------------------------
# 测试
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
    add_executable(test-rh-err tests/unit/test-rh-err.c)
    target_link_libraries(test-rh-err PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/rh-err COMMAND test-rh-err)

    add_executable(test-store tests/unit/test-store.c)
    target_link_libraries(test-store PRIVATE romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    add_test(NAME core/store COMMAND test-store)

    add_executable(test-dedup tests/unit/test-dedup.c)
    target_link_libraries(test-dedup PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    target_compile_definitions(test-dedup PRIVATE
        RH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    add_test(NAME core/dedup COMMAND test-dedup)

    add_executable(test-path tests/unit/test-path.c)
    target_link_libraries(test-path PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/path COMMAND test-path)

    add_executable(test-str tests/unit/test-str.c)
    target_link_libraries(test-str PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/str COMMAND test-str)

    add_executable(test-fname tests/unit/test-fname.c)
    target_link_libraries(test-fname PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/fname COMMAND test-fname)

    add_executable(test-hash tests/unit/test-hash.c)
    target_link_libraries(test-hash PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/hash COMMAND test-hash)

    add_executable(test-records tests/unit/test-records.c)
    target_link_libraries(test-records PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/records COMMAND test-records)

    add_executable(test-platform tests/unit/test-platform.c)
    target_link_libraries(test-platform PRIVATE romham PkgConfig::GLIB2)
    target_compile_definitions(test-platform PRIVATE
        RH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    add_test(NAME core/platform COMMAND test-platform)

    add_executable(test-library tests/unit/test-library.c)
    target_link_libraries(test-library PRIVATE romham PkgConfig::GLIB2)
    add_test(NAME core/library COMMAND test-library)

    add_executable(test-classify tests/unit/test-classify.c)
    target_link_libraries(test-classify PRIVATE romham PkgConfig::GLIB2)
    target_compile_definitions(test-classify PRIVATE
        RH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    add_test(NAME core/classify COMMAND test-classify)

    add_executable(test-import tests/unit/test-import.c)
    target_link_libraries(test-import PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3 PkgConfig::LIBARCHIVE)
    target_compile_definitions(test-import PRIVATE
        RH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    add_test(NAME core/import COMMAND test-import)

    add_executable(test-archive tests/unit/test-archive.c)
    target_link_libraries(test-archive PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::LIBARCHIVE)
    target_compile_definitions(test-archive PRIVATE
        RH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
        RH_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    add_test(NAME core/archive COMMAND test-archive)

    add_executable(test-dat tests/unit/test-dat.c)
    target_link_libraries(test-dat PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    add_test(NAME core/dat COMMAND test-dat)

    add_executable(test-dat-source tests/unit/test-dat-source.c)
    target_link_libraries(test-dat-source PRIVATE romham PkgConfig::GLIB2)
    target_compile_definitions(test-dat-source PRIVATE
        RH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
    add_test(NAME core/dat-source COMMAND test-dat-source)

    if(RH_DAT_FETCH)
        add_executable(test-dat-fetch tests/unit/test-dat-fetch.c)
        target_link_libraries(test-dat-fetch PRIVATE romham PkgConfig::GLIB2)
        add_test(NAME core/dat-fetch COMMAND test-dat-fetch)
    endif()

    add_executable(test-query tests/unit/test-query.c)
    target_link_libraries(test-query PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    add_test(NAME core/query COMMAND test-query)

    add_executable(test-detail tests/unit/test-detail.c)
    target_link_libraries(test-detail PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    add_test(NAME core/detail COMMAND test-detail)

    add_executable(test-manage tests/unit/test-manage.c)
    target_link_libraries(test-manage PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    add_test(NAME core/manage COMMAND test-manage)

    add_executable(test-trash tests/unit/test-trash.c)
    target_link_libraries(test-trash PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    add_test(NAME core/trash COMMAND test-trash)

    add_executable(test-export tests/unit/test-export.c)
    target_link_libraries(test-export PRIVATE
        romham PkgConfig::GLIB2 PkgConfig::SQLITE3)
    target_compile_definitions(test-export PRIVATE
        RH_TEST_FRONTEND_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/frontends"
        RH_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/golden")
    add_test(NAME core/export COMMAND test-export)

    add_test(NAME core/no-gui-linkage
        COMMAND ${CMAKE_COMMAND}
            -DLIB=$<TARGET_FILE:romham>
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check-no-gui-linkage.cmake"
    )

    # 多帧 ICO：工具自己报写了几帧，帧数被截断（例如只写了一帧）时这条会失败。
    add_test(NAME tools/make-ico
        COMMAND make-ico
            "${CMAKE_BINARY_DIR}/test-rom-hamster.ico"
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-16.png"
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-32.png"
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-48.png"
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/rom-hamster-256.png"
    )
    set_tests_properties(tools/make-ico PROPERTIES
        PASS_REGULAR_EXPRESSION "wrote 4 frames")
endif()

# ---------------------------------------------------------------------------
# 安装
# ---------------------------------------------------------------------------
include(GNUInstallDirs)

install(TARGETS rom-hamster RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# 核心库：与系统库目录隔离，避免与发行版 Qt/其他库冲突（§9.1）
install(TARGETS romham
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/rom-hamster"
        NAMELINK_SKIP
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
set_target_properties(rom-hamster PROPERTIES
    INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}/rom-hamster")

# 出厂平台规则（只读，见 §10.2 第 2 层）
install(FILES data/platforms.conf
    DESTINATION "${CMAKE_INSTALL_DATADIR}/rom-hamster")
install(DIRECTORY data/frontends
    DESTINATION "${CMAKE_INSTALL_DATADIR}/rom-hamster")
install(DIRECTORY data/dats
    DESTINATION "${CMAKE_INSTALL_DATADIR}/rom-hamster")

# /etc 下的系统配置与规则副本（conffile，§9.2）
install(FILES data/platforms.conf
    DESTINATION "${CMAKE_INSTALL_SYSCONFDIR}/rom-hamster")
install(FILES data/rom-hamster.conf.template
    DESTINATION "${CMAKE_INSTALL_SYSCONFDIR}/rom-hamster"
    RENAME rom-hamster.conf)

install(FILES data/rom-hamster.1
    DESTINATION "${CMAKE_INSTALL_MANDIR}/man1")

install(FILES LICENSE
    DESTINATION "${CMAKE_INSTALL_DATADIR}/rom-hamster")

# ---------------------------------------------------------------------------
# 翻译（§11）：CLI 用 gettext。msgid 为英文，zh_CN.po 由 msgfmt 编译后安装到
# share/locale；没有 msgfmt 时只提示，不影响构建（输出回落到英文 msgid）。
# ---------------------------------------------------------------------------
target_compile_definitions(rom-hamster PRIVATE
    RH_LOCALEDIR="${CMAKE_INSTALL_FULL_DATADIR}/locale")

find_program(RH_MSGFMT NAMES msgfmt)
if(RH_MSGFMT)
    set(RH_PO_ZH "${CMAKE_CURRENT_SOURCE_DIR}/po/zh_CN.po")
    set(RH_MO_DIR "${CMAKE_BINARY_DIR}/locale/zh_CN/LC_MESSAGES")
    set(RH_MO_ZH "${RH_MO_DIR}/rom-hamster.mo")
    add_custom_command(
        OUTPUT "${RH_MO_ZH}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${RH_MO_DIR}"
        COMMAND "${RH_MSGFMT}" -c -o "${RH_MO_ZH}" "${RH_PO_ZH}"
        DEPENDS "${RH_PO_ZH}"
        COMMENT "编译 po/zh_CN.po"
        VERBATIM
    )
    add_custom_target(rom-hamster-mo ALL DEPENDS "${RH_MO_ZH}")
    install(FILES "${RH_MO_ZH}"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/locale/zh_CN/LC_MESSAGES")
else()
    message(STATUS "未找到 msgfmt：跳过 zh_CN 翻译编译，CLI 输出英文 msgid")
endif()

# CLI 输出编码回归：在 C locale 下仍须是 UTF-8 字节（§15）。
# gettext 接入后 C locale 显示英文 msgid，中文出现在 zh_CN 环境里。
if(UNIX)
    add_test(NAME cli/version-utf8
        COMMAND ${CMAKE_COMMAND} -E env LC_ALL=C LANG=C
                $<TARGET_FILE:rom-hamster> --version)
    set_tests_properties(cli/version-utf8 PROPERTIES
        PASS_REGULAR_EXPRESSION "Repository:")

    # 伪终端回归：GLib 的 g_print/g_printerr 只在 stdout 是终端时才转码
    # （glib/gprint.c 的 g_fputs），只测管道会漏掉「TTY 下中文变 ?」。
    find_program(RH_SCRIPT_EXECUTABLE script)
    if(RH_SCRIPT_EXECUTABLE)
        add_test(NAME cli/version-utf8-tty
            COMMAND ${CMAKE_COMMAND} -E env LC_ALL=C LANG=C
                    ${RH_SCRIPT_EXECUTABLE} -q -c
                    "$<TARGET_FILE:rom-hamster> --version" /dev/null)
        set_tests_properties(cli/version-utf8-tty PROPERTIES
            PASS_REGULAR_EXPRESSION "Repository:")
    endif()
endif()

if(RH_GUI)
    # GUI 在 Windows 是 GUI 子系统；--version 在 QApplication 之前直接输出，
    # 因此这里不依赖显示环境，也用于打包后的自包含自检。
    add_test(NAME gui/version
        COMMAND $<TARGET_FILE:rom-hamster-gui> --version)
    set_tests_properties(gui/version PROPERTIES
        PASS_REGULAR_EXPRESSION "${PROJECT_NAME} ${PROJECT_VERSION}")

    install(TARGETS rom-hamster-gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    set_target_properties(rom-hamster-gui PROPERTIES
        INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}/rom-hamster;$ORIGIN/../lib/rom-hamster/qt6")

    # 素材是 Qt 工程布局；安装时映射成 FDO hicolor，保证桌面能取到图标。
    # 8 档全装：少哪档，桌面就只能把邻近的一档放大或缩小，菜单（24）与
    # 高分屏（128/512）会明显发虚。24/64/128/512 由 256/48 降采样得到，
    # 512 取自 resources/icons/rom-hamster.svg 内嵌的 512 位图。
    foreach(size 16 24 32 48 64 128 256 512)
        install(FILES "resources/icons/rom-hamster-${size}.png"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps"
            RENAME rom-hamster.png)
    endforeach()
    # scalable/apps 不装：rom-hamster.svg 只是「内嵌 512 位图的伪矢量」，
    # 桌面按矢量渲染等于把位图放大；等有真矢量素材后再挂到 scalable。

    install(FILES data/io.github.goddog312.RomHamster.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES data/io.github.goddog312.RomHamster.metainfo.xml
        DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo")
endif()
