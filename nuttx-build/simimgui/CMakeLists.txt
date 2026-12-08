cmake_minimum_required(VERSION 3.16)
project(OledSimulator CXX C)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)

# -------------------------------------------------------
# 必须用 MSYS2 的 **mingw64** 编译器，不能用 ucrt64
# -------------------------------------------------------
# third_party/local/lib 里那两个 .a 是用 mingw64 的 g++ 编的。换成 ucrt64
# 的 g++ 也能连上，但会把两套 libstdc++ 混进一个进程 —— 症状是启动后
# 立刻崩溃，栈长这样：
#
#   SIGSEGV in std::basic_ostream<char>::flush()
#     <- std::basic_istream<char>::seekg()
#     <- SidTuneBase::loadFile()
#     <- SidTune::SidTune()
#     <- host_engine_open()
#
# 看着像 libsidplayfp 自己崩了，其实是运行库不匹配。这里直接拦住。
if(NOT MINGW OR NOT CMAKE_CXX_COMPILER MATCHES "mingw64")
    message(FATAL_ERROR
        "simimgui 必须用 /d/msys64/mingw64 的 gcc/g++ 配置（预编译的 "
        "libsidplayfp.a / libresidfp.a 是 mingw64 ABI）。\n"
        "  rm -rf build && cmake -G Ninja "
        "-DCMAKE_C_COMPILER=/d/msys64/mingw64/bin/gcc.exe "
        "-DCMAKE_CXX_COMPILER=/d/msys64/mingw64/bin/g++.exe ..")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin)

# -------------------------------------------------------
# 目录
# -------------------------------------------------------
# 结构照参考工程 CMakeLists.txt，只留下本项目要的：
#   imgui/   —— 参考工程原样（6 个 .cpp）
#   src/     —— 骨架 + 文件浏览器 + 日志 + 三个面板
#
# 参考工程里的 libvgm-modizer/、midifile/、ftdi_driver/ 都**不复制**：
#   - libvgm-modizer 是别人项目的声音核心，参考工程自己也是链接
#     build/bin/*.a 预编译库，从不参与编译；我们的仿真器不需要它
#   - midifile 只服务 MIDI 播放，本项目没有播放器
#   - ftdi_driver 是硬件传输层，PC 端仿真不碰
# -------------------------------------------------------

set(COMMON_INCLUDES
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/core
    ${CMAKE_SOURCE_DIR}/src/file_browser
    ${CMAKE_SOURCE_DIR}/src/panels
    ${CMAKE_SOURCE_DIR}/src/oled
    ${CMAKE_SOURCE_DIR}/src/mirror
    ${CMAKE_SOURCE_DIR}
    # 板端共享头：mirror_hid_proto.h 放在板级源码目录，PC 直接引用不复制
    ${CMAKE_SOURCE_DIR}/../nuttx-patch/boards/arm/rp23xx/common/src
    # 模拟器自己的 sys/ 垫片（MinGW 没有 <sys/ioctl.h>）
    ${CMAKE_SOURCE_DIR}/src/oled
    ${CMAKE_SOURCE_DIR}/../..
    ${CMAKE_SOURCE_DIR}/../../src
)

# -------------------------------------------------------
# 板上那份 oled_ui.c + LUMEN（**不复制，直接编原目录的文件**）
#
# 判据就是这一条：同一份 C 源码，板子和 PC 编的是同一个文件。
# 复制一份到 simimgui/ 下就变成两份实现，早晚会分叉。
# -------------------------------------------------------
set(OLED_UI_DIR ${CMAKE_SOURCE_DIR}/../nuttx-patch/apps/oled_ui)

set(OLED_SOURCES
    ${OLED_UI_DIR}/oled_ui.c
    ${OLED_UI_DIR}/vendor/core/lm_anim.c
    ${OLED_UI_DIR}/vendor/core/lm_gfx.c
    ${OLED_UI_DIR}/vendor/core/lm_input.c
    ${OLED_UI_DIR}/vendor/core/lm_math.c
    ${OLED_UI_DIR}/vendor/core/lm_overlay.c
    ${OLED_UI_DIR}/vendor/core/lm_settings.c
    ${OLED_UI_DIR}/vendor/core/lm_ui.c
    ${OLED_UI_DIR}/vendor/widget/lm_icons.c
    ${OLED_UI_DIR}/vendor/widget/lm_menu.c
    ${OLED_UI_DIR}/vendor/widget/lm_widgets.c
    ${OLED_UI_DIR}/vendor/fonts/u8g2_fonts_subset.c
    ${OLED_UI_DIR}/vendor/u8g2/u8g2_setup.c
    ${OLED_UI_DIR}/vendor/u8g2/u8g2_font.c
    ${OLED_UI_DIR}/vendor/u8g2/u8g2_ll_hvline.c
    ${OLED_UI_DIR}/vendor/u8g2/u8g2_hvline.c
    ${OLED_UI_DIR}/vendor/u8g2/u8g2_intersection.c
    ${OLED_UI_DIR}/vendor/u8g2/u8g2_kerning.c
    ${OLED_UI_DIR}/vendor/u8g2/u8x8_setup.c
    ${OLED_UI_DIR}/vendor/u8g2/u8x8_display.c
    ${OLED_UI_DIR}/vendor/u8g2/u8x8_cad.c
    ${OLED_UI_DIR}/vendor/u8g2/u8x8_byte.c
    ${OLED_UI_DIR}/vendor/u8g2/u8x8_gpio.c
    ${OLED_UI_DIR}/vendor/u8g2/u8x8_8x8.c
    # 平台层替身（顶替 sh1107_page.c + enc.c）
    src/oled/host_sh1107.c
    src/oled/host_enc.c
    src/oled/host_panel.c
    src/oled/host_oled_ui.c
    src/oled/host_demo.c
    src/oled/host_conmon.c
    src/oled/host_posix.c
    src/oled/host_sidstate.c
    src/oled/host_player.c
    src/oled/host_audio.c
    src/oled/host_meta.cpp
)

