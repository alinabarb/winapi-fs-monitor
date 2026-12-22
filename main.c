#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "monitor.h"
#include "report.h"
#include "stats.h"
#include "ui.h"

typedef struct AppState {
    wchar_t      dirPathW[MONITOR_MAX_PATH_W];
    char         dirPathUtf8[STATS_MAX_PATH_UTF8];
    bool         dirConfigured;
    bool         recursive;
    StatsManager stats;
} AppState;

static volatile LONG g_ctrlStopRequested = 0;

static BOOL WINAPI console_ctrl_handler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT) {
        /* Перехватываем Ctrl+C, чтобы корректно завершить поток мониторинга и закрыть хэндлы */
        InterlockedExchange(&g_ctrlStopRequested, 1);
        return TRUE;
    }
    return FALSE;
}

/* Убирает пробелы по краям и внешние кавычки (удобно при использовании «Копировать как путь» в Windows 11) */
static void trim_and_unquote_w(wchar_t *s) {
    if (!s) {
        return;
    }

    size_t len = wcslen(s);
    size_t start = 0;
    while (start < len && iswspace(s[start])) {
        start++;
    }
    while (len > start && iswspace(s[len - 1])) {
        len--;
    }

    if (len - start >= 2 && s[start] == L'"' && s[len - 1] == L'"') {
        start++;
        len--;
        while (start < len && iswspace(s[start])) {
            start++;
        }
        while (len > start && iswspace(s[len - 1])) {
            len--;
        }
    }

    size_t newLen = len - start;
    if (start > 0 && newLen > 0) {
        wmemmove(s, s + start, newLen);
    }
    s[newLen] = L'\0';
}

/* Строго разбирает целое число в диапазоне [minVal, maxVal]:
   в отличие от atoi(), отвергает строки с мусором в хвосте вроде "5оо" или "1abc" */
static bool parse_strict_int(const char *s, int minVal, int maxVal, int *outVal) {
    if (!s || !outVal) {
        return false;
    }

    const char *p = s;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p < '0' || *p > '9') {
        return false;
    }

    errno = 0;
    char *end = NULL;
    long val = strtol(p, &end, 10);
    if (errno != 0 || end == p) {
        return false;
    }

    while (*end == ' ' || *end == '\t') {
        end++;
    }
    if (*end != '\0') {
        return false;
    }
    if (val < minVal || val > maxVal) {
        return false;
    }

    *outVal = (int)val;
    return true;
}

static bool ask_yes_no(const char *prompt, bool defaultYes) {
    for (;;) {
        char input[64];
        printf("%s %s: ", prompt, defaultYes ? "[Д/н]" : "[д/Н]");
        if (!ui_read_line_utf8(input, sizeof(input))) {
            return defaultYes;
        }

        char *start = input;
        while (*start == ' ' || *start == '\t') {
            start++;
        }
        size_t len = strlen(start);
        while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t')) {
            start[--len] = '\0';
        }

        if (len == 0) {
            return defaultYes;
        }

        if (strcmp(start, "y") == 0 || strcmp(start, "Y") == 0 ||
            strcmp(start, "yes") == 0 || strcmp(start, "Yes") == 0 || strcmp(start, "YES") == 0 ||
            strcmp(start, "1") == 0 ||
            strcmp(start, "д") == 0 || strcmp(start, "Д") == 0 ||
            strcmp(start, "да") == 0 || strcmp(start, "Да") == 0 || strcmp(start, "ДА") == 0) {
            return true;
        }

        if (strcmp(start, "n") == 0 || strcmp(start, "N") == 0 ||
            strcmp(start, "no") == 0 || strcmp(start, "No") == 0 || strcmp(start, "NO") == 0 ||
            strcmp(start, "0") == 0 ||
            strcmp(start, "н") == 0 || strcmp(start, "Н") == 0 ||
            strcmp(start, "нет") == 0 || strcmp(start, "Нет") == 0 || strcmp(start, "НЕТ") == 0) {
            return false;
        }

        ui_print_warning("Некорректный ввод. Введите Д/н (или нажмите Enter для значения по умолчанию).");
    }
}

