#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOX_INNER_WIDTH 74

/* ANSI-последовательности применяются только если консоль подтвердила VT-режим */
static bool g_ansiEnabled = false;
static UINT g_prevOutCP = 0;
static UINT g_prevInCP = 0;
static DWORD g_prevOutMode = 0;
static bool g_havePrevOutMode = false;

static CRITICAL_SECTION g_consoleLock;
static bool g_consoleLockInit = false;
static bool g_liveOutputPaused = false;

static const char *ansi(const char *code) {
    return g_ansiEnabled ? code : "";
}

#define C_RESET   ansi("\x1b[0m")
#define C_BOLD    ansi("\x1b[1m")
#define C_DIM     ansi("\x1b[90m")
#define C_RED     ansi("\x1b[91m")
#define C_GREEN   ansi("\x1b[92m")
#define C_YELLOW  ansi("\x1b[93m")
#define C_BLUE    ansi("\x1b[94m")
#define C_CYAN    ansi("\x1b[96m")
#define C_WHITE   ansi("\x1b[97m")

/* Считает количество отображаемых символов (кодовых точек) в строке UTF-8.
   Стандартный printf("%-Ns") считает байты, из-за чего кириллица ломает рамки таблиц. */
static size_t utf8_display_len(const char *s) {
    if (!s) {
        return 0;
    }
    size_t count = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        /* В UTF-8 байты продолжения имеют битовую маску 10xxxxxx (0x80..0xBF) */
        if ((*p & 0xC0) != 0x80) {
            count++;
        }
    }
    return count;
}

/* Обрезает UTF-8 строку по лимиту видимых символов, не разрывая многобайтовые символы */
static void utf8_truncate(const char *src, char *dst, size_t dstSize, size_t maxCols) {
    if (!dst || dstSize == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }

    size_t totalCols = utf8_display_len(src);
    if (totalCols <= maxCols) {
        size_t bytes = strlen(src);
        if (bytes >= dstSize) {
            bytes = dstSize - 1;
            while (bytes > 0 && (((unsigned char)src[bytes] & 0xC0) == 0x80)) {
                bytes--;
            }
        }
        memcpy(dst, src, bytes);
        dst[bytes] = '\0';
        return;
    }

    size_t keepCols = (maxCols > 3) ? (maxCols - 3) : maxCols;
    size_t cols = 0;
    const unsigned char *p = (const unsigned char *)src;
    size_t outIdx = 0;

    while (*p != '\0' && cols < keepCols) {
        size_t charBytes = 1;
        if ((*p & 0xE0) == 0xC0)      charBytes = 2;
        else if ((*p & 0xF0) == 0xE0) charBytes = 3;
        else if ((*p & 0xF8) == 0xF0) charBytes = 4;

        if (outIdx + charBytes + 4 >= dstSize) {
            break;
        }
        for (size_t i = 0; i < charBytes && *p != '\0'; ++i) {
            dst[outIdx++] = (char)(*p++);
        }
        cols++;
    }

    if (maxCols > 3 && outIdx + 3 < dstSize) {
        dst[outIdx++] = '.';
        dst[outIdx++] = '.';
        dst[outIdx++] = '.';
    }
    dst[outIdx] = '\0';
}

static void print_spaces(size_t n) {
    for (size_t i = 0; i < n; ++i) {
        putchar(' ');
    }
}

static void print_repeat(const char *glyph, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        fputs(glyph, stdout);
    }
}

static void print_box_top(const char *color) {
    fputs(color, stdout);
    fputs("╔", stdout);
    print_repeat("═", BOX_INNER_WIDTH);
    fputs("╗", stdout);
    fputs(C_RESET, stdout);
    putchar('\n');
}

static void print_box_sep(const char *color) {
    fputs(color, stdout);
    fputs("╠", stdout);
    print_repeat("═", BOX_INNER_WIDTH);
    fputs("╣", stdout);
    fputs(C_RESET, stdout);
    putchar('\n');
}

static void print_box_bottom(const char *color) {
    fputs(color, stdout);
    fputs("╚", stdout);
    print_repeat("═", BOX_INNER_WIDTH);
    fputs("╝", stdout);
    fputs(C_RESET, stdout);
    putchar('\n');
}

