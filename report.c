#include "report.h"

#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void report_build_default_filename(ReportFormat format, wchar_t *buf, size_t maxChars) {
    if (!buf || maxChars == 0) {
        return;
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    const wchar_t *ext = (format == REPORT_FORMAT_CSV) ? L"csv" : L"txt";

    _snwprintf(
        buf,
        maxChars,
        L"fs_report_%04u-%02u-%02u_%02u-%02u-%02u.%ls",
        st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond,
        ext
    );
    buf[maxChars - 1] = L'\0';
}

/* Открываем файл через CreateFileW, чтобы при отказе в доступе или неверном пути
   получить точный системный код GetLastError(), а затем оборачиваем его в FILE* для fprintf */
static FILE *open_report_file(const wchar_t *filePathW, DWORD *outErrorCode) {
    HANDLE hFile = CreateFileW(
        filePathW,
        GENERIC_WRITE,
        FILE_SHARE_READ,
        NULL,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );

    if (hFile == INVALID_HANDLE_VALUE) {
        if (outErrorCode) {
            *outErrorCode = GetLastError();
        }
        return NULL;
    }

    int fd = _open_osfhandle((intptr_t)hFile, _O_WRONLY);
    if (fd == -1) {
        CloseHandle(hFile);
        if (outErrorCode) {
            *outErrorCode = ERROR_TOO_MANY_OPEN_FILES;
        }
        return NULL;
    }

    FILE *fp = _fdopen(fd, "wb");
    if (!fp) {
        _close(fd);
        if (outErrorCode) {
            *outErrorCode = ERROR_OUTOFMEMORY;
        }
        return NULL;
    }

    return fp;
}

static void write_utf8_bom(FILE *fp) {
    /* UTF-8 BOM нужен, чтобы Блокнот и Microsoft Excel в Windows сразу определяли
       кодировку UTF-8 и не ломали русские имена файлов */
    static const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
    fwrite(bom, 1, sizeof(bom), fp);
}

static void write_csv_field(FILE *fp, const char *text) {
    if (!text) {
        return;
    }

    bool needQuotes = false;
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p == ';' || *p == '"' || *p == '\r' || *p == '\n') {
            needQuotes = true;
            break;
        }
    }

    if (!needQuotes) {
        fputs(text, fp);
        return;
    }

    fputc('"', fp);
    for (const char *p = text; *p != '\0'; ++p) {
        if (*p == '"') {
            fputc('"', fp);
        }
        fputc(*p, fp);
    }
    fputc('"', fp);
}

static size_t utf8_cols(const char *s) {
    if (!s) {
        return 0;
    }
    size_t count = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; ++p) {
        if ((*p & 0xC0) != 0x80) {
            count++;
        }
    }
    return count;
}

static void write_padded_utf8(FILE *fp, const char *text, size_t width) {
    const char *s = text ? text : "";
    fputs(s, fp);
    size_t len = utf8_cols(s);
    if (len >= width) {
        fputc(' ', fp);
        return;
    }
    while (len < width) {
        fputc(' ', fp);
        len++;
    }
}

