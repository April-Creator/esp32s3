/* lv_conf.h — 最小配置, 未定义的选项使用 LVGL 内部默认值 */
#pragma once

/* RGB565 16bit 颜色 */
#define LV_COLOR_DEPTH 16

/* LVGL 自身对象堆 128KB (从内部RAM分配) */
#define LV_MEM_SIZE (128U * 1024U)

/* 启用 TinyTTF, 用于从 SD 卡加载中文字体 */
#define LV_USE_TINY_TTF 1

/* 兜底内置字体 (SD卡没插字体文件时 UI 还能显示英文) */
#define LV_FONT_MONTSERRAT_14 1
