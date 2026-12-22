#include "monitor.h"

#include <malloc.h>
#include <process.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static bool wide_to_utf8_local(const wchar_t *src, char *dst, size_t dstSize) {
    if (!dst || dstSize == 0) {
        return false;
    }
    if (!src || src[0] == L'\0') {
        dst[0] = '\0';
        return true;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)dstSize, NULL, NULL);
    if (n > 0) {
        return true;
    }
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && dstSize > 1) {
        /* Безопасное усечение слишком длинного пути без разрыва символов UTF-8 */
        size_t srcLen = wcslen(src);
        size_t lo = 0;
        size_t hi = srcLen;
        while (lo < hi) {
            size_t mid = lo + (hi - lo + 1) / 2;
            int need = WideCharToMultiByte(CP_UTF8, 0, src, (int)mid, NULL, 0, NULL, NULL);
            if (need > 0 && (size_t)need < dstSize) {
                lo = mid;
            } else {
                hi = mid - 1;
            }
        }
        if (lo > 0) {
            int written = WideCharToMultiByte(CP_UTF8, 0, src, (int)lo, dst, (int)(dstSize - 1), NULL, NULL);
            if (written > 0) {
                dst[written] = '\0';
                return true;
            }
        }
    }
    dst[0] = '\0';
    return false;
}

static void build_full_path(
    const wchar_t *rootDirW,
    const wchar_t *relPathW,
    wchar_t *outPathW,
    size_t outChars
) {
    if (!outPathW || outChars == 0) {
        return;
    }
    size_t rootLen = wcslen(rootDirW);
    bool hasSlash = (rootLen > 0 && (rootDirW[rootLen - 1] == L'\\' || rootDirW[rootLen - 1] == L'/'));

    if (hasSlash) {
        _snwprintf(outPathW, outChars, L"%ls%ls", rootDirW, relPathW);
    } else {
        _snwprintf(outPathW, outChars, L"%ls\\%ls", rootDirW, relPathW);
    }
    outPathW[outChars - 1] = L'\0';
}

/* Получаем размер и признак каталога без открытия самого файла: GetFileAttributesExW
   работает быстрее и реже конфликтует с процессами, удерживающими эксклюзивную блокировку */
static void query_object_metadata(
    const wchar_t *rootDirW,
    const wchar_t *relPathW,
    uint64_t *outSize,
    bool *outSizeKnown,
    bool *outIsDir
) {
    *outSize = 0;
    *outSizeKnown = false;
    *outIsDir = false;

    wchar_t fullPathW[MONITOR_MAX_PATH_W * 2];
    build_full_path(rootDirW, relPathW, fullPathW, sizeof(fullPathW) / sizeof(fullPathW[0]));

    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(fullPathW, GetFileExInfoStandard, &fad)) {
        /* Файл мог быть мгновенно удален или временно заблокирован другой программой —
           это нормальная ситуация для асинхронного мониторинга, фиксируем размер как н/д */
        return;
    }

    if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        *outIsDir = true;
        *outSize = 0;
        *outSizeKnown = false;
        return;
    }

    *outIsDir = false;
    *outSize = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    *outSizeKnown = true;
}

static void emit_event(
    MonitorContext *ctx,
    EventType type,
    const wchar_t *relPathW,
    const wchar_t *oldRelPathW,
    bool querySize
) {
    char pathUtf8[STATS_MAX_PATH_UTF8];
    char oldPathUtf8[STATS_MAX_PATH_UTF8];

    wide_to_utf8_local(relPathW, pathUtf8, sizeof(pathUtf8));
    if (oldRelPathW && oldRelPathW[0] != L'\0') {
        wide_to_utf8_local(oldRelPathW, oldPathUtf8, sizeof(oldPathUtf8));
    } else {
        oldPathUtf8[0] = '\0';
    }

    uint64_t fileSize = 0;
    bool sizeKnown = false;
    bool isDir = false;

    if (querySize) {
        query_object_metadata(ctx->rootDirW, relPathW, &fileSize, &sizeKnown, &isDir);
    }

    EventRecord rec;
    stats_record_event(
        ctx->stats,
        type,
        pathUtf8,
        oldPathUtf8,
        fileSize,
        sizeKnown,
        isDir,
        &rec
    );

    if (ctx->callbacks.onEvent) {
        ctx->callbacks.onEvent(&rec, ctx->callbacks.userData);
    }
}

