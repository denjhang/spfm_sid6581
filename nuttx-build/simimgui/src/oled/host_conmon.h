/* host_conmon.h - 把板上 /dev/conmon 换成 PC 侧的环形缓冲
 *
 * oled_ui.c 的 Console 页靠两件事工作：
 *   open("/dev/conmon", O_RDONLY|O_NONBLOCK)  →  拿到 fd
 *   read(fd, buf, 64)                          →  抽干，喂给终端状态机
 *
 * PC 上没有这个设备。做法不是改 oled_ui.c，而是在 host_posix.h 里用宏
 * 把 open/read/close/write 转到 host_* 包装函数（见那个文件），
 * 遇到 "/dev/conmon" 就返回一个魔法 fd，read 从这里的环形缓冲取。
 *
 * 谁往里写：LogPanel::Add()（即界面上日志面板的每一条）都镜像一份进来。
 * 于是屏幕上的 Console 页显示的就是这个仿真器自己的日志 —— 既证明了
 * 那条 read 路径是通的，也让 Console 页不再是 "no /dev/conmon"。
 */
#ifndef HOST_CONMON_H
#define HOST_CONMON_H

#ifdef __cplusplus
extern "C" {
#endif

/* 魔法 fd：open("/dev/conmon") 返回它，read/close 认它 */
#define HOST_CONMON_FD 1001

/* 写一段字节（自动按行、超 4 KB 从头部裁） */
void host_conmon_write(const char *data, int len);

#ifdef __cplusplus
}
#endif

#endif /* HOST_CONMON_H */
