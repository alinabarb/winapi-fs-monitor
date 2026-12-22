# WinAPI File System Monitor

A lightweight, multithreaded console utility written in pure C for real-time local file system monitoring on Windows 11 Pro. It uses asynchronous WinAPI I/O (`ReadDirectoryChangesW`) to track file operations, collect session statistics, display a live color-coded log, and export reports without requiring administrator privileges or kernel-mode drivers.

## Key Features

- **Real-Time Asynchronous Monitoring:** Tracks file and directory creation, modification, renaming (paired `old -> new`), and deletion using `ReadDirectoryChangesW` with `OVERLAPPED` I/O.
- **Recursive & Non-Recursive Modes:** Monitor either a single directory or include all nested subdirectories.
- **Multithreaded Architecture:** Runs I/O monitoring in a dedicated worker thread (`_beginthreadex`) synchronized via `CRITICAL_SECTION` and atomic flags, keeping the console UI responsive.
- **Clean Cancellation & Error Handling:** Uses `WaitForMultipleObjects` and `CancelIoEx` for instant, leak-free shutdown. Decodes system errors via `GetLastError()` and `FormatMessageW`.
- **Live Console UI:** Features ANSI color-coded events, full UTF-8/Cyrillic support (`ReadConsoleW`), layout-independent hotkeys, and aligned tables.
- **Session Statistics & Reports:** Tracks total operations, event breakdowns, total processed bytes, and buffer overflows. Exports results to `.txt` or `.csv` (with UTF-8 BOM for Microsoft Excel compatibility).

## Architecture

The project is structured into 5 decoupled modules with no circular dependencies:

| Module | Files | Responsibility |
| :--- | :--- | :--- |
| **Main Controller** | `main.c` | Application entry point, menu loop, strict input validation, session lifecycle, and `Ctrl+C` handling. |
| **Monitor Engine** | `monitor.h`, `monitor.c` | Directory validation, worker thread, asynchronous `ReadDirectoryChangesW` loop, buffer parsing (`FILE_NOTIFY_INFORMATION`), and callbacks. |
| **Statistics & Log** | `stats.h`, `stats.c` | Thread-safe (`CRITICAL_SECTION`) storage for counters and event records (up to 100,000 entries) plus consistent snapshots for reporting. |
| **Console UI** | `ui.h`, `ui.c` | UTF-8 & ANSI terminal setup, color-coded live log, aligned statistics table, hotkey polling, and Win32 error formatting. |
| **Report Generator** | `report.h`, `report.c` | Generates timestamped `.txt` and `.csv` reports with UTF-8 BOM. |

## Requirements & Build

- **OS:** Windows 10 / Windows 11 (NTFS)
- **Compiler:** MSVC (Microsoft Visual Studio Community 2026 recommended)
- **Standard:** C17 (`/std:c17`) with UTF-8 source encoding (`/utf-8`)
- **Dependencies:** Standard C Library & Windows API (`kernel32.lib`) — no external libraries required.

### How to Build
1. Clone the repository:
   ```bash
   git clone https://github.com/alinabarik/winapi-fs-monitor.git
   ```
2. Open `coursework.slnx` in Visual Studio.
3. Select the `Debug | x64` or `Release | x64` configuration.
4. Build the solution (`Ctrl + Shift + B`) and run (`F5` or `Ctrl + F5`).

## Usage

1. Run the compiled executable.
2. Select **`[1]`** to specify the target directory and toggle recursive monitoring.
3. Select **`[2]`** to start real-time monitoring.
4. While monitoring is active, use the hotkeys:
   - **`S`** — View current session statistics table.
   - **`R`** — Pause live log output and save a report (`.txt` / `.csv`) without interrupting background tracking.
   - **`Q` / `Esc` / `Ctrl+C`** — Stop monitoring cleanly and return to the main menu.
5. Select **`[3]`** or **`[4]`** from the main menu to review the last session's summary or export reports.

## Testing

The application was manually tested across 20 functional and edge-case scenarios on Windows 11 Pro (x64, NTFS), including Cyrillic paths, quoted input, non-existent directories, file-instead-of-directory validation, nested subdirectories, temporary/locked files, buffer overflow handling, `Ctrl+C` interruption, and Excel `.csv` export. Compiled cleanly under `/W4 /WX`.