static void process_notify_buffer(
    MonitorContext *ctx,
    const BYTE *buffer,
    DWORD bytesTransferred,
    wchar_t *pendingRenameOldW,
    size_t pendingOldChars
) {
    DWORD offset = 0;
    const size_t headerSize = offsetof(FILE_NOTIFY_INFORMATION, FileName);

    while (offset + headerSize <= bytesTransferred) {
        const FILE_NOTIFY_INFORMATION *info = (const FILE_NOTIFY_INFORMATION *)(buffer + offset);

        if (info->FileNameLength > bytesTransferred - offset - headerSize) {
            break;
        }

        /* Поле FileName в FILE_NOTIFY_INFORMATION не оканчивается нулевым символом,
           поэтому копируем строго FileNameLength / sizeof(WCHAR) символов и ставим L'\0' вручную */
        size_t nameChars = info->FileNameLength / sizeof(WCHAR);
        wchar_t relNameW[MONITOR_MAX_PATH_W];
        if (nameChars >= MONITOR_MAX_PATH_W) {
            nameChars = MONITOR_MAX_PATH_W - 1;
        }
        wmemcpy(relNameW, info->FileName, nameChars);
        relNameW[nameChars] = L'\0';

        /* Если от прошлого шага осталось старое имя переименования, а пришло другое событие,
           сбрасываем его отдельно, чтобы запись не потерялась */
        if (pendingRenameOldW[0] != L'\0' && info->Action != FILE_ACTION_RENAMED_NEW_NAME) {
            emit_event(ctx, EVENT_RENAMED, pendingRenameOldW, NULL, false);
            pendingRenameOldW[0] = L'\0';
        }

        switch (info->Action) {
        case FILE_ACTION_ADDED:
            emit_event(ctx, EVENT_CREATED, relNameW, NULL, true);
            break;

        case FILE_ACTION_MODIFIED:
            emit_event(ctx, EVENT_MODIFIED, relNameW, NULL, true);
            break;

        case FILE_ACTION_REMOVED:
            /* При удалении объекта на диске уже нет — запрос атрибутов бессмыслен */
            emit_event(ctx, EVENT_DELETED, relNameW, NULL, false);
            break;

        case FILE_ACTION_RENAMED_OLD_NAME:
            /* Windows присылает переименование парой: сначала OLD_NAME, затем NEW_NAME.
               Запоминаем старое имя, чтобы объединить их в одну понятную запись "старое -> новое" */
            wcsncpy(pendingRenameOldW, relNameW, pendingOldChars - 1);
            pendingRenameOldW[pendingOldChars - 1] = L'\0';
            break;

        case FILE_ACTION_RENAMED_NEW_NAME:
            emit_event(ctx, EVENT_RENAMED, relNameW, pendingRenameOldW, true);
            pendingRenameOldW[0] = L'\0';
            break;

        default:
            break;
        }

        if (info->NextEntryOffset == 0) {
            break;
        }
        if (info->NextEntryOffset > bytesTransferred - offset) {
            break;
        }
        offset += info->NextEntryOffset;
    }
}