static bool configure_directory(AppState *app) {
    ui_clear_screen();
    ui_print_header();
    putchar('\n');
    ui_print_info("Настройка отслеживаемого каталога");

    if (app->dirConfigured) {
        printf("Текущий каталог: %s\n", app->dirPathUtf8);
        printf("Введите новый путь (или нажмите Enter, чтобы оставить текущий):\n> ");
    } else {
        printf("Введите путь к каталогу (например, C:\\Temp или D:\\Работа\\Тест):\n> ");
    }

    wchar_t rawPathW[MONITOR_MAX_PATH_W];
    if (!ui_read_line_w(rawPathW, sizeof(rawPathW) / sizeof(rawPathW[0]))) {
        ui_print_error("Не удалось прочитать путь из консоли.");
        ui_wait_for_enter();
        return false;
    }
    trim_and_unquote_w(rawPathW);

    if (rawPathW[0] != L'\0') {
        wchar_t fullPathW[MONITOR_MAX_PATH_W];
        DWORD err = ERROR_SUCCESS;

        if (!monitor_validate_directory(
                rawPathW,
                fullPathW,
                sizeof(fullPathW) / sizeof(fullPathW[0]),
                &err)) {
            if (err == ERROR_DIRECTORY) {
                ui_print_error("Указанный путь ведёт к файлу, а не к каталогу.");
            } else {
                ui_print_win32_error("Не удалось открыть каталог для мониторинга", err);
            }
            ui_wait_for_enter();
            return false;
        }

        wcsncpy(app->dirPathW, fullPathW, MONITOR_MAX_PATH_W - 1);
        app->dirPathW[MONITOR_MAX_PATH_W - 1] = L'\0';
        ui_wide_to_utf8(app->dirPathW, app->dirPathUtf8, sizeof(app->dirPathUtf8));
        app->dirConfigured = true;
    } else if (!app->dirConfigured) {
        ui_print_warning("Путь не указан, настройка отменена.");
        ui_wait_for_enter();
        return false;
    }

    app->recursive = ask_yes_no("Отслеживать вложенные подкаталоги рекурсивно?", app->recursive);

    char msg[STATS_MAX_PATH_UTF8 + 128];
    snprintf(msg, sizeof(msg), "Каталог установлен: %s (рекурсия: %s)",
             app->dirPathUtf8, app->recursive ? "вкл." : "выкл.");
    ui_print_success(msg);
    ui_wait_for_enter();
    return true;
}

static void save_report_interactive(StatsManager *stats, bool duringMonitoring) {
    StatsSummary summary = stats_get_summary(stats);
    if (!summary.hasSession) {
        ui_print_warning("Нет данных для отчёта: сначала выполните мониторинг.");
        if (!duringMonitoring) {
            ui_wait_for_enter();
        }
        return;
    }

    if (duringMonitoring) {
        /* Приостанавливаем вывод новых событий на экран, чтобы они не мешали вводу имени файла;
           в фоне рабочий поток продолжает записывать события в журнал без потерь */
        ui_set_live_output_paused(true);
        ui_flush_input();
        putchar('\n');
        ui_print_info("Сохранение отчёта (сбор событий продолжается в фоне)");
    } else {
        ui_clear_screen();
        ui_print_header();
        putchar('\n');
        ui_print_info("Сохранение отчёта на диск");
    }

    printf("Выберите формат отчёта:\n");
    printf("  [1] Текстовый файл (.txt) — статистика и читаемый журнал\n");
    printf("  [2] Таблица CSV (.csv)    — для открытия в Excel\n");

    ReportFormat format = REPORT_FORMAT_TXT;
    bool canceled = false;
    for (;;) {
        printf("Формат [1]: ");
        char fmtInput[32];
        if (!ui_read_line_utf8(fmtInput, sizeof(fmtInput))) {
            canceled = true;
            break;
        }

        const char *p = fmtInput;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            format = REPORT_FORMAT_TXT;
            break;
        }

        int fmtChoice = 0;
        if (parse_strict_int(fmtInput, 1, 2, &fmtChoice)) {
            format = (fmtChoice == 2) ? REPORT_FORMAT_CSV : REPORT_FORMAT_TXT;
            break;
        }

        ui_print_warning("Некорректный формат. Введите 1 или 2 (или нажмите Enter для .txt).");
    }

    if (canceled) {
        ui_print_warning("Сохранение отчёта отменено.");
        if (duringMonitoring) {
            ui_set_live_output_paused(false);
            ui_flush_input();
        }
        return;
    }

    wchar_t defaultNameW[256];
    char defaultNameUtf8[512];
    report_build_default_filename(format, defaultNameW, sizeof(defaultNameW) / sizeof(defaultNameW[0]));
    ui_wide_to_utf8(defaultNameW, defaultNameUtf8, sizeof(defaultNameUtf8));

    printf("Введите путь/имя файла (Enter — по умолчанию \"%s\"):\n> ", defaultNameUtf8);

    wchar_t userPathW[MONITOR_MAX_PATH_W];
    if (!ui_read_line_w(userPathW, sizeof(userPathW) / sizeof(userPathW[0]))) {
        ui_print_warning("Сохранение отчёта отменено.");
        if (duringMonitoring) {
            ui_set_live_output_paused(false);
            ui_flush_input();
        }
        return;
    }
    trim_and_unquote_w(userPathW);

    const wchar_t *targetPathW = (userPathW[0] != L'\0') ? userPathW : defaultNameW;

    DWORD err = ERROR_SUCCESS;
    if (report_save(stats, targetPathW, format, &err)) {
        wchar_t fullSavedW[MONITOR_MAX_PATH_W];
        char fullSavedUtf8[STATS_MAX_PATH_UTF8];
        DWORD fullLen = GetFullPathNameW(targetPathW, MONITOR_MAX_PATH_W, fullSavedW, NULL);
        if (fullLen > 0 && fullLen < MONITOR_MAX_PATH_W) {
            ui_wide_to_utf8(fullSavedW, fullSavedUtf8, sizeof(fullSavedUtf8));
        } else {
            ui_wide_to_utf8(targetPathW, fullSavedUtf8, sizeof(fullSavedUtf8));
        }

        char okMsg[STATS_MAX_PATH_UTF8 + 64];
        snprintf(okMsg, sizeof(okMsg), "Отчёт успешно сохранён: %s", fullSavedUtf8);
        ui_print_success(okMsg);
    } else {
        ui_print_win32_error("Не удалось сохранить отчёт", err);
    }

    if (duringMonitoring) {
        ui_set_live_output_paused(false);
        ui_flush_input();
        putchar('\n');
        ui_print_hotkey_bar();
    } else {
        ui_wait_for_enter();
    }
}

