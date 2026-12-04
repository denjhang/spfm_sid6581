#ifndef CRASH_HANDLER_H
#define CRASH_HANDLER_H

// 崩溃取证：装一个未处理异常过滤器，落 crash_report.txt + crash.dmp。
// 之所以是"取证"不是"防护"：崩溃本来就该被发现，只是别让人猜。
namespace CrashHandler {
void Install();
void Note(const char *what);   // 记下"最后一件正在做的事"，写进报告
}

#endif