static void write_txt_report(FILE *fp, const StatsSummary *summary, const EventRecord *events, size_t count) {
    SYSTEMTIME now;
    GetLocalTime(&now);

    char sizeFmt[64];
    stats_format_size(summary->totalBytesProcessed, sizeFmt, sizeof(sizeFmt));

    fprintf(fp, "========================================================================\r\n");
    fprintf(fp, "  ОТЧЁТ О МОНИТОРИНГЕ ФАЙЛОВОЙ СИСТЕМЫ WINDOWS\r\n");
    fprintf(fp, "========================================================================\r\n");
    fprintf(fp, "Дата формирования:     %02u.%02u.%04u %02u:%02u:%02u\r\n",
            now.wDay, now.wMonth, now.wYear, now.wHour, now.wMinute, now.wSecond);
    fprintf(fp, "Отслеживаемый каталог: %s\r\n",
            summary->hasSession ? summary->monitoredPath : "(не задан)");
    fprintf(fp, "Режим мониторинга:     %s\r\n",
            summary->recursive ? "Рекурсивный (включая подпапки)" : "Только указанный каталог");

    if (summary->hasSession) {
        fprintf(fp, "Начало сеанса:         %02u.%02u.%04u %02u:%02u:%02u\r\n",
                summary->sessionStart.wDay, summary->sessionStart.wMonth, summary->sessionStart.wYear,
                summary->sessionStart.wHour, summary->sessionStart.wMinute, summary->sessionStart.wSecond);
        fprintf(fp, "Окончание сеанса:      %02u.%02u.%04u %02u:%02u:%02u%s\r\n",
                summary->sessionEnd.wDay, summary->sessionEnd.wMonth, summary->sessionEnd.wYear,
                summary->sessionEnd.wHour, summary->sessionEnd.wMinute, summary->sessionEnd.wSecond,
                summary->sessionActive ? " (сеанс активен)" : "");
    }

    fprintf(fp, "\r\n--- СВОДНАЯ СТАТИСТИКА -------------------------------------------------\r\n");
    fprintf(fp, "Всего операций:              %llu\r\n", (unsigned long long)summary->totalEvents);
    fprintf(fp, "  Создано:                   %llu\r\n", (unsigned long long)summary->createdCount);
    fprintf(fp, "  Изменено:                  %llu\r\n", (unsigned long long)summary->modifiedCount);
    fprintf(fp, "  Удалено:                   %llu\r\n", (unsigned long long)summary->deletedCount);
    fprintf(fp, "  Переименовано:             %llu\r\n", (unsigned long long)summary->renamedCount);
    if (summary->totalBytesProcessed >= 1024ULL) {
        fprintf(fp, "Объём обработанных данных:   %s (%llu Б)\r\n",
                sizeFmt, (unsigned long long)summary->totalBytesProcessed);
    } else {
        fprintf(fp, "Объём обработанных данных:   %s\r\n", sizeFmt);
    }
    fprintf(fp, "Переполнений буфера событий: %llu\r\n", (unsigned long long)summary->overflowCount);
    fprintf(fp, "Записей в журнале:           %zu%s\r\n",
            count, summary->logTruncated ? " (достигнут лимит хранения в памяти)" : "");

    fprintf(fp, "\r\n--- ЖУРНАЛ ОПЕРАЦИЙ ----------------------------------------------------\r\n");
    if (count == 0) {
        fprintf(fp, "(События не зафиксированы)\r\n");
        return;
    }

    write_padded_utf8(fp, "№", 7);
    write_padded_utf8(fp, "Время", 25);
    write_padded_utf8(fp, "Событие", 16);
    write_padded_utf8(fp, "Размер", 14);
    fputs("Объект\r\n", fp);
    fprintf(fp, "------------------------------------------------------------------------\r\n");

    for (size_t i = 0; i < count; ++i) {
        const EventRecord *e = &events[i];
        char itemSize[32];
        char idBuf[24];
        char timeBuf[32];

        snprintf(idBuf, sizeof(idBuf), "%llu", (unsigned long long)e->id);
        snprintf(timeBuf, sizeof(timeBuf), "%02u.%02u.%04u %02u:%02u:%02u.%03u",
                 e->timestamp.wDay, e->timestamp.wMonth, e->timestamp.wYear,
                 e->timestamp.wHour, e->timestamp.wMinute, e->timestamp.wSecond,
                 e->timestamp.wMilliseconds);

        if (e->type == EVENT_DELETED) {
            snprintf(itemSize, sizeof(itemSize), "—");
        } else if (e->isDirectory) {
            snprintf(itemSize, sizeof(itemSize), "<ПАПКА>");
        } else if (e->sizeKnown) {
            stats_format_size(e->fileSize, itemSize, sizeof(itemSize));
        } else {
            snprintf(itemSize, sizeof(itemSize), "н/д");
        }

        write_padded_utf8(fp, idBuf, 7);
        write_padded_utf8(fp, timeBuf, 25);
        write_padded_utf8(fp, stats_event_type_full(e->type), 16);
        write_padded_utf8(fp, itemSize, 14);

        if (e->type == EVENT_RENAMED && e->oldPath[0] != '\0') {
            fprintf(fp, "%s -> %s\r\n", e->oldPath, e->path);
        } else {
            fprintf(fp, "%s\r\n", e->path);
        }
    }
}

