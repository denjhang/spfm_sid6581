// log_file.h - 追加到文件的日志（GUI 的诊断底账）
//
// ## 为什么必须有它
//
// 用户的抱怨是"按键特别卡、长按看不见动画条、经常说 USB 断联"。这些
// 现象全部发生在**他手上那一次操作**里，而 LogPanel 的日志只活在内存里：
// 进程一关、或者他一重启，现场就没了，只能靠我猜。
//
// 所以每一条 LogPanel 记录都同时追加到 oled_sim.log（exe 旁边）。
// 用户下次说"又卡了"，直接把这个文件发过来就有完整时间线。
//
// ## 格式
//
//   [12:34:56.789] <模块>: 文本
//
// 毫秒是必须的：按键相关的现象都在几十到几百毫秒量级，只有秒级时间戳
// 根本看不出"按下去到画面变"隔了多久。

#ifndef LOG_FILE_H
#define LOG_FILE_H

namespace LogFile {

// 在 exe 旁边开 oled_sim.log（追加）。path 传 nullptr 就用默认名。
// 重复调用是安全的。文件超过 4 MB 时改名成 .1 重新开始。
void Init(const char *path = nullptr);
void Close();

// 追加一行（自动加 [时:分:秒.毫秒] 和换行）。失败静默 —— 日志不能反过来
// 影响主功能。
void Line(const char *fmt, ...);

// 追加一行**已经带好时间戳**的文本（LogPanel 用：它的内存行里已经有
// 时间戳了，再套一层就成了 "[..] [..] 正文"）。
void Raw(const char *text);

// 当前是否真的写到了文件（界面/自检可以用它说一句实话）
bool Active();
const char *Path();

} // namespace LogFile

#endif // LOG_FILE_H
