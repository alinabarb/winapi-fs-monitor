#ifndef REPORT_H
#define REPORT_H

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

typedef enum ReportFormat {
    REPORT_FORMAT_TXT = 0,
    REPORT_FORMAT_CSV
} ReportFormat;

/* Генерирует имя файла отчета по умолчанию с текущей датой и временем */
void report_build_default_filename(ReportFormat format, wchar_t *buf, size_t maxChars);

/* Сохраняет сводную статистику и весь журнал событий в файл (.txt или .csv).
   При ошибке записывает код WinAPI в outErrorCode (если передан). */
bool report_save(
    StatsManager *stats,
    const wchar_t *filePathW,
    ReportFormat format,
    DWORD *outErrorCode
);

#endif /* REPORT_H */