static unsigned __stdcall monitor_worker_thread(void *param) {
    MonitorContext *ctx = (MonitorContext *)param;

    /* Документация WinAPI требует, чтобы буфер для FILE_NOTIFY_INFORMATION был выровнен по DWORD */
    BYTE *buffer = (BYTE *)_aligned_malloc(MONITOR_BUFFER_SIZE, sizeof(DWORD));
    if (!buffer) {
        InterlockedExchange(&ctx->fatalError, (LONG)ERROR_OUTOFMEMORY);
        InterlockedExchange(&ctx->running, 0);
        if (ctx->callbacks.onError) {
            ctx->callbacks.onError(ERROR_OUTOFMEMORY, ctx->callbacks.userData);
        }
        return 1;
    }

    const DWORD notifyFilter =
        FILE_NOTIFY_CHANGE_FILE_NAME  |
        FILE_NOTIFY_CHANGE_DIR_NAME   |
        FILE_NOTIFY_CHANGE_SIZE       |
        FILE_NOTIFY_CHANGE_LAST_WRITE |
        FILE_NOTIFY_CHANGE_ATTRIBUTES;

    wchar_t pendingRenameOldW[MONITOR_MAX_PATH_W];
    pendingRenameOldW[0] = L'\0';

    HANDLE waitHandles[2] = { ctx->hStopEvent, ctx->hIoEvent };

    while (WaitForSingleObject(ctx->hStopEvent, 0) == WAIT_TIMEOUT) {
        ResetEvent(ctx->hIoEvent);

        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = ctx->hIoEvent;

        BOOL started = ReadDirectoryChangesW(
            ctx->hDir,
            buffer,
            MONITOR_BUFFER_SIZE,
            ctx->recursive ? TRUE : FALSE,
            notifyFilter,
            NULL,
            &ov,
            NULL
        );

        if (!started) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                if (err != ERROR_OPERATION_ABORTED) {
                    InterlockedExchange(&ctx->fatalError, (LONG)err);
                    if (ctx->callbacks.onError) {
                        ctx->callbacks.onError(err, ctx->callbacks.userData);
                    }
                }
                break;
            }
        }

        /* Ждем либо сигнала остановки от UI, либо завершения асинхронного чтения изменений */
        DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);

        if (waitRes == WAIT_OBJECT_0) {
            /* Отменяем активный асинхронный запрос через CancelIoEx и обязательно дожидаемся
               его завершения, чтобы ядро ОС перестало обращаться к буферу и OVERLAPPED до освобождения памяти */
            CancelIoEx(ctx->hDir, &ov);
            DWORD dummyBytes = 0;
            GetOverlappedResult(ctx->hDir, &ov, &dummyBytes, TRUE);
            break;
        }

        if (waitRes == WAIT_OBJECT_0 + 1) {
            DWORD bytesTransferred = 0;
            BOOL ioOk = GetOverlappedResult(ctx->hDir, &ov, &bytesTransferred, FALSE);

            if (!ioOk) {
                DWORD err = GetLastError();
                if (err == ERROR_OPERATION_ABORTED) {
                    break;
                }
                if (err == ERROR_NOTIFY_ENUM_DIR) {
                    stats_record_overflow(ctx->stats);
                    if (ctx->callbacks.onOverflow) {
                        ctx->callbacks.onOverflow(ctx->callbacks.userData);
                    }
                    continue;
                }

                InterlockedExchange(&ctx->fatalError, (LONG)err);
                if (ctx->callbacks.onError) {
                    ctx->callbacks.onError(err, ctx->callbacks.userData);
                }
                break;
            }

            /* При переполнении внутреннего буфера драйвера Windows завершает запрос успешно,
               но возвращает bytesTransferred == 0; однако то же происходит при удалении самой
               отслеживаемой папки — различаем эти случаи проверкой её существования */
            if (bytesTransferred == 0) {
                if (GetFileAttributesW(ctx->rootDirW) == INVALID_FILE_ATTRIBUTES) {
                    InterlockedExchange(&ctx->fatalError, (LONG)ERROR_PATH_NOT_FOUND);
                    if (ctx->callbacks.onError) {
                        ctx->callbacks.onError(ERROR_PATH_NOT_FOUND, ctx->callbacks.userData);
                    }
                    break;
                }
                stats_record_overflow(ctx->stats);
                if (ctx->callbacks.onOverflow) {
                    ctx->callbacks.onOverflow(ctx->callbacks.userData);
                }
                continue;
            }

            process_notify_buffer(
                ctx,
                buffer,
                bytesTransferred,
                pendingRenameOldW,
                sizeof(pendingRenameOldW) / sizeof(pendingRenameOldW[0])
            );
            continue;
        }

        DWORD err = GetLastError();
        InterlockedExchange(&ctx->fatalError, (LONG)err);
        if (ctx->callbacks.onError) {
            ctx->callbacks.onError(err, ctx->callbacks.userData);
        }
        break;
    }

    if (pendingRenameOldW[0] != L'\0') {
        emit_event(ctx, EVENT_RENAMED, pendingRenameOldW, NULL, false);
    }

    _aligned_free(buffer);
    stats_mark_session_end(ctx->stats);
    InterlockedExchange(&ctx->running, 0);
    return 0;
}