/* Выводит строку внутри двойной рамки, выравнивая правую границу по реальной ширине UTF-8 */
static void print_box_line(const char *borderColor, const char *textColor, const char *text, bool center) {
    char clipped[512];
    size_t contentMax = BOX_INNER_WIDTH - 2;
    utf8_truncate(text ? text : "", clipped, sizeof(clipped), contentMax);

    size_t len = utf8_display_len(clipped);
    size_t leftPad = 1;
    size_t rightPad = (BOX_INNER_WIDTH > len + 1) ? (BOX_INNER_WIDTH - len - 1) : 0;

    if (center && BOX_INNER_WIDTH > len) {
        leftPad = (BOX_INNER_WIDTH - len) / 2;
        rightPad = BOX_INNER_WIDTH - len - leftPad;
    }

    printf("%s║%s", borderColor, C_RESET);
    print_spaces(leftPad);
    printf("%s%s%s", textColor, clipped, C_RESET);
    print_spaces(rightPad);
    printf("%s║%s\n", borderColor, C_RESET);
}

static void print_table_row(const char *label, const char *value, const char *valueColor) {
    const size_t col1 = 30;
    const size_t col2 = BOX_INNER_WIDTH - col1 - 5;

    char lbuf[256];
    char vbuf[512];
    utf8_truncate(label, lbuf, sizeof(lbuf), col1);
    utf8_truncate(value, vbuf, sizeof(vbuf), col2);

    size_t lpad = (col1 > utf8_display_len(lbuf)) ? (col1 - utf8_display_len(lbuf)) : 0;
    size_t vpad = (col2 > utf8_display_len(vbuf)) ? (col2 - utf8_display_len(vbuf)) : 0;

    printf("%s│%s %s%s%s", C_CYAN, C_RESET, C_WHITE, lbuf, C_RESET);
    print_spaces(lpad);
    printf(" %s│%s %s%s%s", C_CYAN, C_RESET, valueColor, vbuf, C_RESET);
    print_spaces(vpad);
    printf(" %s│%s\n", C_CYAN, C_RESET);
}

static void print_table_border(const char *left, const char *mid, const char *right) {
    const size_t col1 = 30;
    const size_t col2 = BOX_INNER_WIDTH - col1 - 5;

    fputs(C_CYAN, stdout);
    fputs(left, stdout);
    print_repeat("─", col1 + 2);
    fputs(mid, stdout);
    print_repeat("─", col2 + 2);
    fputs(right, stdout);
    fputs(C_RESET, stdout);
    putchar('\n');
}

bool ui_init(void) {
    g_prevOutCP = GetConsoleOutputCP();
    g_prevInCP = GetConsoleCP();

    /* Переключаем кодовую страницу консоли в UTF-8 для корректного вывода кириллицы и псевдографики */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut != INVALID_HANDLE_VALUE && hOut != NULL) {
        DWORD mode = 0;
        if (GetConsoleMode(hOut, &mode)) {
            g_prevOutMode = mode;
            g_havePrevOutMode = true;
            if (SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
                g_ansiEnabled = true;
            }
        }
    }

    InitializeCriticalSection(&g_consoleLock);
    g_consoleLockInit = true;
    g_liveOutputPaused = false;

    /* Отключаем буферизацию stdout по блокам, чтобы события лога появлялись без задержки */
    setvbuf(stdout, NULL, _IONBF, 0);
    return true;
}

void ui_cleanup(void) {
    if (g_consoleLockInit) {
        DeleteCriticalSection(&g_consoleLock);
        g_consoleLockInit = false;
    }

    if (g_havePrevOutMode) {
        HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (hOut != INVALID_HANDLE_VALUE && hOut != NULL) {
            SetConsoleMode(hOut, g_prevOutMode);
        }
    }

    if (g_prevOutCP != 0) {
        SetConsoleOutputCP(g_prevOutCP);
    }
    if (g_prevInCP != 0) {
        SetConsoleCP(g_prevInCP);
    }
}

