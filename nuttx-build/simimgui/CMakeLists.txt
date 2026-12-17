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
    src/oled/host_engine.c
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
    src/mirror/mpy_link.cpp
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
    message(WARNING
        "refs/hvsc/DOCUMENTS 不在：子曲名/时长数据库将为空。"
        "（不是错误 —— 发出去的源码包不带 HVSC；host_meta.cpp 走 "
        "HAVE_META_BLOBS 关闭的那条分支。）")
endif()

# host_meta.cpp 只在真的嵌了那两段 blob 时才引用 _binary_*_start/_end。
# MinGW/PE 上"长度未知的弱数组"照样是 undefined reference（弱属性对数组
# 无效），所以这里是编译期开关，不靠链接器兜底。
if(META_OBJS)
    target_compile_definitions(oled_ui_lib PRIVATE HAVE_META_BLOBS)
endif()
set(LS_SRC ${REPO_ROOT}/third_party/upstream/libsidplayfp-3.2.0/src)

# ---- 音频核心 A：libsidplayfp（原版 reSIDfp）-------------------------
add_library(sid_lsfp_lib STATIC
    ${REPO_ROOT}/src/sid_rsid.c
    src/oled/host_sidengine.cpp
    src/oled/host_v4e.c
    src/oled/host_chips.c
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

# ---- 音频核心 B：WebSid（Wothke，原生认 PSID v4E / 0x4E）-------------
#
# 上游是 wothke/websid 原样 vendor 在 third_party/websid（src/ 一个字节
# 没改）。三个编译参数是必须的，理由见 Makefile 的 WS_CFLAGS：
#   -DRPI4               打开 sid.cpp 里的 recordPokeSID 钩子（不然那条
#                        #ifdef 里的 SYS_CYCLES 调用不存在，行为一致但
#                        少一条路径；保留是为了将来做寄存器流）
#   -include compat.h    base.h 里 `typedef __uint32_t uint32_t` 是 glibc
#                        内部类型名，MinGW 没有
#   -fno-rtti            WebSid 不用 RTTI，开了会多一堆 typeinfo
set(WS_DIR ${REPO_ROOT}/third_party/websid)
set(WS_SRC ${WS_DIR}/src)
file(GLOB WS_C_SOURCES   ${WS_SRC}/*.c)
file(GLOB WS_CXX_SOURCES ${WS_SRC}/*.cpp)

add_library(websid_lib STATIC
    ${WS_C_SOURCES}
    ${WS_CXX_SOURCES}
    src/oled/host_websid_engine.cpp
)
target_include_directories(websid_lib PRIVATE
    ${WS_SRC}
    ${CMAKE_SOURCE_DIR}/src/oled
    ${CMAKE_SOURCE_DIR}/../nuttx-patch/boards/arm/rp23xx/common/src
    ${LS_SRC}          # sidmd5.h（header-only，算法和 createMD5New 一致）
)
# WebSid 上游是 C99/GNU11 + C++11 写的，**不能**用 CMAKE_CXX_STANDARD=11 的
# 全局设置去覆盖它（那个是给本工程的 6 个 imgui 文件用的）；用逐文件选项。
#
# `-include compat.h` **必须加在两个 target 级**，不能只写在 exists 的
# source 属性里：base.h 第 13 行的 `typedef __uint32_t uint32_t` 是 glibc
# 的内部类型名，MinGW 上根本不存在，而 base.h 自己不 include <stdint.h>。
# 漏了它，编译会在 host_websid_engine.cpp 的 `#include "base.h"` 处炸掉一整片
# "uint32_t does not name a type"。
set_source_files_properties(${WS_C_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-std=gnu11;-O2;-w")
set_source_files_properties(${WS_CXX_SOURCES} PROPERTIES
    COMPILE_OPTIONS "-std=gnu++11;-O2;-w;-fno-rtti")
target_compile_options(websid_lib PRIVATE
    -O2 -w -DRPI4 -fno-rtti
    -include ${WS_DIR}/win/compat.h)

add_executable(OledSimulator WIN32 ${APP_SOURCES} ${META_OBJS})
target_include_directories(OledSimulator PRIVATE ${COMMON_INCLUDES})
target_compile_options(OledSimulator PRIVATE -Wall -Wextra -O2)
target_link_options(OledSimulator PRIVATE -static)

target_link_libraries(OledSimulator PRIVATE
    crypt32
    imgui_lib
    oled_ui_lib
    sid_lsfp_lib
    websid_lib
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

# Opt-in CDC test with real board and PC audio. Keep normal UI builds unchanged.
add_executable(MpyNavigation EXCLUDE_FROM_ALL
    tools/mpy_navigation.cpp src/mirror/mpy_link.cpp ${META_OBJS})
target_include_directories(MpyNavigation PRIVATE ${COMMON_INCLUDES})
target_link_options(MpyNavigation PRIVATE -static)
target_link_libraries(MpyNavigation PRIVATE
    oled_ui_lib sid_lsfp_lib websid_lib
    ${LS_DIR}/lib/libsidplayfp.a ${LS_DIR}/lib/libresidfp.a
    crypt32 winmm ole32 uuid dsound)

# Exercise the desktop player and Windows audio without opening any USB port.
add_executable(PcPlayback EXCLUDE_FROM_ALL tools/pc_playback.cpp ${META_OBJS})
target_include_directories(PcPlayback PRIVATE ${COMMON_INCLUDES})
target_link_options(PcPlayback PRIVATE -static
    -Wl,--wrap=host_audio_open,--wrap=host_engine_fill_stereo)
target_link_libraries(PcPlayback PRIVATE
    oled_ui_lib sid_lsfp_lib websid_lib
    ${LS_DIR}/lib/libsidplayfp.a ${LS_DIR}/lib/libresidfp.a
    winmm ole32 uuid dsound)