bool monitor_validate_directory(
    const wchar_t *inputPathW,
    wchar_t *outFullPathW,
    size_t outFullPathChars,
    DWORD *outErrorCode
) {
    if (outErrorCode) {
        *outErrorCode = ERROR_SUCCESS;
    }
    if (!inputPathW || inputPathW[0] == L'\0' || !outFullPathW || outFullPathChars == 0) {
        if (outErrorCode) {
            *outErrorCode = ERROR_INVALID_PARAMETER;
        }
        return false;
    }

    DWORD fullLen = GetFullPathNameW(inputPathW, (DWORD)outFullPathChars, outFullPathW, NULL);
    if (fullLen == 0 || fullLen >= outFullPathChars) {
        if (outErrorCode) {
            *outErrorCode = (fullLen == 0) ? GetLastError() : ERROR_FILENAME_EXCED_RANGE;
        }
        return false;
    }

    /* Убираем лишние завершающие слеши, оставляя их только для корня диска вроде "C:\" */
    while (fullLen > 3 && (outFullPathW[fullLen - 1] == L'\\' || outFullPathW[fullLen - 1] == L'/')) {
        outFullPathW[--fullLen] = L'\0';
    }

    DWORD attrs = GetFileAttributesW(outFullPathW);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (outErrorCode) {
            *outErrorCode = GetLastError();
        }
        return false;
    }

    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        if (outErrorCode) {
            *outErrorCode = ERROR_DIRECTORY;
        }
        return false;
    }

    /* Пробно открываем каталог с нужным правом FILE_LIST_DIRECTORY: одного GetFileAttributesW
       недостаточно, чтобы заранее выявить отказ в доступе (ERROR_ACCESS_DENIED) */
    HANDLE hTest = CreateFileW(
        outFullPathW,
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        NULL
    );

    if (hTest == INVALID_HANDLE_VALUE) {
        if (outErrorCode) {
            *outErrorCode = GetLastError();
        }
        return false;
    }

    CloseHandle(hTest);
    return true;
}

