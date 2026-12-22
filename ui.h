#ifndef UI_H
#define UI_H

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include "stats.h"

/* Инициализирует UTF-8, ANSI-цвета и блокировку вывода */
bool ui_init(void);
void ui_cleanup(void);

/* Временная приостановка вывода живого лога (например, на время ввода имени отчета) */
void ui_set_live_output_paused(bool paused);

/* Преобразование строк между UTF-16 (WinAPI) и UTF-8 (консоль и отчеты) */
bool ui_wide_to_utf8(const wchar_t *src, char *dst, size_t dstSize);
bool ui_utf8_to_wide(const char *src, wchar_t *dst, size_t dstChars);

/* Форматирование и вывод системной ошибки WinAPI по коду GetLastError() */
void ui_format_win32_error(DWORD errorCode, char *buf, size_t bufSize);
void ui_print_win32_error(const char *context, DWORD errorCode);

/* Информационные сообщения с цветовой подсветкой */
void ui_print_info(const char *msg);
void ui_print_success(const char *msg);
void ui_print_warning(const char *msg);
void ui_print_error(const char *msg);

void ui_clear_screen(void);
void ui_print_header(void);
void ui_print_main_menu(
    const char *dirUtf8,
    bool dirConfigured,
    bool recursive,
    const StatsSummary *summary
);

/* Элементы режима реального времени */
void ui_print_monitoring_banner(const char *dirUtf8, bool recursive);
void ui_print_hotkey_bar(void);
void ui_print_event(const EventRecord *rec);
void ui_print_overflow_warning(void);

/* Таблица сводной статистики */
void ui_print_stats_table(const StatsSummary *summary);

/* Безопасный ввод строк с поддержкой кириллицы */
bool ui_read_line_w(wchar_t *buf, size_t maxChars);
bool ui_read_line_utf8(char *buf, size_t bufSize);
void ui_wait_for_enter(void);

/* Сброс накопившихся нажатий и опрос горячих клавиш без привязки к раскладке */
void ui_flush_input(void);
WORD ui_poll_hotkey(DWORD timeoutMs);

#endif /* UI_H */
