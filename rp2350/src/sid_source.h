/*
 * sid_source.h - SID 回放作为一个可注册的"源"挂到 sched 上。
 *
 * 这一层是原来 main.c 里 Core 1 那段循环的等价物，但把三件属于 SID 自己的
 * 事情从"独占一个核"变成"挂在调度器上的一个源"：
 *
 *   队列           Core 0 推，Core 1 取（单生产者单消费者，无锁）
 *   时间线语义     增量 dt + "t=0 表示 init 完毕"的锚点规则
 *   控制状态机     start / stop / reset，全部在 Core 1 上应用
 *
 * 硬件怎么访问由调用方在注册时传进来（write / chip_reset / clear_all）。
 * 于是这个文件里没有一行 PIO，也没有一行 HID —— 换总线实现（比如以后走
 * 另一个 PIO 或者另一套电平转换）不需要改它。
 */
#ifndef RPFM_SID_SOURCE_H
#define RPFM_SID_SOURCE_H

#include <stdint.h>
#include <stdbool.h>

/* 硬件操作的注入点。三个函数都只在 Core 1 的 fire()/service() 里被调用，
 * 也就是总线独占的时候。 */
typedef struct {
    void (*write)(uint8_t addr, uint8_t data);  /* 一次完整寄存器写 */
    void (*chip_reset)(void);                   /* IC# 脉冲 + 清寄存器 */
} sid_hw_ops_t;

void sid_source_init(const sid_hw_ops_t *ops);

/* ---- Core 0 侧：推事件与控制请求 ------------------------------------- *
 * 每个函数末尾都会 sched_wake()，把可能睡在 __wfe() 里的 Core 1 叫醒。 */
bool sid_source_push(uint16_t dt_us, uint8_t addr, uint8_t data);
void sid_source_start(void);
void sid_source_stop(void);
void sid_source_reset(void);

/* 上行状态用：队列占用与容量。Core 0 读，只看 head/tail 快照。 */
uint32_t sid_source_used(void);
uint32_t sid_source_capacity(void);

#endif