bool monitor_start(
    MonitorContext *ctx,
    const wchar_t *dirPathW,
    bool recursive,
    StatsManager *stats,
    const MonitorCallbacks *callbacks,
    DWORD *outErrorCode
) {
    if (outErrorCode) {
        *outErrorCode = ERROR_SUCCESS;
    }
    if (!ctx || !dirPathW || !stats) {
        if (outErrorCode) {
            *outErrorCode = ERROR_INVALID_PARAMETER;
        }
        return false;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->hDir = INVALID_HANDLE_VALUE;
    ctx->recursive = recursive;
    ctx->stats = stats;
    if (callbacks) {
        ctx->callbacks = *callbacks;
    }

    wcsncpy(ctx->rootDirW, dirPathW, MONITOR_MAX_PATH_W - 1);
    ctx->rootDirW[MONITOR_MAX_PATH_W - 1] = L'\0';

    /* Флаг FILE_FLAG_BACKUP_SEMANTICS обязателен для получения хэндла каталога в WinAPI,
       а полный набор FILE_SHARE_* не мешает другим программам изменять и удалять файлы */
    ctx->hDir = CreateFileW(
        ctx->rootDirW,
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        NULL
    );
    if (ctx->hDir == INVALID_HANDLE_VALUE) {
        if (outErrorCode) {
            *outErrorCode = GetLastError();
        }
        return false;
    }

    ctx->hStopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ctx->hStopEvent) {
        if (outErrorCode) {
            *outErrorCode = GetLastError();
        }
        CloseHandle(ctx->hDir);
        ctx->hDir = INVALID_HANDLE_VALUE;
        return false;
    }

    ctx->hIoEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ctx->hIoEvent) {
        if (outErrorCode) {
            *outErrorCode = GetLastError();
        }
        CloseHandle(ctx->hStopEvent);
        CloseHandle(ctx->hDir);
        ctx->hStopEvent = NULL;
        ctx->hDir = INVALID_HANDLE_VALUE;
        return false;
    }

    char dirUtf8[STATS_MAX_PATH_UTF8];
    wide_to_utf8_local(ctx->rootDirW, dirUtf8, sizeof(dirUtf8));
    stats_reset(ctx->stats, dirUtf8, ctx->recursive);

    InterlockedExchange(&ctx->fatalError, (LONG)ERROR_SUCCESS);
    InterlockedExchange(&ctx->running, 1);

    /* Используем _beginthreadex вместо CreateThread, так как поток вызывает функции CRT */
    uintptr_t threadHandle = _beginthreadex(NULL, 0, monitor_worker_thread, ctx, 0, NULL);
    if (threadHandle == 0) {
        DWORD err = GetLastError();
        if (err == ERROR_SUCCESS) {
            err = ERROR_NOT_ENOUGH_MEMORY;
        }
        if (outErrorCode) {
            *outErrorCode = err;
        }
        InterlockedExchange(&ctx->running, 0);
        stats_mark_session_end(ctx->stats);
        CloseHandle(ctx->hIoEvent);
        CloseHandle(ctx->hStopEvent);
        CloseHandle(ctx->hDir);
        ctx->hIoEvent = NULL;
        ctx->hStopEvent = NULL;
        ctx->hDir = INVALID_HANDLE_VALUE;
        return false;
    }

    ctx->hThread = (HANDLE)threadHandle;
    return true;
}

void monitor_stop(MonitorContext *ctx) {
    if (!ctx) {
        return;
    }

    if (ctx->hStopEvent) {
        SetEvent(ctx->hStopEvent);
    }

    /* Прерываем ожидающую операцию ReadDirectoryChangesW немедленно, не дожидаясь нового события ФС */
    if (ctx->hDir != INVALID_HANDLE_VALUE && ctx->hDir != NULL) {
        CancelIoEx(ctx->hDir, NULL);
    }

    if (ctx->hThread) {
        WaitForSingleObject(ctx->hThread, INFINITE);
        CloseHandle(ctx->hThread);
        ctx->hThread = NULL;
    }

    if (ctx->hIoEvent) {
        CloseHandle(ctx->hIoEvent);
        ctx->hIoEvent = NULL;
    }
    if (ctx->hStopEvent) {
        CloseHandle(ctx->hStopEvent);
        ctx->hStopEvent = NULL;
    }
    if (ctx->hDir != INVALID_HANDLE_VALUE && ctx->hDir != NULL) {
        CloseHandle(ctx->hDir);
        ctx->hDir = INVALID_HANDLE_VALUE;
    }

    InterlockedExchange(&ctx->running, 0);
}

bool monitor_is_running(const MonitorContext *ctx) {
    if (!ctx) {
        return false;
    }
    return InterlockedCompareExchange((volatile LONG *)&ctx->running, 0, 0) != 0;
}

DWORD monitor_get_fatal_error(const MonitorContext *ctx) {
    if (!ctx) {
        return ERROR_SUCCESS;
    }
    return (DWORD)InterlockedCompareExchange((volatile LONG *)&ctx->fatalError, 0, 0);
}