void ui_set_live_output_paused(bool paused) {
    if (!g_consoleLockInit) {
        return;
    }
    EnterCriticalSection(&g_consoleLock);
    g_liveOutputPaused = paused;
    LeaveCriticalSection(&g_consoleLock);
}

bool ui_wide_to_utf8(const wchar_t *src, char *dst, size_t dstSize) {
    if (!dst || dstSize == 0) {
        return false;
    }
    if (!src || src[0] == L'\0') {
        dst[0] = '\0';
        return true;
    }

    int written = WideCharToMultiByte(
        CP_UTF8, 0, src, -1, dst, (int)dstSize, NULL, NULL
    );
    if (written <= 0) {
        dst[0] = '\0';
        return false;
    }
    return true;
}

bool ui_utf8_to_wide(const char *src, wchar_t *dst, size_t dstChars) {
    if (!dst || dstChars == 0) {
        return false;
    }
    if (!src || src[0] == '\0') {
        dst[0] = L'\0';
        return true;
    }

    int written = MultiByteToWideChar(
        CP_UTF8, 0, src, -1, dst, (int)dstChars
    );
    if (written <= 0) {
        dst[0] = L'\0';
        return false;
    }
    return true;
}

void ui_format_win32_error(DWORD errorCode, char *buf, size_t bufSize) {
    if (!buf || bufSize == 0) {
        return;
    }

    wchar_t *wmsg = NULL;
    DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL,
        errorCode,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&wmsg,
        0,
        NULL
    );

    if (len > 0 && wmsg != NULL) {
        while (len > 0 && (wmsg[len - 1] == L'\r' || wmsg[len - 1] == L'\n' || wmsg[len - 1] == L' ')) {
            wmsg[--len] = L'\0';
        }
        if (!ui_wide_to_utf8(wmsg, buf, bufSize)) {
            snprintf(buf, bufSize, "Системная ошибка %lu", (unsigned long)errorCode);
        }
        LocalFree(wmsg);
    } else {
        snprintf(buf, bufSize, "Неизвестная системная ошибка %lu", (unsigned long)errorCode);
    }
}