static void on_monitor_event(const EventRecord *record, void *userData) {
    (void)userData;
    ui_print_event(record);
}

static void on_monitor_overflow(void *userData) {
    (void)userData;
    ui_print_overflow_warning();
}

static void on_monitor_error(DWORD errorCode, void *userData) {
    (void)userData;
    ui_print_win32_error("Мониторинг прерван из-за системной ошибки", errorCode);
}

static void run_monitoring_session(AppState *app) {
    if (!app->dirConfigured) {
        ui_print_warning("Сначала укажите каталог для мониторинга.");
        ui_wait_for_enter();
        if (!configure_directory(app)) {
            return;
        }
    }

    MonitorContext monitor;
    MonitorCallbacks cbs = {
        .onEvent    = on_monitor_event,
        .onOverflow = on_monitor_overflow,
        .onError    = on_monitor_error,
        .userData   = NULL
    };

    DWORD err = ERROR_SUCCESS;
    ui_clear_screen();
    ui_print_monitoring_banner(app->dirPathUtf8, app->recursive);

    InterlockedExchange(&g_ctrlStopRequested, 0);

    if (!monitor_start(&monitor, app->dirPathW, app->recursive, &app->stats, &cbs, &err)) {
        ui_print_win32_error("Не удалось запустить мониторинг", err);
        ui_wait_for_enter();
        return;
    }

    ui_flush_input();

    while (monitor_is_running(&monitor)) {
        if (InterlockedCompareExchange(&g_ctrlStopRequested, 0, 0) != 0) {
            break;
        }

        WORD vk = ui_poll_hotkey(100);
        if (vk == 'Q' || vk == VK_ESCAPE) {
            break;
        } else if (vk == 'S') {
            StatsSummary current = stats_get_summary(&app->stats);
            ui_print_stats_table(&current);
            ui_print_hotkey_bar();
        } else if (vk == 'R') {
            save_report_interactive(&app->stats, true);
        }
    }

    monitor_stop(&monitor);
    InterlockedExchange(&g_ctrlStopRequested, 0);

    putchar('\n');
    DWORD fatalErr = monitor_get_fatal_error(&monitor);
    if (fatalErr != ERROR_SUCCESS) {
        ui_print_win32_error("Рабочий поток завершился с ошибкой", fatalErr);
    } else {
        ui_print_success("Мониторинг остановлен. Все системные ресурсы освобождены.");
    }

    ui_wait_for_enter();
}

int main(void) {
    ui_init();
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    AppState app;
    memset(&app, 0, sizeof(app));
    app.recursive = true;

    if (!stats_init(&app.stats)) {
        ui_print_error("Не удалось инициализировать модуль статистики.");
        ui_cleanup();
        return 1;
    }

    bool running = true;
    while (running) {
        StatsSummary summary = stats_get_summary(&app.stats);

        ui_clear_screen();
        ui_print_header();
        putchar('\n');
        ui_print_main_menu(app.dirPathUtf8, app.dirConfigured, app.recursive, &summary);

        char choiceBuf[64];
        if (!ui_read_line_utf8(choiceBuf, sizeof(choiceBuf))) {
            /* При завершении входного потока (EOF) или прерывании Ctrl+C выходим из цикла штатно */
            break;
        }
        if (InterlockedCompareExchange(&g_ctrlStopRequested, 0, 0) != 0) {
            break;
        }

        int choice = -1;
        if (!parse_strict_int(choiceBuf, 1, 5, &choice)) {
            choice = -1;
        }
        switch (choice) {
        case 1:
            configure_directory(&app);
            break;

        case 2:
            run_monitoring_session(&app);
            break;

        case 3:
            ui_clear_screen();
            ui_print_header();
            summary = stats_get_summary(&app.stats);
            ui_print_stats_table(&summary);
            ui_wait_for_enter();
            break;

        case 4:
            save_report_interactive(&app.stats, false);
            break;

        case 5:
            running = false;
            break;

        default:
            ui_print_warning("Некорректный выбор. Введите число от 1 до 5.");
            ui_wait_for_enter();
            break;
        }
    }

    stats_destroy(&app.stats);
    ui_print_info("Работа программы завершена.");
    ui_cleanup();
    return 0;
}
