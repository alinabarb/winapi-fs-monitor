#ifndef STATS_H
#define STATS_H

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Предел пути в UTF-8 с запасом под кириллицу и вложенные каталоги */
#define STATS_MAX_PATH_UTF8 1024

/* Верхняя граница записей в оперативной памяти, чтобы при долгом
   мониторинге буфер не рос бесконечно; статистика считается всегда */
#define STATS_MAX_LOG_EVENTS 100000

typedef enum EventType {
    EVENT_CREATED = 0,
    EVENT_MODIFIED,
    EVENT_DELETED,
    EVENT_RENAMED
} EventType;

typedef struct EventRecord {
    uint64_t   id;
    SYSTEMTIME timestamp;
    EventType  type;
    char       path[STATS_MAX_PATH_UTF8];
    char       oldPath[STATS_MAX_PATH_UTF8]; /* Заполняется только для EVENT_RENAMED */
    uint64_t   fileSize;
    bool       sizeKnown;
    bool       isDirectory;
} EventRecord;

/* Снимок сводной статистики, безопасный для чтения без удержания блокировки */
typedef struct StatsSummary {
    uint64_t   totalEvents;
    uint64_t   createdCount;
    uint64_t   modifiedCount;
    uint64_t   deletedCount;
    uint64_t   renamedCount;
    uint64_t   totalBytesProcessed;
    uint64_t   overflowCount;
    size_t     storedEventsCount;
    bool       logTruncated;
    bool       hasSession;
    SYSTEMTIME sessionStart;
    SYSTEMTIME sessionEnd;
    bool       sessionActive;
    char       monitoredPath[STATS_MAX_PATH_UTF8];
    bool       recursive;
} StatsSummary;

typedef struct StatsManager {
    CRITICAL_SECTION lock;
    bool             lockInitialized;

    StatsSummary     summary;

    EventRecord     *events;
    size_t           eventsCount;
    size_t           eventsCapacity;
} StatsManager;

bool stats_init(StatsManager *mgr);
void stats_destroy(StatsManager *mgr);

/* Сбрасывает счетчики и очищает журнал перед новым сеансом */
void stats_reset(StatsManager *mgr, const char *monitoredPathUtf8, bool recursive);

void stats_mark_session_end(StatsManager *mgr);
void stats_record_overflow(StatsManager *mgr);

/* Добавляет событие в журнал и обновляет счетчики.
   Если outRecord != NULL, возвращает заполненную копию записи с присвоенным id и временем. */
bool stats_record_event(
    StatsManager *mgr,
    EventType type,
    const char *pathUtf8,
    const char *oldPathUtf8,
    uint64_t fileSize,
    bool sizeKnown,
    bool isDirectory,
    EventRecord *outRecord
);

/* Возвращает потокобезопасную копию сводной статистики */
StatsSummary stats_get_summary(StatsManager *mgr);

/* Копирует весь журнал в отдельный буфер для генерации отчета без долгой блокировки */
bool stats_snapshot_events(StatsManager *mgr, EventRecord **outEvents, size_t *outCount);

/* Атомарно снимает согласованную копию сводной статистики и всего журнала под одной блокировкой */
bool stats_snapshot_all(
    StatsManager *mgr,
    StatsSummary *outSummary,
    EventRecord **outEvents,
    size_t *outCount
);

/* Форматирует объем в байтах/КБ/МБ/ГБ в читаемую строку UTF-8 */
void stats_format_size(uint64_t bytes, char *buf, size_t bufSize);

/* Короткое и полное русскоязычные названия типа события */
const char *stats_event_type_short(EventType type);
const char *stats_event_type_full(EventType type);

#endif /* STATS_H */
