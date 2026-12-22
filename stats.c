#include "stats.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STATS_INITIAL_CAPACITY 256

static void safe_copy_str(char *dst, size_t dstSize, const char *src) {
    if (!dst || dstSize == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= dstSize) {
        len = dstSize - 1;
        /* Не разрываем многобайтовый символ UTF-8 на границе буфера */
        while (len > 0 && (((unsigned char)src[len] & 0xC0) == 0x80)) {
            len--;
        }
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

bool stats_init(StatsManager *mgr) {
    if (!mgr) {
        return false;
    }

    memset(mgr, 0, sizeof(*mgr));

    /* Критическая секция защищает общие счетчики и динамический массив событий:
       рабочий поток мониторинга пишет в них постоянно, а поток UI читает по запросу */
    InitializeCriticalSection(&mgr->lock);
    mgr->lockInitialized = true;
    return true;
}

void stats_destroy(StatsManager *mgr) {
    if (!mgr) {
        return;
    }

    if (mgr->lockInitialized) {
        EnterCriticalSection(&mgr->lock);
        free(mgr->events);
        mgr->events = NULL;
        mgr->eventsCount = 0;
        mgr->eventsCapacity = 0;
        LeaveCriticalSection(&mgr->lock);

        DeleteCriticalSection(&mgr->lock);
        mgr->lockInitialized = false;
    }
}

void stats_reset(StatsManager *mgr, const char *monitoredPathUtf8, bool recursive) {
    if (!mgr || !mgr->lockInitialized) {
        return;
    }

    EnterCriticalSection(&mgr->lock);

    memset(&mgr->summary, 0, sizeof(mgr->summary));
    safe_copy_str(mgr->summary.monitoredPath, sizeof(mgr->summary.monitoredPath), monitoredPathUtf8);
    mgr->summary.recursive = recursive;
    mgr->summary.hasSession = true;
    mgr->summary.sessionActive = true;
    GetLocalTime(&mgr->summary.sessionStart);
    mgr->summary.sessionEnd = mgr->summary.sessionStart;

    /* Память массива не освобождаем, чтобы не делать лишних аллокаций при повторном запуске */
    mgr->eventsCount = 0;

    LeaveCriticalSection(&mgr->lock);
}

void stats_mark_session_end(StatsManager *mgr) {
    if (!mgr || !mgr->lockInitialized) {
        return;
    }

    EnterCriticalSection(&mgr->lock);
    if (mgr->summary.sessionActive) {
        GetLocalTime(&mgr->summary.sessionEnd);
        mgr->summary.sessionActive = false;
    }
    LeaveCriticalSection(&mgr->lock);
}

void stats_record_overflow(StatsManager *mgr) {
    if (!mgr || !mgr->lockInitialized) {
        return;
    }

    EnterCriticalSection(&mgr->lock);
    mgr->summary.overflowCount++;
    LeaveCriticalSection(&mgr->lock);
}

static bool ensure_event_capacity(StatsManager *mgr) {
    if (mgr->eventsCount < mgr->eventsCapacity) {
        return true;
    }
    if (mgr->eventsCapacity >= STATS_MAX_LOG_EVENTS) {
        return false;
    }

    size_t newCap = (mgr->eventsCapacity == 0) ? STATS_INITIAL_CAPACITY : (mgr->eventsCapacity * 2);
    if (newCap > STATS_MAX_LOG_EVENTS) {
        newCap = STATS_MAX_LOG_EVENTS;
    }

    EventRecord *newBuf = (EventRecord *)realloc(mgr->events, newCap * sizeof(EventRecord));
    if (!newBuf) {
        return false;
    }

    mgr->events = newBuf;
    mgr->eventsCapacity = newCap;
    return true;
}

bool stats_record_event(
    StatsManager *mgr,
    EventType type,
    const char *pathUtf8,
    const char *oldPathUtf8,
    uint64_t fileSize,
    bool sizeKnown,
    bool isDirectory,
    EventRecord *outRecord
) {
    if (!mgr || !mgr->lockInitialized) {
        return false;
    }

    EventRecord rec;
    memset(&rec, 0, sizeof(rec));
    GetLocalTime(&rec.timestamp);
    rec.type = type;
    rec.fileSize = fileSize;
    rec.sizeKnown = sizeKnown;
    rec.isDirectory = isDirectory;
    safe_copy_str(rec.path, sizeof(rec.path), pathUtf8);
    safe_copy_str(rec.oldPath, sizeof(rec.oldPath), oldPathUtf8);

    EnterCriticalSection(&mgr->lock);

    mgr->summary.totalEvents++;
    rec.id = mgr->summary.totalEvents;

    switch (type) {
    case EVENT_CREATED:
        mgr->summary.createdCount++;
        break;
    case EVENT_MODIFIED:
        mgr->summary.modifiedCount++;
        break;
    case EVENT_DELETED:
        mgr->summary.deletedCount++;
        break;
    case EVENT_RENAMED:
        mgr->summary.renamedCount++;
        break;
    }

    /* Объем данных учитываем для файлов при создании и изменении, когда размер удалось прочитать */
    if (!isDirectory && sizeKnown && (type == EVENT_CREATED || type == EVENT_MODIFIED)) {
        mgr->summary.totalBytesProcessed += fileSize;
    }

    bool stored = false;
    if (ensure_event_capacity(mgr)) {
        mgr->events[mgr->eventsCount++] = rec;
        mgr->summary.storedEventsCount = mgr->eventsCount;
        stored = true;
    } else {
        mgr->summary.logTruncated = true;
    }

    LeaveCriticalSection(&mgr->lock);

    if (outRecord) {
        *outRecord = rec;
    }
    return stored;
}

StatsSummary stats_get_summary(StatsManager *mgr) {
    StatsSummary copy;
    memset(&copy, 0, sizeof(copy));

    if (!mgr || !mgr->lockInitialized) {
        return copy;
    }

    EnterCriticalSection(&mgr->lock);
    copy = mgr->summary;
    if (copy.sessionActive) {
        GetLocalTime(&copy.sessionEnd);
    }
    LeaveCriticalSection(&mgr->lock);

    return copy;
}

bool stats_snapshot_events(StatsManager *mgr, EventRecord **outEvents, size_t *outCount) {
    if (!mgr || !mgr->lockInitialized || !outEvents || !outCount) {
        return false;
    }

    *outEvents = NULL;
    *outCount = 0;

    /* Снимаем копию массива под блокировкой и сразу отпускаем секцию,
       чтобы запись большого отчета на диск не тормозила поток мониторинга */
    EnterCriticalSection(&mgr->lock);

    size_t count = mgr->eventsCount;
    if (count == 0) {
        LeaveCriticalSection(&mgr->lock);
        return true;
    }

    EventRecord *copy = (EventRecord *)malloc(count * sizeof(EventRecord));
    if (!copy) {
        LeaveCriticalSection(&mgr->lock);
        return false;
    }

    memcpy(copy, mgr->events, count * sizeof(EventRecord));
    LeaveCriticalSection(&mgr->lock);

    *outEvents = copy;
    *outCount = count;
    return true;
}

bool stats_snapshot_all(
    StatsManager *mgr,
    StatsSummary *outSummary,
    EventRecord **outEvents,
    size_t *outCount
) {
    if (!mgr || !mgr->lockInitialized || !outSummary || !outEvents || !outCount) {
        return false;
    }

    memset(outSummary, 0, sizeof(*outSummary));
    *outEvents = NULL;
    *outCount = 0;

    /* Снимаем сводную статистику и копию журнала под одной критической секцией,
       чтобы исключить рассинхронизацию счётчиков и массива записей при активном мониторинге */
    EnterCriticalSection(&mgr->lock);

    StatsSummary summaryCopy = mgr->summary;
    if (summaryCopy.sessionActive) {
        GetLocalTime(&summaryCopy.sessionEnd);
    }

    size_t count = mgr->eventsCount;
    EventRecord *eventsCopy = NULL;
    if (count > 0) {
        eventsCopy = (EventRecord *)malloc(count * sizeof(EventRecord));
        if (!eventsCopy) {
            LeaveCriticalSection(&mgr->lock);
            return false;
        }
        memcpy(eventsCopy, mgr->events, count * sizeof(EventRecord));
    }

    LeaveCriticalSection(&mgr->lock);

    *outSummary = summaryCopy;
    *outEvents = eventsCopy;
    *outCount = count;
    return true;
}

void stats_format_size(uint64_t bytes, char *buf, size_t bufSize) {
    if (!buf || bufSize == 0) {
        return;
    }

    const double kb = 1024.0;
    const double mb = 1024.0 * 1024.0;
    const double gb = 1024.0 * 1024.0 * 1024.0;

    if (bytes < 1024ULL) {
        snprintf(buf, bufSize, "%llu Б", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        snprintf(buf, bufSize, "%.2f КБ", (double)bytes / kb);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, bufSize, "%.2f МБ", (double)bytes / mb);
    } else {
        snprintf(buf, bufSize, "%.2f ГБ", (double)bytes / gb);
    }
}

const char *stats_event_type_short(EventType type) {
    switch (type) {
    case EVENT_CREATED:  return "СОЗДАН";
    case EVENT_MODIFIED: return "ИЗМЕНЁН";
    case EVENT_DELETED:  return "УДАЛЁН";
    case EVENT_RENAMED:  return "ПЕРЕИМ.";
    default:             return "НЕИЗВ.";
    }
}

const char *stats_event_type_full(EventType type) {
    switch (type) {
    case EVENT_CREATED:  return "Создание";
    case EVENT_MODIFIED: return "Изменение";
    case EVENT_DELETED:  return "Удаление";
    case EVENT_RENAMED:  return "Переименование";
    default:             return "Неизвестно";
    }
}
