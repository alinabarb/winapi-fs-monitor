#ifndef MONITOR_H
#define MONITOR_H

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

/* Размер буфера 64 КБ — оптимальный предел для ReadDirectoryChangesW
   (включая сетевые и виртуальные диски, где Windows ограничивает буфер 64 КБ) */
#define MONITOR_BUFFER_SIZE 65536
#define MONITOR_MAX_PATH_W  1024

typedef void (*MonitorEventCallback)(const EventRecord *record, void *userData);
typedef void (*MonitorOverflowCallback)(void *userData);
typedef void (*MonitorErrorCallback)(DWORD errorCode, void *userData);

typedef struct MonitorCallbacks {
    MonitorEventCallback    onEvent;
    MonitorOverflowCallback onOverflow;
    MonitorErrorCallback    onError;
    void                   *userData;
} MonitorCallbacks;

typedef struct MonitorContext {
    wchar_t          rootDirW[MONITOR_MAX_PATH_W];
    bool             recursive;

    HANDLE           hDir;
    HANDLE           hStopEvent;
    HANDLE           hIoEvent;
    HANDLE           hThread;

    StatsManager    *stats;
    MonitorCallbacks callbacks;

    volatile LONG    running;
    volatile LONG    fatalError;
} MonitorContext;

/* Проверяет существование каталога, тип объекта и наличие прав на чтение изменений.
   Нормализованный абсолютный путь записывается в outFullPathW. */
bool monitor_validate_directory(
    const wchar_t *inputPathW,
    wchar_t *outFullPathW,
    size_t outFullPathChars,
    DWORD *outErrorCode
);

/* Запускает асинхронный мониторинг в отдельном рабочем потоке */
bool monitor_start(
    MonitorContext *ctx,
    const wchar_t *dirPathW,
    bool recursive,
    StatsManager *stats,
    const MonitorCallbacks *callbacks,
    DWORD *outErrorCode
);

/* Мгновенно останавливает мониторинг через событие остановки + CancelIoEx и освобождает хэндлы */
void monitor_stop(MonitorContext *ctx);

bool  monitor_is_running(const MonitorContext *ctx);
DWORD monitor_get_fatal_error(const MonitorContext *ctx);

#endif /* MONITOR_H */