static void write_csv_report(FILE *fp, const StatsSummary *summary, const EventRecord *events, size_t count) {
    /* В качестве разделителя выбрана точка с запятой — стандарт для русскоязычного Excel */
    fprintf(fp, "Параметр;Значение\r\n");
    fprintf(fp, "Каталог;");
    write_csv_field(fp, summary->hasSession ? summary->monitoredPath : "");
    fprintf(fp, "\r\n");
    fprintf(fp, "Режим;%s\r\n", summary->recursive ? "Рекурсивный" : "Только корневой");
    fprintf(fp, "Всего операций;%llu\r\n", (unsigned long long)summary->totalEvents);
    fprintf(fp, "Создано;%llu\r\n", (unsigned long long)summary->createdCount);
    fprintf(fp, "Изменено;%llu\r\n", (unsigned long long)summary->modifiedCount);
    fprintf(fp, "Удалено;%llu\r\n", (unsigned long long)summary->deletedCount);
    fprintf(fp, "Переименовано;%llu\r\n", (unsigned long long)summary->renamedCount);
    fprintf(fp, "Объём данных (байт);%llu\r\n", (unsigned long long)summary->totalBytesProcessed);
    fprintf(fp, "Переполнений буфера;%llu\r\n", (unsigned long long)summary->overflowCount);
    fprintf(fp, "\r\n");

    fprintf(fp, "ID;Время;Тип события;Вид объекта;Путь;Предыдущий путь;Размер (байт);Примечание\r\n");

    for (size_t i = 0; i < count; ++i) {
        const EventRecord *e = &events[i];
        char timeBuf[32];
        snprintf(timeBuf, sizeof(timeBuf), "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                 e->timestamp.wYear, e->timestamp.wMonth, e->timestamp.wDay,
                 e->timestamp.wHour, e->timestamp.wMinute, e->timestamp.wSecond,
                 e->timestamp.wMilliseconds);

        const char *objKind = e->isDirectory ? "Каталог" : "Файл";
        const char *note = "";
        if (e->type == EVENT_DELETED) {
            objKind = "Удалён";
            note = "Объект уже отсутствует на диске";
        } else if (!e->isDirectory && !e->sizeKnown) {
            note = "Размер недоступен (удалён или занят другим процессом)";
        }

        fprintf(fp, "%llu;%s;", (unsigned long long)e->id, timeBuf);
        write_csv_field(fp, stats_event_type_full(e->type));
        fputc(';', fp);
        write_csv_field(fp, objKind);
        fputc(';', fp);
        write_csv_field(fp, e->path);
        fputc(';', fp);
        write_csv_field(fp, e->oldPath);
        fputc(';', fp);

        if (!e->isDirectory && e->sizeKnown) {
            fprintf(fp, "%llu;", (unsigned long long)e->fileSize);
        } else {
            fputc(';', fp);
        }

        write_csv_field(fp, note);
        fprintf(fp, "\r\n");
    }
}

bool report_save(
    StatsManager *stats,
    const wchar_t *filePathW,
    ReportFormat format,
    DWORD *outErrorCode
) {
    if (outErrorCode) {
        *outErrorCode = ERROR_SUCCESS;
    }
    if (!stats || !filePathW || filePathW[0] == L'\0') {
        if (outErrorCode) {
            *outErrorCode = ERROR_INVALID_PARAMETER;
        }
        return false;
    }

    StatsSummary summary;
    EventRecord *events = NULL;
    size_t count = 0;

    if (!stats_snapshot_all(stats, &summary, &events, &count)) {
        if (outErrorCode) {
            *outErrorCode = ERROR_OUTOFMEMORY;
        }
        return false;
    }

    FILE *fp = open_report_file(filePathW, outErrorCode);
    if (!fp) {
        free(events);
        return false;
    }

    write_utf8_bom(fp);

    if (format == REPORT_FORMAT_CSV) {
        write_csv_report(fp, &summary, events, count);
    } else {
        write_txt_report(fp, &summary, events, count);
    }

    bool writeOk = (ferror(fp) == 0);
    if (fclose(fp) != 0) {
        writeOk = false;
    }
    free(events);

    if (!writeOk && outErrorCode && *outErrorCode == ERROR_SUCCESS) {
        *outErrorCode = ERROR_WRITE_FAULT;
    }
    return writeOk;
}