add_library(oled_ui_lib STATIC ${OLED_SOURCES})
target_include_directories(oled_ui_lib PRIVATE
    # 板端共享头（mirror_shm.h）：host_sidstate.c 要 include 同一份
    ${CMAKE_SOURCE_DIR}/../nuttx-patch/boards/arm/rp23xx/common/src
    ${OLED_UI_DIR}
    ${OLED_UI_DIR}/vendor
    ${OLED_UI_DIR}/vendor/core
    ${OLED_UI_DIR}/vendor/widget
    ${OLED_UI_DIR}/vendor/fonts
    ${OLED_UI_DIR}/vendor/u8g2
    ${CMAKE_SOURCE_DIR}/src/oled
    # sid_rsid.h（host_player.c 只用它读曲名/子曲数）
    ${CMAKE_SOURCE_DIR}/../../src
)
# -Dmain=oled_ui_main：把 oled_ui.c 的 main 改名，由 host_oled_ui.c 调
# -DLM_USER_CONFIG：启用 lm_user_config.h（128x128）
# -include host_posix.h：补 O_NONBLOCK 等 Windows 缺的 POSIX 宏
# 不加 -ffast-math：浮点必须逐位可复现
target_compile_definitions(oled_ui_lib PRIVATE main=oled_ui_main LM_USER_CONFIG)
target_compile_options(oled_ui_lib PRIVATE -O2 -w -include host_posix.h)

# 只有 oled_ui.c 需要把 open/read/close 换成 host_posix.c 的包装
# （它要读 /dev/conmon）。其它 23 个文件不定义这个宏，避免误伤真文件操作。
set_source_files_properties(${OLED_UI_DIR}/oled_ui.c
    PROPERTIES COMPILE_DEFINITIONS "HOST_POSIX_WRAP_IO")

# -------------------------------------------------------
# ImGui —— 与参考工程 CMakeLists.txt 第 48-57 行完全一致
# -------------------------------------------------------
add_library(imgui_lib STATIC
    imgui/imgui.cpp
    imgui/imgui_draw.cpp
    imgui/imgui_tables.cpp
    imgui/imgui_widgets.cpp
    imgui/imgui_impl_win32.cpp
    imgui/imgui_impl_dx11.cpp
)
target_include_directories(imgui_lib PRIVATE ${COMMON_INCLUDES})
target_compile_options(imgui_lib PRIVATE -O2)

# -------------------------------------------------------
# 应用源码
# -------------------------------------------------------
set(APP_SOURCES
    src/main.cpp
    src/app_icon.rc
    src/core/gui_renderer.cpp
    src/core/log_panel.cpp
    src/core/log_file.cpp
    src/core/crash_handler.cpp
    src/core/autopilot.cpp
    src/core/app_mode.cpp
    src/core/screenshot.cpp
    src/file_browser/file_browser.cpp
    src/panels/browser_panels.cpp
    src/panels/oled_panel.cpp
    src/panels/panel_replay.cpp
    src/panels/panel_model.c
    src/panels/debug_panels.cpp
    src/panels/input_panel.cpp
    src/panels/screen_input.cpp
    src/panels/replay_panel.cpp
    src/panels/mirror_panel.cpp
    src/mirror/mirror_client.cpp
    src/mirror/mirror_hid.cpp
    src/core/host_dropfiles.cpp
    src/core/png_write.c
)