void ui_print_win32_error(const char *context, DWORD errorCode) {
    char msg[512];
    ui_format_win32_error(errorCode, msg, sizeof(msg));

    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    printf("%s[ОШИБКА]%s %s (код %lu: %s)\n",
           C_RED, C_RESET, context ? context : "Сбой WinAPI", (unsigned long)errorCode, msg);
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_info(const char *msg) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    printf("%s[ИНФО]%s %s\n", C_CYAN, C_RESET, msg ? msg : "");
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_success(const char *msg) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    printf("%s[OK]%s %s\n", C_GREEN, C_RESET, msg ? msg : "");
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_warning(const char *msg) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    printf("%s[ВНИМАНИЕ]%s %s\n", C_YELLOW, C_RESET, msg ? msg : "");
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_error(const char *msg) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    printf("%s[ОШИБКА]%s %s\n", C_RED, C_RESET, msg ? msg : "");
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

static const char *russian_events_word(uint64_t n) {
    uint64_t mod100 = n % 100ULL;
    uint64_t mod10 = n % 10ULL;
    if (mod100 >= 11ULL && mod100 <= 14ULL) {
        return "событий";
    }
    if (mod10 == 1ULL) {
        return "событие";
    }
    if (mod10 >= 2ULL && mod10 <= 4ULL) {
        return "события";
    }
    return "событий";
}

void ui_clear_screen(void) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    if (g_ansiEnabled) {
        fputs("\x1b[2J\x1b[H", stdout);
    } else if (g_havePrevOutMode) {
        system("cls");
    } else {
        putchar('\n');
    }
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_header(void) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    print_box_top(C_CYAN);
    print_box_line(C_CYAN, C_BOLD, "МОНИТОРИНГ ФАЙЛОВОЙ СИСТЕМЫ WINDOWS В РЕАЛЬНОМ ВРЕМЕНИ", true);
    print_box_line(C_CYAN, C_DIM, "WinAPI ReadDirectoryChangesW  |  Асинхронный I/O  |  Журнал и отчёты", true);
    print_box_bottom(C_CYAN);
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_main_menu(
    const char *dirUtf8,
    bool dirConfigured,
    bool recursive,
    const StatsSummary *summary
) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);

    char line[512];
    print_box_top(C_BLUE);
    print_box_line(C_BLUE, C_BOLD, "ТЕКУЩАЯ КОНФИГУРАЦИЯ", false);
    print_box_sep(C_BLUE);

    if (dirConfigured && dirUtf8 && dirUtf8[0] != '\0') {
        snprintf(line, sizeof(line), "Каталог:     %s", dirUtf8);
        print_box_line(C_BLUE, C_GREEN, line, false);
    } else {
        print_box_line(C_BLUE, C_YELLOW, "Каталог:     (не выбран)", false);
    }

    snprintf(line, sizeof(line), "Подкаталоги: %s",
             recursive ? "включены (рекурсивный режим)" : "только указанный каталог");
    print_box_line(C_BLUE, C_WHITE, line, false);

    if (summary && summary->hasSession) {
        char sizeBuf[64];
        stats_format_size(summary->totalBytesProcessed, sizeBuf, sizeof(sizeBuf));
        snprintf(line, sizeof(line), "Последний сеанс: %llu %s, обработано %s",
                 (unsigned long long)summary->totalEvents,
                 russian_events_word(summary->totalEvents),
                 sizeBuf);
        print_box_line(C_BLUE, C_DIM, line, false);
    }

    print_box_sep(C_BLUE);
    print_box_line(C_BLUE, C_BOLD, "ГЛАВНОЕ МЕНЮ", false);
    print_box_line(C_BLUE, C_WHITE, "  [1] Указать / изменить каталог и режим мониторинга", false);
    print_box_line(C_BLUE, C_WHITE, "  [2] Запустить мониторинг в реальном времени", false);
    print_box_line(C_BLUE, C_WHITE, "  [3] Просмотреть сводную статистику", false);
    print_box_line(C_BLUE, C_WHITE, "  [4] Сохранить отчёт в файл (.txt / .csv)", false);
    print_box_line(C_BLUE, C_WHITE, "  [5] Выход", false);
    print_box_bottom(C_BLUE);

    printf("\n%sВыберите пункт меню (1-5): %s", C_CYAN, C_RESET);

    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_hotkey_bar(void) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    printf("%sУправление:%s  %s[S]%s Статистика   %s[R]%s Сохранить отчёт   %s[Q]%s Остановить и в меню\n",
           C_BOLD, C_RESET,
           C_CYAN, C_RESET,
           C_CYAN, C_RESET,
           C_RED, C_RESET);
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_monitoring_banner(const char *dirUtf8, bool recursive) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);

    char line[512];
    print_box_top(C_GREEN);
    print_box_line(C_GREEN, C_BOLD, "АКТИВНЫЙ МОНИТОРИНГ ФАЙЛОВОЙ СИСТЕМЫ", true);
    print_box_sep(C_GREEN);

    snprintf(line, sizeof(line), "Каталог: %s", dirUtf8 ? dirUtf8 : "");
    print_box_line(C_GREEN, C_WHITE, line, false);

    snprintf(line, sizeof(line), "Режим:   %s",
             recursive ? "рекурсивный (включая подпапки)" : "только верхний уровень");
    print_box_line(C_GREEN, C_WHITE, line, false);
    print_box_bottom(C_GREEN);

    printf("%sУправление:%s  %s[S]%s Статистика   %s[R]%s Сохранить отчёт   %s[Q]%s Остановить и в меню\n\n",
           C_BOLD, C_RESET,
           C_CYAN, C_RESET,
           C_CYAN, C_RESET,
           C_RED, C_RESET);

    fputs(C_DIM, stdout);
    fputs("Время", stdout);
    print_spaces(15 - utf8_display_len("Время"));
    fputs("Событие", stdout);
    print_spaces(11 - utf8_display_len("Событие"));
    print_spaces(12 - utf8_display_len("Размер"));
    fputs("Размер", stdout);
    fputs("  Объект", stdout);
    fputs(C_RESET, stdout);
    putchar('\n');
    fputs(C_DIM, stdout);
    print_repeat("─", BOX_INNER_WIDTH + 2);
    fputs(C_RESET, stdout);
    putchar('\n');

    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_event(const EventRecord *rec) {
    if (!rec) {
        return;
    }

    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);

    if (g_liveOutputPaused) {
        if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
        return;
    }

    const char *color = C_WHITE;
    switch (rec->type) {
    case EVENT_CREATED:  color = C_GREEN;  break;
    case EVENT_MODIFIED: color = C_YELLOW; break;
    case EVENT_DELETED:  color = C_RED;    break;
    case EVENT_RENAMED:  color = C_CYAN;   break;
    }

    const char *tag = stats_event_type_short(rec->type);
    size_t tagPad = (8 > utf8_display_len(tag)) ? (8 - utf8_display_len(tag)) : 0;

    char sizeStr[32];
    if (rec->type == EVENT_DELETED) {
        snprintf(sizeStr, sizeof(sizeStr), "—");
    } else if (rec->isDirectory) {
        snprintf(sizeStr, sizeof(sizeStr), "<ПАПКА>");
    } else if (rec->sizeKnown) {
        stats_format_size(rec->fileSize, sizeStr, sizeof(sizeStr));
    } else {
        snprintf(sizeStr, sizeof(sizeStr), "н/д");
    }
    size_t sizePad = (12 > utf8_display_len(sizeStr)) ? (12 - utf8_display_len(sizeStr)) : 0;

    printf("%s[%02u:%02u:%02u.%03u]%s %s[%s",
           C_DIM,
           rec->timestamp.wHour,
           rec->timestamp.wMinute,
           rec->timestamp.wSecond,
           rec->timestamp.wMilliseconds,
           C_RESET,
           color,
           tag);
    print_spaces(tagPad);
    printf("]%s ", C_RESET);

    print_spaces(sizePad);
    printf("%s%s%s  ", C_DIM, sizeStr, C_RESET);

    if (rec->type == EVENT_RENAMED && rec->oldPath[0] != '\0') {
        printf("%s%s%s -> %s%s%s\n", C_DIM, rec->oldPath, C_RESET, color, rec->path, C_RESET);
    } else {
        printf("%s%s%s\n", C_WHITE, rec->path, C_RESET);
    }

    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

