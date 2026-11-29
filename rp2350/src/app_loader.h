/*
 * app_loader.h - 从 littlefs 读一个 ELF，装进 SRAM，跳过去跑，然后回来。
 *
 * 边界很清楚：装载器只认 ELF 的结构，不认识 APP 的业务。它不做重定位
 * （原因见 app_abi.h），不做符号解析（entry 从 ELF 头取），不做权限隔离
 * （第一版没有 MPU 保护，APP 写坏内核是自己的责任）。
 */
#ifndef APP_LOADER_H
#define APP_LOADER_H

#include <stdint.h>

/* 结果码。0 = 成功。 */
#define APP_OK              0
#define APP_ERR_NOENT      -1   /* 路径打不开 */
#define APP_ERR_NOTELF     -2   /* 魔数不对 */
#define APP_ERR_NOTARM     -3   /* e_machine 不是 ARM */
#define APP_ERR_NOTEXEC    -4   /* e_type 不是 ET_EXEC，或没有 PT_LOAD 段 */
#define APP_ERR_OUTOFRANGE -5   /* 某段落在 APP 区之外 */
#define APP_ERR_READ       -6   /* 读文件失败 */
#define APP_ERR_NOENTRY    -7   /* entry 不在 APP 区里 */
#define APP_ERR_NOFS       -8   /* 文件系统没挂上 */
#define APP_ERR_RELOC      -9   /* 遇到不支持的重定位类型 */

typedef struct {
    int32_t  rc;          /* APP_OK 或错误码 */
    uint32_t entry;       /* 实际跳转的地址（已加基址） */
    uint32_t segs;        /* 装了几个 PT_LOAD 段 */
    uint32_t bytes;       /* 拷贝的总字节数（不含 .bss） */
    uint32_t relocs;      /* 套了几条重定位 */
    int32_t  ret;         /* app_main() 的返回值 */
} app_run_result_t;

/* 注册 ELF 这个 blob 格式。main() 在 rpfm_fs_init() 之后调一次。
 * 之所以要注册而不是硬编码：下一步 PIO blob 会成为第二个格式，
 * 分发由 blob_loader.c 的 blob_load() 做，装载器主流程不改。 */
void app_loader_init(void);

/* 装载并运行 path 指向的 ELF。返回结果，不抛异常。
 * 调用期间 USB 停在原地（tud_task 不被调用），所以只适合短任务。 */
app_run_result_t app_run(const char *path);

/* 上一次运行的结果，给 get_report 读出去。 */
const app_run_result_t *app_last_result(void);

#endif /* APP_LOADER_H */