# ---- libsidplayfp：模拟器的音频和寄存器，全部来自原版 -------------------
#
#   host_sidengine.cpp   原版 libsidplayfp 的 play/mix（= test/demo.cpp 的写法）
#                        寄存器取原版公开 API getSidStatus()
#   sid_rsid.c           只借它读 PSID/RSID 文件头（曲名、子曲数），不跑 6502
#
# **不链接 src/sid_lsfp.cpp**：那是硬件那条路（把寄存器流录出来发给
# RP2350）。模拟器和硬件是两条独立的链，不互相依赖。硬件工具照旧各自
# 链接 src/sid_lsfp.cpp，见 rp2350/scripts/build_host.sh。
set(REPO_ROOT ${CMAKE_SOURCE_DIR}/../..)
set(LS_DIR ${REPO_ROOT}/third_party/local)

# ---- HVSC 子曲名/时长数据库：**编进 exe**，不在运行时读磁盘 -------------
#
# 用户明确要求"这种数据库应该直接编进模拟器里面去，不论如何，这个东西
# 要内置"。所以构建时用 objcopy 把两个文本文件变成目标文件，符号名是
# _binary_<文件名>_start/_end，host_meta.cpp 直接按指针读。
#
# 文件在 refs/hvsc/C64Music/DOCUMENTS/（HVSC 完整的一份）。refs/ 不在
# 仓库里也不影响：下面的 if 会跳过，数据库为空，页面只是不显示子曲名。
set(HVSC_DOC ${REPO_ROOT}/refs/hvsc/C64Music/DOCUMENTS)
set(META_OBJS "")
set(META_STAGE ${CMAKE_BINARY_DIR}/meta)

if(EXISTS ${HVSC_DOC}/STIL.txt AND EXISTS ${HVSC_DOC}/Songlengths.md5)
    file(MAKE_DIRECTORY ${META_STAGE})
    # objcopy 的符号名由**输入文件名**决定，所以先拷成简短名字
    configure_file(${HVSC_DOC}/STIL.txt        ${META_STAGE}/stil.txt COPYONLY)
    configure_file(${HVSC_DOC}/Songlengths.md5 ${META_STAGE}/songlen.md5 COPYONLY)

    set(META_OBJS ${META_STAGE}/stil_txt.o ${META_STAGE}/songlen_md5.o)

    # **必须 cd 进那个目录再传裸文件名。** objcopy 的符号名是从"输入路径
    # 字符串"派生的：传绝对路径会得到
    #   _binary_E__working_zcode_projects_..._stil_txt_start
    # 传 "stil.txt" 才是 _binary_stil_txt_start。
    add_custom_command(
        OUTPUT ${META_STAGE}/stil_txt.o
        COMMAND ${CMAKE_OBJCOPY}
                -I binary -O pe-x86-64 -B i386:x86-64
                stil.txt stil_txt.o
        WORKING_DIRECTORY ${META_STAGE}
        DEPENDS ${META_STAGE}/stil.txt
        COMMENT "embedding STIL.txt")

    add_custom_command(
        OUTPUT ${META_STAGE}/songlen_md5.o
        COMMAND ${CMAKE_OBJCOPY}
                -I binary -O pe-x86-64 -B i386:x86-64
                songlen.md5 songlen_md5.o
        WORKING_DIRECTORY ${META_STAGE}
        DEPENDS ${META_STAGE}/songlen.md5
        COMMENT "embedding Songlengths.md5")
else()
    message(WARNING "refs/hvsc/DOCUMENTS 不在：子曲名/时长数据库将为空")
endif()
set(LS_SRC ${REPO_ROOT}/third_party/upstream/libsidplayfp-3.1.2/src)

add_library(sid_lsfp_lib STATIC
    ${REPO_ROOT}/src/sid_rsid.c
    src/oled/host_sidengine.cpp
)
target_include_directories(sid_lsfp_lib PRIVATE
    ${LS_DIR}/include
    ${LS_SRC}
    ${LS_SRC}/sidtune
    ${LS_SRC}/c64
    ${LS_SRC}/builders/residfp-builder
    ${REPO_ROOT}/src
    ${CMAKE_SOURCE_DIR}/src/oled
    ${CMAKE_SOURCE_DIR}/../nuttx-patch/boards/arm/rp23xx/common/src
)
target_compile_definitions(sid_lsfp_lib PRIVATE HAVE_CXX17)
target_compile_options(sid_lsfp_lib PRIVATE -O2 -w)

add_executable(OledSimulator WIN32 ${APP_SOURCES} ${META_OBJS})
target_include_directories(OledSimulator PRIVATE ${COMMON_INCLUDES})
target_compile_options(OledSimulator PRIVATE -Wall -Wextra -O2)
target_link_options(OledSimulator PRIVATE -static)

target_link_libraries(OledSimulator PRIVATE
    imgui_lib
    oled_ui_lib
    sid_lsfp_lib
    ${LS_DIR}/lib/libsidplayfp.a
    ${LS_DIR}/lib/libresidfp.a
    d3d11
    dxgi
    d3dcompiler
    dwmapi
    winmm
    cfgmgr32
    setupapi
    gdi32
    comdlg32
    ole32
    uuid
    hid
    setupapi
    dbghelp
    dsound
)