void ui_print_overflow_warning(void) {
    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);
    if (!g_liveOutputPaused) {
        printf("%s[ВНИМАНИЕ] Переполнение буфера ReadDirectoryChangesW: часть событий могла быть пропущена.%s\n",
               C_RED, C_RESET);
    }
    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

static uint64_t systemtime_diff_ms(const SYSTEMTIME *start, const SYSTEMTIME *end) {
    FILETIME ftStart, ftEnd;
    if (!SystemTimeToFileTime(start, &ftStart) || !SystemTimeToFileTime(end, &ftEnd)) {
        return 0;
    }
    ULARGE_INTEGER uStart, uEnd;
    uStart.LowPart = ftStart.dwLowDateTime;
    uStart.HighPart = ftStart.dwHighDateTime;
    uEnd.LowPart = ftEnd.dwLowDateTime;
    uEnd.HighPart = ftEnd.dwHighDateTime;

    if (uEnd.QuadPart <= uStart.QuadPart) {
        return 0;
    }
    /* FILETIME хранит интервалы по 100 наносекунд */
    return (uEnd.QuadPart - uStart.QuadPart) / 10000ULL;
}

void ui_print_stats_table(const StatsSummary *summary) {
    if (!summary) {
        return;
    }

    if (g_consoleLockInit) EnterCriticalSection(&g_consoleLock);

    putchar('\n');
    if (!summary->hasSession) {
        printf("%s[ИНФО]%s Данных пока нет: запустите мониторинг хотя бы один раз.\n", C_YELLOW, C_RESET);
        if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
        return;
    }

    char buf[256];
    char sizeFmt[64];

    print_table_border("┌", "┬", "┐");
    print_table_row("Параметр", "Значение", C_BOLD);
    print_table_border("├", "┼", "┤");

    print_table_row("Отслеживаемый каталог", summary->monitoredPath, C_WHITE);
    print_table_row("Режим наблюдения",
                    summary->recursive ? "Рекурсивный (с подпапками)" : "Только корневой каталог",
                    C_WHITE);
    print_table_row("Статус сеанса",
                    summary->sessionActive ? "Активен" : "Завершён",
                    summary->sessionActive ? C_GREEN : C_DIM);

    snprintf(buf, sizeof(buf), "%02u.%02u.%04u %02u:%02u:%02u",
             summary->sessionStart.wDay, summary->sessionStart.wMonth, summary->sessionStart.wYear,
             summary->sessionStart.wHour, summary->sessionStart.wMinute, summary->sessionStart.wSecond);
    print_table_row("Начало сеанса", buf, C_WHITE);

    uint64_t durMs = systemtime_diff_ms(&summary->sessionStart, &summary->sessionEnd);
    uint64_t totalSec = durMs / 1000ULL;
    snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu.%03llu",
             (unsigned long long)(totalSec / 3600ULL),
             (unsigned long long)((totalSec % 3600ULL) / 60ULL),
             (unsigned long long)(totalSec % 60ULL),
             (unsigned long long)(durMs % 1000ULL));
    print_table_row("Длительность", buf, C_WHITE);

    print_table_border("├", "┼", "┤");

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)summary->totalEvents);
    print_table_row("Всего операций", buf, C_BOLD);

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)summary->createdCount);
    print_table_row("  Создано", buf, C_GREEN);

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)summary->modifiedCount);
    print_table_row("  Изменено", buf, C_YELLOW);

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)summary->deletedCount);
    print_table_row("  Удалено", buf, C_RED);

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)summary->renamedCount);
    print_table_row("  Переименовано", buf, C_CYAN);

    print_table_border("├", "┼", "┤");

    stats_format_size(summary->totalBytesProcessed, sizeFmt, sizeof(sizeFmt));
    if (summary->totalBytesProcessed >= 1024ULL) {
        snprintf(buf, sizeof(buf), "%s (%llu Б)", sizeFmt, (unsigned long long)summary->totalBytesProcessed);
    } else {
        snprintf(buf, sizeof(buf), "%s", sizeFmt);
    }
    print_table_row("Объём обработанных данных", buf, C_WHITE);

    if (summary->logTruncated) {
        snprintf(buf, sizeof(buf), "%zu (достигнут лимит буфера)", summary->storedEventsCount);
        print_table_row("Записей в журнале", buf, C_YELLOW);
    } else {
        snprintf(buf, sizeof(buf), "%zu", summary->storedEventsCount);
        print_table_row("Записей в журнале", buf, C_WHITE);
    }

    snprintf(buf, sizeof(buf), "%llu", (unsigned long long)summary->overflowCount);
    print_table_row("Переполнений буфера", buf, summary->overflowCount > 0 ? C_RED : C_GREEN);

    print_table_border("└", "┴", "┘");
    putchar('\n');

    if (g_consoleLockInit) LeaveCriticalSection(&g_consoleLock);
}

bool ui_read_line_w(wchar_t *buf, size_t maxChars) {
    if (!buf || maxChars < 2) {
        return false;
    }

    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    DWORD consoleMode = 0;

    /* ReadConsoleW напрямую читает UTF-16 из консоли Windows — это надежнее fgets(),
       который при SetConsoleCP(CP_UTF8) может искажать кириллицу в части сборок conhost */
    if (hIn != INVALID_HANDLE_VALUE && hIn != NULL && GetConsoleMode(hIn, &consoleMode)) {
        DWORD readCount = 0;
        SetLastError(ERROR_SUCCESS);
        if (!ReadConsoleW(hIn, buf, (DWORD)(maxChars - 1), &readCount, NULL)) {
            buf[0] = L'\0';
            return false;
        }
        DWORD origReadCount = readCount;
        if (origReadCount == 0 && GetLastError() == ERROR_OPERATION_ABORTED) {
            buf[0] = L'\0';
            return false;
        }
        bool sawNewline = (readCount > 0 && buf[readCount - 1] == L'\n');
        buf[readCount] = L'\0';
        while (readCount > 0 && (buf[readCount - 1] == L'\r' || buf[readCount - 1] == L'\n')) {
            buf[--readCount] = L'\0';
        }
        /* Если строка была длиннее буфера, считываем остаток до перевода строки,
           чтобы лишние символы (включая хвостовой '\n') не попали в следующий запрос меню */
        if (!sawNewline && origReadCount == (DWORD)(maxChars - 1)) {
            wchar_t drain[128];
            DWORD drainRead = 0;
            while (ReadConsoleW(hIn, drain, (DWORD)(sizeof(drain) / sizeof(drain[0])), &drainRead, NULL) && drainRead > 0) {
                if (drain[drainRead - 1] == L'\n') {
                    break;
                }
            }
        }
        return true;
    }

    /* Запасной путь, если стандартный ввод перенаправлен из файла или конвейера */
    char raw[4096];
    if (!fgets(raw, sizeof(raw), stdin)) {
        buf[0] = L'\0';
        return false;
    }
    size_t len = strlen(raw);
    bool sawNewline = (len > 0 && raw[len - 1] == '\n');
    while (len > 0 && (raw[len - 1] == '\r' || raw[len - 1] == '\n')) {
        raw[--len] = '\0';
    }
    if (!sawNewline) {
        int ch = 0;
        while ((ch = fgetc(stdin)) != EOF && ch != '\n') {
            /* Пропускаем хвост слишком длинной строки */
        }
    }
    return ui_utf8_to_wide(raw, buf, maxChars);
}

bool ui_read_line_utf8(char *buf, size_t bufSize) {
    if (!buf || bufSize == 0) {
        return false;
    }
    wchar_t wbuf[1024];
    if (!ui_read_line_w(wbuf, sizeof(wbuf) / sizeof(wbuf[0]))) {
        buf[0] = '\0';
        return false;
    }
    if (ui_wide_to_utf8(wbuf, buf, bufSize)) {
        return true;
    }
    /* Если введённая строка длиннее bufSize, безопасно усекаем её без разрыва UTF-8,
       чтобы слишком длинный ввод не воспринимался вызывающим кодом как EOF */
    if (bufSize == 1) {
        buf[0] = '\0';
        return true;
    }
    size_t srcLen = wcslen(wbuf);
    size_t lo = 0;
    size_t hi = srcLen;
    while (lo < hi) {
        size_t mid = lo + (hi - lo + 1) / 2;
        int need = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)mid, NULL, 0, NULL, NULL);
        if (need > 0 && (size_t)need < bufSize) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    if (lo > 0) {
        int written = WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)lo, buf, (int)(bufSize - 1), NULL, NULL);
        if (written > 0) {
            buf[written] = '\0';
            return true;
        }
    }
    buf[0] = '\0';
    return true;
}

void ui_wait_for_enter(void) {
    printf("%sНажмите Enter для продолжения...%s", C_DIM, C_RESET);
    wchar_t dummy[16];
    ui_read_line_w(dummy, sizeof(dummy) / sizeof(dummy[0]));
}

void ui_flush_input(void) {
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn != INVALID_HANDLE_VALUE && hIn != NULL) {
        FlushConsoleInputBuffer(hIn);
    }
}

WORD ui_poll_hotkey(DWORD timeoutMs) {
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn == INVALID_HANDLE_VALUE || hIn == NULL) {
        Sleep(timeoutMs);
        return 0;
    }

    DWORD mode = 0;
    if (!GetConsoleMode(hIn, &mode)) {
        Sleep(timeoutMs);
        return 0;
    }

    DWORD waitRes = WaitForSingleObject(hIn, timeoutMs);
    if (waitRes != WAIT_OBJECT_0) {
        return 0;
    }

    /* Читаем виртуальный код клавиши (wVirtualKeyCode), чтобы горячие клавиши
       [S], [R], [Q] срабатывали одинаково при английской и русской раскладках */
    INPUT_RECORD rec;
    DWORD read = 0;
    while (PeekConsoleInputW(hIn, &rec, 1, &read) && read > 0) {
        if (!ReadConsoleInputW(hIn, &rec, 1, &read) || read == 0) {
            break;
        }
        if (rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown) {
            WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
            if (vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU) {
                return vk;
            }
        }
    }

    return 0;
}
