#include <windows.h>
#include <intrin.h>
#include <cstdarg>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#undef near
#undef far

#define TLOU_PLUGIN
#include "tlou_plugin_sdk.h"

#pragma comment(lib, "user32.lib")

#ifdef _MSC_VER
#define GET_ON_GUARD_TRY     __try
#define GET_ON_GUARD_EXCEPT  __except (EXCEPTION_EXECUTE_HANDLER)
#else
#define GET_ON_GUARD_TRY     if (1)
#define GET_ON_GUARD_EXCEPT  else
#endif

static const char* const modBaseName = "lets_get_on_with_it";
static const char* const oldModFolder = "Scene Skipper";
static const char* const oldModBaseName = "scene_skipper";


static char global_logPath[MAX_PATH];
static char global_iniPath[MAX_PATH];

#define GET_ON_LOG_MOST_BYTES  (1024u * 1024u)
#define GET_ON_LOG_LINE_MOST   4096

static SRWLOCK global_logLock = SRWLOCK_INIT;

static void writeLog(const char* fmt, ...) {
    if (!global_logPath[0]) return;
    char line[GET_ON_LOG_LINE_MOST];
    SYSTEMTIME now;
    GetLocalTime(&now);
    int used = sprintf_s(line, "%04u-%02u-%02u %02u:%02u:%02u.%03u  ",
                         now.wYear, now.wMonth, now.wDay, now.wHour,
                         now.wMinute, now.wSecond, now.wMilliseconds);
    if (used < 0) return;
    va_list ap;
    va_start(ap, fmt);
    const int text = _vsnprintf_s(line + used, sizeof(line) - used - 1,
                                  _TRUNCATE, fmt, ap);
    va_end(ap);
    used = text < 0 ? (int)strlen(line) : used + text;
    line[used++] = '\n';

    AcquireSRWLockExclusive(&global_logLock);
    char* out = (char*)malloc(GET_ON_LOG_MOST_BYTES);
    if (out) {
        memcpy(out, line, (size_t)used);
        size_t total = (size_t)used;
        const HANDLE old = CreateFileA(global_logPath, GENERIC_READ,
                                       FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        if (old != INVALID_HANDLE_VALUE) {
            DWORD got = 0;
            const DWORD room = (DWORD)(GET_ON_LOG_MOST_BYTES - total);
            if (ReadFile(old, out + total, room, &got, nullptr)) {
                LARGE_INTEGER size;
                if (GetFileSizeEx(old, &size) && size.QuadPart > (LONGLONG)got)
                    while (got > 0 && out[total + got - 1] != '\n') --got;
                total += got;
            }
            CloseHandle(old);
        }
        char fresh[MAX_PATH];
        if (sprintf_s(fresh, "%s.new", global_logPath) > 0) {
            const HANDLE file = CreateFileA(fresh, GENERIC_WRITE, 0, nullptr,
                                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                            nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                DWORD wrote = 0;
                const BOOL ok = WriteFile(file, out, (DWORD)total, &wrote, nullptr)
                             && wrote == (DWORD)total;
                CloseHandle(file);
                if (ok) MoveFileExA(fresh, global_logPath, MOVEFILE_REPLACE_EXISTING);
                else DeleteFileA(fresh);
            }
        }
        free(out);
    }
    ReleaseSRWLockExclusive(&global_logLock);
}

static int formatInto(char* out, size_t room, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int written = _vsnprintf_s(out, room, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (written >= 0) return 1;
    out[0] = 0;
    return 0;
}

static void writeStampDate(char* out, size_t room, uint32_t stamp) {
    const __time64_t seconds = stamp;
    struct tm when;
    if (_gmtime64_s(&when, &seconds) != 0) {
        formatInto(out, room, "an unknown date");
        return;
    }
    formatInto(out, room, "%04d-%02d-%02d %02d:%02d:%02d UTC",
               when.tm_year + 1900, when.tm_mon + 1, when.tm_mday,
               when.tm_hour, when.tm_min, when.tm_sec);
}



extern "C" IMAGE_DOS_HEADER __ImageBase;

static const char utf8ByteOrderMark[] = "\xEF\xBB\xBF";

static const char missingSettingMark[] = "\x01missing\x01";

static const char* defaultSettingsText(HMODULE module, DWORD* length) {
    *length = 0;
    const HRSRC found = FindResourceA(module, "DEFAULT_SETTINGS",
                                      (LPCSTR)RT_RCDATA);
    const HGLOBAL loaded = found ? LoadResource(module, found) : nullptr;
    const char* text = loaded ? (const char*)LockResource(loaded) : nullptr;
    if (!text) return nullptr;
    DWORD size = SizeofResource(module, found);
    if (size >= 3 && memcmp(text, utf8ByteOrderMark, 3) == 0) {
        text += 3;
        size -= 3;
    }
    if (!size) return nullptr;
    *length = size;
    return text;
}

static int settingIsPresent(const char* path, const char* section,
                            const char* key) {
    char held[sizeof(missingSettingMark) + 1];
    SetLastError(0);
    GetPrivateProfileStringA(section, key, missingSettingMark, held,
                             (DWORD)sizeof(held), path);
    const DWORD error = GetLastError();
    if (strcmp(held, missingSettingMark) != 0) return 1;
    if (error == ERROR_FILE_NOT_FOUND) return 0;
    SetLastError(error);
    return -1;
}

struct DefaultSetting {
    char section[256];
    char key[256];
    char value[512];
};

static int copyTrimmed(char* out, size_t room, const char* first,
                       const char* last) {
    while (first < last && (*first == ' ' || *first == '\t')) ++first;
    while (last > first && (last[-1] == ' ' || last[-1] == '\t')) --last;
    out[0] = 0;
    if ((size_t)(last - first) >= room) return 0;
    memcpy(out, first, (size_t)(last - first));
    out[last - first] = 0;
    return 1;
}

static int nextDefaultSetting(const char** at, const char* end,
                              DefaultSetting* setting) {
    while (*at < end) {
        const char* first = *at;
        const char* last = first;
        while (last < end && *last != '\r' && *last != '\n') ++last;
        *at = last;
        while (*at < end && (**at == '\r' || **at == '\n')) ++*at;

        while (first < last && (*first == ' ' || *first == '\t')) ++first;
        if (first == last || *first == ';') continue;
        if (*first == '[') {
            const char* close = (const char*)memchr(first, ']',
                                                    (size_t)(last - first));
            if (!close
                || !copyTrimmed(setting->section, sizeof(setting->section),
                                first + 1, close))
                setting->section[0] = 0;
            continue;
        }
        const char* equals = (const char*)memchr(first, '=',
                                                 (size_t)(last - first));
        if (!setting->section[0] || !equals
            || !copyTrimmed(setting->key, sizeof(setting->key), first, equals)
            || !setting->key[0]
            || !copyTrimmed(setting->value, sizeof(setting->value), equals + 1,
                            last))
            continue;
        return 1;
    }
    return 0;
}

static void addMissingSettings(const char* path, const char* text,
                               DWORD length) {
    const char* at = text;
    DefaultSetting setting = {};
    while (nextDefaultSetting(&at, text + length, &setting)) {
        const int present = settingIsPresent(path, setting.section,
                                             setting.key);
        if (present > 0) continue;
        if (present < 0) {
            const DWORD error = GetLastError();
            writeLog("SETTINGS %s could not be read (Windows error %lu), so "
                     "[%s] %s and the settings after it were not looked up, "
                     "and those it lacks take their default values", path,
                     error, setting.section, setting.key);
            return;
        }
        if (!WritePrivateProfileStringA(setting.section, setting.key,
                                        setting.value, path)) {
            const DWORD error = GetLastError();
            writeLog("SETTINGS [%s] %s could not be added to %s (Windows error "
                     "%lu), so it and the settings after it that the file "
                     "lacks take their default values", setting.section,
                     setting.key, path, error);
            return;
        }
    }
}

static void writeDefaultSettings(HMODULE module, const char* path) {
    if (!path || !path[0]) return;
    DWORD length = 0;
    const char* const text = defaultSettingsText(module, &length);
    if (!text) {
        writeLog("SETTINGS the default settings are not built into this DLL, "
                 "so none were written to %s", path);
        return;
    }

    int empty = 0;
    const HANDLE file = CreateFileA(path, GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE
                                        | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND) {
            writeLog("SETTINGS %s could not be read (Windows error %lu), so "
                     "no settings were added to it, and those it lacks take "
                     "their default values", path, error);
            return;
        }
    } else {
        OVERLAPPED whole = {};
        LARGE_INTEGER size = {};
        char first[3] = {};
        DWORD got = 0;
        const BOOL locked = LockFileEx(file, 0, 0, MAXDWORD, MAXDWORD, &whole);
        const BOOL looked = locked && GetFileSizeEx(file, &size)
                            && ReadFile(file, first, (DWORD)sizeof(first),
                                        &got, nullptr);
        const DWORD error = looked ? ERROR_SUCCESS : GetLastError();
        if (locked) UnlockFileEx(file, 0, MAXDWORD, MAXDWORD, &whole);
        CloseHandle(file);
        if (!looked) {
            writeLog("SETTINGS %s could not be read (Windows error %lu), so "
                     "no settings were added to it, and those it lacks take "
                     "their default values", path, error);
            return;
        }
        if (size.QuadPart > 0) {
            if (got == sizeof(first)
                && memcmp(first, utf8ByteOrderMark, sizeof(first)) == 0)
                writeLog("SETTINGS %s starts with a UTF-8 byte-order mark, "
                         "which Windows reads as part of its first line, so no "
                         "settings were added to it", path);
            else
                addMissingSettings(path, text, length);
            return;
        }
        empty = 1;
    }

    char newPath[MAX_PATH];
    if (_snprintf_s(newPath, sizeof(newPath), _TRUNCATE, "%s.new", path) < 0) {
        writeLog("SETTINGS %s is too long a path to write the default "
                 "settings beside it", path);
        return;
    }
    const HANDLE out = CreateFileA(newPath, GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        writeLog("SETTINGS %s could not be made (Windows error %lu), so the "
                 "default settings were not written to %s", newPath, error,
                 path);
        return;
    }
    DWORD written = 0;
    DWORD error = ERROR_SUCCESS;
    if (!WriteFile(out, text, length, &written, nullptr)) error = GetLastError();
    else if (written != length) error = ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(out)) error = GetLastError();
    if (!CloseHandle(out) && error == ERROR_SUCCESS) error = GetLastError();

    if (error == ERROR_SUCCESS) {
        DWORD kept = ERROR_SUCCESS;
        if (empty) {
            const HANDLE old = CreateFileA(path, DELETE | FILE_READ_ATTRIBUTES,
                                           0, nullptr, OPEN_EXISTING,
                                           FILE_ATTRIBUTE_NORMAL, nullptr);
            if (old == INVALID_HANDLE_VALUE) {
                if (GetLastError() != ERROR_FILE_NOT_FOUND) kept = GetLastError();
            } else {
                LARGE_INTEGER size = {};
                FILE_DISPOSITION_INFO gone = { TRUE };
                if (GetFileSizeEx(old, &size) && size.QuadPart == 0
                    && !SetFileInformationByHandle(old, FileDispositionInfo,
                                                   &gone, (DWORD)sizeof(gone)))
                    kept = GetLastError();
                CloseHandle(old);
            }
        }
        if (kept != ERROR_SUCCESS) {
            DeleteFileA(newPath);
            writeLog("SETTINGS %s is empty and could not be replaced (Windows "
                     "error %lu), so the default settings were not written to "
                     "it, and the settings take their default values", path,
                     kept);
            return;
        }
        if (MoveFileExA(newPath, path, 0)) return;
        error = GetLastError();
    }
    DeleteFileA(newPath);
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) {
        addMissingSettings(path, text, length);
        return;
    }
    writeLog("SETTINGS the default settings could not be written to %s "
             "(Windows error %lu), so the settings take their default values",
             path, error);
}


#define GET_ON_SMALLEST_POINTER  0x10000ull
#define GET_ON_LARGEST_POINTER   0x00007FFFFFFFFFFFull

static int readQword(uint64_t address, uint64_t* out) {
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER) return 0;
    int ok = 0;
    GET_ON_GUARD_TRY { *out = *(const uint64_t*)address; ok = 1; }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int readDword(uint64_t address, unsigned int* out) {
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER) return 0;
    int ok = 0;
    GET_ON_GUARD_TRY { *out = *(const unsigned int*)address; ok = 1; }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int readByte(uint64_t address, unsigned char* out) {
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER) return 0;
    int ok = 0;
    GET_ON_GUARD_TRY { *out = *(const unsigned char*)address; ok = 1; }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int readFloat(uint64_t address, float* out) {
    unsigned int bits = 0;
    if (!readDword(address, &bits)) return 0;
    memcpy(out, &bits, sizeof(*out));
    return 1;
}

static int writeDword(uint64_t address, unsigned int value) {
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER) return 0;
    int ok = 0;
    GET_ON_GUARD_TRY { *(unsigned int*)address = value; ok = 1; }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int writeByte(uint64_t address, unsigned char value) {
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER) return 0;
    int ok = 0;
    GET_ON_GUARD_TRY { *(unsigned char*)address = value; ok = 1; }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int writeQword(uint64_t address, uint64_t value) {
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER) return 0;
    int ok = 0;
    GET_ON_GUARD_TRY { *(uint64_t*)address = value; ok = 1; }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int writableMemory(uint64_t address, uint64_t length) {
    if (!length || address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER
        || length - 1 > GET_ON_LARGEST_POINTER - address)
        return 0;
    const uint64_t end = address + length;
    for (uint64_t at = address; at < end; ) {
        MEMORY_BASIC_INFORMATION region;
        if (VirtualQuery((const void*)(uintptr_t)at, &region, sizeof(region))
                != sizeof(region)
            || region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD))
            return 0;
        const DWORD access =
            region.Protect & ~(DWORD)(PAGE_NOCACHE | PAGE_WRITECOMBINE);
        if (access != PAGE_READWRITE && access != PAGE_WRITECOPY
            && access != PAGE_EXECUTE_READWRITE
            && access != PAGE_EXECUTE_WRITECOPY)
            return 0;
        at = (uint64_t)(uintptr_t)region.BaseAddress + region.RegionSize;
    }
    return 1;
}

static uint64_t global_moduleBase = 0;
static uint64_t global_moduleSize = 0;
static uint64_t global_textBase = 0;
static uint64_t global_textSize = 0;

static int inCode(uint64_t address) {
    return address >= global_textBase
        && address < global_textBase + global_textSize;
}

static int inModule(uint64_t address) {
    return address >= global_moduleBase
        && address < global_moduleBase + global_moduleSize;
}

#define GET_ON_LOADER_JUMP_BYTES    5
#define GET_ON_LOADER_JUMP_MOST     16
#define GET_ON_LOADER_JUMP_REACH    0x80000000ull
#define GET_ON_LOADER_JUMPS_MOST    1024
#define GET_ON_LOADER_REGIONS_MOST  256
#define GET_ON_MEMORY_REGIONS_MOST  65536
#define GET_ON_JUMP_OPCODE          0xE9
#define GET_ON_FILL_OPCODE          0x90

static int loaderCodeRegion(const MEMORY_BASIC_INFORMATION* region) {
    const DWORD access = region->Protect & 0xFFu;
    return region->State == MEM_COMMIT && region->Type == MEM_PRIVATE
        && !(region->Protect & PAGE_GUARD)
        && (access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ
            || access == PAGE_EXECUTE_READWRITE
            || access == PAGE_EXECUTE_WRITECOPY);
}

static int copyMemory(uint64_t address, void* out, size_t count) {
    if (address < GET_ON_SMALLEST_POINTER
        || address > GET_ON_LARGEST_POINTER - (uint64_t)count)
        return 0;
    int ok = 0;
    GET_ON_GUARD_TRY {
        memcpy(out, (const void*)(uintptr_t)address, count);
        ok = 1;
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static uint64_t loaderJumpEnd(uint64_t at) {
    uint8_t bytes[GET_ON_LOADER_JUMP_MOST];
    if (!copyMemory(at, bytes, sizeof(bytes)) || bytes[0] != GET_ON_JUMP_OPCODE)
        return 0;
    int32_t displacement = 0;
    memcpy(&displacement, bytes + 1, sizeof(displacement));
    const uint64_t target = at + GET_ON_LOADER_JUMP_BYTES
                          + (uint64_t)(int64_t)displacement;
    MEMORY_BASIC_INFORMATION region;
    if (inModule(target)
        || VirtualQuery((const void*)(uintptr_t)target, &region, sizeof(region))
               != sizeof(region)
        || !loaderCodeRegion(&region))
        return 0;
    int end = GET_ON_LOADER_JUMP_BYTES;
    while (end < GET_ON_LOADER_JUMP_MOST && bytes[end] == GET_ON_FILL_OPCODE)
        ++end;
    return at + (uint64_t)end;
}

static uint64_t loaderJumpOver(uint64_t address) {
    uint8_t window[GET_ON_LOADER_JUMP_MOST];
    const uint64_t from = address - (GET_ON_LOADER_JUMP_MOST - 1);
    if (!copyMemory(from, window, sizeof(window))) return 0;
    for (int k = GET_ON_LOADER_JUMP_MOST - 1; k >= 0; --k) {
        if (window[k] != GET_ON_JUMP_OPCODE) continue;
        const uint64_t end = loaderJumpEnd(from + (uint64_t)k);
        if (end) return end > address ? end : 0;
    }
    return 0;
}

static int underLoaderJump(uint64_t address, uint64_t count) {
    for (uint64_t i = 0; i < count; ++i)
        if (loaderJumpOver(address + i)) return 1;
    return 0;
}

static int codeByte(uint64_t address, unsigned char* out) {
    return inCode(address) && !underLoaderJump(address, 1)
        && readByte(address, out);
}

static int codeDword(uint64_t address, unsigned int* out) {
    return inCode(address) && inCode(address + 3) && !underLoaderJump(address, 4)
        && readDword(address, out);
}

static unsigned codeField(uint64_t address) {
    unsigned value = 0;
    return codeDword(address, &value) ? value : 0;
}

static uint64_t agreed(uint64_t first, uint64_t second, uint64_t third = 0) {
    uint64_t value = first;
    if (second) {
        if (value && value != second) return 0;
        value = second;
    }
    if (third) {
        if (value && value != third) return 0;
        value = third;
    }
    return value;
}

struct LoaderJump {
    uint64_t start;
    uint64_t end;
};

static LoaderJump global_loaderJumps[GET_ON_LOADER_JUMPS_MOST];
static int        global_loaderJumpCount = 0;
static int        global_loaderJumpsListed = 0;

static void addLoaderJump(uint64_t start, uint64_t end) {
    int at = global_loaderJumpCount;
    while (at > 0 && global_loaderJumps[at - 1].start >= start) --at;
    if ((at < global_loaderJumpCount && global_loaderJumps[at].start == start)
        || global_loaderJumpCount >= GET_ON_LOADER_JUMPS_MOST)
        return;
    memmove(&global_loaderJumps[at + 1], &global_loaderJumps[at],
            (size_t)(global_loaderJumpCount - at) * sizeof(LoaderJump));
    global_loaderJumps[at].start = start;
    global_loaderJumps[at].end = end;
    ++global_loaderJumpCount;
}

static void listLoaderJumps(void) {
    global_loaderJumpsListed = 1;
    global_loaderJumpCount = 0;
    if (global_textSize < GET_ON_LOADER_JUMP_BYTES) return;
    uint64_t regionStart[GET_ON_LOADER_REGIONS_MOST];
    uint64_t regionEnd[GET_ON_LOADER_REGIONS_MOST];
    int regions = 0;
    const uint64_t textEnd = global_textBase + global_textSize;
    uint64_t at = global_textBase > GET_ON_LOADER_JUMP_REACH + GET_ON_SMALLEST_POINTER
                      ? global_textBase - GET_ON_LOADER_JUMP_REACH
                      : GET_ON_SMALLEST_POINTER;
    const uint64_t last = textEnd + GET_ON_LOADER_JUMP_REACH;
    for (int walked = 0; at < last && walked < GET_ON_MEMORY_REGIONS_MOST
                         && regions < GET_ON_LOADER_REGIONS_MOST; ++walked) {
        MEMORY_BASIC_INFORMATION region;
        if (VirtualQuery((const void*)(uintptr_t)at, &region, sizeof(region))
            != sizeof(region))
            break;
        const uint64_t base = (uint64_t)(uintptr_t)region.BaseAddress;
        const uint64_t end = base + region.RegionSize;
        if (end <= at) break;
        if (loaderCodeRegion(&region) && !inModule(base)) {
            regionStart[regions] = base;
            regionEnd[regions++] = end;
        }
        at = end;
    }
    if (!regions) return;
    GET_ON_GUARD_TRY {
        const uint8_t* text = (const uint8_t*)(uintptr_t)global_textBase;
        const uint64_t scanned = global_textSize - GET_ON_LOADER_JUMP_BYTES + 1;
        for (uint64_t i = 0; i < scanned; ) {
            const uint8_t* hit = (const uint8_t*)memchr(text + i, GET_ON_JUMP_OPCODE,
                                                        (size_t)(scanned - i));
            if (!hit) break;
            i = (uint64_t)(hit - text);
            int32_t displacement = 0;
            memcpy(&displacement, hit + 1, sizeof(displacement));
            const uint64_t target = global_textBase + i + GET_ON_LOADER_JUMP_BYTES
                                  + (uint64_t)(int64_t)displacement;
            int low = 0, high = regions;
            while (low < high) {
                const int middle = (low + high) / 2;
                if (regionEnd[middle] <= target) low = middle + 1;
                else high = middle;
            }
            if (low == regions || target < regionStart[low]) {
                ++i;
                continue;
            }
            uint64_t end = i + GET_ON_LOADER_JUMP_BYTES;
            while (end < global_textSize && end - i < GET_ON_LOADER_JUMP_MOST
                   && text[end] == GET_ON_FILL_OPCODE)
                ++end;
            addLoaderJump(global_textBase + i, global_textBase + end);
            if (global_loaderJumpCount >= GET_ON_LOADER_JUMPS_MOST) break;
            i = end;
        }
    } GET_ON_GUARD_EXCEPT { }
}

static uint64_t listedJumpOver(uint64_t address) {
    int low = 0, high = global_loaderJumpCount;
    while (low < high) {
        const int middle = (low + high) / 2;
        if (global_loaderJumps[middle].end <= address) low = middle + 1;
        else high = middle;
    }
    return low < global_loaderJumpCount && global_loaderJumps[low].start <= address
               ? global_loaderJumps[low].end : 0;
}

static int hookCode(const char* name, uint64_t address,
                    LoaderHookCallback callback) {
    if (!loaderHookAddress(name, address, callback, nullptr)) return 0;
    const uint64_t end = global_loaderJumpsListed ? loaderJumpEnd(address) : 0;
    if (end) addLoaderJump(address, end);
    return 1;
}

static int bytesMatchPassingJumps(uint64_t at, const uint8_t* bytes,
                                  const uint8_t* care, int length, int listed) {
    const uint8_t* code = (const uint8_t*)(uintptr_t)at;
    uint64_t passedTo = 0;
    int same = 0;
    for (int i = 0; i < length; ++i) {
        const uint64_t place = at + (uint64_t)i;
        if (place < passedTo || (care && !care[i])) continue;
        if (code[i] == bytes[i]) {
            ++same;
            continue;
        }
        passedTo = listed ? listedJumpOver(place) : loaderJumpOver(place);
        if (!passedTo) return -1;
    }
    return same;
}

static int codeHolds(uint64_t address, const uint8_t* bytes, size_t count) {
    if (!count || !inCode(address) || !inCode(address + count - 1)) return 0;
    int held = 0;
    GET_ON_GUARD_TRY {
        held = bytesMatchPassingJumps(address, bytes, nullptr, (int)count, 0) >= 0;
    } GET_ON_GUARD_EXCEPT { held = 0; }
    return held;
}

static uint64_t idOfName(const char* text) {
    uint64_t hash = 0xCBF29CE484222325ull;
    for (const unsigned char* at = (const unsigned char*)text; *at; ++at) {
        hash ^= (uint64_t)*at;
        hash *= 0x100000001B3ull;
    }
    return hash;
}

static int codeMatches(uint64_t address, const char* pattern);
static int gameWindowInFront(void);


#define GET_ON_GAME_BUILD_STAMP            0x685BEBE1u
#define GET_ON_PART_TWO_STAMP              0x687DF976u
#define GET_ON_PART_TWO_L_STAMP            0x687DFAA4u

#define GET_ON_TASK_MANAGER_RVA            0x047291D0ull
#define GET_ON_CURRENT_TASK_NODE_RVA       0x005EBC10ull
#define GET_ON_CURRENT_GRAPH_RVA           0x005EBE70ull
#define GET_ON_FIND_NODE_RVA               0x006ADB70ull
#define GET_ON_CINEMATIC_MANAGER_RVA       0x068FA658ull
#define GET_ON_SKIP_TARGET_RVA             0x0237DB60ull
#define GET_ON_SKIP_OFFERED_RVA            0x0237E93Cull
#define GET_ON_BROADCAST_EVENT_RVA         0x023A9BACull
#define GET_ON_STATE_SCRIPT_MANAGER_RVA    0x067E3280ull
#define GET_ON_KEYBOARD_STATE_RVA          0x07FE7E00ull
#define GET_ON_HUD_HANDLE_RVA              0x06889AA0ull
#define GET_ON_MENU_ROOT_HANDLE_RVA        0x067A6C10ull
#define GET_ON_AS_MENU_ROOT_RVA            0x01C8A3B8ull
#define GET_ON_MENU_ROOT_IN_MENU_SLOT      0x470

#define GET_ON_NODE_NAME             0x08
#define GET_ON_NODE_FULL_NAME        0x28

#define GET_ON_HANDLE_RECORD         0x00
#define GET_ON_HANDLE_ID             0x08
#define GET_ON_RECORD_OBJECT         0x08
#define GET_ON_PROCESS_ID            0x98

#define GET_ON_MANAGER_CINEMATIC     0xA8
#define GET_ON_CINEMATIC_NAME        0x1E0
#define GET_ON_CINEMATIC_TASK        0x1E8

#define GET_ON_BOXED_BOOL            1
#define GET_ON_BOXED_FLOAT           6
#define GET_ON_BOXED_NAME            7
#define GET_ON_BOXED_STRING          0x13

struct BoxedValue {
    uint64_t value;
    uint32_t unused;
    uint32_t type;
};

typedef uint64_t (*CurrentTaskFn)(uint64_t);
typedef uint64_t (*CurrentGraphFn)(uint64_t);
typedef uint64_t (*FindNodeFn)(uint64_t, uint64_t, int);
typedef unsigned char (*SkipToFn)(uint64_t, uint64_t);
typedef uint64_t (*SkipTargetFn)(uint64_t, uint64_t*, uint64_t*);
typedef unsigned char (*SkipOfferedFn)(uint64_t);
typedef void (*BroadcastFn)(uint64_t, uint64_t, BoxedValue*, BoxedValue*,
                            BoxedValue*, BoxedValue*);
typedef uint64_t (*AsMenuRootFn)(uint64_t);
typedef unsigned char (*InMenuFn)(uint64_t, int);

static const char* const skipToSignature =
    "bool __cdecl GameTaskSubnode::SkipTo(class StringId64) const";
static const char* const listenerUpdateSignature =
    "void __cdecl ScriptManager::ListenerUpdate(void)";
static const char* const parseDataSignature =
    "class jdom::Static::ValuePtr __cdecl jdom::ParseData(const char *,unsigned __int64,class HeapAllocator *)";
static const char* const loadAnimationsSignature =
    "void __cdecl Gui2::WidgetFile::LoadAnimations(class jdom::Static::ValuePtr)";

static int global_gameKnown = 0;
static int global_partTwo = 0;
static int global_game = 0;

static uint64_t objectOfHandle(uint64_t handle, unsigned processId) {
    uint64_t record = 0, object = 0;
    unsigned id = 0, idNow = 0;
    if (!readQword(handle + GET_ON_HANDLE_RECORD, &record) || !record) return 0;
    if (!readDword(handle + GET_ON_HANDLE_ID, &id) || !id) return 0;
    if (!readQword(record + GET_ON_RECORD_OBJECT, &object) || !object) return 0;
    if (!readDword(object + processId, &idNow) || idNow != id) return 0;
    return object;
}

static uint64_t entryOfFunction(uint64_t address) {
    DWORD64 imageBase = 0;
    PRUNTIME_FUNCTION entry =
        RtlLookupFunctionEntry((DWORD64)address, &imageBase, nullptr);
    for (int depth = 0; entry && depth < 16; ++depth) {
        const DWORD unwind = entry->UnwindData;
        if (unwind & 1u) {
            entry = (PRUNTIME_FUNCTION)(imageBase + (unwind & ~1u));
            continue;
        }
        const uint8_t* info = (const uint8_t*)(imageBase + unwind);
        const uint8_t flags = (uint8_t)(info[0] >> 3);
        if (!(flags & UNW_FLAG_CHAININFO)) break;
        const unsigned codes = info[2];
        entry = (PRUNTIME_FUNCTION)(info + 4 + ((codes + 1u) & ~1u) * 2u);
    }
    return entry ? (uint64_t)(imageBase + entry->BeginAddress) : 0;
}


#define GET_ON_PROMPT_SIZE_LEAST         50
#define GET_ON_PROMPT_SIZE_MOST          200
#define GET_ON_PROMPT_SIZE_STEP          10
#define GET_ON_PROMPT_SIZES              (((GET_ON_PROMPT_SIZE_MOST - GET_ON_PROMPT_SIZE_LEAST) / GET_ON_PROMPT_SIZE_STEP) + 1)
#define GET_ON_PROMPT_LONGEST_SECONDS    30
#define GET_ON_PROMPT_PERSISTENT         31

struct PadButton {
    const char* name;
    uint64_t    bit;
    const char* shown;
};

static const PadButton padButton[] = {
    { "PadA", 0x20, "A" },            { "PadB", 0x80, "B" },
    { "PadX", 0x40, "X" },            { "PadY", 0x10, "Y" },
    { "PadLB", 0x100, "LB" },         { "PadRB", 0x1000, "RB" },
    { "PadLT", 0x200, "LT" },         { "PadRT", 0x2000, "RT" },
    { "PadStart", 0x10000, "Start" }, { "PadBack", 0x40000, "Back" },
    { "PadLS", 0x400, "LS" },         { "PadRS", 0x4000, "RS" },
    { "PadUp", 0x1, "Up" },           { "PadDown", 0x2, "Down" },
    { "PadLeft", 0x4, "Left" },       { "PadRight", 0x8, "Right" },
};
#define GET_ON_PAD_BUTTON_COUNT ((int)(sizeof(padButton) / sizeof(padButton[0])))
#define GET_ON_PAD_NO_BUTTON_TEXT "None"

static int padButtonOf(const char* text) {
    if (!text || !text[0] || !_stricmp(text, GET_ON_PAD_NO_BUTTON_TEXT)) return -1;
    for (int b = 0; b < GET_ON_PAD_BUTTON_COUNT; ++b)
        if (!_stricmp(text, padButton[b].name)) return b;
    return -2;
}

struct Settings {
    int enabled;
    int key;
    int showPrompt;
    int corner;
    int size;
    int opacity;
    int seconds;
    int padButton;
};

static Settings global_set = { 1, 0x78, 1, 3, 100, 60, 10, -1 };

static int clampInt(int value, int least, int most) {
    return value < least ? least : value > most ? most : value;
}

static void readSettings(Settings* s) {
    s->enabled = GetPrivateProfileIntA("settings", "enableLetsGetOnWithIt", 1,
                                       global_iniPath) != 0;
    char text[32];
    GetPrivateProfileStringA("settings", "skipButton", "0x78", text,
                             (DWORD)sizeof(text), global_iniPath);
    char* end = nullptr;
    const unsigned long key = strtoul(text, &end, 16);
    const int number = end && end != text;
    s->key = number && key < 0xFF ? (int)key : 0;
    if (text[0] && (!number || key >= 0xFF))
        writeLog("SETTINGS skipButton \"%s\" is not a key's virtual-key code "
                 "in hexadecimal, so the skip key is off", text);
    GetPrivateProfileStringA("settings", "skipControllerButton",
                             GET_ON_PAD_NO_BUTTON_TEXT, text, (DWORD)sizeof(text),
                             global_iniPath);
    const int button = padButtonOf(text);
    s->padButton = button >= 0 ? button : -1;
    if (button < -1)
        writeLog("SETTINGS skipControllerButton \"%s\" is not a controller "
                 "button's name such as PadA, so the skip has no controller "
                 "button", text);
    s->showPrompt = GetPrivateProfileIntA("settings", "showSkipPrompt", 1,
                                          global_iniPath) != 0;
    s->corner = clampInt(GetPrivateProfileIntA("settings", "skipPromptCorner",
                                               3, global_iniPath), 1, 4);
    int size = GetPrivateProfileIntA("settings", "skipPromptSize", 100,
                                     global_iniPath);
    size = (size + GET_ON_PROMPT_SIZE_STEP / 2) / GET_ON_PROMPT_SIZE_STEP * GET_ON_PROMPT_SIZE_STEP;
    s->size = clampInt(size, GET_ON_PROMPT_SIZE_LEAST, GET_ON_PROMPT_SIZE_MOST);
    s->opacity = clampInt(GetPrivateProfileIntA("settings",
                                                "skipPromptOpacity", 60,
                                                global_iniPath), 10, 100);
    s->seconds = clampInt(GetPrivateProfileIntA("settings",
                                                "skipPromptDuration", 10,
                                                global_iniPath),
                          0, GET_ON_PROMPT_PERSISTENT);
}

static int loaderLoadsOldCopy(void) {
    return !loaderResolved("LoaderOriginalBytes");
}

static int oldCopyRuns(char* path, size_t room) {
    char name[64];
    if (!formatInto(name, sizeof(name), "%s.dll", oldModBaseName)) return 0;
    const HMODULE loaded = GetModuleHandleA(name);
    if (loaded) {
        const DWORD length = GetModuleFileNameA(loaded, path, (DWORD)room);
        if (!length || length >= room) formatInto(path, room, "%s", name);
        return 1;
    }
    const char* mods = loaderPluginsFolder();
    if (!loaderLoadsOldCopy() || !mods || !mods[0]
        || !formatInto(path, room, "%s\\%s\\%s", mods, oldModFolder, name))
        return 0;
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES
        && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static int keyOn(void) {
    return global_set.enabled && (global_set.key || global_set.padButton >= 0);
}

static int promptOn(void) {
    return keyOn() && global_set.showPrompt && global_set.seconds > 0;
}

#define GET_ON_SETTINGS_LOOK_EVERY_MS 250u

static FILETIME global_iniReadAt;
static FILETIME global_iniSettlingAt;
static int      global_iniSettling = 0;
static DWORD    global_lastLookAt = 0;

static int iniWrittenAt(FILETIME* out) {
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExA(global_iniPath, GetFileExInfoStandard, &about))
        return 0;
    *out = about.ftLastWriteTime;
    return 1;
}

static int sameTime(const FILETIME* a, const FILETIME* b) {
    return a->dwLowDateTime  == b->dwLowDateTime
        && a->dwHighDateTime == b->dwHighDateTime;
}

static int settingsChanged(Settings* out) {
    const DWORD now = GetTickCount();
    if (now - global_lastLookAt < GET_ON_SETTINGS_LOOK_EVERY_MS) return 0;
    global_lastLookAt = now;

    FILETIME written;
    if (!iniWrittenAt(&written)) return 0;
    if (sameTime(&written, &global_iniReadAt)) {
        global_iniSettling = 0;
        return 0;
    }
    if (!global_iniSettling || !sameTime(&written, &global_iniSettlingAt)) {
        global_iniSettlingAt = written;
        global_iniSettling = 1;
        return 0;
    }
    global_iniReadAt = written;
    global_iniSettling = 0;
    readSettings(out);
    return 1;
}


#define GET_ON_CONDITION_SCRIPTS 2

struct ScriptCondition {
    const char*      script;
    const char*      states[4];
    ScriptCondition* also;
    uint64_t         scriptId;
    uint64_t         stateIds[4];
};

static ScriptCondition global_elevatorRide = {
    "ss-med-construction-building-elevator",
    { "start-elevator", "ride-elevator", nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

static ScriptCondition global_elevatorStarting = {
    "ss-med-construction-building-elevator",
    { "start-elevator", nullptr, nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

static ScriptCondition global_elevatorPlayerClimbing = {
    "ss-med-construction-building-elevator-player-controller",
    { "wait-for-elevator-start", nullptr, nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

static ScriptCondition global_elevatorRisingClimbing = {
    "ss-med-construction-building-elevator",
    { "ride-elevator", nullptr, nullptr, nullptr }, &global_elevatorPlayerClimbing,
    0, { 0, 0, 0, 0 }
};

static ScriptCondition global_elevatorPlayerWalking = {
    "ss-med-construction-building-elevator-player-controller",
    { "elevator-moving-tense", nullptr, nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

static ScriptCondition global_elevatorRising = {
    "ss-med-construction-building-elevator",
    { "ride-elevator", nullptr, nullptr, nullptr }, &global_elevatorPlayerWalking,
    0, { 0, 0, 0, 0 }
};

static ScriptCondition global_elevatorStoppedTop = {
    "ss-med-construction-building-elevator",
    { "elevator-stopped-top", nullptr, nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

static ScriptCondition global_truckClimb = {
    "ss-fob-car-ride-stadium-enter-truck",
    { "player-enter-truck", nullptr, nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

static ScriptCondition global_patrolTownView = {
    "ss-pat-town-view",
    { "anim", nullptr, nullptr, nullptr }, nullptr, 0,
    { 0, 0, 0, 0 }
};

#define GET_ON_ANIMATION_LAYERS 2

struct AnimationStep {
    ScriptCondition* during;
    const char*      object;
    uint64_t         animationId;
    float            frame;
    const char*      what;
    uint64_t         objectId;
};

struct LoopStop {
    const char* script;
    const char* playing;
    const char* over;
    uint64_t    objectId;
    uint64_t    animationId;
    float       frame;
    float       landingFrame;
    const char* what;
    const char* waitsOn;
    const char* loopSound;
    const char* stopSound;
    const char* stopJoint;
    const char* oneOffSound;
    float       oneOffFrame;
    const char* laterObject;
    uint64_t    laterAnimationId;
    float       laterFrame;
    const char* laterSound;
    const char* laterJoint;
    const char* laterWhat;
    uint64_t    scriptId;
    uint64_t    playingId;
    uint64_t    overId;
    uint64_t    loopSoundId;
    uint64_t    stopSoundId;
    uint64_t    stopJointId;
    uint64_t    oneOffSoundId;
    uint64_t    laterObjectId;
    uint64_t    laterSoundId;
    uint64_t    laterJointId;
};

struct RideQuiet {
    const char* dialogue;
    const char* over;
    const char* music;
    const char* shake;
    uint64_t    dialogueId;
    uint64_t    overId;
    uint64_t    musicId;
    uint64_t    shakeId;
};

#define GET_ON_STEPS_MOST 8

struct AnimationEnd {
    const char*      object;
    uint64_t         animationId;
    ScriptCondition* ready;
    ScriptCondition* landed;
    AnimationStep*   steps;
    int              stepCount;
    LoopStop*        loop;
    RideQuiet*       quiet;
    uint64_t         objectId;
};

static AnimationStep global_elevatorSteps[] = {
    { &global_elevatorStarting,       "lev",    0x02593ABE39E53E57ull, 144.0f,
      "Lev's climb into the lift", 0 },
    { &global_elevatorRisingClimbing, "player", 0x0B94CE6614A04D26ull, 363.0f,
      "Abby's climb into the lift", 0 },
};

static LoopStop global_elevatorMotorLoop = {
    "ss-snd-med-construction-building-generator-lp", "kill-lps", "complete",
    0x4A6382D8C626B988ull, 0x34B967D11F17701Aull, 1315.0f, 1346.0f,
    "the lift motor's sound loop", "the motor's ride animation",
    "sfx-igc-med-generator-idle-lp", "sfx-igc-med-generator-stop", "fan",
    "sfx-igc-med-hidden-ascent-elevator", 137.0f,
    "lev", 0x02593ABE39E53E57ull, 1532.0f,
    "sfx-igc-med-construction-building-placing-remote-on-generator", "l_palm",
    "Lev's ride animation",
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static RideQuiet global_elevatorQuiet = {
    "ss-vox-med-construction-building", "done",
    "*music-playlist-med-construction-building-elevator-ride*",
    "script-user-func-shake", 0, 0, 0, 0
};

static AnimationEnd global_elevatorRideEnd = {
    "obj-construction-elevator-1", 0x7B34B121C484E621ull, &global_elevatorRising,
    &global_elevatorStoppedTop, global_elevatorSteps,
    (int)(sizeof(global_elevatorSteps) / sizeof(global_elevatorSteps[0])),
    &global_elevatorMotorLoop, &global_elevatorQuiet, 0
};

static const char* const majorCharacters[] = {
    "ellie", "abby", "joel", "tommy", "maria", "dina", "jesse", "lev", "yara",
    "owen", "mel", "manny", "player"
};

struct LandingMove {
    const char* script;
    const char* waiting;
    const char* next;
    uint64_t    scriptId;
    uint64_t    waitingId;
    uint64_t    nextId;
};

static LandingMove global_patrolRideVoices = {
    "ss-vox-pat-tower-approach-ride", "wait-for-event", "nice-things-start",
    0, 0, 0
};

#define GET_ON_SKIP_ACTION_TASK           0
#define GET_ON_SKIP_ACTION_STOP           1
#define GET_ON_SKIP_ACTION_END_ANIMATION  2

struct SceneSkip {
    int              game;
    const char*      scene;
    const char*      target;
    const char*      label;
    const char*      question;
    int              inGame;
    double           seconds;
    int              action;
    ScriptCondition* condition;
    const char*      fallback;
    int              whileLocked;
    int              byMovie;
    AnimationEnd*    ending;
    int              landsInFade;
    LandingMove*     landingMove;
    uint64_t         sceneId;
    uint64_t         targetId;
    uint64_t         thenId;
};

#define GET_ON_CAR_RIDE_QUESTION    "Skip the car ride?"
#define GET_ON_TRUCK_RIDE_LABEL     "Skip Truck Ride"
#define GET_ON_TRUCK_RIDE_QUESTION  "Skip the truck ride?"
#define GET_ON_CREDITS_LABEL        "Skip Credits"

static const int partTwoRideFallback = 0;

static SceneSkip global_sceneTable[] = {
    { 1, "hom-intro",                     "hom-house-daughter-room",     nullptr,         nullptr,           0,  30.975 },
    { 1, "hom-house-daughter-room-phone", "hom-house-daughter-room",     nullptr,         nullptr,           1,  30.975 },
    { 1, "hom-house-study",               "hom-road-suburbs-start",      nullptr,         nullptr,           1,  30.598 },
    { 1, "hom-road-suburbs-start",        "hom-town-crash-rescue-intro", "Skip Car Ride", GET_ON_CAR_RIDE_QUESTION, 1, 173.351, GET_ON_SKIP_ACTION_TASK, nullptr, nullptr, 0, 0, nullptr, 1 },
    { 1, "hom-road-suburbs-intersection", "hom-town-crash-rescue-intro", "Skip Car Ride", GET_ON_CAR_RIDE_QUESTION, 1, 139.054, GET_ON_SKIP_ACTION_TASK, nullptr, nullptr, 0, 0, nullptr, 1 },
    { 1, "hom-road-woods-start",          "hom-town-crash-rescue-intro", "Skip Car Ride", GET_ON_CAR_RIDE_QUESTION, 1, 119.750, GET_ON_SKIP_ACTION_TASK, nullptr, nullptr, 0, 0, nullptr, 1 },
    { 1, "hom-road-highway",              "hom-town-crash-rescue-intro", "Skip Car Ride", GET_ON_CAR_RIDE_QUESTION, 1,  96.413, GET_ON_SKIP_ACTION_TASK, nullptr, nullptr, 0, 0, nullptr, 1 },
    { 1, "hom-road-freeway-traffic",      "hom-town-crash-rescue-intro", "Skip Car Ride", GET_ON_CAR_RIDE_QUESTION, 1,  55.572, GET_ON_SKIP_ACTION_TASK, nullptr, nullptr, 0, 0, nullptr, 1 },
    { 1, "hom-losing-daughter",           "hom-credits",                 nullptr,         nullptr,           0,   0.0   },
    { 1, "hom-credits",                   "mil-20years-later",           "Skip Titles",   nullptr,           0,   0.0   },
    { 1, "mil-20years-later",             "mil-street-start",            nullptr,         nullptr,           0,   0.0   },
    { 1, "end-credits",                   "cin-end-credits-t1x",         GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP },
    { 1, "dlc-credits",                   "cin-end-credits-t1x",         GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP },
    { 1, "menu-credits",                  "cin-end-credits-t1x",         GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP, nullptr, nullptr, 0, 1 },
    { 1, "menu-credits-t1ps4",            "t1_ps4-credits",              GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP, nullptr, nullptr, 0, 1 },
    { 1, "menu-credits-left-behind",      "left-behind_ps4-credits",     GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP, nullptr, nullptr, 0, 1 },
    { 2, "efg-prologue-restring-a",       "efg-prologue-ride-to-jackson", "Skip Cinematic", nullptr, 0, 0.0, GET_ON_SKIP_ACTION_TASK, nullptr, "efg-prologue-leave-house", 1 },
    { 2, "efg-prologue-restring-b",       "efg-prologue-ride-to-jackson", "Skip Cinematic", nullptr, 0, 0.0, GET_ON_SKIP_ACTION_TASK, nullptr, "efg-prologue-leave-house", 1 },
    { 2, "efg-prologue-restring-c",       "efg-prologue-ride-to-jackson", "Skip Cinematic", nullptr, 0, 0.0, GET_ON_SKIP_ACTION_TASK, nullptr, "efg-prologue-leave-house", 1 },
    { 2, "fob-stadium-gun-range",         "fob-car-ride-ambush-intro",   GET_ON_TRUCK_RIDE_LABEL, GET_ON_TRUCK_RIDE_QUESTION, 1, 123.981, GET_ON_SKIP_ACTION_TASK, &global_truckClimb },
    { 2, "fob-car-ride-stadium",          "fob-car-ride-ambush-intro",   GET_ON_TRUCK_RIDE_LABEL, GET_ON_TRUCK_RIDE_QUESTION, 1, 103.741 },
    { 2, "fob-car-ride-farmland",         "fob-car-ride-ambush-intro",   GET_ON_TRUCK_RIDE_LABEL, GET_ON_TRUCK_RIDE_QUESTION, 1,  88.084 },
    { 2, "fob-car-ride-checkpoint",       "fob-car-ride-ambush-intro",   GET_ON_TRUCK_RIDE_LABEL, GET_ON_TRUCK_RIDE_QUESTION, 1,  72.453 },
    { 2, "fob-car-ride-jungle",           "fob-car-ride-ambush-intro",   GET_ON_TRUCK_RIDE_LABEL, GET_ON_TRUCK_RIDE_QUESTION, 1,  42.857 },
    { 2, "med-construction-building",     "med-construction-building-reached-top", "Skip Elevator Ride", "Skip the elevator ride?", 1, 44.843, GET_ON_SKIP_ACTION_END_ANIMATION, &global_elevatorRide, nullptr, 0, 0, &global_elevatorRideEnd },
    { 2, "pat-tower-approach",            "pat-tower-approach-ride",     nullptr,         nullptr,           1,  34.733, GET_ON_SKIP_ACTION_TASK, &global_patrolTownView, nullptr, 0, 0, nullptr, 0, &global_patrolRideVoices },
    { 2, "epi-guitar-fail-credits",       "cin-end-credits-t2",          GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP },
    { 2, "menu-credits",                  "cin-end-credits-t2r",         GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP, nullptr, nullptr, 0, 1 },
    { 2, "menu-credits-2025",             "cin-end-credits-t2r-2025",    GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP, nullptr, nullptr, 0, 1 },
    { 2, "menu-credits-t2",               "cin-end-credits-t2",          GET_ON_CREDITS_LABEL,   nullptr,           0,   0.0, GET_ON_SKIP_ACTION_STOP, nullptr, nullptr, 0, 1 },
};

#define GET_ON_SCENE_COUNT ((int)(sizeof(global_sceneTable) / sizeof(global_sceneTable[0])))

struct FrameSkip {
    const char* scene;
    const char* cinematic;
    float       frame;
    const char* after;
    uint64_t    sceneId;
    uint64_t    cinematicId;
    uint64_t    afterId;
};

static FrameSkip global_frameTable[] = {
    { "hom-losing-daughter", "cin-hom-losing-daughter", 3399.0f, "hom-credits", 0, 0, 0 },
};

#define GET_ON_FRAME_SKIP_COUNT ((int)(sizeof(global_frameTable) / sizeof(global_frameTable[0])))

static void nameTheCondition(ScriptCondition* first) {
    for (ScriptCondition* c = first; c && !c->scriptId; c = c->also) {
        c->scriptId = idOfName(c->script);
        for (int k = 0; k < 4; ++k)
            c->stateIds[k] = c->states[k] ? idOfName(c->states[k]) : 0;
    }
}

static void nameTheTables(void) {
    for (int i = 0; i < GET_ON_SCENE_COUNT; ++i) {
        SceneSkip* row = &global_sceneTable[i];
        if (row->fallback && partTwoRideFallback) {
            row->target = row->fallback;
            row->thenId = idOfName(row->fallback);
        }
        row->sceneId = idOfName(row->scene);
        row->targetId = idOfName(row->target);
        nameTheCondition(row->condition);
        if (row->ending) {
            row->ending->objectId = idOfName(row->ending->object);
            nameTheCondition(row->ending->ready);
            nameTheCondition(row->ending->landed);
            for (int k = 0; k < row->ending->stepCount; ++k) {
                AnimationStep* step = &row->ending->steps[k];
                step->objectId = idOfName(step->object);
                nameTheCondition(step->during);
            }
            LoopStop* loop = row->ending->loop;
            if (loop) {
                loop->scriptId = idOfName(loop->script);
                loop->playingId = idOfName(loop->playing);
                loop->overId = idOfName(loop->over);
                loop->loopSoundId = idOfName(loop->loopSound);
                loop->stopSoundId = idOfName(loop->stopSound);
                loop->stopJointId = idOfName(loop->stopJoint);
                loop->oneOffSoundId = idOfName(loop->oneOffSound);
                loop->laterObjectId = idOfName(loop->laterObject);
                loop->laterSoundId = idOfName(loop->laterSound);
                loop->laterJointId = idOfName(loop->laterJoint);
            }
            RideQuiet* quiet = row->ending->quiet;
            if (quiet) {
                quiet->dialogueId = idOfName(quiet->dialogue);
                quiet->overId = idOfName(quiet->over);
                quiet->musicId = idOfName(quiet->music);
                quiet->shakeId = quiet->shake ? idOfName(quiet->shake) : 0;
            }
        }
        LandingMove* move = row->landingMove;
        if (move) {
            move->scriptId = idOfName(move->script);
            move->waitingId = idOfName(move->waiting);
            move->nextId = idOfName(move->next);
        }
    }
    for (int i = 0; i < GET_ON_FRAME_SKIP_COUNT; ++i) {
        global_frameTable[i].sceneId = idOfName(global_frameTable[i].scene);
        global_frameTable[i].cinematicId = idOfName(global_frameTable[i].cinematic);
        global_frameTable[i].afterId = idOfName(global_frameTable[i].after);
    }
}

static const SceneSkip* rowWithAction(uint64_t scene, int action) {
    for (int i = 0; i < GET_ON_SCENE_COUNT; ++i) {
        const SceneSkip* row = &global_sceneTable[i];
        if (row->game == global_game && row->sceneId == scene
            && row->action == action)
            return row;
    }
    return nullptr;
}

static const SceneSkip* sceneSkipFor(uint64_t scene) {
    const SceneSkip* row = rowWithAction(scene, GET_ON_SKIP_ACTION_TASK);
    return row ? row : rowWithAction(scene, GET_ON_SKIP_ACTION_END_ANIMATION);
}

static const SceneSkip* creditsSkipFor(uint64_t task) {
    return rowWithAction(task, GET_ON_SKIP_ACTION_STOP);
}

static const FrameSkip* frameSkipFor(uint64_t scene) {
    for (int i = 0; i < GET_ON_FRAME_SKIP_COUNT; ++i)
        if (global_frameTable[i].sceneId == scene) return &global_frameTable[i];
    return nullptr;
}

static const char* taskNameFor(uint64_t task) {
    for (int i = 0; i < GET_ON_SCENE_COUNT; ++i) {
        if (global_sceneTable[i].game != global_game) continue;
        if (global_sceneTable[i].targetId == task)
            return global_sceneTable[i].target;
        if (global_sceneTable[i].sceneId == task)
            return global_sceneTable[i].scene;
    }
    return "the task the game's own Skip Cinematic goes to";
}


static uint64_t global_currentTask = 0;

static uint64_t currentTaskNode(void) {
    uint64_t node = 0;
    GET_ON_GUARD_TRY {
        node = ((CurrentTaskFn)(global_moduleBase + GET_ON_CURRENT_TASK_NODE_RVA))(
            global_moduleBase + GET_ON_TASK_MANAGER_RVA);
    } GET_ON_GUARD_EXCEPT { node = 0; }
    return node;
}

static uint64_t nodeNamed(uint64_t name, int byName) {
    uint64_t node = 0;
    GET_ON_GUARD_TRY {
        const uint64_t graph = ((CurrentGraphFn)(global_moduleBase
                                                 + GET_ON_CURRENT_GRAPH_RVA))(
            global_moduleBase + GET_ON_TASK_MANAGER_RVA);
        if (graph)
            node = ((FindNodeFn)(global_moduleBase + GET_ON_FIND_NODE_RVA))(graph,
                                                                    name,
                                                                    byName);
    } GET_ON_GUARD_EXCEPT { node = 0; }
    return node;
}

static uint64_t currentCinematicProcess(void) {
    uint64_t manager = 0;
    if (!readQword(global_moduleBase + GET_ON_CINEMATIC_MANAGER_RVA, &manager)
        || !manager)
        return 0;
    return objectOfHandle(manager + GET_ON_MANAGER_CINEMATIC, GET_ON_PROCESS_ID);
}

static uint64_t currentCinematicTaskNode(void) {
    const uint64_t process = currentCinematicProcess();
    if (!process) return 0;
    uint64_t taskFullName = 0;
    if (!readQword(process + GET_ON_CINEMATIC_TASK, &taskFullName) || !taskFullName)
        return 0;
    return nodeNamed(taskFullName, 0);
}

static uint64_t skipTheGameOffers(uint64_t* checkpoint) {
    uint64_t manager = 0, skipTo = 0, answer = 0, node = 0;
    unsigned char offered = 0;
    *checkpoint = 0;
    if (!global_currentTask) return 0;
    if (!readQword(global_moduleBase + GET_ON_CINEMATIC_MANAGER_RVA, &manager)
        || !manager)
        return 0;
    GET_ON_GUARD_TRY {
        offered = ((SkipOfferedFn)(global_moduleBase + GET_ON_SKIP_OFFERED_RVA))(
                      manager) & 1;
        if (offered)
            node = ((SkipTargetFn)(global_moduleBase + GET_ON_SKIP_TARGET_RVA))(
                manager, &skipTo, &answer);
    } GET_ON_GUARD_EXCEPT { offered = 0; node = 0; }
    if (!offered || !node) return 0;
    *checkpoint = answer;
    return node;
}

static uint64_t partOneMenuRoot(void) {
    const uint64_t object = objectOfHandle(global_moduleBase
                                           + GET_ON_MENU_ROOT_HANDLE_RVA, GET_ON_PROCESS_ID);
    if (!object) return 0;
    uint64_t root = 0;
    GET_ON_GUARD_TRY {
        root = ((AsMenuRootFn)(global_moduleBase + GET_ON_AS_MENU_ROOT_RVA))(object);
    } GET_ON_GUARD_EXCEPT { root = 0; }
    return root;
}

static int inGameMenuUp(void) {
    const uint64_t root = partOneMenuRoot();
    if (!root) return 0;
    unsigned char up = 0;
    GET_ON_GUARD_TRY {
        uint64_t table = 0, method = 0;
        if (readQword(root, &table)
            && readQword(table + GET_ON_MENU_ROOT_IN_MENU_SLOT, &method)
            && inCode(method))
            up = ((InMenuFn)method)(root, 0);
    } GET_ON_GUARD_EXCEPT { up = 0; }
    return up != 0;
}



#define GET_ON_CINEMATIC_STOP_AUDIO_RVA  0x024E5A80ull
#define GET_ON_CINEMATIC_ANIM_ENDED      0x52A
#define GET_ON_CINEMATIC_SEEK_RVA        0x024EBECCull
#define GET_ON_CINEMATIC_MASTER_RVA      0x024E6600ull
#define GET_ON_CINEMATIC_MASTER_HANDLE   0x298
#define GET_ON_MASTER_TIME               0x450
#define GET_ON_CINEMATIC_SEEK_PENDING    0x500
#define GET_ON_FRAME_SKIP_MARGIN         15

typedef void (*CinematicSeekFn)(uint64_t, float);
typedef uint64_t (*CinematicMasterFn)(uint64_t, const void*);
typedef void (*CinematicStopAudioFn)(uint64_t, char);

static int cinematicTime(uint64_t cinematic, float* time) {
    uint64_t master = 0;
    GET_ON_GUARD_TRY {
        master = ((CinematicMasterFn)(global_moduleBase + GET_ON_CINEMATIC_MASTER_RVA))(
            cinematic, (const void*)(uintptr_t)(cinematic
                                                + GET_ON_CINEMATIC_MASTER_HANDLE));
    } GET_ON_GUARD_EXCEPT { master = 0; }
    return master && readFloat(master + GET_ON_MASTER_TIME, time);
}

static uint64_t frameSkipCinematic(const FrameSkip* landing, float* frame) {
    *frame = 0.0f;
    const uint64_t cinematic = currentCinematicProcess();
    uint64_t playing = 0;
    float time = 0.0f, pending = 0.0f;
    if (!cinematic || !readQword(cinematic + GET_ON_CINEMATIC_NAME, &playing)
        || playing != landing->cinematicId || !cinematicTime(cinematic, &time))
        return 0;
    if (readFloat(cinematic + GET_ON_CINEMATIC_SEEK_PENDING, &pending)
        && pending > time && pending < 1.0e6f)
        time = pending;
    *frame = time * 30.0f;
    return cinematic;
}

static int frameSkipLanded(const FrameSkip* landing) {
    float frame = 0.0f;
    return frameSkipCinematic(landing, &frame)
        && frame >= landing->frame - (float)GET_ON_FRAME_SKIP_MARGIN;
}

static int stopCinematicAudio(uint64_t cinematic) {
    unsigned char ended = 0;
    readByte(cinematic + GET_ON_CINEMATIC_ANIM_ENDED, &ended);
    if (ended) writeByte(cinematic + GET_ON_CINEMATIC_ANIM_ENDED, 0);
    int ok = 1;
    GET_ON_GUARD_TRY {
        ((CinematicStopAudioFn)(global_moduleBase + GET_ON_CINEMATIC_STOP_AUDIO_RVA))(
            cinematic, 1);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    if (ended) writeByte(cinematic + GET_ON_CINEMATIC_ANIM_ENDED, ended);
    return ok;
}






#define GET_ON_MOVIE_STOP_SLOT         0x40
#define GET_ON_MOVIE_PLAYING_SLOT      0x70
#define GET_ON_MOVIE_TIME_SLOT         0x90
#define GET_ON_MOVIE_STARTED_SLOT      0xB8
#define GET_ON_MOVIE_TIME_AT           3
#define GET_ON_MOVIE_FIELD_LIMIT       0x10000
#define GET_ON_CREDITS_LEAST_SECONDS   5.0f

#define GET_ON_MOVIE_PLAYER_RVA        0x03560730ull
#define GET_ON_SAVE_MANAGER_RVA        0x04730880ull
#define GET_ON_SAVE_UNDER_WAY_RVA      0x0060B830ull

#define GET_ON_SAVE_SYSTEM_AT          3
#define GET_ON_SAVERS_FIRST_AT         15
#define GET_ON_SAVERS_STRIDE_AT        33

static const char* const movieStopOpening =
    "33 C0 66 C7 41 32 00 01 48 89 41 20 89 41 28 B0 01 C6 41 2F 00 C3";
static const char* const partOneMoviePlayingOpening =
    "48 85 D2 74 09 48 39 91 80 00 00 00 75 15 83 79 78 00 75 06 80 79 2C 00";
static const char* const partTwoMoviePlayingOpening =
    "8B 41 78 48 85 D2 74 1C 85 C0 74 09 48 39 91 80 00 00 00 74 18 80 79 2C";
static const char* const movieTimeOpening =
    "C5 FA 10 ?? ?? ?? 00 00 C5 ?? 57 ?? C5 F8 2F ?? C5 ?? C2 ?? 02 0F 93 C0";
static const char* const movieStartedOpening = "83 79 78 05 0F 94 C0 C3";
static const char* const saveUnderWayOpening =
    "48 83 B9 ?? ?? 00 00 00 74 21 33 C0 48 83 C1 ?? 8B 11 85 D2 74 05 83 FA "
    "07 7C 13 48 FF C0 48 81 C1 ?? ?? 00 00 48 83 F8 03 7C E5 32 C0 C3 B0 01 "
    "C3";

typedef unsigned char (*MovieStopFn)(uint64_t, uint64_t);
typedef unsigned char (*MoviePlayingFn)(uint64_t, uint64_t);
typedef unsigned char (*MovieStartedFn)(uint64_t);
typedef unsigned char (*SaveUnderWayFn)(uint64_t);

struct CreditsParts {
    uint64_t    playerPointer;
    const char* playingOpening;
    uint64_t    saveManager;
    uint64_t    saveUnderWay;
};

static CreditsParts global_creditsParts;
static int      global_creditsFound = 0;
static uint64_t global_creditsTable = 0;
static unsigned global_creditsTimeAt = 0;
static int      global_creditsRefused = 0;

static void fillPartOneCredits(void) {
    CreditsParts* c = &global_creditsParts;
    c->playerPointer = global_moduleBase + GET_ON_MOVIE_PLAYER_RVA;
    c->playingOpening = partOneMoviePlayingOpening;
    c->saveManager = global_moduleBase + GET_ON_SAVE_MANAGER_RVA;
    c->saveUnderWay = global_moduleBase + GET_ON_SAVE_UNDER_WAY_RVA;
    global_creditsFound = codeMatches(c->saveUnderWay, saveUnderWayOpening);
    if (!global_creditsFound)
        writeLog("CREDITS the game's test for a save under way is not what "
                 "Let's Get On With It expects, so the skip key does not end "
                 "the credits");
}

static uint64_t slotOpening(uint64_t table, unsigned slot, const char* opening) {
    uint64_t method = 0;
    if (!readQword(table + slot, &method) || !codeMatches(method, opening))
        return 0;
    return method;
}

static uint64_t creditsPlayer(void) {
    if (!global_creditsFound || global_creditsRefused) return 0;
    uint64_t player = 0, table = 0;
    if (!readQword(global_creditsParts.playerPointer, &player) || !player
        || !readQword(player, &table) || !inModule(table))
        return 0;
    if (table == global_creditsTable) return player;
    const uint64_t timeRead = slotOpening(table, GET_ON_MOVIE_TIME_SLOT,
                                          movieTimeOpening);
    unsigned char operandForm = 0;
    unsigned at = 0;
    if (!slotOpening(table, GET_ON_MOVIE_STOP_SLOT, movieStopOpening)
        || !slotOpening(table, GET_ON_MOVIE_PLAYING_SLOT,
                        global_creditsParts.playingOpening)
        || !slotOpening(table, GET_ON_MOVIE_STARTED_SLOT, movieStartedOpening)
        || !timeRead || !codeByte(timeRead + GET_ON_MOVIE_TIME_AT, &operandForm)
        || (operandForm & 0xC7) != 0x81
        || !codeDword(timeRead + GET_ON_MOVIE_TIME_AT + 1, &at) || !at || (at & 3)
        || at >= GET_ON_MOVIE_FIELD_LIMIT) {
        global_creditsRefused = 1;
        writeLog("CREDITS the movie player's methods are not what Let's Get "
                 "On With It expects, so the skip key does not end the "
                 "credits");
        return 0;
    }
    global_creditsTimeAt = at;
    global_creditsTable = table;
    return player;
}

static int moviePlays(uint64_t player, uint64_t movie) {
    uint64_t table = 0, started = 0, playing = 0;
    unsigned char ok = 0;
    if (!readQword(player, &table)
        || !readQword(table + GET_ON_MOVIE_STARTED_SLOT, &started)
        || !readQword(table + GET_ON_MOVIE_PLAYING_SLOT, &playing))
        return 0;
    GET_ON_GUARD_TRY {
        ok = ((MovieStartedFn)started)(player)
          && ((MoviePlayingFn)playing)(player, movie);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok != 0;
}

static const SceneSkip* creditsSkipPlaying(void) {
    const uint64_t player = creditsPlayer();
    if (!player) return nullptr;
    for (int i = 0; i < GET_ON_SCENE_COUNT; ++i) {
        const SceneSkip* row = &global_sceneTable[i];
        if (row->game == global_game && row->action == GET_ON_SKIP_ACTION_STOP
            && row->byMovie && moviePlays(player, row->targetId))
            return row;
    }
    return nullptr;
}

static const SceneSkip* creditsSkipNow(uint64_t current) {
    const SceneSkip* row = current ? creditsSkipFor(current) : nullptr;
    return row ? row : creditsSkipPlaying();
}

static int creditsStoppable(const SceneSkip* row) {
    const uint64_t player = creditsPlayer();
    float played = 0.0f;
    if (!player || !moviePlays(player, row->targetId)
        || !readFloat(player + global_creditsTimeAt, &played)
        || !(played >= GET_ON_CREDITS_LEAST_SECONDS))
        return 0;
    unsigned char saving = 1;
    GET_ON_GUARD_TRY {
        saving = ((SaveUnderWayFn)global_creditsParts.saveUnderWay)(
            global_creditsParts.saveManager);
    } GET_ON_GUARD_EXCEPT { saving = 1; }
    return !saving;
}

static uint32_t global_skipsMade = 0;
static uint32_t global_lastHow = 0;
static uint64_t global_lastScene = 0;
static uint64_t global_lastTarget = 0;
static float    global_lastFrame = 0.0f;
static float    global_lastFrom = 0.0f;
static uint32_t global_lastFromPause = 0;
static float    global_lastTimeAdded = 0.0f;
static float    global_lastFadeAdded = 0.0f;

#define GET_ON_SKIP_BY_TABLE  1
#define GET_ON_SKIP_BY_GAME   2
#define GET_ON_SKIP_BY_MOVE   3
#define GET_ON_SKIP_BY_STOP   4

static int stopCreditsMovie(const SceneSkip* row) {
    const uint64_t player = creditsPlayer();
    uint64_t table = 0, stop = 0;
    unsigned char stopped = 0;
    if (player && readQword(player, &table)
        && readQword(table + GET_ON_MOVIE_STOP_SLOT, &stop)) {
        GET_ON_GUARD_TRY { stopped = ((MovieStopFn)stop)(player, 0); }
        GET_ON_GUARD_EXCEPT { stopped = 0; }
    }
    if (!stopped) {
        writeLog("SKIP the credits movie %s could not be stopped", row->target);
        return 0;
    }
    ++global_skipsMade;
    global_lastHow = GET_ON_SKIP_BY_STOP;
    global_lastScene = row->sceneId;
    global_lastTarget = row->targetId;
    global_lastFrame = global_lastFrom = 0.0f;
    global_lastFromPause = 0;
    global_lastTimeAdded = global_lastFadeAdded = 0.0f;
    return 1;
}



static int resolveSkip(uint64_t* scene, uint64_t* target, uint64_t* checkpoint,
                       int* cinematic, int* how, uint64_t* countedFrom) {
    uint64_t name = 0;
    *scene = *target = *checkpoint = *countedFrom = 0;
    *cinematic = 0;
    *how = 0;
    uint64_t current = 0;
    if (global_currentTask)
        readQword(global_currentTask + GET_ON_NODE_NAME, &current);
    const SceneSkip* credits = creditsSkipNow(current);
    if (credits) {
        *scene = credits->sceneId;
        if (!creditsStoppable(credits)) return 0;
        *target = credits->targetId;
        *how = GET_ON_SKIP_BY_STOP;
        return 1;
    }
    const uint64_t cineNode = currentCinematicTaskNode();
    if (cineNode && readQword(cineNode + GET_ON_NODE_NAME, &name) && name) {
        *cinematic = 1;
        const FrameSkip* landing = frameSkipFor(name);
        if (landing && landing->afterId && frameSkipLanded(landing)) {
            *countedFrom = name;
            name = landing->afterId;
        }
        *scene = name;
        const SceneSkip* listed = sceneSkipFor(name);
        if (listed) {
            *target = listed->targetId;
            *checkpoint = idOfName("default");
            *how = GET_ON_SKIP_BY_TABLE;
            return 1;
        }
        uint64_t answer = 0, offered = 0;
        const uint64_t node = skipTheGameOffers(&answer);
        if (node && readQword(node + GET_ON_NODE_NAME, &offered) && offered) {
            *target = offered;
            *checkpoint = answer ? answer : idOfName("default");
            *how = GET_ON_SKIP_BY_GAME;
            return 1;
        }
    }
    if (current) {
        if (!*scene) *scene = current;
        const SceneSkip* listed = sceneSkipFor(current);
        if (listed && listed->inGame) {
            *scene = current;
            *countedFrom = 0;
            *target = listed->targetId;
            *checkpoint = idOfName("default");
            *how = GET_ON_SKIP_BY_TABLE;
            return 1;
        }
    }
    return 0;
}

static float moveFrameFor(uint64_t scene, int cinematic) {
    if (!cinematic) return 0.0f;
    const FrameSkip* landing = frameSkipFor(scene);
    if (!landing) return 0.0f;
    float frame = 0.0f;
    if (!frameSkipCinematic(landing, &frame)
        || frame >= landing->frame - (float)GET_ON_FRAME_SKIP_MARGIN)
        return 0.0f;
    return landing->frame;
}

static const char* labelFor(uint64_t scene, int cinematic) {
    const SceneSkip* listed = sceneSkipFor(scene);
    if (!listed) listed = creditsSkipFor(scene);
    if (listed && listed->label) return listed->label;
    return cinematic ? "Skip Cinematic" : "Skip Scene";
}




#define GET_ON_GAME_INFO_RVA             0x06433100ull
#define GET_ON_GAME_INFO_SPEEDRUN_ON     0x477C
#define GET_ON_GAME_INFO_SPEEDRUN_TIME   0x4960
#define GET_ON_GAME_INFO_TIME_PLAYING    0x4958
#define GET_ON_GAME_TABLE_GAME_INFO      0
#define GET_ON_GAME_TABLE_INPUT          1
#define GET_ON_CINEMATIC_TIMER_STOPPED   0xC9
#define GET_ON_LANDING_FADE_LONGEST      3.0
#define GET_ON_LANDING_WAIT_MS           60000u

typedef uint64_t (*TableEntryFn)(unsigned);

static uint64_t global_gameInfoGetter = 0;
static unsigned global_speedrunTimeAt = GET_ON_GAME_INFO_SPEEDRUN_TIME;
static unsigned global_timePlayingAt = GET_ON_GAME_INFO_TIME_PLAYING;
static int      global_speedrunFound = 0;
static int      global_timePlayingFound = 0;

static const SceneSkip* global_markRow = nullptr;
static double   global_markChapter = 0.0;

static uint64_t  global_landingTarget = 0;
static int       global_landingStarted = 0;
static int       global_landingLooked = 0;
static ULONGLONG global_landingSince = 0;
static double    global_landingPlaying = 0.0;
static double    global_landingChapter = 0.0;
static double    global_landingStood = 0.0;

static int partTwoSpeedrunOn(void);

static uint64_t gameTableEntry(unsigned index) {
    uint64_t entry = 0;
    if (global_gameInfoGetter) {
        GET_ON_GUARD_TRY { entry = ((TableEntryFn)global_gameInfoGetter)(index); }
        GET_ON_GUARD_EXCEPT { entry = 0; }
    } else if (global_game == 1)
        readQword(global_moduleBase + GET_ON_GAME_INFO_RVA + 8ull * index, &entry);
    if (entry < GET_ON_SMALLEST_POINTER || entry > GET_ON_LARGEST_POINTER) return 0;
    return entry;
}

static uint64_t gameInfo(void) {
    return gameTableEntry(GET_ON_GAME_TABLE_GAME_INFO);
}

static int gameInfoDouble(unsigned at, double* out) {
    const uint64_t info = gameInfo();
    uint64_t bits = 0;
    if (!info || !readQword(info + at, &bits)) return 0;
    memcpy(out, &bits, sizeof(*out));
    return 1;
}

static int speedrunChapter(double* seconds) {
    return global_speedrunFound && gameInfoDouble(global_speedrunTimeAt, seconds);
}

static int setSpeedrunChapter(double seconds) {
    const uint64_t info = global_speedrunFound ? gameInfo() : 0;
    uint64_t bits = 0;
    memcpy(&bits, &seconds, sizeof(bits));
    return info && writeQword(info + global_speedrunTimeAt, bits);
}

static int speedrunModeOn(void) {
    if (global_game == 2) return partTwoSpeedrunOn();
    const uint64_t info = gameInfo();
    unsigned int on = 0;
    return info && readDword(info + GET_ON_GAME_INFO_SPEEDRUN_ON, &on) && on;
}

static void keepSpeedrunMark(const SceneSkip* row) {
    if (row && row->seconds <= 0.0) row = nullptr;
    if (!row && !global_markRow) return;
    double chapter = 0.0;
    if (!speedrunChapter(&chapter)) return;
    if (global_markRow && chapter + 0.0005 < global_markChapter)
        global_markRow = nullptr;
    if (row && row != global_markRow) {
        global_markRow = row;
        global_markChapter = chapter;
    }
}

static float speedrunJump(const SceneSkip* row) {
    const SceneSkip* marked = global_markRow;
    global_markRow = nullptr;
    global_landingTarget = 0;
    global_lastFadeAdded = 0.0f;
    if (!row || marked != row || !speedrunModeOn()) return 0.0f;
    double chapter = 0.0;
    if (!speedrunChapter(&chapter)) return 0.0f;
    if (row->action == GET_ON_SKIP_ACTION_TASK && !row->landsInFade
        && global_timePlayingFound) {
        global_landingStarted = global_landingLooked = 0;
        global_landingSince = GetTickCount64();
        global_landingStood = 0.0;
        global_landingTarget = row->targetId;
    }
    const double left = row->seconds - (chapter - global_markChapter);
    if (left <= 0.0) return 0.0f;
    if (!setSpeedrunChapter(chapter + left)) {
        writeLog("SPEEDRUN the speedrun timer could not be given the %.3f s "
                 "the skip left out", left);
        return 0.0f;
    }
    return (float)left;
}


#define GET_ON_SKIP_TICKS 2

static uint64_t global_skipToFunction = 0;
static int      global_skipKeyWasDown = 0;
static int      global_skipTicks = -1;
static uint64_t global_skipNode = 0;
static uint64_t global_skipTarget = 0;
static uint64_t global_skipCheckpoint = 0;

static uint32_t global_pendingHow = 0;
static uint64_t global_pendingScene = 0;
static uint32_t global_pendingFromPause = 0;

static volatile LONG global_pauseOffer = 0;
static volatile LONG global_pauseSkipAsked = 0;

static int keyIsDown(int key) {
    unsigned char state = 0;
    if (key <= 0 || key > 0xFF
        || !readByte(global_moduleBase + GET_ON_KEYBOARD_STATE_RVA + (uint64_t)key,
                     &state))
        return 0;
    return (state & 0x80) != 0;
}

static int skipKeyDown(void) {
    const int key = global_set.key;
    if (key <= 0 || key > 0xFF) return 0;
    if (global_game == 2) return (GetAsyncKeyState(key) & 0x8000) != 0;
    return keyIsDown(key);
}

struct PadParts {
    unsigned joypad;
    unsigned held;
    unsigned index;
    unsigned source;
    unsigned inputInUse;
    uint64_t iconText;
};

#define GET_ON_PAD_JOYPAD_INDEX       2

#define GET_ON_PART_ONE_JOYPAD        0x4DA0
#define GET_ON_PART_ONE_PAD_HELD      0x130
#define GET_ON_PART_ONE_PAD_INDEX     0x140
#define GET_ON_PART_ONE_PAD_SOURCE    0x144
#define GET_ON_PART_ONE_INPUT_IN_USE  0x530
#define GET_ON_PAD_ICON_TEXT_RVA      0x020E0D74ull

#define GET_ON_PART_TWO_PAD_HELD      0x138

static PadParts global_padParts;
static int      global_padFound = 0;
static int      global_padLayout = 0;
static int      global_skipPadWasDown = 0;

static const char* const partOnePadIconOpening =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 "
    "48 8B 1D";

static void fillPartOnePad(void) {
    PadParts* p = &global_padParts;
    p->joypad = GET_ON_PART_ONE_JOYPAD;
    p->held = GET_ON_PART_ONE_PAD_HELD;
    p->index = GET_ON_PART_ONE_PAD_INDEX;
    p->source = GET_ON_PART_ONE_PAD_SOURCE;
    p->inputInUse = GET_ON_PART_ONE_INPUT_IN_USE;
    p->iconText = codeMatches(global_moduleBase + GET_ON_PAD_ICON_TEXT_RVA,
                              partOnePadIconOpening)
                      ? global_moduleBase + GET_ON_PAD_ICON_TEXT_RVA : 0;
    global_padFound = 1;
}

static uint64_t padJoypad(void) {
    if (!global_padFound || global_padLayout < 0) return 0;
    const uint64_t input = gameTableEntry(GET_ON_GAME_TABLE_INPUT);
    if (!input) return 0;
    const uint64_t joypad = input + global_padParts.joypad;
    if (!global_padLayout) {
        unsigned number = 0;
        unsigned char from = 0xFF;
        if (!readDword(joypad + global_padParts.index, &number)
            || !readByte(joypad + global_padParts.source, &from))
            return 0;
        global_padLayout = number == GET_ON_PAD_JOYPAD_INDEX && from == 0 ? 1 : -1;
        if (global_padLayout < 0) {
            writeLog("PAD the game's joypad 2 is not laid out as Let's Get On "
                     "With It expects (its index %u, its source %u), so the "
                     "controller button makes no skips", number,
                     (unsigned)from);
            return 0;
        }
    }
    return joypad;
}

static uint64_t padButtonsHeld(void) {
    const uint64_t joypad = padJoypad();
    uint64_t held = 0;
    if (!joypad || !readQword(joypad + global_padParts.held, &held)) return 0;
    return held;
}

static int controllerInUse(void) {
    if (!global_padFound) return 0;
    const uint64_t input = gameTableEntry(GET_ON_GAME_TABLE_INPUT);
    unsigned inUse = 1;
    return input && readDword(input + global_padParts.inputInUse, &inUse)
        && inUse == 0;
}

static int skipPressed(void) {
    if (!gameWindowInFront()) {
        global_skipKeyWasDown = global_skipPadWasDown = 1;
        return 0;
    }
    const int keyDown = skipKeyDown();
    const int padDown = global_set.padButton >= 0
        && (padButtonsHeld() & padButton[global_set.padButton].bit) != 0;
    const int pressed = (keyDown && !global_skipKeyWasDown)
                     || (padDown && !global_skipPadWasDown);
    global_skipKeyWasDown = keyDown;
    global_skipPadWasDown = padDown;
    return pressed;
}

static int skipToFrame(uint64_t scene) {
    const FrameSkip* landing = frameSkipFor(scene);
    if (!landing) return 0;
    float frame = 0.0f;
    const uint64_t cinematic = frameSkipCinematic(landing, &frame);
    if (!cinematic || frame >= landing->frame - (float)GET_ON_FRAME_SKIP_MARGIN)
        return 0;
    const float seconds = landing->frame / 30.0f;
    if (!stopCinematicAudio(cinematic))
        writeLog("SKIP the audio of %s could not be stopped before the move: "
                 "the call faulted", landing->cinematic);
    int ok = 1;
    GET_ON_GUARD_TRY {
        ((CinematicSeekFn)(global_moduleBase + GET_ON_CINEMATIC_SEEK_RVA))(cinematic,
                                                                    seconds);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    float pending = 0.0f;
    readFloat(cinematic + GET_ON_CINEMATIC_SEEK_PENDING, &pending);
    if (!ok || pending != seconds)
        writeLog("SKIP %s could not be moved to frame %.0f: %s",
                 landing->cinematic, landing->frame,
                 !ok ? "the call faulted" : "the cinematic did not take the time");
    else {
        ++global_skipsMade;
        global_lastHow = GET_ON_SKIP_BY_MOVE;
        global_lastScene = scene;
        global_lastTarget = 0;
        global_lastFrame = landing->frame;
        global_lastFrom = frame;
        global_lastFromPause = 0;
        global_lastTimeAdded = global_lastFadeAdded = 0.0f;
    }
    return 1;
}

static void skipWhenAsked(void) {
    if (global_skipTicks > 0) {
        --global_skipTicks;
        return;
    }
    if (global_skipTicks == 0) {
        global_skipTicks = -1;
        unsigned char skipped = 0;
        GET_ON_GUARD_TRY {
            skipped = ((SkipToFn)global_skipToFunction)(global_skipNode,
                                                        global_skipCheckpoint);
        } GET_ON_GUARD_EXCEPT { skipped = 0; }
        if (!skipped) {
            writeLog("SKIP the game refused to play the skip's target, %s, "
                     "from its checkpoint", taskNameFor(global_skipTarget));
            global_markRow = nullptr;
            return;
        }
        global_lastTimeAdded = speedrunJump(
            global_pendingHow == GET_ON_SKIP_BY_TABLE ? sceneSkipFor(global_pendingScene)
                                                       : nullptr);
        ++global_skipsMade;
        global_lastHow = global_pendingHow;
        global_lastScene = global_pendingScene;
        global_lastTarget = global_skipTarget;
        global_lastFrame = global_lastFrom = 0.0f;
        global_lastFromPause = global_pendingFromPause;
        return;
    }

    const int pressed = skipPressed();
    const int confirmed = InterlockedExchange(&global_pauseSkipAsked, 0) != 0;
    if (!confirmed && (!pressed || !keyOn() || inGameMenuUp())) return;

    uint64_t scene = 0, target = 0, checkpoint = 0, countedFrom = 0;
    int cinematic = 0, how = 0;
    if (!resolveSkip(&scene, &target, &checkpoint, &cinematic, &how,
                     &countedFrom))
        return;
    if (confirmed && (how != GET_ON_SKIP_BY_TABLE || cinematic)) return;

    if (how == GET_ON_SKIP_BY_STOP) {
        const SceneSkip* credits = creditsSkipFor(scene);
        if (credits) stopCreditsMovie(credits);
        return;
    }
    if (!global_skipToFunction) return;

    if (cinematic && skipToFrame(scene)) return;

    const uint64_t node = nodeNamed(target, 1);
    if (!node) {
        writeLog("SKIP the running task graph does not hold the skip's "
                 "target, %s", taskNameFor(target));
        return;
    }
    uint64_t fullName = 0;
    readQword(node + GET_ON_NODE_FULL_NAME, &fullName);
    if (cinematic) {
        BoxedValue skipTo = { fullName, 0, GET_ON_BOXED_NAME };
        BoxedValue atCheckpoint = { 0, 0, GET_ON_BOXED_NAME };
        BoxedValue none = { 0, 0, 0 };
        BoxedValue alsoNone = { 0, 0, 0 };
        int sent = 1;
        GET_ON_GUARD_TRY {
            ((BroadcastFn)(global_moduleBase + GET_ON_BROADCAST_EVENT_RVA))(
                global_moduleBase + GET_ON_STATE_SCRIPT_MANAGER_RVA,
                idOfName("cinematic-skip"), &skipTo, &atCheckpoint, &none,
                &alsoNone);
        } GET_ON_GUARD_EXCEPT { sent = 0; }
        if (!sent) {
            writeLog("SKIP the broadcast of cinematic-skip faulted, so no skip "
                     "is made");
            return;
        }
    }
    global_skipNode = node;
    global_skipTarget = target;
    global_skipCheckpoint = checkpoint ? checkpoint : idOfName("default");
    global_skipTicks = GET_ON_SKIP_TICKS;
    global_pendingHow = (uint32_t)how;
    global_pendingScene = scene;
    global_pendingFromPause = (uint32_t)confirmed;
}



#define GET_ON_PAUSE_OFFERED_ENTRY_RVA  0x0237E93Full
#define GET_ON_PAUSE_OFFERED_EXIT_RVA   0x0237E9B4ull
#define GET_ON_PAUSE_ROW_ASKS_RVA       0x01BFEC84ull
#define GET_ON_PAUSE_CONFIRMED_RVA      0x01C8679Dull
#define GET_ON_PART_TWO_RETURN_BELOW_R8  0x10
#define GET_ON_PART_TWO_TEXT_ID_AT       0x88

static const uint8_t pauseOfferedEntryBytes[] = {
    0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x20 };
static const uint8_t pauseOfferedExitBytes[] = { 0x48, 0x8B, 0x74, 0x24, 0x48 };
static const uint8_t pauseConfirmedBytes[] = { 0x4C, 0x8B, 0xF8, 0x48, 0x85, 0xC0 };
static const uint8_t partTwoOfferedEntryBytes[] = { 0x48, 0x89, 0x44, 0x24, 0x40 };
static const uint8_t partTwoOfferedExitBytes[] = { 0x48, 0x83, 0xC4, 0x20, 0x5F };
static const uint8_t partTwoConfirmedBytes[] = { 0x4C, 0x8B, 0xF0, 0x48, 0x85, 0xC0 };
static const uint8_t partTwoTextAnsweredBytes[] = { 0x48, 0x8B, 0x4C, 0x24, 0x50 };

struct PauseSite {
    uint64_t       address;
    const uint8_t* bytes;
    size_t         count;
};

struct PauseSites {
    PauseSite offeredEntry;
    PauseSite offeredExit;
    PauseSite confirmed;
    PauseSite textAnswered;
    uint64_t  rowAsks;
};

static PauseSites global_pauseSites;

static volatile LONG global_pauseRowAsker = 0;
static int           global_pauseHooked = 0;

static const char* global_pauseWords = nullptr;
static const char* global_pauseAsks = nullptr;

static int partTwoPauseOffer(const char** words, const char** asks);

static void updatePauseOffer(void) {
    const char* words = nullptr;
    const char* asks = nullptr;
    int offered = 0;
    if (global_game == 2)
        offered = partTwoPauseOffer(&words, &asks);
    else {
        uint64_t scene = 0, target = 0, checkpoint = 0, countedFrom = 0;
        int cinematic = 0, how = 0;
        offered = resolveSkip(&scene, &target, &checkpoint, &cinematic, &how,
                              &countedFrom)
               && how == GET_ON_SKIP_BY_TABLE && !cinematic;
        const SceneSkip* listed = offered ? sceneSkipFor(scene) : nullptr;
        words = offered ? labelFor(scene, 0) : nullptr;
        asks = listed ? listed->question : nullptr;
    }
    global_pauseWords = words;
    global_pauseAsks = asks;
    InterlockedExchange(&global_pauseOffer, offered);
}

static void updateSpeedrunMark(void) {
    uint64_t scene = 0, target = 0, checkpoint = 0, countedFrom = 0;
    int cinematic = 0, how = 0;
    const int offered = resolveSkip(&scene, &target, &checkpoint, &cinematic,
                                    &how, &countedFrom);
    keepSpeedrunMark(offered && how == GET_ON_SKIP_BY_TABLE ? sceneSkipFor(scene)
                                                             : nullptr);
}




#define GET_ON_TEXT_DB_RVA           0x0346B8C0ull
#define GET_ON_FIND_TEXT_RVA         0x0048E750ull
#define GET_ON_TEXT_ANSWERED_RVA     0x0048E87Cull
#define GET_ON_PAUSE_TEXT_ROOM       512

static const uint8_t textAnsweredBytes[] = {
    0x48, 0x8B, 0xBC, 0x24, 0x80, 0x00, 0x00, 0x00 };

typedef const char* (*FindTextFn)(uint64_t, uint64_t);

struct PauseText {
    const char*          name;
    uint64_t             id;
    char                 buffer[2][GET_ON_PAUSE_TEXT_ROOM];
    int                  next;
    const char* volatile answer;
};

static PauseText     global_pauseTitle = { "MENU_SKIPMOVIE", 0, { { 0 }, { 0 } }, 0,
                                           nullptr };
static PauseText     global_pauseQuestion = { "MENU_SKIP_CINEMATIC_CONFIRM", 0,
                                              { { 0 }, { 0 } }, 0, nullptr };
static volatile LONG global_pauseWordsOn = 0;
static int           global_textHooked = 0;
static const char*   global_pauseWordsFor = nullptr;
static const char*   global_pauseAsksFor = nullptr;
static int           global_pauseWordsFailed = 0;

static void textAnswered(void* registers, void*) {
    if (!global_pauseWordsOn) return;
    uint64_t id = 0;
    if (global_game == 2) {
        if (!readQword((uint64_t)(uintptr_t)registers
                           + 8ull * LOADER_REGISTER_COUNT + GET_ON_PART_TWO_TEXT_ID_AT,
                       &id))
            return;
    } else
        id = loaderHookRegister(registers, LOADER_REGISTER_RBX);
    const char* answer = id == global_pauseTitle.id ? global_pauseTitle.answer
                       : id == global_pauseQuestion.id ? global_pauseQuestion.answer
                       : nullptr;
    if (answer)
        loaderHookSetRegister(registers, LOADER_REGISTER_RAX, (uint64_t)(uintptr_t)answer);
}

static char* pauseTextBuffer(PauseText* t) {
    return t->buffer[t->next];
}

static void pauseTextMade(PauseText* t, int made) {
    t->answer = made ? t->buffer[t->next] : nullptr;
    if (made) t->next ^= 1;
}

static void promptNoun(const char* label, char* out, size_t room) {
    const char* at = label;
    if (_strnicmp(at, "Skip ", 5) == 0) at += 5;
    size_t n = 0;
    for (; *at && n + 1 < room; ++at)
        out[n++] = (char)tolower((unsigned char)*at);
    out[n] = 0;
}

static int replaceCinematic(const char* text, const char* noun, char* out,
                            size_t room) {
    static const char word[] = "cinematic";
    const size_t length = sizeof(word) - 1;
    size_t n = 0;
    int replaced = 0;
    for (const char* at = text; *at; ) {
        const int starts = at == text || !isalpha((unsigned char)at[-1]);
        if (starts && _strnicmp(at, word, length) == 0
            && !isalpha((unsigned char)at[length])) {
            const int allUpper = isupper((unsigned char)at[0])
                              && isupper((unsigned char)at[1]);
            const int firstUpper = isupper((unsigned char)at[0]);
            for (size_t k = 0; noun[k]; ++k) {
                if (n + 1 >= room) return 0;
                char c = noun[k];
                if (allUpper || (firstUpper && k == 0))
                    c = (char)toupper((unsigned char)c);
                out[n++] = c;
            }
            at += length;
            replaced = 1;
            continue;
        }
        if (n + 1 >= room) return 0;
        out[n++] = *at++;
    }
    out[n] = 0;
    return replaced;
}

static void makePauseWords(const char* label, const char* question) {
    char* title = pauseTextBuffer(&global_pauseTitle);
    size_t n = 0;
    for (const char* at = label; *at && n + 1 < GET_ON_PAUSE_TEXT_ROOM; ++at)
        title[n++] = (char)toupper((unsigned char)*at);
    title[n] = 0;
    pauseTextMade(&global_pauseTitle, n > 0);

    char* asked = pauseTextBuffer(&global_pauseQuestion);
    if (question && question[0]) {
        strncpy_s(asked, GET_ON_PAUSE_TEXT_ROOM, question, _TRUNCATE);
        pauseTextMade(&global_pauseQuestion, 1);
        return;
    }

    if (global_pauseWordsFailed || global_game != 1) {
        pauseTextMade(&global_pauseQuestion, 0);
        return;
    }
    char game[GET_ON_PAUSE_TEXT_ROOM];
    game[0] = 0;
    int ok = 1;
    GET_ON_GUARD_TRY {
        const char* found = ((FindTextFn)(global_moduleBase + GET_ON_FIND_TEXT_RVA))(
            global_moduleBase + GET_ON_TEXT_DB_RVA, global_pauseQuestion.id);
        if (found) strncpy_s(game, sizeof(game), found, _TRUNCATE);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    if (!ok) {
        global_pauseWordsFailed = 1;
        writeLog("PAUSE asking for the game's question for the skip box faulted, "
                 "so the box keeps the game's question");
        pauseTextMade(&global_pauseQuestion, 0);
        return;
    }
    char noun[64];
    promptNoun(label, noun, sizeof(noun));
    pauseTextMade(&global_pauseQuestion,
                  game[0] && noun[0]
                  && replaceCinematic(game, noun, asked, GET_ON_PAUSE_TEXT_ROOM));
}

static int sameWords(const char* a, const char* b) {
    if (!a || !b) return a == b;
    return a == b || strcmp(a, b) == 0;
}

static void keepPauseWords(void) {
    if (!global_pauseHooked || !global_textHooked) return;
    const char* wanted = global_pauseOffer ? global_pauseWords : nullptr;
    const char* asks = wanted ? global_pauseAsks : nullptr;
    if (!wanted) {
        InterlockedExchange(&global_pauseWordsOn, 0);
        global_pauseWordsFor = nullptr;
        global_pauseAsksFor = nullptr;
        return;
    }
    if (sameWords(wanted, global_pauseWordsFor)
        && sameWords(asks, global_pauseAsksFor))
        return;
    InterlockedExchange(&global_pauseWordsOn, 0);
    makePauseWords(wanted, asks);
    global_pauseWordsFor = wanted;
    global_pauseAsksFor = asks;
    InterlockedExchange(&global_pauseWordsOn, 1);
}

static void pauseOfferedEntry(void* registers, void*) {
    uint64_t returnTo = 0;
    const uint64_t at = global_game == 2
        ? loaderHookRegister(registers, LOADER_REGISTER_R8) - GET_ON_PART_TWO_RETURN_BELOW_R8
        : loaderHookRegister(registers, LOADER_REGISTER_RAX);
    if (!readQword(at, &returnTo)) return;
    const LONG me = (LONG)GetCurrentThreadId();
    if (returnTo == global_pauseSites.rowAsks)
        InterlockedExchange(&global_pauseRowAsker, me);
    else
        InterlockedCompareExchange(&global_pauseRowAsker, 0, me);
}

static void pauseOfferedExit(void* registers, void*) {
    const LONG me = (LONG)GetCurrentThreadId();
    if (InterlockedCompareExchange(&global_pauseRowAsker, 0, me) != me) return;
    if (!global_pauseOffer) return;
    const int which = global_game == 2 ? LOADER_REGISTER_RAX : LOADER_REGISTER_RBX;
    const uint64_t answer = loaderHookRegister(registers, which);
    if (!(answer & 0xFF))
        loaderHookSetRegister(registers, which, (answer & ~0xFFull) | 1);
}

static void pauseConfirmed(void* registers, void*) {
    if (loaderHookRegister(registers, LOADER_REGISTER_RAX)) return;
    if (global_pauseOffer) InterlockedExchange(&global_pauseSkipAsked, 1);
}

static int hookPauseMenu(const char* name, const char* what,
                         const PauseSite* site, LoaderHookCallback callback,
                         const char* without) {
    if (!site->address || !site->bytes
        || !codeHolds(site->address, site->bytes, site->count)) {
        writeLog("PAUSE the game's code %s is not what Let's Get On With It "
                 "expects, so %s", what, without);
        return 0;
    }
    if (!hookCode(name, site->address, callback)) {
        writeLog("PAUSE the loader refused the hook %s, so %s", what, without);
        return 0;
    }
    return 1;
}

static void fillPartOnePauseSites(void) {
    PauseSites* s = &global_pauseSites;
    s->offeredEntry = { global_moduleBase + GET_ON_PAUSE_OFFERED_ENTRY_RVA,
                        pauseOfferedEntryBytes,
                        sizeof(pauseOfferedEntryBytes) };
    s->offeredExit = { global_moduleBase + GET_ON_PAUSE_OFFERED_EXIT_RVA,
                       pauseOfferedExitBytes,
                       sizeof(pauseOfferedExitBytes) };
    s->confirmed = { global_moduleBase + GET_ON_PAUSE_CONFIRMED_RVA,
                     pauseConfirmedBytes,
                     sizeof(pauseConfirmedBytes) };
    s->textAnswered = { global_moduleBase + GET_ON_TEXT_ANSWERED_RVA,
                        textAnsweredBytes,
                        sizeof(textAnsweredBytes) };
    s->rowAsks = global_moduleBase + GET_ON_PAUSE_ROW_ASKS_RVA;
}

static void installPauseMenuSkip(void) {
    static const char* const noSkip = "the pause menu offers no skip of its own";
    const PauseSites* s = &global_pauseSites;
    if (!hookPauseMenu("get_on_pause_confirmed",
                       "where Yes in the pause menu's skip box is handled",
                       &s->confirmed, pauseConfirmed, noSkip))
        return;
    if (!hookPauseMenu("get_on_pause_offered_exit",
                       "where the game's Skip Cinematic test answers",
                       &s->offeredExit, pauseOfferedExit, noSkip))
        return;
    global_pauseHooked = hookPauseMenu("get_on_pause_offered_entry",
                                       "where the game's Skip Cinematic test "
                                       "begins",
                                       &s->offeredEntry, pauseOfferedEntry,
                                       noSkip);
    if (!global_pauseHooked) return;
    global_pauseTitle.id = idOfName(global_pauseTitle.name);
    global_pauseQuestion.id = idOfName(global_pauseQuestion.name);
    global_textHooked = hookPauseMenu("get_on_text_answered",
                                      "where the game's text lookup answers",
                                      &s->textAnswered, textAnswered,
                                      "the pause menu's skip keeps the game's "
                                      "words");
}


#define GET_ON_GET_OR_CREATE_CHILD_RVA   0x0254A1D8ull
#define GET_ON_ASSIGN_CATEGORY_RVA       0x025450FCull
#define GET_ON_KEY_ICON_TEXT_RVA         0x020E0EE4ull
#define GET_ON_ICON_BUILDER_TYPE_RVA     0x02C79208ull
#define GET_ON_FIRST_CHILD_OBJECT_RVA    0x02549FC0ull
#define GET_ON_NEXT_SIBLING_OBJECT_RVA   0x0254A190ull
#define GET_ON_WIDGET_FILE_ID            0x1A8
#define GET_ON_WIDGET_OWN_CATEGORIES     0x2E8
#define GET_ON_WIDGET_IS_VISIBLE_SLOT    0x320
#define GET_ON_WIDGET_SET_PROPERTY_SLOT  0x380
#define GET_ON_LAYOUT_RECT               0x248
#define GET_ON_TEXT_CLASS_RVA            0x02EB83D0ull
#define GET_ON_IMAGE_CLASS_RVA           0x02EB7F00ull
#define GET_ON_TITLE_CARDS_BIT           (1u << 21)

struct PromptParts {
    uint64_t getOrCreate;
    uint64_t assignCategory;
    uint64_t keyIconText;
    uint64_t builderClass;
    uint64_t firstChild;
    uint64_t nextSibling;
    unsigned widgetFileId;
    unsigned ownCategories;
    unsigned isVisibleSlot;
    unsigned setPropertySlot;
    unsigned layoutRect;
    uint64_t textClass;
    uint64_t imageClass;
    unsigned titleCards;
    uint64_t hudHandle;
    unsigned hudProcessId;
};

static PromptParts global_promptParts;
static int         global_promptPartsFound = 0;

static void fillPartOnePrompt(void) {
    PromptParts* p = &global_promptParts;
    p->getOrCreate = global_moduleBase + GET_ON_GET_OR_CREATE_CHILD_RVA;
    p->assignCategory = global_moduleBase + GET_ON_ASSIGN_CATEGORY_RVA;
    p->keyIconText = global_moduleBase + GET_ON_KEY_ICON_TEXT_RVA;
    p->builderClass = global_moduleBase + GET_ON_ICON_BUILDER_TYPE_RVA;
    p->firstChild = global_moduleBase + GET_ON_FIRST_CHILD_OBJECT_RVA;
    p->nextSibling = global_moduleBase + GET_ON_NEXT_SIBLING_OBJECT_RVA;
    p->widgetFileId = GET_ON_WIDGET_FILE_ID;
    p->ownCategories = GET_ON_WIDGET_OWN_CATEGORIES;
    p->isVisibleSlot = GET_ON_WIDGET_IS_VISIBLE_SLOT;
    p->setPropertySlot = GET_ON_WIDGET_SET_PROPERTY_SLOT;
    p->layoutRect = GET_ON_LAYOUT_RECT;
    p->textClass = global_moduleBase + GET_ON_TEXT_CLASS_RVA;
    p->imageClass = global_moduleBase + GET_ON_IMAGE_CLASS_RVA;
    p->titleCards = GET_ON_TITLE_CARDS_BIT;
    p->hudHandle = global_moduleBase + GET_ON_HUD_HANDLE_RVA;
    p->hudProcessId = GET_ON_PROCESS_ID;
    global_promptPartsFound = 1;
}

#define GET_ON_PROMPT_FILE_PREFIX        "lets-get-on-with-it/skip-prompt-"
#define GET_ON_PROMPT_NAME               "lets-get-on-with-it-skip-prompt"
#define GET_ON_PROMPT_DOCUMENT_ROOM      8192
#define GET_ON_PROMPT_REGISTER_TRIES     4
#define GET_ON_REGISTRAR_HOOK_NAME       "WidgetFile_Register"
#define GET_ON_PROMPT_FADE_IN_MS         500
#define GET_ON_PROMPT_FADE_OUT_MS        800
#define GET_ON_PROMPT_FAST_MS            2000
#define GET_ON_PROMPT_CHECK_MS           250
#define GET_ON_PROMPT_MAKE_GAP_MS        500
#define GET_ON_PROMPT_MAKE_GAP_MAX_MS    30000
#define GET_ON_PROMPT_MAX_FADE_STEP_MS   100
#define GET_ON_PROMPT_OFFER_GRACE_MS     1500
#define GET_ON_PROMPT_MEASURE_CHECKS     40
#define GET_ON_PROMPT_MAX_CHILDREN       4096
#define GET_ON_PROMPT_MARGIN_X           0.03f
#define GET_ON_PROMPT_MARGIN_Y           0.05f
#define GET_ON_READER_SEARCH_BACK        0x8000
#define GET_ON_MAX_READER_CALLERS        8

#define GET_ON_PHASE_HIDDEN              0
#define GET_ON_PHASE_IN                  1
#define GET_ON_PHASE_HELD                2
#define GET_ON_PHASE_OUT                 3
#define GET_ON_PHASE_GONE                4

typedef uint64_t (*WidgetStepFn)(uint64_t);
typedef uint64_t (*GetOrCreateChildFn)(uint64_t, const void*, const char*,
                                       const char*, uint64_t, uint64_t,
                                       uint64_t, uint64_t);
typedef void (*AssignCategoryFn)(uint64_t, unsigned);
typedef unsigned char (*WidgetAnswerFn)(uint64_t);
typedef void (*SetPropertyFn)(uint64_t, uint64_t, const BoxedValue*);
struct IconBuilder {
    uint64_t type;
    uint64_t capacity;
    uint64_t length;
    char     text[0x108];
};
typedef void (*KeyIconTextFn)(uint64_t, IconBuilder*, uint64_t);
typedef void (*ParseDocumentFn)(void*, const char*, uint64_t, void*);
typedef void (*RegisterWidgetFileFn)(void*, const char*, void*);

struct PromptFile {
    int           size;
    char          name[64];
    uint64_t      id;
    char          text[GET_ON_PROMPT_DOCUMENT_ROOM];
    int           length;
    volatile LONG registered;
    LONG          tries;
};

static PromptFile global_promptFiles[GET_ON_PROMPT_SIZES];
static PromptFile* volatile global_promptFileUsed = nullptr;
static volatile LONG global_promptFilesDone = 0;
static volatile LONG global_promptRegisterBusy = 0;
static int       global_promptFilesSaid = 0;
static uint64_t  global_parseDocument = 0;
static uint64_t  global_registerWidgetFile = 0;
static uint64_t  global_promptParseSlot[16];
static int       global_promptMakeFailed = 0;
static uint64_t  global_promptLive = 0;
static uint64_t  global_promptImage = 0;
static uint64_t  global_promptLabel = 0;
static uint64_t  global_promptProbe = 0;
static ULONGLONG global_promptLastMake = 0;
static unsigned  global_promptMakeGap = GET_ON_PROMPT_MAKE_GAP_MS;
static ULONGLONG global_promptNextCheck = 0;
static ULONGLONG global_promptFastUntil = 0;
static char      global_promptTexts[4][256];
static int       global_promptTextNext = 0;
static const char* global_promptTextNow = "";
static char      global_promptIcon[256];
static char      global_promptIconLarge[256];
static int       global_promptIconKey = -1;
static int       global_promptIconIsPath = 0;
static ULONGLONG global_promptPadAskAt = 0;
static int       global_promptIconMeasured = 0;
static int       global_promptIconChecks = 0;
static int       global_promptPhase = GET_ON_PHASE_HIDDEN;
static ULONGLONG global_promptPhaseMs = 0;
static ULONGLONG global_promptLastTick = 0;
static uint64_t  global_promptOffer = 0;
static uint64_t  global_promptLostOffer = 0;
static ULONGLONG global_promptLostAt = 0;
static int       global_promptLostPhase = GET_ON_PHASE_HIDDEN;
static float     global_promptAlpha = -1.0f;




#define GET_ON_PROMPT_GUID_ROOT    "46a9c1612b4d4e6798314c48f9142"
#define GET_ON_PROMPT_GUID_ICON    "3f1fe674d84540b1aa9dcd70eaec3"
#define GET_ON_PROMPT_GUID_LABEL   "a3595acff28e4ff192eb978d07883"
#define GET_ON_PROMPT_GUID_PROBE   "a6cdb856b69e47029461ea018746d"

static const char promptDocumentFormat[] =
    "{\"size\": [%.4f, %.4f], \"grid\": [100, 100], \"lang\": \"eng\", "
    "\"defaultEngineClass\": \"\", \"defaultScript\": \"\", \"fps\": 60.0, "
    "\"currentFrame\": 0.0, \"textTracking.x\": 0.0, \"textTracking.y\": 0.0, "
    "\"animation\": {\"labels\": []}, \"items\": ["
    "{\"animation\": {\"keyframes\": {}}, \"anchorMaxN.x\": 0.03, "
    "\"anchorMaxN.y\": 0.95, \"anchorMinN.x\": 0.03, \"anchorMinN.y\": 0.95, "
    "\"class\": \"Group\", \"color.a\": 255, \"depth\": 0.0, "
    "\"flowDirection\": \"Horizontal\", \"flowGridSize.x\": 0, "
    "\"flowGridSize.y\": 0, \"flowMargins.b\": 0.0, \"flowMargins.l\": 0.0, "
    "\"flowMargins.r\": 0.0, \"flowMargins.t\": 0.0, \"flowSpacing\": %.4f, "
    "\"focusable\": 0, \"guid\": \"" GET_ON_PROMPT_GUID_ROOT "%03x\", "
    "\"inheritAlpha\": 1, \"inheritRotation\": 1, \"inheritScale\": 1, "
    "\"inheritTint\": 0, \"isHoverable\": 0, \"isMaskInverted\": 0, "
    "\"isMaskOrClip\": 0, \"layoutMode\": \"Unspecified\", \"locked\": 0, "
    "\"name\": \"root\", \"noSpawn\": 0, \"parent\": null, \"pivotAs.x\": 0.0, "
    "\"pivotAs.y\": 0.0, \"pivotN.x\": 0.0, \"pivotN.y\": 1.0, "
    "\"rectSizeDelta.height\": %.4f, \"rectSizeDelta.width\": %.4f, "
    "\"resizeDirection\": \"AllDirections\", \"rotation\": 0.0, "
    "\"scale.x\": 1.0, \"scale.y\": 1.0, \"tint.blend\": 0.0, "
    "\"tint.end\": 4294967295, \"tint.start\": 4294967295, \"visible\": 0}, "
    "{\"animation\": {\"keyframes\": {}}, \"alignH\": 2, \"alignV\": 1, "
    "\"anchorMaxN.x\": 0.0, \"anchorMaxN.y\": 1.0, \"anchorMinN.x\": 0.0, "
    "\"anchorMinN.y\": 0.0, \"autoSize\": 0, "
    "\"brightnessAdjustId\": \"inspect-prompt-brightness\", "
    "\"brightnessSettingsId\": \"button-mash-rect-size\", \"class\": \"Image\", "
    "\"color.a\": 255, \"depth\": 0.0, \"effect\": \"SoftOutline\", "
    "\"explicitSize\": 0, \"focusable\": 0, "
    "\"guid\": \"" GET_ON_PROMPT_GUID_ICON "%03x\", \"inheritAlpha\": 1, "
    "\"inheritRotation\": 1, \"inheritScale\": 1, \"inheritTint\": 0, "
    "\"isHoverable\": 0, \"isMaskInverted\": 0, \"isMaskOrClip\": 0, "
    "\"layoutMode\": \"Unspecified\", \"locked\": 0, \"name\": \"icon\", "
    "\"noSpawn\": 0, \"parent\": \"" GET_ON_PROMPT_GUID_ROOT "%03x\", \"path\": \"\", "
    "\"pivotAs.x\": %.4f, \"pivotAs.y\": 0.0, \"pivotN.x\": 0.5, "
    "\"pivotN.y\": 0.5, \"rasterSize.height\": 0.0, \"rasterSize.width\": 0.0, "
    "\"rectSizeDelta.height\": 0.0, \"rectSizeDelta.width\": %.4f, "
    "\"rotation\": 0.0, \"scale.x\": 1.0, \"scale.y\": 1.0, "
    "\"scaleMode\": \"StretchAspect\", "
    "\"slices\": [0.328125, 0.328125, 0.328125, 0.328125], "
    "\"tint.blend\": 0.0, "
    "\"tint.end\": \"t2-white\", \"tint.start\": \"t2-white\", \"visible\": 1}, "
    "{\"animation\": {\"keyframes\": {}}, \"alignH\": 0, \"alignV\": 2, "
    "\"anchorMaxN.x\": 0.0, \"anchorMaxN.y\": 1.0, \"anchorMinN.x\": 0.0, "
    "\"anchorMinN.y\": 0.0, \"autoSize\": 1, \"autoSizeMode\": \"Horizontal\", "
    "\"brightnessAdjustId\": \"inspect-prompt-brightness\", "
    "\"brightnessSettingsId\": \"drop-shadow-rect-size\", \"cipherId\": \"\", "
    "\"class\": \"Text\", \"color.a\": 255, \"depth\": 1.0, "
    "\"effect\": \"SoftOutline\", \"faceId\": \"Default\", \"focusable\": 0, "
    "\"guid\": \"" GET_ON_PROMPT_GUID_LABEL "%03x\", \"inheritAlpha\": 1, "
    "\"inheritRotation\": 1, \"inheritScale\": 1, \"inheritTint\": 0, "
    "\"isHoverable\": 0, \"isMaskInverted\": 0, \"isMaskOrClip\": 0, "
    "\"layoutMode\": \"Unspecified\", \"locked\": 0, \"multiline\": 0, "
    "\"name\": \"label\", \"noSpawn\": 0, "
    "\"parent\": \"" GET_ON_PROMPT_GUID_ROOT "%03x\", \"pivotAs.x\": %.4f, "
    "\"pivotAs.y\": 0.0, \"pivotN.x\": 0.0, \"pivotN.y\": 0.5, "
    "\"pointSize\": %d, \"rectSizeDelta.height\": 0.0, "
    "\"rectSizeDelta.width\": %.4f, \"rotation\": 0.0, \"scale.x\": 1.0, "
    "\"scale.y\": 1.0, \"text\": \"\", "
    "\"tint.blend\": 0.0, \"tint.end\": \"t2-white\", "
    "\"tint.start\": \"t2-white\", \"tracking.x\": 0.0, \"tracking.y\": 0.0, "
    "\"visible\": 1}, "
    "{\"animation\": {\"keyframes\": {}}, \"alignH\": 2, \"alignV\": 1, "
    "\"anchorMaxN.x\": 0.0, \"anchorMaxN.y\": 0.5, \"anchorMinN.x\": 0.0, "
    "\"anchorMinN.y\": 0.5, \"autoSize\": 1, \"class\": \"Image\", "
    "\"color.a\": 0, \"depth\": 2.0, \"explicitSize\": 0, \"focusable\": 0, "
    "\"guid\": \"" GET_ON_PROMPT_GUID_PROBE "%03x\", \"inheritAlpha\": 1, "
    "\"inheritRotation\": 1, \"inheritScale\": 1, \"inheritTint\": 0, "
    "\"isHoverable\": 0, \"isMaskInverted\": 0, \"isMaskOrClip\": 0, "
    "\"layoutMode\": \"Exclude\", \"locked\": 0, \"name\": \"probe\", "
    "\"noSpawn\": 0, \"parent\": \"" GET_ON_PROMPT_GUID_ROOT "%03x\", \"path\": \"\", "
    "\"pivotAs.x\": 0.0, \"pivotAs.y\": 0.0, \"pivotN.x\": 0.0, "
    "\"pivotN.y\": 0.5, \"rasterSize.height\": 0.0, \"rasterSize.width\": 0.0, "
    "\"rectSizeDelta.height\": 0.0, \"rectSizeDelta.width\": 0.0, "
    "\"rotation\": 0.0, \"scale.x\": 1.0, \"scale.y\": 1.0, "
    "\"scaleMode\": \"Original\", "
    "\"slices\": [0.328125, 0.328125, 0.328125, 0.328125], "
    "\"tint.blend\": 0.0, \"tint.end\": 4294967295, "
    "\"tint.start\": 4294967295, \"visible\": 1}"
    "]}";

static int writePromptDocument(char* out, size_t room, int size) {
    const double f = (double)size / 100.0;
    const double height = 64.0 * f, width = 600.0 * f;
    const double iconWidth = 54.0 * f;
    const double spacing = 15.0 * f;
    const int points = (int)(41.0 * f + 0.5);
    const unsigned tail = (unsigned)size & 0xFFFu;
    const int written = _snprintf_s(out, room, _TRUNCATE,
        promptDocumentFormat,
        width, height,
        spacing, tail, height, width,
        tail, tail, iconWidth / 2.0, iconWidth,
        tail, tail, iconWidth + spacing, points, 400.0 * f,
        tail, tail);
    return written > 0 ? written : 0;
}

static PromptFile* promptFileFor(int size) {
    for (int i = 0; i < GET_ON_PROMPT_SIZES; ++i)
        if (global_promptFiles[i].size == size) return &global_promptFiles[i];
    return nullptr;
}


static uint64_t soleCallSite(uint64_t target) {
    if (!global_textBase || !global_textSize || !target) return 0;
    const uint8_t* text = (const uint8_t*)global_textBase;
    uint64_t found = 0;
    int count = 0;
    for (uint64_t i = 0; i + 5 <= global_textSize; ++i) {
        if (text[i] != 0xE8) continue;
        int32_t relative = 0;
        memcpy(&relative, text + i + 1, 4);
        const uint64_t site = global_textBase + i;
        if ((uint64_t)((int64_t)site + 5 + relative) != target) continue;
        if (++count > 1) return 0;
        found = site;
    }
    return count == 1 ? found : 0;
}

static uint64_t functionStartBefore(uint64_t site) {
    for (uint64_t at = site; at > global_textBase + 2; --at) {
        unsigned char one = 0, two = 0;
        if (!readByte(at - 1, &one) || !readByte(at - 2, &two)) return 0;
        if (one == 0xCC && two == 0xCC) return at;
        if (site - at > GET_ON_READER_SEARCH_BACK) return 0;
    }
    return 0;
}

static uint64_t findWidgetFileReader(void) {
    const uint64_t animations = loaderFindFunction(
        "Gui2::WidgetFile::LoadAnimations", loadAnimationsSignature);
    const uint64_t site = animations ? soleCallSite(animations) : 0;
    return site ? functionStartBefore(site) : 0;
}

static uint64_t findWidgetFileRegistrar(uint64_t reader) {
    if (!global_textBase || !global_textSize || !reader) return 0;
    uint64_t starts[GET_ON_MAX_READER_CALLERS];
    int counts[GET_ON_MAX_READER_CALLERS], found = 0;
    const uint8_t* text = (const uint8_t*)global_textBase;
    for (uint64_t i = 0; i + 5 <= global_textSize; ++i) {
        if (text[i] != 0xE8) continue;
        int32_t relative = 0;
        memcpy(&relative, text + i + 1, 4);
        const uint64_t site = global_textBase + i;
        if ((uint64_t)((int64_t)site + 5 + relative) != reader) continue;
        const uint64_t start = functionStartBefore(site);
        if (!start) continue;
        int at = 0;
        while (at < found && starts[at] != start) ++at;
        if (at == found) {
            if (found >= GET_ON_MAX_READER_CALLERS) continue;
            starts[found] = start;
            counts[found++] = 0;
        }
        ++counts[at];
    }
    int chosen = -1, twice = 0;
    for (int k = 0; k < found; ++k)
        if (counts[k] >= 2) { chosen = k; ++twice; }
    return twice == 1 ? starts[chosen] : 0;
}

static uint64_t engineMemoryScope(void) {
    const uint64_t block = __readgsqword(0x20);
    uint64_t first = 0, scope = 0;
    if (!block || !readQword(block, &first) || !first) return 0;
    if (!readQword(first + 0x38, &scope)) return 0;
    return scope;
}

static void registerNextPromptFile(uint64_t table) {
    PromptFile* file = nullptr;
    PromptFile* used = global_promptFileUsed;
    if (used && !used->registered && used->tries < GET_ON_PROMPT_REGISTER_TRIES)
        file = used;
    for (int i = 0; i < GET_ON_PROMPT_SIZES && !file; ++i)
        if (!global_promptFiles[i].registered
            && global_promptFiles[i].tries < GET_ON_PROMPT_REGISTER_TRIES)
            file = &global_promptFiles[i];
    if (!file) return;
    ++file->tries;

    if (!engineMemoryScope()) return;
    if (!global_registerWidgetFile)
        global_registerWidgetFile = loaderHookTrampoline(GET_ON_REGISTRAR_HOOK_NAME);
    if (!global_registerWidgetFile) {
        file->tries = GET_ON_PROMPT_REGISTER_TRIES;
        return;
    }

    memset(global_promptParseSlot, 0, sizeof(global_promptParseSlot));
    int ok = 1;
    GET_ON_GUARD_TRY {
        ((ParseDocumentFn)global_parseDocument)(global_promptParseSlot,
                                                file->text,
                                                (uint64_t)file->length, nullptr);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    const uint64_t document = global_promptParseSlot[0];
    if (!ok || !document) {
        if (file->tries >= GET_ON_PROMPT_REGISTER_TRIES)
            writeLog("PROMPT the widget file %s could not be parsed (%s)",
                     file->name, ok ? "it parsed to nothing"
                                    : "jdom::ParseData faulted");
        return;
    }
    ok = 1;
    GET_ON_GUARD_TRY {
        ((RegisterWidgetFileFn)global_registerWidgetFile)(
            (void*)table, file->name, (void*)document);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    if (!ok) {
        if (file->tries >= GET_ON_PROMPT_REGISTER_TRIES)
            writeLog("PROMPT the widget file %s faulted in the registrar",
                     file->name);
        return;
    }
    InterlockedExchange(&file->registered, 1);
}

static void promptRegistrarHook(void* registers, void* user) {
    (void)user;
    if (global_promptFilesDone) return;
    if (InterlockedCompareExchange(&global_promptRegisterBusy, 1, 0) != 0)
        return;
    registerNextPromptFile(loaderHookRegister(registers, LOADER_REGISTER_RCX));
    int waiting = 0;
    for (int i = 0; i < GET_ON_PROMPT_SIZES; ++i)
        if (!global_promptFiles[i].registered
            && global_promptFiles[i].tries < GET_ON_PROMPT_REGISTER_TRIES)
            ++waiting;
    if (!waiting) InterlockedExchange(&global_promptFilesDone, 1);
    InterlockedExchange(&global_promptRegisterBusy, 0);
}

static int installPromptFiles(void) {
    for (int i = 0; i < GET_ON_PROMPT_SIZES; ++i) {
        PromptFile* file = &global_promptFiles[i];
        file->size = GET_ON_PROMPT_SIZE_LEAST + i * GET_ON_PROMPT_SIZE_STEP;
        sprintf_s(file->name, "%s%d", GET_ON_PROMPT_FILE_PREFIX, file->size);
        file->id = idOfName(file->name);
        file->length = writePromptDocument(file->text, sizeof(file->text),
                                           file->size);
        file->registered = 0;
        file->tries = file->length ? 0 : GET_ON_PROMPT_REGISTER_TRIES;
        if (!file->length)
            writeLog("PROMPT the widget file %s does not fit in %d bytes",
                     file->name, GET_ON_PROMPT_DOCUMENT_ROOM);
    }
    global_promptFileUsed = promptFileFor(global_set.size);

    global_parseDocument = loaderFindFunction("jdom::ParseData",
                                              parseDataSignature);
    const uint64_t reader = global_parseDocument ? findWidgetFileReader() : 0;
    const uint64_t registrar = reader ? findWidgetFileRegistrar(reader) : 0;
    if (!global_parseDocument || !registrar
        || !hookCode(GET_ON_REGISTRAR_HOOK_NAME, registrar,
                     promptRegistrarHook)) {
        writeLog("PROMPT %s, so the prompt's widget files cannot be registered "
                 "and no prompt is shown; the skip key still skips",
                 !global_parseDocument ? "jdom::ParseData was not found"
                 : !reader ? "the widget file reader was not found"
                 : !registrar ? "the widget file registrar could not be told "
                                "apart from the reader's other caller"
                 : "the loader refused the hook on the registrar");
        global_promptFilesDone = 1;
        for (int i = 0; i < GET_ON_PROMPT_SIZES; ++i)
            global_promptFiles[i].tries = GET_ON_PROMPT_REGISTER_TRIES;
        return 0;
    }
    global_registerWidgetFile = loaderHookTrampoline(GET_ON_REGISTRAR_HOOK_NAME);
    return 1;
}


static uint64_t firstChildObjectOf(uint64_t container) {
    if (container < GET_ON_SMALLEST_POINTER || !global_promptParts.firstChild)
        return 0;
    uint64_t answer = 0;
    GET_ON_GUARD_TRY {
        answer = ((WidgetStepFn)global_promptParts.firstChild)(container);
    } GET_ON_GUARD_EXCEPT { answer = 0; }
    return answer;
}

static uint64_t nextSiblingObjectOf(uint64_t child) {
    if (child < GET_ON_SMALLEST_POINTER || !global_promptParts.nextSibling) return 0;
    uint64_t answer = 0;
    GET_ON_GUARD_TRY {
        answer = ((WidgetStepFn)global_promptParts.nextSibling)(child);
    } GET_ON_GUARD_EXCEPT { answer = 0; }
    return answer;
}

static uint64_t hudRoot(void) {
    if (!global_promptParts.hudHandle) return 0;
    return objectOfHandle(global_promptParts.hudHandle,
                          global_promptParts.hudProcessId);
}


#define GET_ON_PARENT_INTERFACE   0
#define GET_ON_PARENT_MENU        1

static int global_promptParentKind = GET_ON_PARENT_INTERFACE;
static int global_promptNoMenuRootSaid = 0;

static uint64_t gameMenuRoot(void);
static int extrasCreditsPlaying(void);

static uint64_t promptParentOf(int kind) {
    return kind == GET_ON_PARENT_MENU ? gameMenuRoot() : hudRoot();
}

static uint64_t methodOf(uint64_t widget, unsigned slot) {
    uint64_t table = 0, m = 0;
    if (!readQword(widget, &table) || !table) return 0;
    if (!readQword(table + slot, &m) || !inCode(m)) return 0;
    return m;
}

static uint64_t classTableOf(uint64_t widget) {
    uint64_t table = 0;
    if (!readQword(widget, &table) || !table || !inModule(table)) return 0;
    return table;
}

static int widgetDrawn(uint64_t widget) {
    const uint64_t method = methodOf(widget, global_promptParts.isVisibleSlot);
    if (!method) return -1;
    int answer = -1;
    GET_ON_GUARD_TRY { answer = ((WidgetAnswerFn)method)(widget) ? 1 : 0; }
    GET_ON_GUARD_EXCEPT { answer = -1; }
    return answer;
}

static uint64_t widgetFileOf(uint64_t widget) {
    uint64_t file = 0;
    readQword(widget + global_promptParts.widgetFileId, &file);
    return file;
}

static uint64_t childMadeFrom(uint64_t parent, uint64_t file, int* several) {
    uint64_t match = 0;
    int matches = 0, n = 0;
    *several = 0;
    if (!file) return 0;
    for (uint64_t c = firstChildObjectOf(parent); c && n < GET_ON_PROMPT_MAX_CHILDREN;
         c = nextSiblingObjectOf(c), ++n)
        if (widgetFileOf(c) == file) { match = c; ++matches; }
    if (matches > 1) { *several = matches; return 0; }
    return match;
}

static void keepTitleCardsOnly(uint64_t live) {
    const PromptParts* p = &global_promptParts;
    unsigned own = 0;
    if (!readDword(live + p->ownCategories, &own) || own == p->titleCards)
        return;
    GET_ON_GUARD_TRY {
        ((AssignCategoryFn)p->assignCategory)(live, p->titleCards);
    } GET_ON_GUARD_EXCEPT {}
    unsigned now = 0;
    readDword(live + p->ownCategories, &now);
    if (now != p->titleCards)
        writeDword(live + p->ownCategories, p->titleCards);
}

static uint64_t propertyHash(const char* name) {
    uint64_t hash = 0xCBF29CE484222325ull;
    for (; *name; ++name) {
        hash ^= (uint64_t)(int64_t)(signed char)*name;
        hash *= 0x100000001B3ull;
    }
    return hash;
}

static int setProperty(uint64_t widget, const char* name,
                       const BoxedValue* value) {
    const uint64_t method =
        widget ? methodOf(widget, global_promptParts.setPropertySlot) : 0;
    if (!method) return 0;
    int ok = 1;
    GET_ON_GUARD_TRY { ((SetPropertyFn)method)(widget, propertyHash(name), value); }
    GET_ON_GUARD_EXCEPT { ok = 0; }
    return ok;
}

static int setFloatProperty(uint64_t widget, const char* name, float number) {
    BoxedValue value = { 0, 0, GET_ON_BOXED_FLOAT };
    memcpy(&value.value, &number, sizeof(number));
    return setProperty(widget, name, &value);
}

static int setBoolProperty(uint64_t widget, const char* name, int on) {
    BoxedValue value = { on ? 1ull : 0ull, 0, GET_ON_BOXED_BOOL };
    return setProperty(widget, name, &value);
}

static int setTextProperty(uint64_t widget, const char* name, const char* text) {
    BoxedValue value = { (uint64_t)(uintptr_t)text, 0, GET_ON_BOXED_STRING };
    return setProperty(widget, name, &value);
}


static const uint8_t gameCodeOfKey[256] = {
    0, 0, 0, 0, 0, 0, 0, 0,
    0xAB, 0x8F, 0, 0, 0, 0x99, 0, 0,
    0, 0, 0, 0xA9, 0, 0, 0, 0,
    0, 0, 0, 0x9C, 0, 0, 0, 0,
    0x20, 0xAD, 0xAE, 0xB0, 0xAF, 0xB1, 0xB3, 0xB2,
    0xB4, 0, 0, 0, 0, 0xAC, 0xAA, 0,
    0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0, 0, 0, 0, 0, 0,
    0, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
    0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F,
    0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56, 0x57,
    0x58, 0x59, 0x5A, 0, 0, 0, 0, 0,
    0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8C, 0x8A, 0, 0x8B, 0x8E, 0x8D,
    0x9D, 0x9E, 0x9F, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4,
    0xA5, 0xA6, 0xA7, 0xA8, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0x90, 0x91, 0x93, 0x94, 0x96, 0x97, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0x3B, 0x3D, 0x2C, 0x2D, 0x2E, 0x2F,
    0x60, 0xB7, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0x5B, 0x5C, 0x5D, 0x27, 0xB8,
    0, 0, 0xB9, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
};

static const char* keyName(int key, char* out, size_t size) {
    static const struct { int key; const char* name; } named[] = {
        { 0x01, "Left Mouse" }, { 0x02, "Right Mouse" }, { 0x04, "Middle Mouse" },
        { 0x05, "Mouse 4" }, { 0x06, "Mouse 5" },
        { 0x08, "Backspace" }, { 0x09, "Tab" }, { 0x0D, "Enter" },
        { 0x10, "Shift" }, { 0x11, "Ctrl" }, { 0x12, "Alt" }, { 0x13, "Pause" },
        { 0x14, "Caps Lock" }, { 0x1B, "Esc" }, { 0x20, "Space" },
        { 0x21, "Page Up" }, { 0x22, "Page Down" }, { 0x23, "End" },
        { 0x24, "Home" }, { 0x25, "Left" }, { 0x26, "Up" }, { 0x27, "Right" },
        { 0x28, "Down" }, { 0x2C, "Print Screen" }, { 0x2D, "Insert" },
        { 0x2E, "Delete" }, { 0x5B, "Left Windows" }, { 0x5C, "Right Windows" },
        { 0x5D, "Menu" }, { 0x6A, "Num *" }, { 0x6B, "Num +" }, { 0x6D, "Num -" },
        { 0x6E, "Num ." }, { 0x6F, "Num /" }, { 0x90, "Num Lock" },
        { 0x91, "Scroll Lock" }, { 0xA0, "Left Shift" }, { 0xA1, "Right Shift" },
        { 0xA2, "Left Ctrl" }, { 0xA3, "Right Ctrl" }, { 0xA4, "Left Alt" },
        { 0xA5, "Right Alt" }, { 0xBA, "; :" }, { 0xBB, "= +" }, { 0xBC, ", <" },
        { 0xBD, "- _" }, { 0xBE, ". >" }, { 0xBF, "/ ?" }, { 0xC0, "` ~" },
        { 0xDB, "[ {" }, { 0xDC, "\\ |" }, { 0xDD, "] }" }, { 0xDE, "' \"" },
    };
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); ++i)
        if (named[i].key == key) {
            strncpy_s(out, size, named[i].name, _TRUNCATE);
            return out;
        }
    if ((key >= 0x30 && key <= 0x39) || (key >= 0x41 && key <= 0x5A))
        sprintf_s(out, size, "%c", key);
    else if (key >= 0x60 && key <= 0x69)
        sprintf_s(out, size, "Num %d", key - 0x60);
    else if (key >= 0x70 && key <= 0x87)
        sprintf_s(out, size, "F%d", key - 0x6F);
    else
        sprintf_s(out, size, "Key %02X", key);
    return out;
}

static void keyIconPath(uint8_t code, int large, char* out, size_t room) {
    out[0] = 0;
    if (!global_promptParts.keyIconText) return;
    IconBuilder builder;
    memset(&builder, 0, sizeof(builder));
    builder.type = global_promptParts.builderClass;
    builder.capacity = 0x100;
    int ok = 1;
    GET_ON_GUARD_TRY {
        ((KeyIconTextFn)global_promptParts.keyIconText)(
            (uint64_t)code, &builder, large ? 1ull : 0ull);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    builder.text[sizeof(builder.text) - 1] = 0;
    if (ok && builder.length < 0x100) strcpy_s(out, room, builder.text);
}

#define GET_ON_PROMPT_PAD_ICON     0x100
#define GET_ON_PROMPT_PAD_ASK_MS   2000

typedef void (*PadIconTextFn)(uint64_t, IconBuilder*, uint64_t, uint64_t);

static void padIconPath(int button, int large, char* out, size_t room) {
    out[0] = 0;
    if (!global_padParts.iconText || button < 0 || button >= GET_ON_PAD_BUTTON_COUNT)
        return;
    IconBuilder builder;
    memset(&builder, 0, sizeof(builder));
    builder.type = global_promptParts.builderClass;
    builder.capacity = 0x100;
    int ok = 1;
    GET_ON_GUARD_TRY {
        ((PadIconTextFn)global_padParts.iconText)(
            padButton[button].bit, &builder, large ? 1ull : 0ull, 0);
    } GET_ON_GUARD_EXCEPT { ok = 0; }
    builder.text[sizeof(builder.text) - 1] = 0;
    if (ok && builder.length < 0x100) strcpy_s(out, room, builder.text);
}

static int promptIconWanted(void) {
    if (global_set.padButton >= 0 && (!global_set.key || controllerInUse()))
        return GET_ON_PROMPT_PAD_ICON + global_set.padButton;
    return global_set.key;
}

static int skipIconChanged(void) {
    const int wanted = promptIconWanted();
    if (wanted != global_promptIconKey) return 1;
    if (wanted < GET_ON_PROMPT_PAD_ICON) return 0;
    const ULONGLONG now = GetTickCount64();
    if (now < global_promptPadAskAt) return 0;
    global_promptPadAskAt = now + GET_ON_PROMPT_PAD_ASK_MS;
    char again[256];
    padIconPath(wanted - GET_ON_PROMPT_PAD_ICON, 0, again, sizeof(again));
    if (!strcmp(again, global_promptIcon)) return 0;
    global_promptIconKey = -1;
    return 1;
}

static void findSkipIcon(void) {
    const int wanted = promptIconWanted();
    if (global_promptIconKey == wanted) return;
    global_promptIconKey = wanted;
    global_promptIcon[0] = global_promptIconLarge[0] = 0;
    global_promptIconIsPath = 0;
    if (wanted >= GET_ON_PROMPT_PAD_ICON) {
        padIconPath(wanted - GET_ON_PROMPT_PAD_ICON, 0, global_promptIcon,
                    sizeof(global_promptIcon));
        padIconPath(wanted - GET_ON_PROMPT_PAD_ICON, 1, global_promptIconLarge,
                    sizeof(global_promptIconLarge));
        global_promptPadAskAt = GetTickCount64() + GET_ON_PROMPT_PAD_ASK_MS;
    } else {
        const int key = wanted;
        uint8_t code = key > 0 && key < 256 ? gameCodeOfKey[key] : 0;
        if (!code) return;
        if (code >= 0x41 && code <= 0x5A) code = (uint8_t)(code + 0x20);
        keyIconPath(code, 0, global_promptIcon, sizeof(global_promptIcon));
        keyIconPath(code, 1, global_promptIconLarge,
                    sizeof(global_promptIconLarge));
    }
    global_promptIconIsPath = global_promptIcon[0]
                              && strstr(global_promptIcon, ".svg")
                              && !strchr(global_promptIcon, '<')
                              && !strchr(global_promptIcon, '|');
    if (!strstr(global_promptIconLarge, "_large.svg"))
        global_promptIconLarge[0] = 0;
}


static void setAnchor(uint64_t prompt, const char* minName,
                      const char* maxName, float at) {
    if (at >= 0.5f) {
        setFloatProperty(prompt, maxName, at);
        setFloatProperty(prompt, minName, at);
    } else {
        setFloatProperty(prompt, minName, at);
        setFloatProperty(prompt, maxName, at);
    }
}

static void placeCorner(uint64_t prompt) {
    const int corner = global_set.corner;
    const int right = corner == 2 || corner == 4;
    const int bottom = corner == 3 || corner == 4;
    setAnchor(prompt, "anchorMinN.x", "anchorMaxN.x",
              right ? 1.0f - GET_ON_PROMPT_MARGIN_X : GET_ON_PROMPT_MARGIN_X);
    setAnchor(prompt, "anchorMinN.y", "anchorMaxN.y",
              bottom ? 1.0f - GET_ON_PROMPT_MARGIN_Y : GET_ON_PROMPT_MARGIN_Y);
    setFloatProperty(prompt, "pivotN.x", right ? 1.0f : 0.0f);
    setFloatProperty(prompt, "pivotN.y", bottom ? 1.0f : 0.0f);
    setFloatProperty(prompt, "pivotAs.x", 0.0f);
    setFloatProperty(prompt, "pivotAs.y", 0.0f);
}

static void findPromptParts(uint64_t prompt) {
    global_promptImage = global_promptLabel = global_promptProbe = 0;
    int n = 0;
    for (uint64_t part = firstChildObjectOf(prompt); part && n < 16;
         part = nextSiblingObjectOf(part), ++n) {
        const uint64_t table = classTableOf(part);
        if (!table) continue;
        if (table == global_promptParts.imageClass) {
            if (!global_promptImage) global_promptImage = part;
            else if (!global_promptProbe) global_promptProbe = part;
        } else if (table == global_promptParts.textClass && !global_promptLabel)
            global_promptLabel = part;
    }
}

static void showPromptText(const char* label) {
    char text[256];
    if (global_promptIcon[0] && !global_promptIconIsPath)
        sprintf_s(text, "%s %s", global_promptIcon, label);
    else if (!global_promptIcon[0]) {
        char keyText[48];
        const int button = global_promptIconKey - GET_ON_PROMPT_PAD_ICON;
        const char* name = button >= 0 && button < GET_ON_PAD_BUTTON_COUNT
            ? padButton[button].shown
            : keyName(global_set.key, keyText, sizeof(keyText));
        sprintf_s(text, "[%s] %s", name, label);
    } else
        strcpy_s(text, sizeof(text), label);
    if (!strcmp(text, global_promptTextNow)) return;
    char* keep = global_promptTexts[global_promptTextNext];
    global_promptTextNext = (global_promptTextNext + 1) % 4;
    strcpy_s(keep, sizeof(global_promptTexts[0]), text);
    if (setTextProperty(global_promptLabel, "value", keep))
        global_promptTextNow = keep;
}

static void setPromptAlpha(uint64_t prompt, float alpha) {
    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    if (alpha == global_promptAlpha) return;
    if (setFloatProperty(prompt, "fcolor.a", alpha)) global_promptAlpha = alpha;
}

static float promptAlphaNow(void) {
    const float opacity = (float)global_set.opacity / 100.0f;
    switch (global_promptPhase) {
    case GET_ON_PHASE_IN:
        return opacity * (float)global_promptPhaseMs / (float)GET_ON_PROMPT_FADE_IN_MS;
    case GET_ON_PHASE_HELD:
        return opacity;
    case GET_ON_PHASE_OUT:
        return opacity * (1.0f - (float)global_promptPhaseMs
                                 / (float)GET_ON_PROMPT_FADE_OUT_MS);
    default:
        return 0.0f;
    }
}

static int promptShowing(void) {
    return global_promptPhase == GET_ON_PHASE_IN || global_promptPhase == GET_ON_PHASE_HELD
        || global_promptPhase == GET_ON_PHASE_OUT;
}

static void setPromptIcon(void) {
    findSkipIcon();
    global_promptIconMeasured = 0;
    global_promptIconChecks = 0;
    if (!global_promptImage) return;
    if (global_promptIcon[0] && global_promptIconIsPath) {
        const char* picture = global_set.size > 100 && global_promptIconLarge[0]
                                  ? global_promptIconLarge : global_promptIcon;
        setTextProperty(global_promptImage, "value", picture);
        setBoolProperty(global_promptImage, "visible", 1);
        if (global_promptProbe)
            setTextProperty(global_promptProbe, "value", global_promptIcon);
    } else
        setBoolProperty(global_promptImage, "visible", 0);
}

static void measurePromptIcon(void) {
    if (global_promptIconMeasured || !global_promptImage || !global_promptProbe
        || !global_promptIconIsPath
        || global_promptIconChecks >= GET_ON_PROMPT_MEASURE_CHECKS)
        return;
    const uint64_t rect = global_promptProbe + global_promptParts.layoutRect;
    float width = 0.0f, height = 0.0f;
    if (!readFloat(rect + 8, &width) || !readFloat(rect + 12, &height))
        return;
    if (width < 1.0f || height < 1.0f) {
        ++global_promptIconChecks;
        return;
    }
    const float f = (float)global_set.size / 100.0f;
    setFloatProperty(global_promptImage, "rectSizeDelta.width", width * f);
    global_promptIconMeasured = 1;
}

static void applyPromptLook(uint64_t prompt) {
    placeCorner(prompt);
    setPromptIcon();
    global_promptTextNow = "";
    global_promptAlpha = -1.0f;
    setPromptAlpha(prompt, promptAlphaNow());
    setBoolProperty(prompt, "visible", promptShowing());
}

static uint64_t heldPrompt(void) {
    const uint64_t parent = promptParentOf(global_promptParentKind);
    const PromptFile* file = global_promptFileUsed;
    int several = 0;
    if (!global_promptLive || !parent || !file
        || childMadeFrom(parent, file->id, &several) != global_promptLive)
        return 0;
    return global_promptLive;
}

static void dropPrompt(void) {
    const uint64_t live = heldPrompt();
    if (live) {
        setPromptAlpha(live, 0.0f);
        setBoolProperty(live, "visible", 0);
    }
    global_promptLive = 0;
    global_promptImage = global_promptLabel = global_promptProbe = 0;
    global_promptPhase = GET_ON_PHASE_HIDDEN;
    global_promptOffer = 0;
}

static int partTwoPromptOffer(uint64_t* target, const char** label);

static int promptOffer(uint64_t* target, const char** label) {
    *target = 0;
    *label = "";
    if (global_partTwo) return partTwoPromptOffer(target, label);
    uint64_t scene = 0, checkpoint = 0, countedFrom = 0;
    int cinematic = 0, how = 0;
    if (!resolveSkip(&scene, target, &checkpoint, &cinematic, &how,
                     &countedFrom))
        return 0;
    *label = labelFor(scene, cinematic);
    return 1;
}

static void updatePrompt(uint64_t prompt) {
    uint64_t target = 0;
    const char* label = "";
    const int offered = promptOffer(&target, &label);
    const ULONGLONG now = GetTickCount64();
    if (!offered) {
        if (global_promptPhase != GET_ON_PHASE_HIDDEN) {
            setPromptAlpha(prompt, 0.0f);
            setBoolProperty(prompt, "visible", 0);
            global_promptLostOffer = global_promptOffer;
            global_promptLostAt = now;
            global_promptLostPhase = global_promptPhase;
            global_promptPhase = GET_ON_PHASE_HIDDEN;
            global_promptOffer = 0;
        }
        return;
    }
    const uint64_t offer = target ^ (idOfName(label) * 0x9E3779B97F4A7C15ull);
    showPromptText(label);
    if (offer == global_promptOffer) return;
    global_promptOffer = offer;
    if (offer == global_promptLostOffer
        && now - global_promptLostAt <= GET_ON_PROMPT_OFFER_GRACE_MS
        && global_promptLostPhase == GET_ON_PHASE_GONE) {
        global_promptPhase = GET_ON_PHASE_GONE;
        return;
    }
    global_promptPhase = GET_ON_PHASE_IN;
    global_promptPhaseMs = 0;
    global_promptLastTick = now;
    setPromptAlpha(prompt, 0.0f);
    setBoolProperty(prompt, "visible", 1);
}

static void makeSkipPrompt(uint64_t parent, int kind, ULONGLONG now) {
    const PromptFile* file = global_promptFileUsed;
    if (!file || !file->registered) {
        if (global_promptFilesDone && !global_promptFilesSaid) {
            global_promptFilesSaid = 1;
            writeLog("PROMPT the widget file %s was not registered, so no "
                     "prompt is shown at this size; the skip key still skips",
                     file ? file->name : "for the prompt's size");
        }
        return;
    }
    uint64_t name[3] = { idOfName(GET_ON_PROMPT_NAME), 0, 0 };
    uint64_t w = 0;
    GET_ON_GUARD_TRY {
        w = ((GetOrCreateChildFn)global_promptParts.getOrCreate)(
            parent, name, file->name, GET_ON_PROMPT_NAME, 0, 0, 0, 0);
    } GET_ON_GUARD_EXCEPT { w = 0; }
    global_promptLastMake = now;
    global_promptMakeGap = global_promptMakeGap * 2 > GET_ON_PROMPT_MAKE_GAP_MAX_MS
                               ? GET_ON_PROMPT_MAKE_GAP_MAX_MS
                               : global_promptMakeGap * 2;
    if (!w && !global_promptMakeFailed) {
        global_promptMakeFailed = 1;
        writeLog("PROMPT the prompt could not be made from %s under the %s; "
                 "it is tried again later", file->name,
                 kind == GET_ON_PARENT_MENU ? "menu root" : "interface root");
    }
    global_promptFastUntil = now + GET_ON_PROMPT_FAST_MS;
}

static void ensureSkipPrompt(void) {
    if (!global_promptPartsFound || !promptOn()) return;
    const ULONGLONG now = GetTickCount64();
    const int fast = !global_promptLive || now < global_promptFastUntil;
    if (!fast && now < global_promptNextCheck) return;
    global_promptNextCheck = now + GET_ON_PROMPT_CHECK_MS;

    const int kind = extrasCreditsPlaying() ? GET_ON_PARENT_MENU
                                            : GET_ON_PARENT_INTERFACE;
    if (kind != global_promptParentKind) {
        dropPrompt();
        global_promptParentKind = kind;
        global_promptMakeGap = GET_ON_PROMPT_MAKE_GAP_MS;
        global_promptLastMake = 0;
    }
    const uint64_t parent = promptParentOf(kind);
    const PromptFile* file = global_promptFileUsed;
    if (!parent && kind == GET_ON_PARENT_MENU && !global_promptNoMenuRootSaid) {
        global_promptNoMenuRootSaid = 1;
        writeLog("PROMPT the menu root (Menu2::RootGame) was not found, so no "
                 "prompt is shown during the credits started from Extras; the "
                 "skip key still ends them");
    }
    if (!parent || !file) return;

    int several = 0;
    const uint64_t live = childMadeFrom(parent, file->id, &several);
    if (several) {
        global_promptLive = 0;
        return;
    }
    if (!live) {
        global_promptLive = 0;
        if (now - global_promptLastMake >= global_promptMakeGap)
            makeSkipPrompt(parent, kind, now);
        return;
    }

    if (live != global_promptLive) {
        global_promptLive = live;
        global_promptMakeGap = GET_ON_PROMPT_MAKE_GAP_MS;
        global_promptFastUntil = now + GET_ON_PROMPT_FAST_MS;
        findPromptParts(live);
        applyPromptLook(live);
    } else {
        const uint64_t image = global_promptImage, label = global_promptLabel;
        const uint64_t probe = global_promptProbe;
        findPromptParts(live);
        const int iconChanged = skipIconChanged();
        if (image != global_promptImage || probe != global_promptProbe
            || iconChanged)
            setPromptIcon();
        if (label != global_promptLabel || iconChanged)
            global_promptTextNow = "";
    }
    keepTitleCardsOnly(live);
    updatePrompt(live);
    measurePromptIcon();
}

static void fadeSkipPrompt(void) {
    if (!global_promptPartsFound || !promptOn() || !global_promptLive
        || !promptShowing())
        return;
    const uint64_t parent = promptParentOf(global_promptParentKind);
    const PromptFile* file = global_promptFileUsed;
    int several = 0;
    if (!parent || !file || childMadeFrom(parent, file->id, &several)
                            != global_promptLive)
        return;
    const uint64_t live = global_promptLive;
    const ULONGLONG now = GetTickCount64();
    ULONGLONG step = now - global_promptLastTick;
    global_promptLastTick = now;
    if (step > GET_ON_PROMPT_MAX_FADE_STEP_MS) step = GET_ON_PROMPT_MAX_FADE_STEP_MS;
    if (widgetDrawn(live) != 1) return;
    global_promptPhaseMs += step;

    if (global_promptPhase == GET_ON_PHASE_IN
        && global_promptPhaseMs >= (ULONGLONG)GET_ON_PROMPT_FADE_IN_MS) {
        global_promptPhase = GET_ON_PHASE_HELD;
        global_promptPhaseMs = 0;
    } else if (global_promptPhase == GET_ON_PHASE_HELD
               && global_set.seconds <= GET_ON_PROMPT_LONGEST_SECONDS
               && global_promptPhaseMs
                  >= (ULONGLONG)global_set.seconds * 1000ull) {
        global_promptPhase = GET_ON_PHASE_OUT;
        global_promptPhaseMs = 0;
    } else if (global_promptPhase == GET_ON_PHASE_OUT
               && global_promptPhaseMs >= (ULONGLONG)GET_ON_PROMPT_FADE_OUT_MS) {
        global_promptPhase = GET_ON_PHASE_GONE;
        setPromptAlpha(live, 0.0f);
        setBoolProperty(live, "visible", 0);
        return;
    }
    setPromptAlpha(live, promptAlphaNow());
}



static void applySettings(const Settings* now) {
    const Settings was = global_set;
    global_set = *now;
    if (!global_promptPartsFound) return;
    const uint64_t live = heldPrompt();
    if (!live) global_promptLive = 0;

    if (!promptOn()) {
        dropPrompt();
        return;
    }
    if (now->size != was.size) {
        dropPrompt();
        global_promptFileUsed = promptFileFor(now->size);
        global_promptMakeGap = GET_ON_PROMPT_MAKE_GAP_MS;
        global_promptLastMake = 0;
        global_promptIconMeasured = 0;
        return;
    }
    if (!live) return;
    if (now->corner != was.corner) placeCorner(live);
    if (now->key != was.key || now->padButton != was.padButton) {
        setPromptIcon();
        global_promptTextNow = "";
    }
    if (now->opacity != was.opacity) {
        global_promptAlpha = -1.0f;
        setPromptAlpha(live, promptAlphaNow());
    }
}












#define GET_ON_PART_TWO_PATTERN_BYTES    160
#define GET_ON_PART_TWO_COUNTDOWN        2
#define GET_ON_PART_TWO_NO_COUNTDOWN     0xFFFFFFFFu
#define GET_ON_PART_TWO_WAIT_TICKS       120
#define GET_ON_COUNTDOWN_READ_BYTES      "41 8B 86"
#define GET_ON_PART_TWO_ROOT_SLOTS       256
#define GET_ON_PART_TWO_LARGEST_FIELD    0x1000000u
#define GET_ON_MODE_ENCOUNTER_SELECTION  1
#define GET_ON_MODE_CINEMATIC_SELECTION  2

static const char* const messageBoxSignature =
    "void __cdecl Menu2::RootGame::EventHandlerMessageBox(class Event &)";
static const char* const rootUpdateSignature =
    "void __cdecl Menu2::RootGame::PostRenderUpdate(void)";

static const char* const skipOfferedPattern =
    "48 89 5C 24 08 57 48 83 EC 20 33 C0 4C 8D 44 24 38 48 8D 54 24 40 "
    "?? ?? ?? ?? ?? 48 89 44 24 38 E8 ?? ?? ?? ?? 45 33 C0 48 8D 0D ?? ?? ?? "
    "?? 33 D2 48 8B F8 E8";
#define GET_ON_OFFERED_TARGET_AT         0x21
#define GET_ON_OFFERED_TASK_MANAGER_AT   0x2B

static const char* const yesHeadPattern =
    "33 F6 48 89 75 D0 48 89 75 E0 E8 ?? ?? ?? ?? 4C 8D 45 E0 48 8D 55 D0 "
    "48 8B C8 E8 ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? 0F 84 ?? ?? ?? ?? 8B 05 ?? ?? "
    "?? ?? 83 F8 01 75 ?? 48 8B 5D E0 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C "
    "8B C3 49 8B D6 48 8B C8 E8 ?? ?? ?? ?? 84 C0";
#define GET_ON_YES_GETTER_AT             0x0B
#define GET_ON_YES_TARGET_AT             0x1B
#define GET_ON_YES_MODE_AT               0x2D
#define GET_ON_YES_MODE_JUMP_AT          0x35
#define GET_ON_YES_TASK_MANAGER_AT       0x3D
#define GET_ON_YES_FIRST_GRAPH_AT        0x42
#define GET_ON_YES_SELECTION_ENDS_AT     0x50

static const char* const secondModePattern =
    "8B 05 ?? ?? ?? ?? 83 F8 02 75 ?? 48 8B 5D E0 48 8D 0D ?? ?? ?? ?? E8 ?? "
    "?? ?? ?? 4C 8B C3 49 8B D6 48 8B C8 E8 ?? ?? ?? ?? 84 C0";
#define GET_ON_MODE_MODE_AT              0x02
#define GET_ON_MODE_COMPARE              0x06
#define GET_ON_MODE_JUMP_AT              0x0A
#define GET_ON_MODE_TASK_MANAGER_AT      0x12
#define GET_ON_MODE_FIRST_GRAPH_AT       0x17
#define GET_ON_MODE_SELECTION_ENDS_AT    0x25

static const char* const speedrunPattern =
    "48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 49 8B D6 48 "
    "8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? C6 87 ?? ?? ?? "
    "?? 01";
#define GET_ON_SPEEDRUN_OBJECT_AT        0x03
#define GET_ON_SPEEDRUN_ON_AT            0x08
#define GET_ON_SPEEDRUN_ON_JUMP_AT       0x10
#define GET_ON_SPEEDRUN_OBJECT_AGAIN_AT  0x1A
#define GET_ON_SPEEDRUN_ENDS_AT          0x1F
#define GET_ON_SPEEDRUN_ENDS_JUMP_AT     0x27

static const char* const broadcastPattern =
    "89 74 24 3C 48 89 74 24 30 89 74 24 4C 48 89 74 24 40 C7 44 24 5C 07 00 "
    "00 00 48 8B 45 E0 48 89 44 24 50 C7 45 04 07 00 00 00 48 8B 45 D0 48 89 "
    "45 F8 48 BA E6 C5 36 D8 E8 E3 B2 05 48 8D 44 24 30 48 89 44 24 28 48 8D "
    "44 24 40 48 89 44 24 20 4C 8D 4C 24 50 4C 8D 45 F8 48 8D 0D ?? ?? ?? ?? "
    "E8 ?? ?? ?? ?? BA 02 00 00 00 89 97 ?? ?? ?? ??";
#define GET_ON_BROADCAST_MANAGER_AT      0x5C
#define GET_ON_BROADCAST_CALL_AT         0x61
#define GET_ON_BROADCAST_COUNTDOWN_AT    0x6C

static const char* const countdownPattern =
    "41 8B 86 ?? ?? ?? ?? 85 C0 0F 85 ?? ?? ?? ?? 41 C7 86 ?? ?? ?? ?? FF FF "
    "FF FF 48 89 BD ?? ?? ?? ?? 48 89 BD ?? ?? ?? ?? E8 ?? ?? ?? ?? 4C 8D 85 "
    "?? ?? ?? ?? 48 8D 95 ?? ?? ?? ?? 48 8B C8 E8";
#define GET_ON_COUNTDOWN_READ_AT         0x03
#define GET_ON_COUNTDOWN_IDLE_AT         0x12
#define GET_ON_COUNTDOWN_GETTER_AT       0x29
#define GET_ON_COUNTDOWN_TARGET_AT       0x3F

static const char* const skipToCallPattern =
    "48 8B 95 ?? ?? ?? ?? 48 B8 FE C5 20 86 16 A5 AD EB 48 85 D2 48 0F 44 D0 "
    "48 89 95 ?? ?? ?? ?? 48 8B CE E8 ?? ?? ?? ?? 84 C0";
#define GET_ON_SKIP_TO_CALL_AT           0x23

static const char* const hideInterfacePattern =
    "48 83 EC 28 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 D2 48 8B 08 4C 8B 81 ?? ?? "
    "?? ?? 48 8B C8 41 FF D0 84 C0 75 ?? E8 ?? ?? ?? ?? 45 33 C0 33 D2 48 8B "
    "C8 E8 ?? ?? ?? ?? 84 C0 75 ?? 48 8B 0D ?? ?? ?? ?? 48 8B 15 ?? ?? ?? ?? "
    "48 8B 01 FF 50 70 84 C0 74 ?? 48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 50 78 84 "
    "C0 75 ?? 33 D2 8D 4A 17 E8 ?? ?? ?? ?? BA D5 EF BF FF";
#define GET_ON_HIDE_MENU_ROOT_AT         0x0A
#define GET_ON_HIDE_IN_MENU_SLOT_AT      0x16
#define GET_ON_HIDE_GETTER_AT            0x25

static const char* const skipRowPattern =
    "80 3D ?? ?? ?? ?? 00 0F 85 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? "
    "?? ?? 84 C0 0F 85 ?? ?? ?? ?? E9";
#define GET_ON_ROW_BYTE_AT               0x02
#define GET_ON_ROW_HIDDEN_JUMP_AT        0x09
#define GET_ON_ROW_GETTER_AT             0x0E
#define GET_ON_ROW_OFFERED_AT            0x16
#define GET_ON_ROW_SHOWN_JUMP_AT         0x1E
#define GET_ON_ROW_HIDDEN_AGAIN_AT       0x23
#define GET_ON_ROW_ASKS_AT               0x1A
#define GET_ON_YES_CONFIRMED_AT          0x1F
static const char* const rowHiddenAnswer = "B0 01";
static const char* const rowShownAnswer = "32 C0";

static const char* const skipTargetOpening =
    "4C 8B DC 56 57 41 54 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 "
    "24 38";
static const char* const getterOpening =
    "48 83 EC 38 48 8B 05 ?? ?? ?? ?? 48 85 C0 0F 85";
#define GET_ON_GETTER_POINTER_AT         0x07
static const char* const firstGraphOpening =
    "48 81 C1 B0 00 00 00 48 8B 01 48 3B C1 75 03 33 C0 C3 48 8B 40 10 C3";
static const char* const selectionEndsOpening =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B E9 49 "
    "8B D8";
static const char* const speedrunOnOpening =
    "48 83 EC 28 33 D2 33 C9 E8 ?? ?? ?? ?? 8B 90 ?? ?? ?? ?? 83 EA 01";
static const char* const speedrunEndsOpening =
    "40 53 48 83 EC 20 48 8B DA 33 C9 33 D2 E8 ?? ?? ?? ?? 48 8D 4C 24 38 8B "
    "90";
static const char* const broadcastOpening =
    "48 89 5C 24 08 48 89 6C 24 10 56 57 41 54 41 56 41 57 48 81 EC 80 01 00 "
    "00";
static const char* const menuRootOpening =
    "48 83 EC 28 E8 ?? ?? ?? ?? 4C 8B C8 33 C0 4D 85 C9 74";

#define PART_TWO_EVENT_ENTRY     0x13
#define PART_TWO_DISPATCH_BYTES  0x100
static const char* const dispatchSignature =
    "void __cdecl SsManager::BroadcastEvent(class Process *,class Event &)";

static const char* const drainPattern =
    "48 83 EC 28 33 D2 8D 4A 13 E8 ?? ?? ?? ?? B2 01 48 8B C8 E8 ?? ?? ?? ?? "
    "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 D2 8D 4A 13 E8 ?? ?? ?? ?? 33 D2 "
    "48 8B C8 48 83 C4 28 E9 ?? ?? ?? ??";
#define DRAIN_ENTRY_AT           0x0A
#define DRAIN_SET_AT             0x14
#define DRAIN_QUEUE_AT           0x1B
#define DRAIN_ENTRY_AGAIN_AT     0x2A
#define DRAIN_SET_AGAIN_AT       0x38

static const char* const broadcastDispatchCall =
    "4C 8D 44 24 40 33 D2 48 8B CF E8";
#define BROADCAST_DISPATCH_AT    0xE3
#define DISPATCH_CALL_AT         0x0B

static const char* const dispatchQueuePattern =
    "33 D2 8D 4A 13 E8 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 84 C0 74 ?? 41 80 "
    "8E 2A 01 00 00 02 48 89 5C 24 40 89 5C 24 48 C5 F8 10 44 24 40 C5 F9 7F "
    "44 24 40 4C 8D 44 24 40 49 8B D6 48 8D 0D ?? ?? ?? ?? E8";
#define DISPATCH_ENTRY_AT        0x06
#define DISPATCH_TEST_AT         0x0E
#define DISPATCH_QUEUE_AT        0x3E

static const char* const eventEntryOpening =
    "8B C1 48 8D 0D ?? ?? ?? ?? 48 8B 04 C1 C3";
static const char* const deliverAtOnceOpening =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B6 F2 48 "
    "8B F9 4C 8D 0D ?? ?? ?? ?? 41 B8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 81 "
    "C1 80 01 00 00 E8 ?? ?? ?? ?? 0F B6 5F 06 40 88 77 06";
static const char* const queueTestOpening =
    "80 79 06 00 75 ?? 80 79 34 00 75 ?? B0 01 C3";

static const uint64_t eventEntryTouchedFrom = 0x06;
static const uint64_t eventEntryTouchedEnd = 0x194;

typedef uint64_t (*EventEntryFn)(unsigned);
typedef unsigned char (*DeliverAtOnceFn)(uint64_t, unsigned char);
typedef uint64_t (*FirstGraphFn)(uint64_t);
typedef unsigned char (*SelectionEndsFn)(uint64_t, uint64_t, uint64_t);
typedef unsigned char (*SpeedrunOnFn)(uint64_t);
typedef unsigned char (*SpeedrunEndsFn)(uint64_t, uint64_t);
typedef uint64_t (*MenuRootFn)(void);

struct PartTwoParts {
    uint64_t skipOffered;
    uint64_t skipTarget;
    uint64_t managerPointer;
    uint64_t taskManager;
    uint64_t modeWord;
    uint64_t firstGraph;
    uint64_t selectionEnds;
    uint64_t speedrunPointer;
    uint64_t speedrunOn;
    uint64_t speedrunEnds;
    uint64_t scriptManager;
    uint64_t broadcast;
    uint64_t menuRoot;
    uint64_t rootUpdate;
    uint64_t rowHidden;
    uint64_t countdownRead;
    uint64_t eventEntry;
    uint64_t deliverAtOnce;
    unsigned inMenuSlot;
    unsigned countdown;
    uint64_t skipTo;
    uint64_t rootUpdateLength;
    uint64_t confirmed;
    uint64_t rowAsks;
};

static PartTwoParts global_partTwoParts;
static uint64_t global_partTwoRootTable = 0;
static volatile LONG64 global_partTwoWaitRoot = 0;
static volatile LONG global_partTwoWaitAbandoned = 0;
static uint64_t global_partTwoWaitNode = 0;
static uint64_t global_partTwoWaitSkipTo = 0;
static uint64_t global_partTwoWaitCheckpoint = 0;
static int      global_partTwoWaitTicks = 0;
static int      global_partTwoSaid = 0;

#define GET_ON_SAID_ROOT         1
#define GET_ON_SAID_OFFER        2
#define GET_ON_SAID_TESTS        4
#define GET_ON_SAID_BROADCAST    8
#define GET_ON_SAID_COUNTDOWN    16
#define GET_ON_SAID_NOT_COUNTED  32
#define GET_ON_SAID_MENU         64
#define SAID_RESTORE     128

static int parsePattern(const char* text, uint8_t* bytes, uint8_t* care,
                        int room) {
    int length = 0;
    for (const char* at = text; *at; ) {
        while (*at == ' ') ++at;
        if (!*at) break;
        if (length >= room) return 0;
        if (at[0] == '?' && at[1] == '?') {
            bytes[length] = 0;
            care[length++] = 0;
            at += 2;
            continue;
        }
        char* stop = nullptr;
        const unsigned long value = strtoul(at, &stop, 16);
        if (!stop || stop == at || value > 0xFF) return 0;
        bytes[length] = (uint8_t)value;
        care[length++] = 1;
        at = stop;
    }
    return length && care[0] ? length : 0;
}

static int bytesMatch(const uint8_t* at, const uint8_t* bytes,
                      const uint8_t* care, int length) {
    for (int i = 0; i < length; ++i)
        if (care[i] && at[i] != bytes[i]) return 0;
    return 1;
}

static int codeMatches(uint64_t address, const char* pattern) {
    uint8_t bytes[GET_ON_PART_TWO_PATTERN_BYTES], care[GET_ON_PART_TWO_PATTERN_BYTES];
    const int length = parsePattern(pattern, bytes, care,
                                    GET_ON_PART_TWO_PATTERN_BYTES);
    if (!length || !inCode(address)
        || !inCode(address + (uint64_t)length - 1))
        return 0;
    int matched = 0;
    GET_ON_GUARD_TRY {
        matched = bytesMatchPassingJumps(address, bytes, care, length, 0) >= 0;
    } GET_ON_GUARD_EXCEPT { matched = 0; }
    return matched;
}

#define GET_ON_SEARCH_BYTES_LEAST 4
static int placesIn(uint64_t first, uint64_t length, const char* pattern,
                    uint64_t* found, int room) {
    uint8_t bytes[GET_ON_PART_TWO_PATTERN_BYTES], care[GET_ON_PART_TWO_PATTERN_BYTES];
    const int size = parsePattern(pattern, bytes, care, GET_ON_PART_TWO_PATTERN_BYTES);
    if (!size || !first || length < (uint64_t)size) return 0;
    if (!global_loaderJumpsListed) listLoaderJumps();
    int count = 0;
    GET_ON_GUARD_TRY {
        const uint64_t last = first + length - (uint64_t)size;
        int next = 0;
        for (uint64_t at = first; at <= last && count <= room; ) {
            const uint8_t* hit = (const uint8_t*)memchr(
                (const void*)(uintptr_t)at, bytes[0], (size_t)(last - at) + 1);
            if (!hit) break;
            const uint64_t place = (uint64_t)(uintptr_t)hit;
            while (next < global_loaderJumpCount
                   && global_loaderJumps[next].end <= place)
                ++next;
            const int nearJump = next < global_loaderJumpCount
                && global_loaderJumps[next].start < place + (uint64_t)size;
            if (nearJump ? bytesMatchPassingJumps(place, bytes, care, size, 1)
                               >= GET_ON_SEARCH_BYTES_LEAST
                         : bytesMatch(hit, bytes, care, size)) {
                if (count < room) found[count] = place;
                ++count;
            }
            at = place + 1;
        }
        for (int j = 0; j < global_loaderJumpCount && count <= room; ++j) {
            const LoaderJump* jump = &global_loaderJumps[j];
            for (uint64_t place = jump->start; place < jump->end && count <= room;
                 ++place) {
                if (place < first || place > last
                    || *(const uint8_t*)(uintptr_t)place == bytes[0]
                    || bytesMatchPassingJumps(place, bytes, care, size, 1)
                           < GET_ON_SEARCH_BYTES_LEAST)
                    continue;
                if (count < room) found[count] = place;
                ++count;
            }
        }
    } GET_ON_GUARD_EXCEPT { count = 0; }
    return count;
}

static uint64_t onlyPlaceIn(uint64_t first, uint64_t length,
                            const char* pattern) {
    uint64_t found = 0;
    return placesIn(first, length, pattern, &found, 1) == 1 ? found : 0;
}

static uint64_t displacementTarget(uint64_t at) {
    unsigned int word = 0;
    if (!at || !codeDword(at, &word)) return 0;
    return at + 4 + (uint64_t)(int64_t)(int32_t)word;
}

static uint64_t shortJumpTarget(uint64_t at) {
    unsigned char byte = 0;
    if (!at || !codeByte(at, &byte)) return 0;
    return at + 1 + (uint64_t)(int64_t)(int8_t)byte;
}

static int inData(uint64_t address) {
    return inModule(address) && !inCode(address);
}

static uint64_t functionNamed(const char* name, const char* signature,
                              uint64_t* length) {
    *length = 0;
    const uint64_t found = loaderFindFunction(name, signature);
    uint64_t entry = 0;
    GET_ON_GUARD_TRY { entry = found ? entryOfFunction(found) : 0; }
    GET_ON_GUARD_EXCEPT { entry = 0; }
    if (!entry) return 0;
    DWORD64 imageBase = 0;
    const PRUNTIME_FUNCTION part =
        RtlLookupFunctionEntry((DWORD64)entry, &imageBase, nullptr);
    if (!part || imageBase + part->BeginAddress != entry
        || part->EndAddress <= part->BeginAddress)
        return 0;
    *length = part->EndAddress - part->BeginAddress;
    return entry;
}

static int partTwoNotFound(const char* what) {
    writeLog("SKIP %s was not found in the game's code as Let's Get On With "
             "It expects it, so the skip key makes no skips", what);
    return 0;
}

static int findPartTwo(void) {
    static const char* const yesBranch =
        "the pause menu's Yes for Skip Cinematic, in "
        "Menu2::RootGame::EventHandlerMessageBox";
    PartTwoParts p;
    memset(&p, 0, sizeof(p));

    const uint64_t offered = onlyPlaceIn(global_textBase, global_textSize,
                                         skipOfferedPattern);
    if (!offered)
        return partTwoNotFound("the game's Skip Cinematic test (SkipOffered)");
    p.skipOffered = offered;
    p.skipTarget = displacementTarget(offered + GET_ON_OFFERED_TARGET_AT);
    if (!codeMatches(p.skipTarget, skipTargetOpening))
        return partTwoNotFound("the game's Skip Cinematic target (SkipTarget)");

    uint64_t length = 0;
    const uint64_t handler = functionNamed(
        "Menu2::RootGame::EventHandlerMessageBox", messageBoxSignature,
        &length);
    const uint64_t head = onlyPlaceIn(handler, length, yesHeadPattern);
    const uint64_t mode = onlyPlaceIn(handler, length, secondModePattern);
    const uint64_t speedrun = onlyPlaceIn(handler, length, speedrunPattern);
    const uint64_t broadcast = onlyPlaceIn(handler, length, broadcastPattern);
    if (!head || !mode || !speedrun || !broadcast
        || shortJumpTarget(head + GET_ON_YES_MODE_JUMP_AT) != mode + GET_ON_MODE_COMPARE
        || shortJumpTarget(mode + GET_ON_MODE_JUMP_AT) != speedrun
        || displacementTarget(speedrun + GET_ON_SPEEDRUN_ON_JUMP_AT) != broadcast
        || displacementTarget(speedrun + GET_ON_SPEEDRUN_ENDS_JUMP_AT) != broadcast)
        return partTwoNotFound(yesBranch);
    const uint64_t getter = displacementTarget(head + GET_ON_YES_GETTER_AT);
    p.taskManager = agreed(displacementTarget(offered + GET_ON_OFFERED_TASK_MANAGER_AT),
                           displacementTarget(head + GET_ON_YES_TASK_MANAGER_AT),
                           displacementTarget(mode + GET_ON_MODE_TASK_MANAGER_AT));
    p.modeWord = agreed(displacementTarget(head + GET_ON_YES_MODE_AT),
                        displacementTarget(mode + GET_ON_MODE_MODE_AT));
    p.firstGraph = displacementTarget(head + GET_ON_YES_FIRST_GRAPH_AT);
    p.selectionEnds = displacementTarget(head + GET_ON_YES_SELECTION_ENDS_AT);
    p.speedrunPointer = agreed(displacementTarget(speedrun + GET_ON_SPEEDRUN_OBJECT_AT),
                               displacementTarget(speedrun
                                                  + GET_ON_SPEEDRUN_OBJECT_AGAIN_AT));
    p.speedrunOn = displacementTarget(speedrun + GET_ON_SPEEDRUN_ON_AT);
    p.speedrunEnds = displacementTarget(speedrun + GET_ON_SPEEDRUN_ENDS_AT);
    p.scriptManager = displacementTarget(broadcast + GET_ON_BROADCAST_MANAGER_AT);
    p.broadcast = displacementTarget(broadcast + GET_ON_BROADCAST_CALL_AT);
    p.countdown = codeField(broadcast + GET_ON_BROADCAST_COUNTDOWN_AT);
    if (!p.taskManager || !p.modeWord || !p.speedrunPointer
        || displacementTarget(head + GET_ON_YES_TARGET_AT) != p.skipTarget
        || displacementTarget(mode + GET_ON_MODE_FIRST_GRAPH_AT) != p.firstGraph
        || displacementTarget(mode + GET_ON_MODE_SELECTION_ENDS_AT) != p.selectionEnds)
        return partTwoNotFound(yesBranch);
    if (!codeMatches(getter, getterOpening))
        return partTwoNotFound("the cinematic manager's getter");
    p.managerPointer = displacementTarget(getter + GET_ON_GETTER_POINTER_AT);
    p.confirmed = head + GET_ON_YES_CONFIRMED_AT;

    const uint64_t row = onlyPlaceIn(global_textBase, global_textSize,
                                     skipRowPattern);
    const uint64_t rowByte = row ? displacementTarget(row + GET_ON_ROW_BYTE_AT) : 0;
    const uint64_t hidden = row ? displacementTarget(row + GET_ON_ROW_HIDDEN_JUMP_AT) : 0;
    p.rowHidden = rowByte ? rowByte + 1 : 0;
    if (!row || displacementTarget(row + GET_ON_ROW_GETTER_AT) != getter
        || displacementTarget(row + GET_ON_ROW_OFFERED_AT) != p.skipOffered
        || displacementTarget(row + GET_ON_ROW_HIDDEN_AGAIN_AT) != hidden
        || !codeMatches(hidden, rowHiddenAnswer)
        || !codeMatches(displacementTarget(row + GET_ON_ROW_SHOWN_JUMP_AT),
                        rowShownAnswer)
        || !inData(p.rowHidden))
        return partTwoNotFound("the pause menu's test for its Skip Cinematic "
                               "row");
    p.rowAsks = row + GET_ON_ROW_ASKS_AT;
    if (!codeMatches(p.firstGraph, firstGraphOpening)
        || !codeMatches(p.selectionEnds, selectionEndsOpening))
        return partTwoNotFound("the game's test for the end of an encounter "
                               "or cinematic selection");
    if (!codeMatches(p.speedrunOn, speedrunOnOpening)
        || !codeMatches(p.speedrunEnds, speedrunEndsOpening))
        return partTwoNotFound("the game's test for the end of a speedrun");
    if (!codeMatches(p.broadcast, broadcastOpening))
        return partTwoNotFound("the game's broadcast of a state script event");

    static const char* const atOnce =
        "the game's delivery of a state script event at once";
    const uint64_t drain = onlyPlaceIn(global_textBase, global_textSize,
                                       drainPattern);
    if (!drain) return partTwoNotFound(atOnce);
    p.eventEntry = displacementTarget(drain + DRAIN_ENTRY_AT);
    p.deliverAtOnce = displacementTarget(drain + DRAIN_SET_AT);
    uint64_t dispatchLength = 0;
    const uint64_t dispatch = functionNamed("SsManager::BroadcastEvent",
                                            dispatchSignature, &dispatchLength);
    const uint64_t choice =
        dispatch && codeMatches(p.broadcast + BROADCAST_DISPATCH_AT,
                                broadcastDispatchCall)
        && displacementTarget(p.broadcast + BROADCAST_DISPATCH_AT
                              + DISPATCH_CALL_AT) == dispatch
            ? onlyPlaceIn(dispatch, PART_TWO_DISPATCH_BYTES, dispatchQueuePattern)
            : 0;
    const uint64_t queue = choice
        ? agreed(displacementTarget(drain + DRAIN_QUEUE_AT),
                 displacementTarget(choice + DISPATCH_QUEUE_AT))
        : 0;
    if (!choice
        || displacementTarget(drain + DRAIN_ENTRY_AGAIN_AT) != p.eventEntry
        || displacementTarget(drain + DRAIN_SET_AGAIN_AT) != p.deliverAtOnce
        || !inData(queue)
        || !codeMatches(p.eventEntry, eventEntryOpening)
        || !codeMatches(p.deliverAtOnce, deliverAtOnceOpening)
        || displacementTarget(choice + DISPATCH_ENTRY_AT) != p.eventEntry
        || !codeMatches(displacementTarget(choice + DISPATCH_TEST_AT),
                        queueTestOpening))
        return partTwoNotFound(atOnce);

    const uint64_t update = functionNamed("Menu2::RootGame::PostRenderUpdate",
                                          rootUpdateSignature, &length);
    const uint64_t count = onlyPlaceIn(update, length, countdownPattern);
    const uint64_t call = onlyPlaceIn(update, length, skipToCallPattern);
    uint64_t skipToLength = 0;
    const uint64_t skipTo = functionNamed("GameTaskSubnode::SkipTo",
                                          skipToSignature, &skipToLength);
    p.countdown = count ? (unsigned)agreed(p.countdown,
                                           codeField(count + GET_ON_COUNTDOWN_READ_AT),
                                           codeField(count + GET_ON_COUNTDOWN_IDLE_AT))
                        : 0;
    if (!count || !call || !skipTo || !p.countdown
        || displacementTarget(count + GET_ON_COUNTDOWN_GETTER_AT) != getter
        || displacementTarget(count + GET_ON_COUNTDOWN_TARGET_AT) != p.skipTarget
        || displacementTarget(call + GET_ON_SKIP_TO_CALL_AT) != skipTo
        || !codeMatches(count, GET_ON_COUNTDOWN_READ_BYTES))
        return partTwoNotFound("the skip countdown in "
                               "Menu2::RootGame::PostRenderUpdate");
    p.rootUpdate = update;
    p.rootUpdateLength = length;
    p.countdownRead = count;
    p.skipTo = skipTo;

    const uint64_t hide = onlyPlaceIn(global_textBase, global_textSize,
                                      hideInterfacePattern);
    p.menuRoot = hide ? displacementTarget(hide + GET_ON_HIDE_MENU_ROOT_AT) : 0;
    if (!hide || displacementTarget(hide + GET_ON_HIDE_GETTER_AT) != getter
        || !codeDword(hide + GET_ON_HIDE_IN_MENU_SLOT_AT, &p.inMenuSlot)
        || !p.inMenuSlot || (p.inMenuSlot & 7)
        || p.inMenuSlot >= GET_ON_PART_TWO_ROOT_SLOTS * 8
        || !codeMatches(p.menuRoot, menuRootOpening))
        return partTwoNotFound("the game's test for an in-game menu, and the "
                               "menu root (Menu2::RootGame)");

    if (!inData(p.managerPointer) || !inData(p.taskManager)
        || !inData(p.modeWord) || !inData(p.speedrunPointer)
        || !inData(p.scriptManager) || !p.countdown || (p.countdown & 3)
        || p.countdown >= GET_ON_PART_TWO_LARGEST_FIELD)
        return partTwoNotFound("the data the game's Skip Cinematic uses");
    global_partTwoParts = p;
    return 1;
}


static const char* const hudGetterPattern =
    "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 1B 8B 05 ?? ?? ?? ?? 85 C0 "
    "74 11 48 8B 51 08 48 85 D2 74 08 39 82 ?? 00 00 00 74 18 33 C9 E8 ?? ?? "
    "?? ?? 48 85 C0 75 0C 48 8D 0D";
#define HUD_HANDLE_AT            0x07
#define HUD_ID_AT                0x12
#define HUD_PROCESS_ID_AT        0x25
#define HUD_FAILURE_AT           0x3A
static const char* const hudFailureText = "Unable to spawn HUD2::Root!\n";

static const char* const lookPromptPattern =
    "48 B8 CA 5A 9A 22 72 0C 6C 91 4C 89 44 24 28 48 8D 54 24 40 44 88 44 24 "
    "20 48 8B CF 4C 89 44 24 50 4C 89 44 24 48 4C 8D 05 ?? ?? ?? ?? 48 89 44 "
    "24 40 E8";
#define LOOK_FILE_AT             0x29
#define LOOK_CALL_AT             0x33
static const char* const lookPromptFile = "hud-look-at/look-root";
static const char* const getOrCreateOpening =
    "40 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 88 00 00 00";

#define CHILD_SEARCH_AT          0x58
static const char* const childSearchPattern =
    "49 8B CF E8 ?? ?? ?? ?? 48 8B F0 48 85 C0 74 ?? 0F 1F 84 00 00 00 00 00 "
    "48 8B 06 48 8D 54 24 50 48 8B BE ?? ?? ?? ?? 48 8B CE FF 90 ?? ?? ?? ?? "
    "49 8B 06 48 39 44 24 50 75 ?? 49 8B 46 08 48 39 44 24 58 75 ?? 49 8B 46 "
    "10 48 39 44 24 60 75 ?? 48 85 DB 0F 84 ?? ?? ?? ?? 48 3B FB 0F 84 ?? ?? "
    "?? ?? 48 8B CE E8";
#define SEARCH_FIRST_CHILD_AT    0x04
#define SEARCH_FILE_ID_AT        0x23
#define SEARCH_NEXT_SIBLING_AT   0x66

static const char* const assignCategoryPattern =
    "44 8B 81 ?? ?? 00 00 41 8B C0 0B C2 89 81 ?? ?? 00 00 44 3B C0 74 07 80 "
    "89 ?? ?? 00 00 20 C3";
#define ASSIGN_OWN_AT            0x03
#define ASSIGN_OWN_AGAIN_AT      0x0E

static const char* const textClassPattern =
    "C6 83 B0 05 00 00 01 48 8D 05 ?? ?? ?? ?? 48 89 03 48 8D 05 ?? ?? ?? ?? "
    "48 89 83 C0 04 00 00 80 A3 B8 05 00 00 E0";
#define TEXT_CLASS_AT            0x0A
static const char* const imageClassPattern =
    "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 03 "
    "48 8D 05 ?? ?? ?? ?? 48 89 83 C0 04 00 00 33 C0 48 89 83 C8 04 00 00 89 "
    "83 D0 04 00 00 48 89 83 D8 04 00 00";
#define IMAGE_CLASS_AT           0x11

static const char* const isVisiblePattern =
    "48 89 5C 24 08 57 48 83 EC 20 F6 81 ?? ?? 00 00 10 48 8B D9 75 ?? 33 D2 "
    "8D 4A 17 E8";

static const char* const setFloatPattern =
    "C7 44 24 2C 06 00 00 00 89 74 24 24 FF 90 ?? ?? 00 00";
#define SET_FLOAT_SLOT_AT        0x0E
static const char* const imageSetterOpening =
    "40 53 48 83 EC 20 48 B8 EA 0C E8 30 94 FD E4 7C";

static const char* const layoutWidthPattern =
    "C5 FA 10 9B ?? ?? 00 00 C5 E2 5C C0 C5 FA 59 D4 C5 E2 5C E6 C5 F2 5F EA "
    "C5 DA 59 C7 C5 FA 58 CE C5 F2 5F DE C5 DA 5C D5 C5 E2 5D C2 C5 FA 11 44 "
    "24 20";
#define LAYOUT_WIDTH_AT          0x04

static const char* const iconMakerPattern =
    "48 8D 05 ?? ?? ?? ?? 48 89 44 24 20 48 C7 44 24 28 00 01 00 00 C6 44 24 "
    "38 00 48 C7 44 24 30 00 00 00 00 44 0F B6 C2 48 8D 54 24 20 E8";
#define MAKER_CLASS_AT           0x03
#define MAKER_WRITER_AT          0x2D
#define PROMPT_MAKERS            8
static const char* const keyIconWriterOpening =
    "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 48 8B FA "
    "45 0F B6 F0 48 8B D1 48 8D 4C 24 30 E8";

static const char* const cinematicMaskPattern =
    "BA D5 EF BF FF 41 B8 01 00 00 00 48 8B C8";
#define CINEMATIC_MASK_AT        0x01
#define PART_TWO_TITLE_CARDS_BIT (1u << 22)

#define PROMPT_FIELD_LIMIT       0x1000
#define PROMPT_TABLE_SLOTS       128

static int promptNotFound(const char* what) {
    writeLog("PROMPT %s was not found in the game's code as Let's Get On "
             "With It expects it, so no prompt is shown; the skip key still "
             "skips", what);
    return 0;
}

static int dataHoldsText(uint64_t address, const char* text) {
    const uint64_t length = strlen(text) + 1;
    if (!inData(address) || !inData(address + length - 1)) return 0;
    int same = 0;
    GET_ON_GUARD_TRY {
        same = memcmp((const void*)(uintptr_t)address, text,
                      (size_t)length) == 0;
    } GET_ON_GUARD_EXCEPT { same = 0; }
    return same;
}

static int fieldPlaceFits(unsigned place, unsigned size) {
    return place && place < PROMPT_FIELD_LIMIT && !(place % size);
}

static int findPartTwoPrompt(void) {
    PromptParts p;
    memset(&p, 0, sizeof(p));
    const uint64_t code = global_textBase, codeSize = global_textSize;

    const uint64_t getter = onlyPlaceIn(code, codeSize, hudGetterPattern);
    const uint64_t handleId = getter ? displacementTarget(getter + HUD_ID_AT) : 0;
    p.hudHandle = getter ? agreed(displacementTarget(getter + HUD_HANDLE_AT),
                                  handleId ? handleId - GET_ON_HANDLE_ID : 0)
                         : 0;
    if (!getter || !inData(p.hudHandle)
        || !codeDword(getter + HUD_PROCESS_ID_AT, &p.hudProcessId)
        || !fieldPlaceFits(p.hudProcessId, 4)
        || !dataHoldsText(displacementTarget(getter + HUD_FAILURE_AT),
                          hudFailureText))
        return promptNotFound("the interface root (HUD2::Root)");

    const uint64_t look = onlyPlaceIn(code, codeSize, lookPromptPattern);
    p.getOrCreate = look ? displacementTarget(look + LOOK_CALL_AT) : 0;
    if (!look || !codeMatches(p.getOrCreate, getOrCreateOpening)
        || !dataHoldsText(displacementTarget(look + LOOK_FILE_AT),
                          lookPromptFile))
        return promptNotFound("the widget system's get-or-create");
    const uint64_t search = p.getOrCreate + CHILD_SEARCH_AT;
    p.firstChild = displacementTarget(search + SEARCH_FIRST_CHILD_AT);
    p.nextSibling = displacementTarget(search + SEARCH_NEXT_SIBLING_AT);
    if (!codeMatches(search, childSearchPattern) || !inCode(p.firstChild)
        || !inCode(p.nextSibling)
        || !codeDword(search + SEARCH_FILE_ID_AT, &p.widgetFileId)
        || !fieldPlaceFits(p.widgetFileId, 8))
        return promptNotFound("the widget system's walk through a widget's "
                              "children");

    p.assignCategory = onlyPlaceIn(code, codeSize, assignCategoryPattern);
    p.ownCategories = p.assignCategory
        ? (unsigned)agreed(codeField(p.assignCategory + ASSIGN_OWN_AT),
                           codeField(p.assignCategory + ASSIGN_OWN_AGAIN_AT))
        : 0;
    if (!p.assignCategory || !fieldPlaceFits(p.ownCategories, 4))
        return promptNotFound("the widget system's assignment of a widget's "
                              "categories");

    const uint64_t textMaker = onlyPlaceIn(code, codeSize, textClassPattern);
    const uint64_t imageMaker = onlyPlaceIn(code, codeSize, imageClassPattern);
    p.textClass = textMaker ? displacementTarget(textMaker + TEXT_CLASS_AT) : 0;
    p.imageClass = imageMaker ? displacementTarget(imageMaker + IMAGE_CLASS_AT)
                              : 0;
    if (!inData(p.textClass) || !inData(p.imageClass)
        || p.textClass == p.imageClass)
        return promptNotFound("the class tables of a Text and an Image");

    const uint64_t isVisible = onlyPlaceIn(code, codeSize, isVisiblePattern);
    int slots = 0;
    for (unsigned slot = 0; isVisible && slot < PROMPT_TABLE_SLOTS; ++slot) {
        uint64_t method = 0;
        if (!readQword(p.textClass + 8ull * slot, &method)) {
            slots = 0;
            break;
        }
        if (method == isVisible) {
            p.isVisibleSlot = 8u * slot;
            ++slots;
        }
    }
    uint64_t imageMethod = 0;
    if (slots != 1
        || !readQword(p.imageClass + p.isVisibleSlot, &imageMethod)
        || imageMethod != isVisible)
        return promptNotFound("a widget's IsVisible");

    const uint64_t setFloat = onlyPlaceIn(code, codeSize, setFloatPattern);
    uint64_t imageSetter = 0;
    if (!setFloat
        || !codeDword(setFloat + SET_FLOAT_SLOT_AT, &p.setPropertySlot)
        || !p.setPropertySlot || (p.setPropertySlot & 7)
        || p.setPropertySlot >= PROMPT_TABLE_SLOTS * 8
        || !readQword(p.imageClass + p.setPropertySlot, &imageSetter)
        || !codeMatches(imageSetter, imageSetterOpening))
        return promptNotFound("a widget's property setter");

    const uint64_t layout = onlyPlaceIn(code, codeSize, layoutWidthPattern);
    unsigned width = 0;
    if (!layout || !codeDword(layout + LAYOUT_WIDTH_AT, &width)
        || width <= 8 || !fieldPlaceFits(width, 4))
        return promptNotFound("a widget's laid-out rectangle");
    p.layoutRect = width - 8;

    uint64_t makers[PROMPT_MAKERS];
    const int makerCount = placesIn(code, codeSize, iconMakerPattern, makers,
                                    PROMPT_MAKERS);
    int writers = 0;
    for (int i = 0; i < makerCount && i < PROMPT_MAKERS; ++i) {
        const uint64_t writer = displacementTarget(makers[i] + MAKER_WRITER_AT);
        if (!codeMatches(writer, keyIconWriterOpening)) continue;
        ++writers;
        p.keyIconText = writer;
        p.builderClass = displacementTarget(makers[i] + MAKER_CLASS_AT);
    }
    if (makerCount > PROMPT_MAKERS || writers != 1 || !inData(p.builderClass))
        return promptNotFound("the game's key icon writer");

    const uint64_t hide = onlyPlaceIn(code, codeSize, cinematicMaskPattern);
    unsigned turnedOff = 0;
    p.titleCards = PART_TWO_TITLE_CARDS_BIT;
    if (!hide || !codeDword(hide + CINEMATIC_MASK_AT, &turnedOff)
        || (turnedOff & p.titleCards))
        return promptNotFound("the interface categories a cinematic turns "
                              "off");

    global_promptParts = p;
    global_promptPartsFound = 1;
    return 1;
}





#define GET_ON_OFFERED_CURRENT_TASK_AT   0x35
#define GET_ON_OFFERED_ENTRY_AT          0x16
#define GET_ON_OFFERED_FALSE_RETURN_AT   0x93
#define GET_ON_CURRENT_TASK_MANAGER_AT   0x16
#define GET_ON_COUNTDOWN_INFO_AT         0x43
#define GET_ON_INFO_GETTER_AT            0x08
#define GET_ON_INFO_TEST_SLOT_AT         0x14
#define GET_ON_SPEEDRUN_ON_GETTER_AT     0x09
#define GET_ON_SKIP_TARGET_SEARCHED      0x300
#define GET_ON_GRAPH_PAIR_GRAPH_AT       0x08
#define GET_ON_GRAPH_PAIR_FIND_AT        0x16
#define GET_ON_PAUSE_LOCK_AT             0x03
#define GET_ON_PAUSE_LOCK_AGAIN_AT       0x0D
#define GET_ON_CHAPTER_TIME_AT           0x38
#define GET_ON_CHAPTER_TIME_AGAIN_AT     0x46
#define GET_ON_CHAPTER_GETTER_AT         0x19
#define GET_ON_TIME_PLAYING_AT           0x08
#define GET_ON_TIME_PLAYING_AGAIN_AT     0x10
#define GET_ON_VISIT_CALL_AT             0x04
#define GET_ON_KILL_CALL_AT              0x04
#define GET_ON_KILL_SCRIPT_AT            0x10
#define GET_ON_TRACK_STATE_TEST_AT       0x85
#define GET_ON_TRACK_STATE_AT            0x03
#define GET_ON_MOVIE_POINTER_AT          0x10
#define GET_ON_SAVE_NATIVE_MANAGER_AT    0x0C
#define GET_ON_SAVE_NATIVE_CALL_AT       0x11
#define GET_ON_SAVE_NATIVES              32
#define GET_ON_AUTO_SAVE_FIRST_AT        12
#define GET_ON_AUTO_SAVE_THIRD_AT        24
#define GET_ON_JOYPAD_GETTER_AT          0x06
#define GET_ON_JOYPAD_ADD_AT             0x0C
#define GET_ON_JOYPAD_SOURCE_AT          0x02
#define GET_ON_JOYPAD_INDEX_AT           0x08
#define GET_ON_INPUT_GETTER_AT           0x06
#define GET_ON_INPUT_IN_USE_AT           0x0C
#define GET_ON_FIND_TEXT_MOST_BYTES      0x300
#define GET_ON_PART_TWO_THEN_MS          30000
#define GET_ON_PART_TWO_PROCESS_ID       0x94
#define GET_ON_PART_TWO_CINEMATIC_TASK   0x168

static const char* const currentTaskOpening =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 80 3D ?? ?? "
    "?? ?? 00 41 0F B6 F0 0F B6 EA 48 8B F9";
static const char* const graphPairPattern =
    "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 45 33 C0 48 8B D3 48 8B C8 E8";
static const char* const currentGraphOpening =
    "40 53 48 83 EC 30 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 28 48 8B D9 "
    "33 D2 33 C9 E8";
static const char* const findNodeOpening =
    "4C 8B CA 48 85 D2 74 ?? 33 D2 41 8B C1 45 84 C0 74";
static const char* const gameInfoTestPattern =
    "48 8B F0 33 D2 33 C9 E8 ?? ?? ?? ?? 48 8B 10 48 8B C8 FF 92 ?? ?? ?? ?? "
    "84 C0 74";
static const char* const gameInfoGetterOpening =
    "8B C1 48 8D 0D ?? ?? ?? ?? 48 8B 04 C1 C3";
static const char* const pauseLockPattern =
    "0F B6 99 ?? ?? 00 00 88 5C 24 50 C6 81 ?? ?? 00 00 00";
static const char* const chapterAdderPattern =
    "40 53 48 83 EC 30 33 D2 C5 F8 29 74 24 20 48 8B D9 C5 F8 28 F1 8D 4A 01 "
    "E8 ?? ?? ?? ?? C5 F8 57 C0 C5 FA 10 48 30 C5 F8 2F C8 76 04 C5 CA 5E F1 "
    "C5 CA 5A C6 C5 FB 58 8B ?? ?? ?? ?? C5 F8 28 74 24 20 C5 FB 11 8B";
static const char* const timePlayingAdderPattern =
    "C5 F2 5A C1 C5 FB 58 89 ?? ?? 00 00 C5 FB 11 89 ?? ?? 00 00 C3";
static const char* const visitAllSignature =
    "void __cdecl SsManager::VisitAllInstances(void (__cdecl *)(class "
    "SsInstance &,void *),void *)";
static const char* const killAllSignature =
    "void __cdecl SsManager::KillAllInstancesOfStateScript(class StringId64)";
static const char* const runTrackGroupSignature =
    "void __cdecl SsInstance::RunTrackGroup(const class SsTrackGroup &,bool,"
    "class Event *)";
static const char* const visitAllOpening =
    "48 85 D2 0F 84 ?? ?? ?? ?? 48 89 5C 24 08 55 56 57 48 83 EC 60";
static const char* const visitCallPattern =
    "48 8B CA E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B D5 48 8B C8 FF D6";
static const char* const killComparePattern =
    "48 8B CF E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 39 58 ?? 75";
static const char* const instanceOfOpening =
    "48 85 C9 74 10 F6 41 08 04 75 0A 48 8B 01 48 FF A0 ?? ?? 00 00 33 C0 C3";
static const char* const trackStateTestPattern =
    "48 8B 43 ?? 48 B9 41 77 15 3C BE D5 D8 0B 48 3B C1";
static const char* const movieStopCallPattern =
    "C6 40 32 01 90 48 8B CA E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 33 D2 48 8B "
    "01 FF 50 40";
static const char* const autoSaveTestOpening =
    "48 83 B9 ?? ?? 00 00 00 74 2C 8B 41 ?? 85 C0 74 05 83 F8 07 7C 1D 8B 81 "
    "?? ?? 00 00 85 C0 74 16 83 F8 07 7D 11 8B 81 ?? ?? 00 00 39 81 ?? ?? 00 "
    "00 75 03 B0 01 C3 32 C0 C3";
static const char* const saveNativePattern =
    "40 53 48 83 EC 20 48 8B D9 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 33 D2 84 "
    "C0 48 8B C3 0F 95 C2 48 89 13 48 83 C4 20 5B C3";
static const char* const joypadPattern =
    "33 D2 8D 4A 01 E8 ?? ?? ?? ?? 48 05 ?? ?? ?? ?? 48 89 44 24 58";
static const char* const joypadInitPattern =
    "88 9D ?? 01 00 00 89 BD ?? 01 00 00 89 B5 ?? 01 00 00 E8";
static const char* const inputInUsePattern =
    "33 D2 8D 4A 01 E8 ?? ?? ?? ?? 8B B0 ?? ?? 00 00 E8";
static const char* const padIconOpening =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 "
    "4C 8B F2 48 8B F9 33 D2 33 C9 41 0F B6 F1 41 0F B6 E8 E8";
static const char* const findTextOpening =
    "4C 8B DC 49 89 5B 18 49 89 6B 20 48 89 54 24 10 56 57 41 56 48 83 EC 60";
static const char* const findTextEnds = "48 8B 4C 24 50 48 33 CC";

typedef uint64_t (*CurrentTaskTwoFn)(uint64_t, uint64_t, uint64_t);
typedef unsigned char (*GameInfoTestFn)(uint64_t);
typedef void (*VisitInstanceFn)(void*, void*);
typedef void (*VisitAllFn)(uint64_t, VisitInstanceFn, void*);

struct PartTwoTableParts {
    uint64_t currentTask;
    uint64_t currentGraph;
    uint64_t findNode;
    unsigned infoTestSlot;
    uint64_t pauseLockRead;
    unsigned pauseLock;
    uint64_t visitAll;
    unsigned instanceScriptAt;
    unsigned instanceStateAt;
};

static PartTwoTableParts global_partTwoTableParts;
static int global_partTwoTable = 0;
static int global_partTwoStates = 0;
static uint64_t global_partTwoPhaseNative = 0;
static uint64_t global_partTwoPhaseReader = 0;
static uint64_t global_partTwoFrameReader = 0;
static volatile LONG global_partTwoPauseLocked = 0;

static uint64_t findGameInfoGetter(void) {
    const uint64_t getter = displacementTarget(global_partTwoParts.speedrunOn
                                               + GET_ON_SPEEDRUN_ON_GETTER_AT);
    if (codeMatches(getter, gameInfoGetterOpening)) return getter;
    writeLog("SKIP GameInfo's getter was not found in the game's code as "
             "Let's Get On With It expects it, so its own skips, the "
             "speedrun time they add and the controller button are off");
    return 0;
}

static int partTwoTableNotFound(const char* what) {
    writeLog("SKIP %s was not found in the game's code as Let's Get On With "
             "It expects it, so its own skips and its stop of the credits "
             "are off and the skip key makes only the game's own", what);
    return 0;
}

static void partTwoPauseLockRead(void* registers, void* user) {
    (void)user;
    unsigned char locked = 0;
    readByte(loaderHookRegister(registers, LOADER_REGISTER_RCX)
                 + global_partTwoTableParts.pauseLock, &locked);
    InterlockedExchange(&global_partTwoPauseLocked, locked != 0);
}

static int findPartTwoTable(void) {
    const PartTwoParts* p = &global_partTwoParts;
    PartTwoTableParts t;
    memset(&t, 0, sizeof(t));
    if (!global_gameInfoGetter) return 0;

    t.currentTask = displacementTarget(p->skipOffered + GET_ON_OFFERED_CURRENT_TASK_AT);
    const uint64_t managerByte =
        displacementTarget(t.currentTask + GET_ON_CURRENT_TASK_MANAGER_AT);
    if (!codeMatches(t.currentTask, currentTaskOpening)
        || (managerByte && managerByte + 1 != p->taskManager))
        return partTwoTableNotFound("the game's current task");

    const uint64_t pair = onlyPlaceIn(p->skipTarget, GET_ON_SKIP_TARGET_SEARCHED,
                                      graphPairPattern);
    t.currentGraph = pair ? displacementTarget(pair + GET_ON_GRAPH_PAIR_GRAPH_AT) : 0;
    t.findNode = pair ? displacementTarget(pair + GET_ON_GRAPH_PAIR_FIND_AT) : 0;
    if (!pair || agreed(displacementTarget(pair + 3), p->taskManager) != p->taskManager
        || !codeMatches(t.currentGraph, currentGraphOpening)
        || !codeMatches(t.findNode, findNodeOpening))
        return partTwoTableNotFound("the game's search of the running task "
                                    "graph");

    const uint64_t info = p->countdownRead + GET_ON_COUNTDOWN_INFO_AT;
    if (!codeMatches(info, gameInfoTestPattern)
        || displacementTarget(info + GET_ON_INFO_GETTER_AT) != global_gameInfoGetter
        || !codeDword(info + GET_ON_INFO_TEST_SLOT_AT, &t.infoTestSlot)
        || !t.infoTestSlot || (t.infoTestSlot & 7)
        || t.infoTestSlot >= PROMPT_FIELD_LIMIT)
        return partTwoTableNotFound("the game's test for its own list of "
                                    "cinematics");

    t.pauseLockRead = onlyPlaceIn(p->rootUpdate, p->rootUpdateLength,
                                  pauseLockPattern);
    t.pauseLock = t.pauseLockRead
        ? (unsigned)agreed(codeField(t.pauseLockRead + GET_ON_PAUSE_LOCK_AT),
                           codeField(t.pauseLockRead + GET_ON_PAUSE_LOCK_AGAIN_AT))
        : 0;
    if (!t.pauseLockRead || !t.pauseLock || t.pauseLock >= PROMPT_FIELD_LIMIT)
        return partTwoTableNotFound("the menu root's pause lock");
    global_partTwoTableParts = t;
    if (!hookCode("get_on_pause_lock", t.pauseLockRead,
                  partTwoPauseLockRead)) {
        writeLog("SKIP the loader refused the hook where "
                 "Menu2::RootGame::PostRenderUpdate copies the pause lock, so "
                 "Let's Get On With It's own skips are off and the skip key "
                 "makes only the game's own");
        return 0;
    }
    return 1;
}

static int findPartTwoStates(void) {
    static const char* const off =
        "the state scripts' states cannot be read, so the skips of the lift "
        "ride, of the climb into the truck and of PATROL's first scene are "
        "off";
    PartTwoTableParts* t = &global_partTwoTableParts;
    uint64_t length = 0;
    const uint64_t visit = functionNamed("SsManager::VisitAllInstances",
                                         visitAllSignature, &length);
    const uint64_t call = codeMatches(visit, visitAllOpening)
                              ? onlyPlaceIn(visit, length, visitCallPattern) : 0;
    const uint64_t instanceOf = call ? displacementTarget(call + GET_ON_VISIT_CALL_AT) : 0;
    const uint64_t kill = functionNamed("SsManager::KillAllInstancesOfStateScript",
                                        killAllSignature, &length);
    const uint64_t compare = kill ? onlyPlaceIn(kill, length, killComparePattern)
                                  : 0;
    unsigned char scriptAt = 0, stateAt = 0;
    const uint64_t track = functionNamed("SsInstance::RunTrackGroup",
                                         runTrackGroupSignature, &length);
    if (!call || !codeMatches(instanceOf, instanceOfOpening) || !compare
        || displacementTarget(compare + GET_ON_KILL_CALL_AT) != instanceOf
        || !codeByte(compare + GET_ON_KILL_SCRIPT_AT, &scriptAt) || !scriptAt
        || !track || length <= GET_ON_TRACK_STATE_TEST_AT
        || !codeMatches(track + GET_ON_TRACK_STATE_TEST_AT, trackStateTestPattern)
        || !codeByte(track + GET_ON_TRACK_STATE_TEST_AT + GET_ON_TRACK_STATE_AT, &stateAt)
        || !stateAt || stateAt == scriptAt) {
        writeLog("SKIP the game's visit of its state scripts was not found in "
                 "its code as Let's Get On With It expects it, so %s", off);
        return 0;
    }
    t->visitAll = visit;
    t->instanceScriptAt = scriptAt;
    t->instanceStateAt = stateAt;
    return 1;
}

static int findPartTwoSpeedrun(void) {
    const uint64_t adder = onlyPlaceIn(global_textBase, global_textSize,
                                       chapterAdderPattern);
    const unsigned at = adder
        ? (unsigned)agreed(codeField(adder + GET_ON_CHAPTER_TIME_AT),
                           codeField(adder + GET_ON_CHAPTER_TIME_AGAIN_AT))
        : 0;
    if (!adder || !at || (at & 7) || at >= GET_ON_PART_TWO_LARGEST_FIELD
        || displacementTarget(adder + GET_ON_CHAPTER_GETTER_AT) != global_gameInfoGetter) {
        writeLog("SPEEDRUN the game's chapter-time adder was not found in its "
                 "code as Let's Get On With It expects it, so its skips add no "
                 "time to the speedrun timer");
        return 0;
    }
    global_speedrunTimeAt = at;

    const uint64_t playing = onlyPlaceIn(global_textBase, global_textSize,
                                         timePlayingAdderPattern);
    const unsigned playingAt = playing
        ? (unsigned)agreed(codeField(playing + GET_ON_TIME_PLAYING_AT),
                           codeField(playing + GET_ON_TIME_PLAYING_AGAIN_AT))
        : 0;
    if (!playingAt || (playingAt & 7) || playingAt >= GET_ON_PART_TWO_LARGEST_FIELD
        || playingAt == at)
        writeLog("SPEEDRUN the game's time-playing adder was not found in its "
                 "code as Let's Get On With It expects it, so a skip adds "
                 "nothing for the fade where it lands");
    else {
        global_timePlayingAt = playingAt;
        global_timePlayingFound = 1;
    }
    return 1;
}

static int findPartTwoCredits(void) {
    CreditsParts c;
    memset(&c, 0, sizeof(c));
    const uint64_t stop = onlyPlaceIn(global_textBase, global_textSize,
                                      movieStopCallPattern);
    c.playerPointer = stop ? displacementTarget(stop + GET_ON_MOVIE_POINTER_AT) : 0;
    c.playingOpening = partTwoMoviePlayingOpening;
    const uint64_t autoSave = onlyPlaceIn(global_textBase, global_textSize,
                                          autoSaveTestOpening);
    c.saveUnderWay = onlyPlaceIn(global_textBase, global_textSize,
                                 saveUnderWayOpening);
    uint64_t natives[GET_ON_SAVE_NATIVES];
    const int count = autoSave
        ? placesIn(global_textBase, global_textSize, saveNativePattern, natives,
                   GET_ON_SAVE_NATIVES)
        : 0;
    int callers = 0;
    for (int i = 0; i < count && i < GET_ON_SAVE_NATIVES; ++i)
        if (displacementTarget(natives[i] + GET_ON_SAVE_NATIVE_CALL_AT) == autoSave) {
            c.saveManager = displacementTarget(natives[i] + GET_ON_SAVE_NATIVE_MANAGER_AT);
            ++callers;
        }
    unsigned stride = 0, third = 0;
    unsigned char first = 0, firstAgain = 0;
    const int sameSavers = c.saveUnderWay && autoSave
        && agreed(codeField(c.saveUnderWay + GET_ON_SAVE_SYSTEM_AT),
                  codeField(autoSave + GET_ON_SAVE_SYSTEM_AT))
        && codeByte(c.saveUnderWay + GET_ON_SAVERS_FIRST_AT, &first)
        && codeByte(autoSave + GET_ON_AUTO_SAVE_FIRST_AT, &firstAgain)
        && first == firstAgain
        && codeDword(c.saveUnderWay + GET_ON_SAVERS_STRIDE_AT, &stride)
        && codeDword(autoSave + GET_ON_AUTO_SAVE_THIRD_AT, &third)
        && third == first + 2u * stride;
    if (!inData(c.playerPointer) || count > GET_ON_SAVE_NATIVES || callers != 1
        || !inData(c.saveManager) || !sameSavers) {
        writeLog("CREDITS the movie player or the game's test for a save under "
                 "way was not found in its code as Let's Get On With It "
                 "expects it, so the skip key does not end the credits");
        return 0;
    }
    global_creditsParts = c;
    return 1;
}

static int findPartTwoPad(void) {
    const PartTwoParts* p = &global_partTwoParts;
    PadParts pad;
    memset(&pad, 0, sizeof(pad));
    const uint64_t joypad = global_gameInfoGetter
        ? onlyPlaceIn(p->rootUpdate, p->rootUpdateLength, joypadPattern) : 0;
    const uint64_t init = onlyPlaceIn(global_textBase, global_textSize,
                                      joypadInitPattern);
    const uint64_t input = onlyPlaceIn(global_textBase, global_textSize,
                                       inputInUsePattern);
    if (!joypad || !init || !input
        || displacementTarget(joypad + GET_ON_JOYPAD_GETTER_AT) != global_gameInfoGetter
        || displacementTarget(input + GET_ON_INPUT_GETTER_AT) != global_gameInfoGetter
        || !codeDword(joypad + GET_ON_JOYPAD_ADD_AT, &pad.joypad)
        || !codeDword(init + GET_ON_JOYPAD_SOURCE_AT, &pad.source)
        || !codeDword(init + GET_ON_JOYPAD_INDEX_AT, &pad.index)
        || !codeDword(input + GET_ON_INPUT_IN_USE_AT, &pad.inputInUse)
        || !pad.joypad || pad.joypad >= GET_ON_PART_TWO_LARGEST_FIELD
        || !pad.source || pad.source >= PROMPT_FIELD_LIMIT
        || !pad.index || pad.index >= PROMPT_FIELD_LIMIT || (pad.index & 3)
        || !pad.inputInUse || pad.inputInUse >= GET_ON_PART_TWO_LARGEST_FIELD
        || (pad.inputInUse & 3)) {
        writeLog("PAD the game's joypads were not found in its code as "
                 "Let's Get On With It expects them, so the controller button "
                 "makes no skips");
        return 0;
    }
    pad.held = GET_ON_PART_TWO_PAD_HELD;
    pad.iconText = onlyPlaceIn(global_textBase, global_textSize, padIconOpening);
    if (!pad.iconText)
        writeLog("PAD the game's controller button icons were not found in its "
                 "code as Let's Get On With It expects them, so the prompt "
                 "shows the button's name");
    global_padParts = pad;
    return 1;
}

static int findPartTwoPauseMenu(void) {
    const PartTwoParts* p = &global_partTwoParts;
    PauseSites* s = &global_pauseSites;
    const uint64_t find = onlyPlaceIn(global_textBase, global_textSize,
                                      findTextOpening);
    uint64_t end = 0;
    for (uint64_t o = 0; find && !end && o < GET_ON_FIND_TEXT_MOST_BYTES; ++o)
        if (codeMatches(find + o, findTextEnds)) end = find + o;
    if (!end) {
        writeLog("PAUSE the game's text lookup was not found in its code as "
                 "Let's Get On With It expects it, so the pause menu offers no "
                 "skip of its own");
        return 0;
    }
    s->offeredEntry = { p->skipOffered + GET_ON_OFFERED_ENTRY_AT,
                        partTwoOfferedEntryBytes,
                        sizeof(partTwoOfferedEntryBytes) };
    s->offeredExit = { p->skipOffered + GET_ON_OFFERED_FALSE_RETURN_AT,
                       partTwoOfferedExitBytes,
                       sizeof(partTwoOfferedExitBytes) };
    s->confirmed = { p->confirmed, partTwoConfirmedBytes,
                     sizeof(partTwoConfirmedBytes) };
    s->textAnswered = { end, partTwoTextAnsweredBytes,
                        sizeof(partTwoTextAnsweredBytes) };
    s->rowAsks = p->rowAsks;
    return 1;
}

static int gameWindowInFront(void) {
    HWND front = GetForegroundWindow();
    if (!front) return 0;
    DWORD process = 0;
    GetWindowThreadProcessId(front, &process);
    return process == GetCurrentProcessId();
}

static void partTwoSayOnce(int which, const char* line) {
    if (global_partTwoSaid & which) return;
    global_partTwoSaid |= which;
    writeLog("%s", line);
}

static uint64_t partTwoMenuRoot(void) {
    uint64_t root = 0, table = 0;
    GET_ON_GUARD_TRY { root = ((MenuRootFn)global_partTwoParts.menuRoot)(); }
    GET_ON_GUARD_EXCEPT { root = 0; }
    if (!root || !readQword(root, &table) || !inModule(table)) return 0;
    if (table == global_partTwoRootTable) return root;
    for (unsigned slot = 0; slot < GET_ON_PART_TWO_ROOT_SLOTS; ++slot) {
        uint64_t method = 0;
        if (!readQword(table + 8ull * slot, &method)) return 0;
        if (method == global_partTwoParts.rootUpdate) {
            global_partTwoRootTable = table;
            return root;
        }
    }
    return 0;
}

static int partTwoMenuUp(uint64_t root) {
    const uint64_t method = methodOf(root, global_partTwoParts.inMenuSlot);
    if (!method) return -1;
    int up = -1;
    GET_ON_GUARD_TRY { up = ((InMenuFn)method)(root, 0) != 0; }
    GET_ON_GUARD_EXCEPT { up = -1; }
    return up;
}

static const char* const offerFaulted =
    "SKIP asking the game for its Skip Cinematic faulted, so the skip key made "
    "no skip";

static int partTwoRowShown(uint64_t manager) {
    unsigned char hidden = 0;
    if (!readByte(global_partTwoParts.rowHidden, &hidden)) return -1;
    if (hidden) return 0;
    int offered = -1;
    GET_ON_GUARD_TRY {
        offered = ((SkipOfferedFn)global_partTwoParts.skipOffered)(manager) != 0;
    } GET_ON_GUARD_EXCEPT { offered = -1; }
    return offered;
}

static int partTwoOffer(uint64_t* node, uint64_t* skipTo, uint64_t* checkpoint) {
    const PartTwoParts* p = &global_partTwoParts;
    *node = *skipTo = *checkpoint = 0;
    uint64_t manager = 0;
    if (!readQword(p->managerPointer, &manager) || !manager) return 0;
    const int offered = partTwoRowShown(manager);
    if (offered < 0) partTwoSayOnce(GET_ON_SAID_OFFER, offerFaulted);
    if (offered <= 0) return offered;

    uint64_t target = 0;
    int asked = 1;
    GET_ON_GUARD_TRY {
        target = ((SkipTargetFn)p->skipTarget)(manager, skipTo, checkpoint);
    } GET_ON_GUARD_EXCEPT { asked = 0; }
    if (!asked) {
        partTwoSayOnce(GET_ON_SAID_OFFER, offerFaulted);
        return -1;
    }
    if (!target) return 0;

    int elsewhere = 0;
    GET_ON_GUARD_TRY {
        unsigned mode = 0;
        if (readDword(p->modeWord, &mode)
            && (mode == GET_ON_MODE_ENCOUNTER_SELECTION
                || mode == GET_ON_MODE_CINEMATIC_SELECTION)) {
            const uint64_t graph = ((FirstGraphFn)p->firstGraph)(p->taskManager);
            elsewhere = !graph
                     || ((SelectionEndsFn)p->selectionEnds)(graph, target,
                                                            *checkpoint) != 0;
        }
        uint64_t speedrun = 0;
        if (!elsewhere && readQword(p->speedrunPointer, &speedrun))
            elsewhere = ((SpeedrunOnFn)p->speedrunOn)(speedrun) != 0
                     && ((SpeedrunEndsFn)p->speedrunEnds)(speedrun, target) != 0;
    } GET_ON_GUARD_EXCEPT { asked = 0; }
    if (!asked) {
        partTwoSayOnce(GET_ON_SAID_TESTS, "SKIP the game's test for the end of a "
                                   "selection or a speedrun faulted, so the "
                                   "skip key made no skip");
        return -1;
    }
    if (elsewhere) return 0;
    *node = target;
    return 1;
}

struct SkipChoice {
    int              how;
    int              cinematic;
    uint64_t         scene;
    const SceneSkip* row;
    uint64_t         node;
    uint64_t         skipTo;
    uint64_t         checkpoint;
};

static SkipChoice global_partTwoChoice;
static int        global_partTwoChoiceAnswer = 0;

static uint64_t currentTaskPartTwo(void) {
    uint64_t node = 0;
    GET_ON_GUARD_TRY {
        node = ((CurrentTaskTwoFn)global_partTwoTableParts.currentTask)(
            global_partTwoParts.taskManager, 0, 0);
    } GET_ON_GUARD_EXCEPT { node = 0; }
    return node;
}

static uint64_t nodeNamedPartTwo(uint64_t name, int byName) {
    const PartTwoTableParts* t = &global_partTwoTableParts;
    uint64_t node = 0;
    GET_ON_GUARD_TRY {
        const uint64_t graph = ((CurrentGraphFn)t->currentGraph)(
            global_partTwoParts.taskManager);
        if (graph) node = ((FindNodeFn)t->findNode)(graph, name, byName);
    } GET_ON_GUARD_EXCEPT { node = 0; }
    return node;
}

static uint64_t cinematicTaskPartTwo(void) {
    uint64_t manager = 0, taskFullName = 0;
    if (!readQword(global_partTwoParts.managerPointer, &manager) || !manager)
        return 0;
    const uint64_t process = objectOfHandle(manager + GET_ON_MANAGER_CINEMATIC,
                                            GET_ON_PART_TWO_PROCESS_ID);
    if (!process || !readQword(process + GET_ON_PART_TWO_CINEMATIC_TASK, &taskFullName)
        || !taskFullName)
        return 0;
    return nodeNamedPartTwo(taskFullName, 0);
}

static int partTwoSpeedrunOn(void) {
    const PartTwoParts* p = &global_partTwoParts;
    uint64_t speedrun = 0;
    int on = 0;
    if (!global_partTwo || !readQword(p->speedrunPointer, &speedrun)) return 0;
    GET_ON_GUARD_TRY { on = ((SpeedrunOnFn)p->speedrunOn)(speedrun) != 0; }
    GET_ON_GUARD_EXCEPT { on = 0; }
    return on;
}

static int partTwoOwnSkipsAllowed(void) {
    unsigned mode = 0;
    if (!readDword(global_partTwoParts.modeWord, &mode)
        || mode == GET_ON_MODE_ENCOUNTER_SELECTION || mode == GET_ON_MODE_CINEMATIC_SELECTION)
        return 0;
    const uint64_t info = gameInfo();
    uint64_t table = 0, method = 0;
    if (!info || !readQword(info, &table)
        || !readQword(table + global_partTwoTableParts.infoTestSlot, &method)
        || !inCode(method))
        return 0;
    unsigned char ownList = 1;
    GET_ON_GUARD_TRY { ownList = ((GameInfoTestFn)method)(info); }
    GET_ON_GUARD_EXCEPT { ownList = 1; }
    return !ownList;
}

static int partTwoRowTarget(const SceneSkip* row, SkipChoice* c) {
    const PartTwoParts* p = &global_partTwoParts;
    if (row->action == GET_ON_SKIP_ACTION_END_ANIMATION
        && (!row->ending || !global_partTwoPhaseNative || !global_partTwoPhaseReader
            || !global_partTwoFrameReader))
        return 0;
    const uint64_t node = nodeNamedPartTwo(row->targetId, 1);
    uint64_t fullName = 0, speedrun = 0;
    if (!node || !readQword(node + GET_ON_NODE_FULL_NAME, &fullName)
        || !readQword(p->speedrunPointer, &speedrun))
        return 0;
    int ends = 1;
    GET_ON_GUARD_TRY {
        ends = ((SpeedrunOnFn)p->speedrunOn)(speedrun) != 0
            && ((SpeedrunEndsFn)p->speedrunEnds)(speedrun, node) != 0;
    } GET_ON_GUARD_EXCEPT { ends = 1; }
    if (ends) return 0;
    c->how = GET_ON_SKIP_BY_TABLE;
    c->row = row;
    c->node = node;
    c->skipTo = fullName;
    c->checkpoint = 0;
    return 1;
}

struct StateSearch {
    int      count;
    uint64_t script[GET_ON_CONDITION_SCRIPTS];
    uint64_t state[GET_ON_CONDITION_SCRIPTS];
    uint64_t instance[GET_ON_CONDITION_SCRIPTS];
    int      found[GET_ON_CONDITION_SCRIPTS];
};

static void stateOfInstance(void* instance, void* user) {
    StateSearch* s = (StateSearch*)user;
    const PartTwoTableParts* t = &global_partTwoTableParts;
    uint64_t script = 0;
    if (!instance
        || !readQword((uint64_t)(uintptr_t)instance + t->instanceScriptAt, &script))
        return;
    for (int k = 0; k < s->count; ++k)
        if (!s->found[k] && script == s->script[k]
            && readQword((uint64_t)(uintptr_t)instance + t->instanceStateAt,
                         &s->state[k])) {
            s->instance[k] = (uint64_t)(uintptr_t)instance;
            s->found[k] = 1;
        }
}

static int runningInstance(uint64_t script, uint64_t* state, uint64_t* instance) {
    *state = *instance = 0;
    if (!global_partTwoStates) return 0;
    StateSearch search;
    memset(&search, 0, sizeof(search));
    search.count = 1;
    search.script[0] = script;
    ((VisitAllFn)global_partTwoTableParts.visitAll)(
        global_partTwoParts.scriptManager, stateOfInstance, &search);
    if (!search.found[0]) return 0;
    *state = search.state[0];
    *instance = search.instance[0];
    return 1;
}

static int conditionHolds(const ScriptCondition* c) {
    if (!c) return 1;
    if (!global_partTwoStates) return 0;
    StateSearch search;
    memset(&search, 0, sizeof(search));
    for (const ScriptCondition* k = c; k && search.count < GET_ON_CONDITION_SCRIPTS;
         k = k->also)
        search.script[search.count++] = k->scriptId;
    ((VisitAllFn)global_partTwoTableParts.visitAll)(
        global_partTwoParts.scriptManager, stateOfInstance, &search);
    int i = 0;
    for (const ScriptCondition* k = c; k && i < GET_ON_CONDITION_SCRIPTS; k = k->also, ++i) {
        int inState = 0;
        for (int n = 0; n < 4; ++n)
            if (k->stateIds[n] && k->stateIds[n] == search.state[i]) inState = 1;
        if (!search.found[i] || !inState) return 0;
    }
    return 1;
}

static int partTwoResolve(SkipChoice* c) {
    memset(c, 0, sizeof(*c));
    uint64_t current = 0, name = 0;
    if (global_partTwoTable) {
        const uint64_t task = currentTaskPartTwo();
        if (task) readQword(task + GET_ON_NODE_NAME, &current);
    }
    const SceneSkip* credits = creditsSkipNow(current);
    if (credits) {
        c->scene = credits->sceneId;
        if (!creditsStoppable(credits)) return 0;
        c->how = GET_ON_SKIP_BY_STOP;
        c->row = credits;
        return 1;
    }
    const int locked = global_partTwoPauseLocked != 0;
    const uint64_t cineNode = global_partTwoTable ? cinematicTaskPartTwo() : 0;
    if (cineNode && readQword(cineNode + GET_ON_NODE_NAME, &name) && name) {
        c->cinematic = 1;
        c->scene = name;
        const SceneSkip* played = sceneSkipFor(name);
        if (played && !played->inGame && (!locked || played->whileLocked)
            && partTwoOwnSkipsAllowed() && partTwoRowTarget(played, c))
            return 1;
    }
    if (locked) return 0;
    const int offered = partTwoOffer(&c->node, &c->skipTo, &c->checkpoint);
    if (offered > 0) {
        c->how = GET_ON_SKIP_BY_GAME;
        return 1;
    }
    const SceneSkip* row = current ? sceneSkipFor(current) : nullptr;
    if (row && row->inGame && partTwoOwnSkipsAllowed()
        && conditionHolds(row->condition) && partTwoRowTarget(row, c)) {
        c->scene = current;
        return 1;
    }
    return offered;
}

static int partTwoPromptOffer(uint64_t* target, const char** label) {
    const SkipChoice* c = &global_partTwoChoice;
    if (global_partTwoChoiceAnswer <= 0 || !c->how) return 0;
    if (c->how == GET_ON_SKIP_BY_STOP) *target = c->row->targetId;
    else readQword(c->node + GET_ON_NODE_NAME, target);
    *label = c->row && c->row->label ? c->row->label
           : c->cinematic || c->how == GET_ON_SKIP_BY_GAME ? "Skip Cinematic"
           : "Skip Scene";
    return 1;
}

static uint64_t gameMenuRoot(void) {
    if (global_partTwo) return partTwoMenuRoot();
    return global_gameKnown ? partOneMenuRoot() : 0;
}

static int extrasCreditsPlaying(void) {
    uint64_t current = 0;
    if (global_partTwo) {
        const uint64_t task = global_partTwoTable ? currentTaskPartTwo() : 0;
        if (task) readQword(task + GET_ON_NODE_NAME, &current);
    } else if (global_currentTask)
        readQword(global_currentTask + GET_ON_NODE_NAME, &current);
    const SceneSkip* row = creditsSkipNow(current);
    return row && row->byMovie;
}

static int partTwoPauseOffer(const char** words, const char** asks) {
    const SkipChoice* c = &global_partTwoChoice;
    if (global_partTwoChoiceAnswer <= 0 || c->how != GET_ON_SKIP_BY_TABLE
        || c->cinematic || !c->row)
        return 0;
    *words = c->row->label ? c->row->label : "Skip Scene";
    *asks = c->row->question;
    return 1;
}

static void partTwoSpeedrunMark(void) {
    const SkipChoice* c = &global_partTwoChoice;
    keepSpeedrunMark(global_partTwoChoiceAnswer > 0 && c->how == GET_ON_SKIP_BY_TABLE
                         ? c->row : nullptr);
}

static int              global_partTwoWaitHow = 0;
static const SceneSkip* global_partTwoWaitRow = nullptr;
static uint32_t         global_partTwoWaitFromPause = 0;
static uint64_t         global_partTwoWaitScene = 0;
static uint64_t         global_partTwoThenTask = 0;
static ULONGLONG        global_partTwoThenUntil = 0;
static const SceneSkip* global_landingMoveRow = nullptr;
static ULONGLONG        global_landingMoveSince = 0;
static ULONGLONG        global_landingMoveAt = 0;




#define GET_ON_ENDING_LANDS_MS           3000u
#define GET_ON_LOOP_STOP_TICKS           30
#define GET_ON_LATER_MARGIN_FRAMES       15.0f
#define GET_ON_RIDE_MUSIC_FADE           2.0f
#define GET_ON_RIDE_SHAKE_FADE           0.1f
#define GET_ON_LANDING_MOVE_MS           2000u
#define GET_ON_NATIVE_FUNCTION_AT        0x08
#define GET_ON_PLAIN_CALL_AT             0x79
#define GET_ON_STEP_FRAME_PAST           0.01f
#define GET_ON_STEP_UNREAD_FRAMES        30
#define GET_ON_NATIVE_SET_UP_FARTHEST    0x200
#define GET_ON_NATIVE_SET_UPS_MOST       64
#define GET_ON_REGISTRATION_RECORD_AT    0x03
#define GET_ON_SET_UP_CODE_AT            0x03
#define GET_ON_SET_UP_RECORD_AT          0x0A

static_assert(sizeof(global_elevatorSteps) / sizeof(global_elevatorSteps[0])
                  <= GET_ON_STEPS_MOST,
              "an ending has at most GET_ON_STEPS_MOST steps");

static const char* const phaseNativeRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 FA D3 A0 2D 5D E3 CE 25";
static const char* const phaseReaderRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 0E C3 8E 69 02 DE 8E 78";
static const char* const frameReaderRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 88 D6 7A DA 9C 73 74 84";
static const char* const nativeSetUpPattern = "48 8D 15 ?? ?? ?? ?? 48 8D 0D";
static const char* const phaseNativeOpening =
    "40 55 53 56 57 41 56 41 57 48 8D 6C 24 E8 48 81 EC 18 01 00 00 C5 F8 29 "
    "B4 24 00 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F0 48 8B F9 C5 "
    "F9 EF C0 33 C0 C5 FC 11 45 B8 C5 F8 11 45 D8 48 89 45 E8 41 BF 02 00 00 "
    "00";
static const char* const animationReaderOpening =
    "40 55 53 56 57 41 56 48 8D 6C 24 F0 48 81 EC 10 01 00 00 C5 F8 29 B4 24 "
    "00 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F0 48 8B ?? C5 F9 EF "
    "C0 33 C0 C5 FC 11 45 B8 C5 F8 11 45 D8 48 89 45 E8 C7 44 24 20 01 00 00 "
    "00";
static const char* const goRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 0B 67 3F B5 07 39 95 08";
static const char* const entityExistsRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 76 B6 F4 0E C0 57 3B 12";
static const char* const stopSpeakingRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 DA 17 F4 9E BC 70 59 06";
static const char* const goOpening =
    "40 53 56 57 48 81 EC 80 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 "
    "24 70 49 8B F8 48 8B D9 C5 F9 EF C0 33 C0 C5 FC 11 44 24 38 C5 F8 11 44 "
    "24 58 48 89 44 24 68 C7 44 24 20 01 00 00 00";
static const char* const entityExistsOpening =
    "40 53 48 83 EC 70 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 68 48 8B D9 "
    "C5 F9 EF C0 33 C0 C5 FC 11 44 24 30 C5 F8 11 44 24 50 48 89 44 24 60 C7 "
    "44 24 20 01 00 00 00";
static const char* const stopSpeakingOpening =
    "40 55 53 56 57 48 8D 6C 24 C1 48 81 EC E8 00 00 00 48 8B 05 ?? ?? ?? ?? "
    "48 33 C4 48 89 45 2F 48 8B F9 C5 F9 EF C0 33 C0 C5 FC 11 45 F7 C5 F8 11 "
    "45 17 48 89 45 27 C7 44 24 20 01 00 00 00";
static const char* const cameraAnimationDisableRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 D0 37 F4 85 3F 6D 94 20";
static const char* const cameraAnimationDisableOpening =
    "40 53 48 81 EC 80 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 78 "
    "48 8B D9 C5 F9 EF C0 33 C0 C5 FC 11 44 24 40 C5 F8 11 44 24 60 48 89 44 "
    "24 70 C7 44 24 20 01 00 00 00 48 8D 4C 24 40 C5 F8 77 E8 ?? ?? ?? ?? 90 "
    "44 8B 05 ?? ?? ?? ?? 48 8D 54 24 38 48 8D 4C 24 40 E8 ?? ?? ?? ?? 8B 15 "
    "?? ?? ?? ?? 48 8D 4C 24 40 E8 ?? ?? ?? ?? C5 FA 59 0D ?? ?? ?? ?? C4 E1 "
    "FA 2C C9 48 89 4C 24 30 4C 8D 44 24 30 48 8B 54 24 38 33 C9 E8";
static const char* const goChangeCallPattern =
    "45 33 C9 44 0F B6 C6 48 8B 54 24 30 48 8B C8 E8";
static const char* const stateChangeOpening =
    "40 53 55 56 41 57 48 83 EC 48 F6 81 D0 03 00 00 02 41 0F B6 E9 44 88 4C "
    "24 20 48 8B DA 48 8B F1 0F 85 ?? ?? ?? ?? 49 BF A8 C0 E1 10 B2 E3 E1 CD "
    "49 3B D7 0F 84 ?? ?? ?? ?? 48 B8 A6 70 35 8D EF 8C 8E DA 48 3B D0 0F 84 "
    "?? ?? ?? ?? 48 3B 51";
#define GET_ON_GO_SEARCHED               0xE0
#define GET_ON_GO_CHANGE_CALL_AT         0x10
#define GET_ON_STATE_CHANGE_STATE_AT     0x4F

static const char* const playAtJointRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 00 E1 53 AD CC C3 15 0B";
static const char* const playAtPositionRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 87 B7 E6 F7 EA 41 36 D2";
static const char* const stopSoundRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 F7 91 9E C4 77 FC B5 E2";
static const char* const playAtJointOpening =
    "40 53 56 57 48 81 EC A0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 "
    "24 90 00 00 00 48 8B D9 C5 F9 EF C0 33 C0 C5 FC 11 44 24 58 C5 F8 11 44 "
    "24 78 48 89 84 24 88 00 00 00 C7 44 24 20 05 00 00 00";
static const char* const playAtPositionOpening =
    "4C 8B DC 53 57 48 81 EC D8 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 "
    "84 24 C0 00 00 00 48 8B D9 C5 F9 EF C0 33 C0 C4 C1 7C 11 43 A0 C4 C1 78 "
    "11 43 C0 49 89 43 D0 C7 44 24 20 04 00 00 00";
static const char* const stopSoundOpening =
    "40 55 53 56 57 48 8D 6C 24 C1 48 81 EC E8 00 00 00 48 8B 05 ?? ?? ?? ?? "
    "48 33 C4 48 89 45 2F 48 8B D9 C5 F9 EF C0 33 C0 C5 FC 11 45 F7 C5 F8 11 "
    "45 17 48 89 45 27 C7 44 24 20 01 00 00 00";
static const char* const plainCallPattern =
    "48 8B 46 08 4D 8B CF 4C 8B C7 8B D5 48 8D 4C 24 28 FF D0 4C 8B 00 4D 89 "
    "06";

static const char* const currentPlaylistRegistration =
    "48 8D 05 ?? ?? ?? ?? 49 B8 36 4E 94 EE 3C 45 17 CD";
static const char* const currentPlaylistOpening =
    "40 53 48 83 EC 30 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 28 33 D2 48 "
    "8B D9 8D 4A 0D E8 ?? ?? ?? ?? 48 8D 54 24 20 48 8B C8 E8";
#define GET_ON_PLAYLIST_ENTRY_AT         0x1C
#define GET_ON_PLAYLIST_GETTER_AT        0x1E
#define GET_ON_PLAYLIST_READER_AT        0x2B
static const char* const playlistReaderOpening =
    "80 79 08 00 74 0E 48 8B 81 ?? ?? ?? ?? 48 89 02 48 8B C2 C3";
#define GET_ON_MUSIC_ON_AT               0x08
#define GET_ON_READER_PLAYLIST_AT        0x09
static const char* const slotStopPattern =
    "48 8B C4 55 56 41 54 48 83 EC 70 48 63 F2 45 0F B6 E1 C5 F8 29 70 C8 48 "
    "8B E9 C5 F8 28 F2 83 FE 02 0F 83 ?? ?? ?? ?? 48 89 58 08 32 DB 48 89 78 "
    "18 48 8D B9 ?? ?? ?? ?? 4C 89 70 E0 4C 69 C6 ?? ?? ?? ?? 4C 89 78 D8 49 "
    "03 F8";
#define GET_ON_SLOT_STOP_SLOTS_AT        0x34
#define GET_ON_SLOT_STOP_SIZE_AT         0x3F
#define GET_ON_SLOT_PLAYLIST_AT          0x08
#define GET_ON_MUSIC_SLOT_PLAYING        0
#define GET_ON_GAME_TABLE_MOST           0x40

typedef void (*SlotStopFn)(uint64_t manager, unsigned slot, float fade,
                           unsigned char reset, unsigned char now);

struct MusicParts {
    uint64_t slotStop;
    unsigned managerEntry;
    unsigned playingPlaylistAt;
};

static MusicParts global_musicParts;

static const char* const skipPuzzlePopPattern =
    "48 8B CF E8 ?? ?? ?? ?? 48 8B 15 ?? ?? ?? ?? 48 8B C8 E8 ?? ?? ?? ?? 33 "
    "D2 8D 4A 16 E8 ?? ?? ?? ?? BA 01 00 00 00 48 8B C8 E8";
#define GET_ON_POP_STACK_AT              0x04
#define GET_ON_POP_PAGE_AT               0x0B
#define GET_ON_POP_CALL_AT               0x13
#define GET_ON_POP_GETTER_AT             0x1D
#define GET_ON_POP_EVERY_PAGE            0
#define GET_ON_POP_WRITTEN_FROM          0x4C0
#define GET_ON_POP_WRITTEN_END           0x1644
static const char* const ingameStackOpening = "48 BA B4 DE CA B1 EC C3 4E 3F E9";
static const char* const popToPageOpening =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B DA 48 8B F9 48 8D 05 "
    "?? ?? ?? ?? 48 89 44 24 20 41 B9 ?? ?? ?? ?? 4C 8D 05 ?? ?? ?? ?? 48 8D "
    "91 C0 04 00 00 48 81 C1 C0 04 00 00 E8 ?? ?? ?? ?? 48 63 8F 40 16 00 00 "
    "83 F9 0A 7D ?? 48 69 D1 B8 01 00 00 8D 41 01 89 87 40 16 00 00 C6 84 3A "
    "C0 06 00 00 00 C7 84 3A 10 05 00 00 04 00 00 00";

typedef uint64_t (*PageStackFn)(void);
typedef void (*PopToPageFn)(uint64_t stack, uint64_t page);

struct PagePopParts {
    uint64_t stackGetter;
    uint64_t popToPage;
};

static PagePopParts global_pagePop;

typedef uint64_t* (*PartTwoNativeFn)(uint64_t* answer, int count,
                                    const uint64_t* arguments, uint64_t context);
typedef unsigned char (*StateChangeFn)(uint64_t instance, uint64_t state,
                                       unsigned char force, unsigned char alsoScript);

static uint64_t currentTaskName(void);

static const SceneSkip* global_endingRow = nullptr;
static uint64_t         global_endingScene = 0;
static uint32_t         global_endingFromPause = 0;
static int              global_endingCalled = 0;
static ULONGLONG        global_endingCalledAt = 0;
static uint32_t         global_endingStepsMade = 0;
static uint32_t         global_endingStepsSaid = 0;
static int              global_endingStepUnread[GET_ON_STEPS_MOST];

#define GET_ON_RIDE_LOOP_DONE    1u
#define GET_ON_RIDE_LATER_DONE   2u
#define GET_ON_RIDE_LOOP_THERE   4u

static uint32_t         global_endingRides = 0;
static int              global_endingRidesTicks = 0;

#define GET_ON_LOOP_UNSEEN       0
#define GET_ON_LOOP_MOVED        1
#define GET_ON_LOOP_STOPPED      2
#define GET_ON_LOOP_NONE         3
#define GET_ON_LOOP_ENDED        4
#define GET_ON_LOOP_LEFT         5
#define GET_ON_LOOP_UNCONFIRMED  6

#define GET_ON_QUIETED_DIALOGUE  1u
#define GET_ON_QUIETED_SPEAKERS  2u
#define GET_ON_QUIETED_MUSIC     4u
#define GET_ON_QUIETED_ONE_OFF   8u
#define GET_ON_QUIETED_SHAKE     16u

static int       global_endingLoop = GET_ON_LOOP_UNSEEN;
static int       global_endingLoopTicks = 0;
static uint32_t  global_endingQuieted = 0;

#define GET_ON_FINISH_WAITING       1u
#define GET_ON_FINISH_LATER_MOVED   2u
#define GET_ON_FINISH_BY_ITSELF     4u
#define GET_ON_FINISH_HELD_LOOP     8u
#define GET_ON_FINISH_HELD_LATER    16u
#define GET_ON_FINISH_HELD_OTHER    32u
#define GET_ON_FINISH_LOOP_STOPPED  64u
#define GET_ON_FINISH_LATER_SOUND   128u
#define GET_ON_FINISH_MOVED         256u
#define GET_ON_FINISH_LEFT          512u
#define GET_ON_FINISH_LATER_UNREAD  1024u
#define GET_ON_FINISH_RIDES_UNREAD  2048u

static uint32_t         global_endingFinish = 0;
static const LoopStop*  global_finishLoop = nullptr;
static const SceneSkip* global_finishRow = nullptr;
static uint64_t         global_finishInstance = 0;
static int              global_finishEndedEarly = 0;
static int              global_finishUnread = 0;

#define GET_ON_SOUND_AT_JOINT     0
#define GET_ON_SOUND_AT_POSITION  1
#define GET_ON_SOUND_STOP         2
#define GET_ON_SOUND_NATIVES      3

struct SoundNative {
    const char*     name;
    const char*     registration;
    const char*     opening;
    PartTwoNativeFn watcher;
    uint64_t        record;
    uint64_t        code;
    volatile LONG64 before;
};

static uint64_t* soundPlayedAtJoint(uint64_t* answer, int count,
                                    const uint64_t* arguments, uint64_t context);
static uint64_t* soundPlayedAtPosition(uint64_t* answer, int count,
                                       const uint64_t* arguments, uint64_t context);
static uint64_t* soundStopped(uint64_t* answer, int count,
                              const uint64_t* arguments, uint64_t context);

static SoundNative global_soundNatives[GET_ON_SOUND_NATIVES] = {
    { "play-sound-at-joint", playAtJointRegistration, playAtJointOpening,
      soundPlayedAtJoint, 0, 0, 0 },
    { "play-sound-at-position", playAtPositionRegistration, playAtPositionOpening,
      soundPlayedAtPosition, 0, 0, 0 },
    { "stop-sound", stopSoundRegistration, stopSoundOpening, soundStopped, 0, 0, 0 },
};
static int global_soundsFound = 0;
static int global_soundsWrapped = 0;

static const LoopStop* volatile global_soundWatch = nullptr;
static volatile LONG global_loopHandle = 0;
static volatile LONG global_loopStopped = 0;
static volatile LONG global_oneOffHandle = 0;
static volatile LONG global_oneOffPlayed = 0;

static uint64_t global_partTwoStateChange = 0;
static uint64_t global_partTwoEntityExists = 0;
static uint64_t global_partTwoStopSpeaking = 0;
static uint64_t global_partTwoCameraAnimationDisable = 0;

static uint64_t partTwoNativeCode(const char* registration, const char* opening,
                                  uint64_t* recordOut = nullptr) {
    const uint64_t place = onlyPlaceIn(global_textBase, global_textSize,
                                       registration);
    const uint64_t record = place
        ? displacementTarget(place + GET_ON_REGISTRATION_RECORD_AT) : 0;
    uint64_t code = 0;
    int setUps = 0;
    if (record) {
        const uint64_t from = place - global_textBase > GET_ON_NATIVE_SET_UP_FARTHEST
            ? place - GET_ON_NATIVE_SET_UP_FARTHEST : global_textBase;
        const uint64_t textEnd = global_textBase + global_textSize;
        const uint64_t farthest = 2ull * GET_ON_NATIVE_SET_UP_FARTHEST;
        uint64_t places[GET_ON_NATIVE_SET_UPS_MOST];
        const int count = placesIn(from, textEnd - from < farthest ? textEnd - from : farthest,
                                   nativeSetUpPattern, places,
                                   GET_ON_NATIVE_SET_UPS_MOST);
        for (int i = 0; count <= GET_ON_NATIVE_SET_UPS_MOST && i < count; ++i)
            if (displacementTarget(places[i] + GET_ON_SET_UP_RECORD_AT) == record) {
                code = displacementTarget(places[i] + GET_ON_SET_UP_CODE_AT);
                ++setUps;
            }
    }
    if (!inData(record) || setUps != 1 || !codeMatches(code, opening)) return 0;
    if (recordOut) *recordOut = record;
    return code;
}

static int findPartTwoPhaseNatives(void) {
    global_partTwoPhaseNative = partTwoNativeCode(phaseNativeRegistration,
                                                  phaseNativeOpening);
    global_partTwoPhaseReader = partTwoNativeCode(phaseReaderRegistration,
                                                  animationReaderOpening);
    global_partTwoFrameReader = partTwoNativeCode(frameReaderRegistration,
                                                  animationReaderOpening);
    const char* missing = !global_partTwoPhaseNative ? "set-animation-phase"
                        : !global_partTwoPhaseReader ? "get-animation-phase"
                        : !global_partTwoFrameReader ? "get-animation-frame"
                        : nullptr;
    if (!missing) return 1;
    global_partTwoPhaseNative = global_partTwoPhaseReader = global_partTwoFrameReader = 0;
    writeLog("SKIP the game's %s was not found in its code as Let's Get On "
             "With It expects it, so the lift's ride is not skipped", missing);
    return 0;
}

static int findPartTwoStateChange(void) {
    const uint64_t go = partTwoNativeCode(goRegistration, goOpening);
    const uint64_t call = go ? onlyPlaceIn(go, GET_ON_GO_SEARCHED, goChangeCallPattern) : 0;
    const uint64_t change = call ? displacementTarget(call + GET_ON_GO_CHANGE_CALL_AT) : 0;
    unsigned char stateAt = 0;
    if (!codeMatches(change, stateChangeOpening)
        || !codeByte(change + GET_ON_STATE_CHANGE_STATE_AT, &stateAt)
        || stateAt != global_partTwoTableParts.instanceStateAt) {
        writeLog("SKIP the game's change of a state script's state was not "
                 "found in its code as Let's Get On With It expects it, so the "
                 "lift's skip leaves the ride's lines playing and the lift "
                 "motor's sound loop where it has not yet started, and "
                 "PATROL's skip leaves the ride's conversation where it "
                 "waits");
        return 0;
    }
    global_partTwoStateChange = change;
    return 1;
}

static int findPartTwoQuietParts(void) {
    const uint64_t exists = partTwoNativeCode(entityExistsRegistration,
                                              entityExistsOpening);
    const uint64_t speaking = partTwoNativeCode(stopSpeakingRegistration,
                                                stopSpeakingOpening);
    const char* missing = !exists ? "entity-exists?"
                        : !speaking ? "stop-speaking"
                        : nullptr;
    if (missing) {
        writeLog("SKIP the game's %s was not found in its code as Let's Get "
                 "On With It expects it, so the lift's skip leaves the "
                 "characters speaking at its landing", missing);
        return 0;
    }
    global_partTwoEntityExists = exists;
    global_partTwoStopSpeaking = speaking;
    return 1;
}

static int findPartTwoShakeStop(void) {
    global_partTwoCameraAnimationDisable =
        partTwoNativeCode(cameraAnimationDisableRegistration,
                          cameraAnimationDisableOpening);
    if (global_partTwoCameraAnimationDisable) return 1;
    writeLog("SKIP the game's camera-animation-disable was not found in its "
             "code as Let's Get On With It expects it, so after a skip of the "
             "lift the camera shakes on past the landing for the rest of the "
             "ride's time");
    return 0;
}

static int findPartTwoMusicStop(void) {
    const uint64_t native = partTwoNativeCode(currentPlaylistRegistration,
                                              currentPlaylistOpening);
    const uint64_t reader = native
        ? displacementTarget(native + GET_ON_PLAYLIST_READER_AT) : 0;
    const uint64_t stop = onlyPlaceIn(global_textBase, global_textSize,
                                      slotStopPattern);
    unsigned char entry = 0;
    const unsigned playlistAt = codeMatches(reader, playlistReaderOpening)
        ? codeField(reader + GET_ON_READER_PLAYLIST_AT) : 0;
    const unsigned slotsAt = stop ? codeField(stop + GET_ON_SLOT_STOP_SLOTS_AT) : 0;
    const unsigned slotSize = stop ? codeField(stop + GET_ON_SLOT_STOP_SIZE_AT) : 0;
    if (!native || !stop || !global_gameInfoGetter
        || displacementTarget(native + GET_ON_PLAYLIST_GETTER_AT) != global_gameInfoGetter
        || !codeByte(native + GET_ON_PLAYLIST_ENTRY_AT, &entry)
        || entry >= GET_ON_GAME_TABLE_MOST
        || !fieldPlaceFits(slotsAt, 8) || !fieldPlaceFits(slotSize, 8)
        || !fieldPlaceFits(playlistAt, 8)
        || playlistAt != slotsAt + GET_ON_MUSIC_SLOT_PLAYING * slotSize
                             + GET_ON_SLOT_PLAYLIST_AT) {
        writeLog("SKIP the game's stop of the music playing was not found in "
                 "its code as Let's Get On With It expects it, so a skip of "
                 "the lift after its music has started leaves that music "
                 "playing");
        return 0;
    }
    global_musicParts.slotStop = stop;
    global_musicParts.managerEntry = entry;
    global_musicParts.playingPlaylistAt = playlistAt;
    return 1;
}

static int findPartTwoPagePop(void) {
    const uint64_t place = onlyPlaceIn(global_textBase, global_textSize,
                                       skipPuzzlePopPattern);
    const uint64_t stack = place ? displacementTarget(place + GET_ON_POP_STACK_AT) : 0;
    const uint64_t page = place ? displacementTarget(place + GET_ON_POP_PAGE_AT) : 0;
    const uint64_t pop = place ? displacementTarget(place + GET_ON_POP_CALL_AT) : 0;
    uint64_t pageId = ~0ull;
    if (!place || !codeMatches(stack, ingameStackOpening)
        || !codeMatches(pop, popToPageOpening)
        || (global_gameInfoGetter
            && displacementTarget(place + GET_ON_POP_GETTER_AT) != global_gameInfoGetter)
        || !inData(page) || !readQword(page, &pageId)
        || pageId != GET_ON_POP_EVERY_PAGE) {
        writeLog("PAUSE the game's closing of the pause menu was not found in "
                 "its code as Let's Get On With It expects it, so a skip of "
                 "the lift chosen in the pause menu is made once the pause "
                 "menu is closed");
        return 0;
    }
    global_pagePop.stackGetter = stack;
    global_pagePop.popToPage = pop;
    return 1;
}

static int findPartTwoSoundParts(void) {
    for (int i = 0; i < GET_ON_SOUND_NATIVES; ++i) {
        SoundNative* n = &global_soundNatives[i];
        n->code = partTwoNativeCode(n->registration, n->opening, &n->record);
        if (n->code) continue;
        writeLog("SKIP the game's %s was not found in its code as Let's Get "
                 "On With It expects it, so the lift's skip cannot tell when "
                 "the lift motor's sound loop stops, nor stop it or the lift's "
                 "ascent sound after the landing", n->name);
        for (int k = 0; k < GET_ON_SOUND_NATIVES; ++k)
            global_soundNatives[k].code = global_soundNatives[k].record = 0;
        return 0;
    }
    global_soundsFound = 1;
    return 1;
}

static int executableMemory(uint64_t address) {
    MEMORY_BASIC_INFORMATION region;
    if (address < GET_ON_SMALLEST_POINTER || address > GET_ON_LARGEST_POINTER
        || VirtualQuery((const void*)(uintptr_t)address, &region, sizeof(region))
               != sizeof(region)
        || region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD))
        return 0;
    const DWORD access = region.Protect & 0xFFu;
    return access == PAGE_EXECUTE || access == PAGE_EXECUTE_READ
        || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
}

static uint64_t* callSoundBefore(int which, uint64_t* answer, int count,
                                 const uint64_t* arguments, uint64_t context) {
    const uint64_t before = (uint64_t)global_soundNatives[which].before;
    return ((PartTwoNativeFn)(uintptr_t)before)(answer, count, arguments, context);
}

static void keepSoundHandle(const uint64_t* given, int count,
                            const uint64_t* arguments) {
    const LoopStop* l = global_soundWatch;
    uint64_t sound = 0, handle = 0;
    if (!l || !given || count < 1
        || !readQword((uint64_t)(uintptr_t)arguments, &sound)
        || !readQword((uint64_t)(uintptr_t)given, &handle) || !(uint32_t)handle)
        return;
    if (sound == l->loopSoundId) {
        InterlockedExchange(&global_loopHandle, (LONG)(uint32_t)handle);
        InterlockedExchange(&global_loopStopped, 0);
        InterlockedExchange(&global_oneOffHandle, 0);
        InterlockedExchange(&global_oneOffPlayed, 0);
    } else if (sound == l->oneOffSoundId) {
        InterlockedExchange(&global_oneOffHandle, (LONG)(uint32_t)handle);
        InterlockedExchange(&global_oneOffPlayed, 1);
    }
}

static uint64_t* soundPlayedAtJoint(uint64_t* answer, int count,
                                    const uint64_t* arguments, uint64_t context) {
    uint64_t* given = callSoundBefore(GET_ON_SOUND_AT_JOINT, answer, count,
                                      arguments, context);
    keepSoundHandle(given, count, arguments);
    return given;
}

static uint64_t* soundPlayedAtPosition(uint64_t* answer, int count,
                                       const uint64_t* arguments, uint64_t context) {
    uint64_t* given = callSoundBefore(GET_ON_SOUND_AT_POSITION, answer, count,
                                      arguments, context);
    keepSoundHandle(given, count, arguments);
    return given;
}

static uint64_t* soundStopped(uint64_t* answer, int count,
                              const uint64_t* arguments, uint64_t context) {
    unsigned handle = 0;
    const int read = count >= 1 && global_soundWatch
        && readDword((uint64_t)(uintptr_t)arguments, &handle) && handle;
    uint64_t* given = callSoundBefore(GET_ON_SOUND_STOP, answer, count,
                                      arguments, context);
    if (!read) return given;
    if (InterlockedCompareExchange(&global_loopHandle, 0, (LONG)handle) == (LONG)handle)
        InterlockedExchange(&global_loopStopped, 1);
    InterlockedCompareExchange(&global_oneOffHandle, 0, (LONG)handle);
    return given;
}

static void wrapSoundNatives(void) {
    if (!global_soundsFound || global_soundsWrapped) return;
    int wrapped = 0;
    for (int i = 0; i < GET_ON_SOUND_NATIVES; ++i) {
        SoundNative* n = &global_soundNatives[i];
        if (n->before) {
            ++wrapped;
            continue;
        }
        uint64_t table = 0, caller = 0, held = 0;
        if (!readQword(n->record, &table) || !table) return;
        if (!inModule(table) || !readQword(table, &caller)
            || !codeMatches(caller + GET_ON_PLAIN_CALL_AT, plainCallPattern)
            || !readQword(n->record + GET_ON_NATIVE_FUNCTION_AT, &held)
            || (inCode(held) ? held != n->code : !executableMemory(held))) {
            global_soundsWrapped = -1;
            writeLog("SKIP the game's %s is not a script native as Let's Get "
                     "On With It expects it, so the lift's skip cannot tell "
                     "when the lift motor's sound loop stops, nor stop it or "
                     "the lift's ascent sound after the landing", n->name);
            return;
        }
        InterlockedExchange64(&n->before, (LONG64)held);
        LONG64 was = 0;
        GET_ON_GUARD_TRY {
            was = InterlockedCompareExchange64(
                (volatile LONG64*)(uintptr_t)(n->record + GET_ON_NATIVE_FUNCTION_AT),
                (LONG64)(uintptr_t)n->watcher, (LONG64)held);
        } GET_ON_GUARD_EXCEPT { was = 0; }
        if ((uint64_t)was != held) {
            InterlockedExchange64(&n->before, 0);
            return;
        }
        ++wrapped;
    }
    if (wrapped == GET_ON_SOUND_NATIVES) global_soundsWrapped = 1;
}

static void keepSoundWatch(void) {
    wrapSoundNatives();
    const LoopStop* watched = nullptr;
    if (global_soundsWrapped > 0) {
        const SceneSkip* row = sceneSkipFor(currentTaskName());
        watched = row && row->ending ? row->ending->loop : nullptr;
    }
    if (watched == global_soundWatch) return;
    global_soundWatch = nullptr;
    InterlockedExchange(&global_loopHandle, 0);
    InterlockedExchange(&global_loopStopped, 0);
    InterlockedExchange(&global_oneOffHandle, 0);
    InterlockedExchange(&global_oneOffPlayed, 0);
    global_soundWatch = watched;
}

static uint64_t callPartTwoNative(uint64_t code, const uint64_t* arguments,
                                  int count) {
    uint64_t answer = 0;
    ((PartTwoNativeFn)code)(&answer, count, arguments, 0);
    return answer;
}

static int changeScriptState(uint64_t instance, uint64_t state) {
    return instance && global_partTwoStateChange
        && ((StateChangeFn)global_partTwoStateChange)(instance, state, 0, 0) != 0;
}

static int animationPlace(uint64_t object, uint64_t animation, float* phase,
                          float* frame) {
    const uint64_t arguments[3] = { object, GET_ON_ANIMATION_LAYERS, animation };
    uint64_t answer = 0;
    ((PartTwoNativeFn)global_partTwoPhaseReader)(&answer, 3, arguments, 0);
    memcpy(phase, &answer, sizeof(*phase));
    answer = 0;
    ((PartTwoNativeFn)global_partTwoFrameReader)(&answer, 3, arguments, 0);
    memcpy(frame, &answer, sizeof(*frame));
    return *phase > 0.0f && *phase <= 1.0f && *frame > 0.0f;
}

static void setAnimationPhase(uint64_t object, uint64_t animation, float phase) {
    uint64_t arguments[4] = { object, 0, GET_ON_ANIMATION_LAYERS, animation };
    memcpy(&arguments[1], &phase, sizeof(phase));
    uint64_t answer = 0;
    ((PartTwoNativeFn)global_partTwoPhaseNative)(&answer, 4, arguments, 0);
}

static int keepEnding(const SkipChoice* c, int confirmed) {
    if (global_endingRow || !c->row->ending) return 0;
    global_endingScene = c->scene;
    global_endingFromPause = (uint32_t)confirmed;
    global_endingCalled = 0;
    global_endingStepsMade = 0;
    global_endingStepsSaid = 0;
    memset(global_endingStepUnread, 0, sizeof(global_endingStepUnread));
    global_endingRides = 0;
    global_endingRidesTicks = 0;
    global_endingLoop = GET_ON_LOOP_UNSEEN;
    global_endingLoopTicks = 0;
    global_endingQuieted = 0;
    global_endingFinish = 0;
    global_finishLoop = nullptr;
    global_endingRow = c->row;
    return 1;
}

static void stepTowardsEnding(const SceneSkip* row) {
    const AnimationEnd* e = row->ending;
    for (int i = 0; i < e->stepCount && i < GET_ON_STEPS_MOST; ++i) {
        const AnimationStep* s = &e->steps[i];
        if (!conditionHolds(s->during)) continue;
        const uint32_t bit = 1u << i;
        const int unsaid = !(global_endingStepsSaid & bit);
        float phase = 0.0f, frame = 0.0f;
        if (!animationPlace(s->objectId, s->animationId, &phase, &frame)) {
            if (++global_endingStepUnread[i] >= GET_ON_STEP_UNREAD_FRAMES && unsaid) {
                global_endingStepsSaid |= bit;
                writeLog("SKIP %s could not be read during %s, so the skip "
                         "asked during %s waits for the game to get past it",
                         s->what, s->during->states[0], row->scene);
            }
            return;
        }
        global_endingStepUnread[i] = 0;
        if (frame >= s->frame) return;
        const double to = (double)phase * (s->frame + GET_ON_STEP_FRAME_PAST) / frame;
        if (to > 1.0) {
            if (unsaid) {
                global_endingStepsSaid |= bit;
                writeLog("SKIP %s ends before its frame %.0f, so it was not "
                         "moved on and the skip asked during %s waits for the "
                         "game to get past it", s->what, s->frame, row->scene);
            }
            return;
        }
        if ((global_endingStepsMade & bit) && unsaid) {
            global_endingStepsSaid |= bit;
            writeLog("SKIP %s was moved on to its frame %.0f, but on a later "
                     "frame it was short of it again, so it is moved on again",
                     s->what, s->frame);
        }
        global_endingStepsMade |= bit;
        setAnimationPhase(s->objectId, s->animationId, (float)to);
        return;
    }
}

static void endLoopBeforeStart(const SceneSkip* row) {
    const LoopStop* l = row->ending->loop;
    if (!l || global_endingLoop != GET_ON_LOOP_UNSEEN) return;
    uint64_t state = 0, instance = 0;
    if (!runningInstance(l->scriptId, &state, &instance) || state == l->overId) {
        global_endingLoop = GET_ON_LOOP_NONE;
        InterlockedExchange(&global_oneOffHandle, 0);
        return;
    }
    if (state == l->playingId) return;
    if (changeScriptState(instance, l->overId)) {
        global_endingLoop = GET_ON_LOOP_ENDED;
        InterlockedExchange(&global_oneOffHandle, 0);
        return;
    }
    global_endingLoop = GET_ON_LOOP_LEFT;
    InterlockedExchange(&global_oneOffHandle, 0);
    if (global_partTwoStateChange)
        writeLog("SKIP %s could not be moved to %s before %s had started, "
                 "so the loop may start, and is left for Let's Get On With It "
                 "to stop after the landing of the skip asked during %s",
                 l->script, l->over, l->what, row->scene);
}

#define GET_ON_MOVE_UNREAD     0
#define GET_ON_MOVE_THERE      1
#define GET_ON_MOVE_TOO_SHORT  2
#define GET_ON_MOVE_MADE       3

static int moveAnimationOn(uint64_t object, uint64_t animation, float target) {
    float phase = 0.0f, frame = 0.0f;
    if (!animationPlace(object, animation, &phase, &frame)) return GET_ON_MOVE_UNREAD;
    if (frame >= target) return GET_ON_MOVE_THERE;
    const double to = (double)phase * (target + GET_ON_STEP_FRAME_PAST) / frame;
    if (to > 1.0) return GET_ON_MOVE_TOO_SHORT;
    setAnimationPhase(object, animation, (float)to);
    return GET_ON_MOVE_MADE;
}

static int ridesAtLanding(const SceneSkip* row) {
    const LoopStop* l = row->ending->loop;
    if (!l) return 1;
    const struct {
        uint32_t    done;
        uint64_t    object;
        uint64_t    animation;
        const char* what;
    } rides[2] = {
        { GET_ON_RIDE_LOOP_DONE, l->objectId, l->animationId, l->waitsOn },
        { GET_ON_RIDE_LATER_DONE, l->laterObjectId, l->laterAnimationId, l->laterWhat },
    };
    int waiting = 0;
    for (int i = 0; i < 2; ++i) {
        if (global_endingRides & rides[i].done) continue;
        const int moved = moveAnimationOn(rides[i].object, rides[i].animation,
                                          l->landingFrame);
        if (moved == GET_ON_MOVE_UNREAD) {
            if (global_endingRidesTicks + 1 < GET_ON_STEP_UNREAD_FRAMES) {
                waiting = 1;
                continue;
            }
            writeLog("SKIP %s could not be read before the end of the skip "
                     "asked during %s was set, so it was not moved on to its "
                     "frame %.0f", rides[i].what, row->scene, l->landingFrame);
        } else if (moved == GET_ON_MOVE_TOO_SHORT) {
            writeLog("SKIP %s ends before its frame %.0f, so it was not moved "
                     "on at the skip asked during %s", rides[i].what,
                     l->landingFrame, row->scene);
        } else {
            if (rides[i].done == GET_ON_RIDE_LOOP_DONE)
                global_endingRides |= GET_ON_RIDE_LOOP_THERE;
            else if (moved == GET_ON_MOVE_MADE)
                global_endingFinish |= GET_ON_FINISH_LATER_MOVED;
        }
        global_endingRides |= rides[i].done;
    }
    if (!waiting) return 1;
    ++global_endingRidesTicks;
    return 0;
}

static int loopStoppedBeforeEnd(const SceneSkip* row) {
    const LoopStop* l = row->ending->loop;
    if (!l || global_endingLoop >= GET_ON_LOOP_STOPPED) return 1;
    if (global_soundWatch == l && global_loopStopped) {
        global_endingLoop = GET_ON_LOOP_STOPPED;
        return 1;
    }
    if (!(global_endingRides & GET_ON_RIDE_LOOP_THERE)) {
        global_endingLoop = GET_ON_LOOP_LEFT;
        return 1;
    }
    if (global_endingLoop != GET_ON_LOOP_MOVED) {
        global_endingLoop = GET_ON_LOOP_MOVED;
        global_endingLoopTicks = 0;
        return 0;
    }
    moveAnimationOn(l->objectId, l->animationId, l->landingFrame);
    if (++global_endingLoopTicks <= GET_ON_LOOP_STOP_TICKS) return 0;
    global_endingLoop = GET_ON_LOOP_UNCONFIRMED;
    return 1;
}

static void stopRideMusic(const RideQuiet* q, const SceneSkip* row) {
    const MusicParts* m = &global_musicParts;
    if (!m->slotStop) return;
    const uint64_t manager = gameTableEntry(m->managerEntry);
    unsigned char on = 0;
    uint64_t playlist = 0;
    if (!manager || !readByte(manager + GET_ON_MUSIC_ON_AT, &on)
        || !readQword(manager + m->playingPlaylistAt, &playlist)) {
        writeLog("SKIP the music manager could not be read at the landing of "
                 "the skip asked during %s, so the ride's music may play on",
                 row->scene);
        return;
    }
    if (!on || playlist != q->musicId) return;
    ((SlotStopFn)m->slotStop)(manager, GET_ON_MUSIC_SLOT_PLAYING,
                              GET_ON_RIDE_MUSIC_FADE, 0, 0);
    global_endingQuieted |= GET_ON_QUIETED_MUSIC;
}

static void stopRideShake(const RideQuiet* q) {
    if (!q->shakeId || !global_partTwoCameraAnimationDisable) return;
    const float fade = GET_ON_RIDE_SHAKE_FADE;
    uint64_t arguments[2] = { q->shakeId, 0 };
    memcpy(&arguments[1], &fade, sizeof(fade));
    callPartTwoNative(global_partTwoCameraAnimationDisable, arguments, 2);
    global_endingQuieted |= GET_ON_QUIETED_SHAKE;
}

static void quietTheLanding(const SceneSkip* row) {
    const RideQuiet* q = row->ending->quiet;
    if (q && global_partTwoStateChange) {
        uint64_t state = 0, instance = 0;
        if (runningInstance(q->dialogueId, &state, &instance) && state != q->overId) {
            if (changeScriptState(instance, q->overId))
                global_endingQuieted |= GET_ON_QUIETED_DIALOGUE;
            else
                writeLog("SKIP %s could not be moved to %s at the landing of the "
                         "skip asked during %s, so the ride's lines may play on",
                         q->dialogue, q->over, row->scene);
        }
    }
    if (q && global_partTwoEntityExists && global_partTwoStopSpeaking) {
        for (size_t i = 0; i < sizeof(majorCharacters) / sizeof(majorCharacters[0]); ++i) {
            const uint64_t who = idOfName(majorCharacters[i]);
            if (!callPartTwoNative(global_partTwoEntityExists, &who, 1)) continue;
            callPartTwoNative(global_partTwoStopSpeaking, &who, 1);
            global_endingQuieted |= GET_ON_QUIETED_SPEAKERS;
        }
    }
    if (q) stopRideMusic(q, row);
    if (q) stopRideShake(q);
    const LoopStop* l = row->ending->loop;
    if (!l) return;
    const LONG oneOff = global_soundWatch == l
                            ? InterlockedExchange(&global_oneOffHandle, 0) : 0;
    if (oneOff) {
        const uint64_t handle = (uint32_t)oneOff;
        callPartTwoNative(global_soundNatives[GET_ON_SOUND_STOP].code, &handle, 1);
        global_endingQuieted |= GET_ON_QUIETED_ONE_OFF;
    }
}

static void playSoundAtJoint(uint64_t sound, uint64_t object, uint64_t joint) {
    const uint64_t arguments[5] = { sound, object, joint, 0, 0 };
    callPartTwoNative(global_soundNatives[GET_ON_SOUND_AT_JOINT].code, arguments, 5);
}

static void finishSoundScript(void) {
    const LoopStop* l = global_finishLoop;
    if (!l) return;
    const SceneSkip* row = global_finishRow;
    const uint64_t task = currentTaskName();
    uint64_t state = 0, instance = 0;
    const int running = runningInstance(l->scriptId, &state, &instance);
    const int over = !running || state == l->overId;
    if ((task != row->sceneId && task != row->targetId)
        || (running && instance != global_finishInstance)
        || (over && !global_finishEndedEarly)) {
        if (over) global_endingFinish |= GET_ON_FINISH_BY_ITSELF;
        global_finishLoop = nullptr;
        global_endingFinish &= ~GET_ON_FINISH_WAITING;
        return;
    }
    float phase = 0.0f, frame = 0.0f;
    const int laterRead = animationPlace(l->laterObjectId, l->laterAnimationId, &phase, &frame);
    const int loopRead = !laterRead
                         && animationPlace(l->objectId, l->animationId, &phase, &frame);
    const float margin = laterRead && !over ? GET_ON_LATER_MARGIN_FRAMES : 0.0f;
    if (laterRead || loopRead) {
        global_finishUnread = 0;
        if (frame < l->laterFrame + margin) return;
    } else if (++global_finishUnread < GET_ON_STEP_UNREAD_FRAMES)
        return;
    global_finishLoop = nullptr;
    global_endingFinish &= ~GET_ON_FINISH_WAITING;
    if (loopRead) global_endingFinish |= GET_ON_FINISH_LATER_UNREAD;
    else if (!laterRead) global_endingFinish |= GET_ON_FINISH_RIDES_UNREAD;
    const int later = global_soundsFound;
    if (over) {
        global_endingFinish |= GET_ON_FINISH_BY_ITSELF;
        if (later) {
            playSoundAtJoint(l->laterSoundId, l->laterObjectId, l->laterJointId);
            global_endingFinish |= GET_ON_FINISH_LATER_SOUND;
        }
        return;
    }

    const int inPlaying = state == l->playingId;
    const int watched = global_soundWatch == l;
    const LONG kept = inPlaying && watched && !global_loopStopped ? global_loopHandle : 0;
    const int heldByLater = !kept && inPlaying && watched && global_loopStopped;
    char held[256];
    if (kept) {
        const int beforeOneOff = !global_oneOffPlayed;
        global_endingFinish |= beforeOneOff ? GET_ON_FINISH_HELD_OTHER
                                            : GET_ON_FINISH_HELD_LOOP;
        formatInto(held, sizeof(held), "held in %s by its wait for %s to reach "
                   "its frame %.0f", l->playing, l->waitsOn,
                   beforeOneOff ? l->oneOffFrame : l->frame);
        playSoundAtJoint(l->stopSoundId, l->objectId, l->stopJointId);
        const uint64_t handle = (uint32_t)kept;
        callPartTwoNative(global_soundNatives[GET_ON_SOUND_STOP].code, &handle, 1);
        InterlockedCompareExchange(&global_loopHandle, 0, kept);
        global_endingFinish |= GET_ON_FINISH_LOOP_STOPPED;
    } else if (heldByLater) {
        global_endingFinish |= GET_ON_FINISH_HELD_LATER;
        formatInto(held, sizeof(held), "held in %s by its wait for %s to reach "
                   "its frame %.0f", l->playing, l->laterWhat, l->laterFrame);
    } else {
        global_endingFinish |= GET_ON_FINISH_HELD_OTHER;
        if (inPlaying)
            formatInto(held, sizeof(held), "held in %s by a wait that could not "
                       "be told, the handle of %s not being kept, so the loop "
                       "may play on", l->playing, l->what);
        else
            formatInto(held, sizeof(held), "held in a state before %s",
                       l->playing);
    }
    if (later) {
        playSoundAtJoint(l->laterSoundId, l->laterObjectId, l->laterJointId);
        global_endingFinish |= GET_ON_FINISH_LATER_SOUND;
    }
    const int moved = changeScriptState(instance, l->overId);
    global_endingFinish |= moved ? GET_ON_FINISH_MOVED : GET_ON_FINISH_LEFT;
    if (heldByLater && loopRead && moved) return;
    char when[192];
    if (laterRead)
        formatInto(when, sizeof(when), "when %s passed its frame %.0f", l->laterWhat,
                   l->laterFrame + margin);
    else if (loopRead)
        formatInto(when, sizeof(when), "when %s passed its frame %.0f with %s no "
                   "longer playing", l->waitsOn, l->laterFrame, l->laterWhat);
    else
        formatInto(when, sizeof(when), "when neither %s nor %s could be read",
                   l->laterWhat, l->waitsOn);
    writeLog("SKIP %s had not reached %s %s after the landing of the skip "
             "asked during %s, %s; Let's Get On With It %s%s%s%s%s%s%s it to "
             "%s",
             l->script, l->over, when, row->scene, held,
             kept ? "played " : "", kept ? l->stopSound : "",
             kept ? " and stopped the loop, " : "",
             later ? "played " : "", later ? l->laterSound : "",
             later ? ", " : "", moved ? "moved" : "could not move", l->over);
}

static void partTwoEndingTick(void) {
    finishSoundScript();
    const SceneSkip* row = global_endingRow;
    if (!row) return;
    const AnimationEnd* e = row->ending;
    if (global_endingCalled) {
        if (conditionHolds(e->landed)) {
            if (e->loop && global_partTwoStateChange) {
                uint64_t state = 0, instance = 0;
                const int running = runningInstance(e->loop->scriptId, &state, &instance);
                global_finishInstance = running ? instance : 0;
                global_finishEndedEarly = global_endingLoop == GET_ON_LOOP_ENDED;
                global_finishUnread = 0;
                global_finishLoop = e->loop;
                global_finishRow = row;
                global_endingFinish |= GET_ON_FINISH_WAITING;
            }
            quietTheLanding(row);
            global_endingRow = nullptr;
            global_lastTimeAdded = speedrunJump(row);
            ++global_skipsMade;
            global_lastHow = GET_ON_SKIP_BY_TABLE;
            global_lastScene = global_endingScene;
            global_lastTarget = row->targetId;
            global_lastFrame = global_lastFrom = 0.0f;
            global_lastFromPause = global_endingFromPause;
        } else if (GetTickCount64() - global_endingCalledAt > GET_ON_ENDING_LANDS_MS) {
            global_endingRow = nullptr;
            writeLog("SKIP %s's animation was moved on to its end during %s, but "
                     "%s did not reach %s within %u s, so the skip was not "
                     "counted", e->object, row->scene, e->landed->script,
                     e->landed->states[0], GET_ON_ENDING_LANDS_MS / 1000u);
        }
        return;
    }
    const SkipChoice* c = &global_partTwoChoice;
    if (global_partTwoChoiceAnswer <= 0 || c->how != GET_ON_SKIP_BY_TABLE
        || c->row != row) {
        if (currentTaskName() != row->sceneId || !conditionHolds(row->condition)) {
            global_endingRow = nullptr;
            writeLog("SKIP the skip asked during %s was not made: %s's animation "
                     "could not yet be moved on to its end when the scene was "
                     "over", row->scene, e->object);
        }
        return;
    }
    const uint64_t root = partTwoMenuRoot();
    if (root && partTwoMenuUp(root) != 0) return;
    endLoopBeforeStart(row);
    if (!conditionHolds(e->ready)) {
        stepTowardsEnding(row);
        return;
    }
    if (!ridesAtLanding(row) || !loopStoppedBeforeEnd(row)) return;
    float phase = 0.0f, frame = 0.0f;
    if (!animationPlace(e->objectId, e->animationId, &phase, &frame)) return;
    global_endingCalled = 1;
    global_endingCalledAt = GetTickCount64();
    setAnimationPhase(e->objectId, e->animationId, 1.0f);
}

static void closePauseMenu(const SceneSkip* row) {
    const PagePopParts* p = &global_pagePop;
    if (!p->popToPage) return;
    uint64_t stack = 0;
    GET_ON_GUARD_TRY { stack = ((PageStackFn)p->stackGetter)(); }
    GET_ON_GUARD_EXCEPT { stack = 0; }
    if (!stack || stack > GET_ON_LARGEST_POINTER - GET_ON_POP_WRITTEN_END
        || !writableMemory(stack + GET_ON_POP_WRITTEN_FROM,
                           GET_ON_POP_WRITTEN_END - GET_ON_POP_WRITTEN_FROM)) {
        writeLog("PAUSE the pause menu's page stack could not be had, so the "
                 "skip asked during %s is made once the pause menu is closed",
                 row->scene);
        return;
    }
    ((PopToPageFn)p->popToPage)(stack, GET_ON_POP_EVERY_PAGE);
}

static int partTwoSkip(int confirmed) {
    static const char* const countdownLost =
        "SKIP the menu root's skip countdown could not be read or written, so "
        "the skip key made no skip";
    const PartTwoParts* p = &global_partTwoParts;
    const SkipChoice* c = &global_partTwoChoice;
    if (global_partTwoChoiceAnswer <= 0 || !c->how) return 0;
    if (confirmed && (c->how != GET_ON_SKIP_BY_TABLE || c->cinematic)) return 0;
    if (c->how == GET_ON_SKIP_BY_STOP) {
        const uint64_t menuRoot = partTwoMenuRoot();
        if (menuRoot && partTwoMenuUp(menuRoot) != 0) return 0;
        return stopCreditsMovie(c->row);
    }

    const uint64_t root = partTwoMenuRoot();
    if (!root) {
        partTwoSayOnce(GET_ON_SAID_ROOT, "SKIP the menu root (Menu2::RootGame) was "
                                  "not there, or not the one whose update "
                                  "makes the skip, so the skip key made no "
                                  "skip");
        return 0;
    }
    if (!confirmed) {
        const int menuUp = partTwoMenuUp(root);
        if (menuUp < 0)
            partTwoSayOnce(GET_ON_SAID_MENU, "SKIP the game could not be asked whether "
                                      "an in-game menu is up, so the skip key "
                                      "made no skip");
        if (menuUp) return 0;
    }
    if (c->how == GET_ON_SKIP_BY_TABLE
        && c->row->action == GET_ON_SKIP_ACTION_END_ANIMATION) {
        if (!keepEnding(c, confirmed)) return 0;
        if (confirmed) closePauseMenu(c->row);
        return 1;
    }
    unsigned waiting = 0;
    if (!readDword(root + p->countdown, &waiting)) {
        partTwoSayOnce(GET_ON_SAID_COUNTDOWN, countdownLost);
        return 0;
    }
    if ((int)waiting >= 0) return 0;

    global_partTwoWaitHow = c->how;
    global_partTwoWaitRow = c->row;
    global_partTwoWaitFromPause = (uint32_t)confirmed;
    global_partTwoWaitScene = c->scene;
    global_partTwoWaitNode = c->node;
    global_partTwoWaitSkipTo = c->skipTo;
    global_partTwoWaitCheckpoint = c->checkpoint;
    global_partTwoWaitTicks = 0;
    if (!writeDword(root + p->countdown, GET_ON_PART_TWO_COUNTDOWN)) {
        partTwoSayOnce(GET_ON_SAID_COUNTDOWN, countdownLost);
        return 0;
    }
    InterlockedExchange(&global_partTwoWaitAbandoned, 0);
    InterlockedExchange64(&global_partTwoWaitRoot, (LONG64)root);
    return 1;
}

static int partTwoStillOffered(void) {
    const PartTwoParts* p = &global_partTwoParts;
    uint64_t manager = 0;
    if (!readQword(p->managerPointer, &manager) || !manager) return 0;
    const int offered = partTwoRowShown(manager);
    uint64_t node = 0, skipTo = 0, checkpoint = 0;
    int asked = offered >= 0;
    if (offered > 0) {
        GET_ON_GUARD_TRY {
            node = ((SkipTargetFn)p->skipTarget)(manager, &skipTo, &checkpoint);
        } GET_ON_GUARD_EXCEPT { asked = 0; }
    }
    if (!asked) partTwoSayOnce(GET_ON_SAID_OFFER, offerFaulted);
    return asked && offered > 0 && node == global_partTwoWaitNode
        && skipTo == global_partTwoWaitSkipTo
        && checkpoint == global_partTwoWaitCheckpoint;
}

static uint64_t partTwoEventEntry(void) {
    uint64_t entry = 0;
    GET_ON_GUARD_TRY {
        entry = ((EventEntryFn)global_partTwoParts.eventEntry)(
            PART_TWO_EVENT_ENTRY);
    } GET_ON_GUARD_EXCEPT { entry = 0; }
    if (!entry || entry > GET_ON_LARGEST_POINTER - eventEntryTouchedEnd
        || !writableMemory(entry + eventEntryTouchedFrom,
                           eventEntryTouchedEnd - eventEntryTouchedFrom))
        return 0;
    return entry;
}

static int partTwoBroadcast(void) {
    const PartTwoParts* p = &global_partTwoParts;
    BoxedValue skipToName = { global_partTwoWaitSkipTo, 0, GET_ON_BOXED_NAME };
    BoxedValue atCheckpoint = { global_partTwoWaitCheckpoint, 0, GET_ON_BOXED_NAME };
    BoxedValue none = { 0, 0, 0 };
    BoxedValue alsoNone = { 0, 0, 0 };
    const uint64_t event = idOfName("cinematic-skip");
    const uint64_t entry = partTwoEventEntry();
    if (!entry) {
        partTwoSayOnce(GET_ON_SAID_BROADCAST, "SKIP the game could not be set to hand "
                                       "the skip event to the scripts at "
                                       "once, so the skip key made no skip");
        return 0;
    }
    const unsigned char was = ((DeliverAtOnceFn)p->deliverAtOnce)(entry, 1);
    ((BroadcastFn)p->broadcast)(p->scriptManager, event, &skipToName,
                                &atCheckpoint, &none, &alsoNone);
    const uint64_t again = partTwoEventEntry();
    if (again)
        ((DeliverAtOnceFn)p->deliverAtOnce)(again, was);
    else
        partTwoSayOnce(SAID_RESTORE, "SKIP the game's handing of events to the "
                                     "scripts could not be set back after the "
                                     "skip key's skip event");
    return 1;
}

static void partTwoRowSkip(uint64_t countdown) {
    const SceneSkip* row = global_partTwoWaitRow;
    SkipChoice now;
    if (!row || partTwoResolve(&now) <= 0 || now.how != GET_ON_SKIP_BY_TABLE
        || now.row != row || now.node != global_partTwoWaitNode
        || (now.cinematic && !partTwoBroadcast())) {
        writeDword(countdown, GET_ON_PART_TWO_NO_COUNTDOWN);
        return;
    }
    writeDword(countdown, GET_ON_PART_TWO_NO_COUNTDOWN);
    unsigned char skipped = 0;
    GET_ON_GUARD_TRY {
        skipped = ((SkipToFn)global_partTwoParts.skipTo)(global_partTwoWaitNode,
                                                         idOfName("default"));
    } GET_ON_GUARD_EXCEPT { skipped = 0; }
    if (!skipped) {
        writeLog("SKIP the game refused to play the skip's target, %s, from "
                 "its checkpoint", row->target);
        global_markRow = nullptr;
        return;
    }
    global_lastTimeAdded = speedrunJump(row);
    ++global_skipsMade;
    global_lastHow = GET_ON_SKIP_BY_TABLE;
    global_lastScene = global_partTwoWaitScene;
    global_lastTarget = row->targetId;
    global_lastFrame = global_lastFrom = 0.0f;
    global_lastFromPause = global_partTwoWaitFromPause;
    if (row->thenId) {
        global_partTwoThenTask = row->thenId;
        global_partTwoThenUntil = GetTickCount64() + GET_ON_PART_TWO_THEN_MS;
    }
    if (row->landingMove && global_partTwoStateChange) {
        global_landingMoveRow = row;
        global_landingMoveSince = GetTickCount64();
        global_landingMoveAt = 0;
    }
}

static void landingMoveTick(void) {
    const SceneSkip* row = global_landingMoveRow;
    if (!row) return;
    const LandingMove* m = row->landingMove;
    const ULONGLONG now = GetTickCount64();
    if (currentTaskName() != row->targetId) {
        if (global_landingMoveAt || now - global_landingMoveSince > GET_ON_LANDING_WAIT_MS)
            global_landingMoveRow = nullptr;
        return;
    }
    if (!global_landingMoveAt) global_landingMoveAt = now;
    if (now - global_landingMoveAt > GET_ON_LANDING_MOVE_MS) {
        global_landingMoveRow = nullptr;
        return;
    }
    uint64_t state = 0, instance = 0;
    if (!runningInstance(m->scriptId, &state, &instance) || state != m->waitingId)
        return;
    global_landingMoveRow = nullptr;
    if (!changeScriptState(instance, m->nextId))
        writeLog("SKIP %s could not be moved from %s to %s after the landing "
                 "of the skip asked during %s", m->script, m->waiting, m->next,
                 row->scene);
}

static void partTwoCountdownRead(void* registers, void* user) {
    (void)user;
    const uint64_t root = loaderHookRegister(registers, LOADER_REGISTER_R14);
    if (!root || root != (uint64_t)global_partTwoWaitRoot) return;
    const uint64_t countdown = root + global_partTwoParts.countdown;
    unsigned now = 0;
    if (!readDword(countdown, &now) || now == 1 || now == 2) return;
    if ((uint64_t)InterlockedCompareExchange64(&global_partTwoWaitRoot, 0,
                                               (LONG64)root) != root
        || now != 0)
        return;
    if (global_partTwoWaitAbandoned) {
        writeDword(countdown, GET_ON_PART_TWO_NO_COUNTDOWN);
        return;
    }
    if (global_partTwoWaitHow == GET_ON_SKIP_BY_TABLE) {
        partTwoRowSkip(countdown);
        return;
    }
    if (!partTwoStillOffered() || !partTwoBroadcast()) {
        writeDword(countdown, GET_ON_PART_TWO_NO_COUNTDOWN);
        return;
    }
    uint64_t name = 0;
    readQword(global_partTwoWaitNode + GET_ON_NODE_NAME, &name);
    ++global_skipsMade;
    global_lastHow = GET_ON_SKIP_BY_GAME;
    global_lastScene = 0;
    global_lastTarget = name;
    global_lastFrame = global_lastFrom = 0.0f;
    global_lastFromPause = 0;
    global_lastTimeAdded = global_lastFadeAdded = 0.0f;
}

static void partTwoWatchCountdown(void) {
    const uint64_t root = (uint64_t)global_partTwoWaitRoot;
    if (!root || global_partTwoWaitAbandoned) return;
    unsigned waiting = 0;
    if (partTwoMenuRoot() != root
        || !readDword(root + global_partTwoParts.countdown, &waiting)) {
        InterlockedExchange(&global_partTwoWaitAbandoned, 1);
        return;
    }
    if (waiting > GET_ON_PART_TWO_COUNTDOWN) {
        InterlockedCompareExchange64(&global_partTwoWaitRoot, 0, (LONG64)root);
        return;
    }
    if (++global_partTwoWaitTicks < GET_ON_PART_TWO_WAIT_TICKS) return;
    if ((uint64_t)InterlockedCompareExchange64(&global_partTwoWaitRoot, 0,
                                               (LONG64)root) != root)
        return;
    writeDword(root + global_partTwoParts.countdown, GET_ON_PART_TWO_NO_COUNTDOWN);
    partTwoSayOnce(GET_ON_SAID_NOT_COUNTED, "SKIP the game did not count down the "
                                     "skip the skip key started, so the skip "
                                     "key withdrew it");
}

static void partTwoSkipWhenAsked(void) {
    partTwoWatchCountdown();
    const int pressed = skipPressed();
    const int confirmed = InterlockedExchange(&global_pauseSkipAsked, 0) != 0;
    if (global_partTwoThenTask) {
        const SkipChoice* c = &global_partTwoChoice;
        if (GetTickCount64() > global_partTwoThenUntil)
            global_partTwoThenTask = 0;
        else if (global_partTwoChoiceAnswer > 0 && c->how == GET_ON_SKIP_BY_GAME
                 && c->scene == global_partTwoThenTask
                 && !global_partTwoWaitRoot && partTwoSkip(0))
            global_partTwoThenTask = 0;
    }
    if ((pressed && keyOn()) || confirmed) partTwoSkip(confirmed);
}


static uint64_t currentTaskName(void) {
    uint64_t task = 0, name = 0;
    if (global_partTwo) task = global_partTwoTable ? currentTaskPartTwo() : 0;
    else task = global_currentTask;
    if (task) readQword(task + GET_ON_NODE_NAME, &name);
    return name;
}

static int cinematicStopsTimer(void) {
    uint64_t manager = 0;
    unsigned char stopped = 0;
    const uint64_t pointer = global_partTwo ? global_partTwoParts.managerPointer
                                            : global_moduleBase + GET_ON_CINEMATIC_MANAGER_RVA;
    return readQword(pointer, &manager) && manager
        && readByte(manager + GET_ON_CINEMATIC_TIMER_STOPPED, &stopped) && stopped;
}

static int menuUpNow(void) {
    if (!global_partTwo) return inGameMenuUp();
    const uint64_t root = partTwoMenuRoot();
    return root && partTwoMenuUp(root) > 0;
}

static void landingFadeTick(void) {
    const uint64_t target = global_landingTarget;
    if (!target) return;
    double playing = 0.0, chapter = 0.0;
    if (!speedrunModeOn() || !gameInfoDouble(global_timePlayingAt, &playing)
        || !speedrunChapter(&chapter)) {
        global_landingTarget = 0;
        return;
    }
    const uint64_t current = currentTaskName();
    const double played = playing - global_landingPlaying;
    const double counted = chapter - global_landingChapter;
    const int looked = global_landingLooked;
    global_landingLooked = 1;
    global_landingPlaying = playing;
    global_landingChapter = chapter;
    if (!looked) {
        global_landingStarted = current == target;
        return;
    }
    if (!global_landingStarted) {
        if (current != target) {
            if (GetTickCount64() - global_landingSince > GET_ON_LANDING_WAIT_MS)
                global_landingTarget = 0;
            return;
        }
        global_landingStarted = 1;
    } else if (current != target) {
        global_landingTarget = 0;
        return;
    }
    if (counted < 0.0) {
        global_landingTarget = 0;
        return;
    }
    const int cinematic = cinematicStopsTimer();
    if (!cinematic && !menuUpNow() && played > counted)
        global_landingStood += played - counted;
    if (counted <= 0.0 && !cinematic) return;
    global_landingTarget = 0;
    if (global_landingStood <= 0.0) return;
    if (global_landingStood > GET_ON_LANDING_FADE_LONGEST) {
        writeLog("SPEEDRUN the speedrun timer stood for %.3f s where the skip "
                 "landed, longer than a landing's fade, so nothing was added "
                 "for it", global_landingStood);
        return;
    }
    if (!setSpeedrunChapter(chapter + global_landingStood)) {
        writeLog("SPEEDRUN the speedrun timer could not be given the %.3f s of "
                 "the fade where the skip landed", global_landingStood);
        return;
    }
    global_lastFadeAdded = (float)global_landingStood;
    global_lastTimeAdded += global_lastFadeAdded;
}


static volatile LONG global_ticking = 0;

static void letsGetOnWithItTick(void* registers, void* user) {
    (void)registers; (void)user;
    if (InterlockedCompareExchange(&global_ticking, 1, 0) != 0) return;
    Settings fresh;
    if (settingsChanged(&fresh)) applySettings(&fresh);
    if (global_partTwo && global_set.enabled) {
        global_partTwoChoiceAnswer = partTwoResolve(&global_partTwoChoice);
        updatePauseOffer();
        partTwoSpeedrunMark();
        landingFadeTick();
        keepPauseWords();
        partTwoSkipWhenAsked();
        keepSoundWatch();
        partTwoEndingTick();
        landingMoveTick();
        ensureSkipPrompt();
        fadeSkipPrompt();
    } else if (global_gameKnown && global_set.enabled) {
        global_currentTask = currentTaskNode();
        updatePauseOffer();
        updateSpeedrunMark();
        landingFadeTick();
        keepPauseWords();
        skipWhenAsked();
        ensureSkipPrompt();
        fadeSkipPrompt();
    } else {
        global_partTwoChoiceAnswer = 0;
        InterlockedExchange(&global_pauseOffer, 0);
        InterlockedExchange(&global_pauseSkipAsked, 0);
        if (global_gameKnown || global_partTwo) keepPauseWords();
    }
    InterlockedExchange(&global_ticking, 0);
}


struct LetsGetOnWithItView {
    uint32_t size;
    uint32_t offered;
    uint64_t scene;
    uint64_t countedFrom;
    uint64_t target;
    uint32_t how;
    uint32_t cinematic;
    float    moveTo;
    uint32_t phase;
    uint32_t skips;
    uint32_t lastHow;
    uint64_t lastScene;
    uint64_t lastTarget;
    float    lastFrame;
    float    lastFrom;
    char     label[64];
    uint32_t pauseOffered;
    uint32_t lastFromPause;
    float    lastTimeAdded;
    uint32_t padButton;
    uint32_t padHeld;
    uint32_t controllerInUse;
    uint32_t pauseLocked;
    float    creditsPlayed;
    float    lastFadeAdded;
    uint32_t endingKept;
    uint32_t endingSteps;
    uint32_t endingLoop;
    uint32_t endingQuieted;
    uint32_t endingFinish;
};

#define GET_ON_VIEW_FIRST_SIZE 160

static_assert(offsetof(LetsGetOnWithItView, lastTimeAdded) + sizeof(float)
                  <= GET_ON_VIEW_FIRST_SIZE
              && offsetof(LetsGetOnWithItView, padHeld)
                  >= GET_ON_VIEW_FIRST_SIZE,
              "the first layout's fields keep their places");
static_assert(offsetof(LetsGetOnWithItView, endingFinish) == 196
                  && sizeof(LetsGetOnWithItView) == 200,
              "endingFinish lies in v1.2.0_beta_5's padding at the layout's end");

extern "C" TLOU_PLUGIN_EXPORT int LetsGetOnWithItDescribe(LetsGetOnWithItView* view) {
    if (!view || view->size < GET_ON_VIEW_FIRST_SIZE) return 0;
    const uint32_t asked = view->size;
    LetsGetOnWithItView v;
    memset(&v, 0, sizeof(v));
    v.size = asked;
    if (global_partTwo && global_set.enabled) {
        const SkipChoice c = global_partTwoChoice;
        const char* label = "";
        v.offered = partTwoPromptOffer(&v.target, &label) ? 1u : 0u;
        v.scene = c.scene;
        v.how = v.offered ? (uint32_t)c.how : 0u;
        v.cinematic = (uint32_t)c.cinematic;
        if (v.offered && promptOn())
            strncpy_s(v.label, sizeof(v.label), label, _TRUNCATE);
    } else if (global_gameKnown && global_set.enabled) {
        uint64_t checkpoint = 0;
        int cinematic = 0, how = 0;
        v.offered = (uint32_t)resolveSkip(&v.scene, &v.target, &checkpoint,
                                          &cinematic, &how, &v.countedFrom);
        v.how = (uint32_t)how;
        v.cinematic = (uint32_t)cinematic;
        if (v.offered) v.moveTo = moveFrameFor(v.scene, cinematic);
        if (v.offered && promptOn())
            strncpy_s(v.label, sizeof(v.label), labelFor(v.scene, cinematic),
                      _TRUNCATE);
    }
    v.phase = promptOn() && global_promptLive ? (uint32_t)global_promptPhase : 0;
    v.skips = global_skipsMade;
    v.lastHow = global_lastHow;
    v.lastScene = global_lastScene;
    v.lastTarget = global_lastTarget;
    v.lastFrame = global_lastFrame;
    v.lastFrom = global_lastFrom;
    v.pauseOffered = global_pauseHooked && global_pauseOffer ? 1u : 0u;
    v.lastFromPause = global_lastFromPause;
    v.lastTimeAdded = global_lastTimeAdded;
    v.padButton = global_set.padButton >= 0
        ? (uint32_t)padButton[global_set.padButton].bit : 0u;
    v.padHeld = v.padButton && (padButtonsHeld() & v.padButton) ? 1u : 0u;
    v.controllerInUse = controllerInUse() ? 1u : 0u;
    v.pauseLocked = global_partTwoPauseLocked ? 1u : 0u;
    const uint64_t player = creditsPlayer();
    if (player) readFloat(player + global_creditsTimeAt, &v.creditsPlayed);
    v.lastFadeAdded = global_lastFadeAdded;
    v.endingKept = !global_endingRow ? 0u : global_endingCalled ? 2u : 1u;
    v.endingSteps = global_endingStepsMade;
    v.endingLoop = (uint32_t)global_endingLoop;
    v.endingQuieted = global_endingQuieted;
    v.endingFinish = global_endingFinish;
    memcpy(view, &v, asked < sizeof(v) ? (size_t)asked : sizeof(v));
    return 1;
}

extern "C" TLOU_PLUGIN_EXPORT const char* PluginName(void) { return "Let's Get On With It"; }
extern "C" TLOU_PLUGIN_EXPORT const char* PluginVersion(void) { return "v1.2.0"; }
extern "C" TLOU_PLUGIN_EXPORT const char* PluginAuthor(void)  { return "mwith77"; }

extern "C" TLOU_PLUGIN_EXPORT int SupportsGame(LoaderHandle) { return 1; }

static volatile LONG global_initCalled = 0;

static DWORD WINAPI standalone(LPVOID) {
    Sleep(2000);
    if (!global_initCalled)
        writeLog("no loader present; nothing can be hooked");
    return 0;
}

static void pathsFrom(const char* modFolder) {
    formatInto(global_iniPath, sizeof(global_iniPath), "%s\\%s.ini", modFolder,
               modBaseName);
    formatInto(global_logPath, sizeof(global_logPath), "%s\\%s.log",
               modFolder, modBaseName);
}

extern "C" TLOU_PLUGIN_EXPORT int Init(LoaderHandle loader) {
    InterlockedExchange(&global_initCalled, 1);
    if (!loaderBind(loader)) return 0;
    loaderWatchBadArguments(PluginName());

    const char* folder = loaderModFolder();
    if (folder && *folder) pathsFrom(folder);

    char oldCopy[MAX_PATH];
    if (oldCopyRuns(oldCopy, sizeof(oldCopy))) {
        writeLog("%s, the Scene Skipper (this mod's old name), is loaded too, "
                 "so Let's Get On With It does nothing until it is removed",
                 oldCopy);
        return 1;
    }
    writeDefaultSettings((HMODULE)&__ImageBase, global_iniPath);
    iniWrittenAt(&global_iniReadAt);
    readSettings(&global_set);
    nameTheTables();

    global_moduleBase = loaderGameModuleBase();
    global_moduleSize = loaderGameModuleSize();
    global_textBase = loaderGameTextBase();
    global_textSize = loaderGameTextSize();
    if (!global_moduleBase || !global_textSize) {
        writeLog("the loader did not give the game's place in memory, so "
                 "Let's Get On With It does nothing");
        return 0;
    }
    const uint32_t stamp = loaderGameTimeDateStamp();
    if (!stamp) {
        writeLog("the loader does not give the game's time stamp, so the "
                 "game's build cannot be checked and Let's Get On With It does "
                 "nothing");
        return 1;
    }
    global_gameKnown = stamp == GET_ON_GAME_BUILD_STAMP;
    if (!global_gameKnown && stamp != GET_ON_PART_TWO_STAMP
        && stamp != GET_ON_PART_TWO_L_STAMP) {
        const char* exe = loaderGameExeName();
        char game[96], built[48];
        if (!exe || !exe[0] || !formatInto(game, sizeof(game), "the game, %s,",
                                           exe))
            formatInto(game, sizeof(game), "the game");
        writeStampDate(built, sizeof(built), stamp);
        writeLog("%s is not tlou-i.exe 1.1.5.0, tlou-ii.exe 1.6.0 or "
                 "tlou-ii-l.exe 1.6.0, the builds Let's Get On With It is made "
                 "for (this game was built on %s), so Let's Get On With It "
                 "does nothing", game, built);
        return 1;
    }
    if (!global_gameKnown) {
        global_game = 2;
        global_partTwo = findPartTwo();
        if (!global_partTwo) return 1;
        if (!hookCode("get_on_skip_countdown",
                      global_partTwoParts.countdownRead, partTwoCountdownRead)) {
            global_partTwo = 0;
            writeLog("SKIP the loader refused the hook where "
                     "Menu2::RootGame::PostRenderUpdate reads the skip "
                     "countdown, so the skip key makes no skips");
            return 1;
        }
        global_gameInfoGetter = findGameInfoGetter();
        global_partTwoTable = findPartTwoTable();
        global_partTwoStates = global_partTwoTable && findPartTwoStates();
        if (global_partTwoStates) {
            findPartTwoStateChange();
            if (findPartTwoPhaseNatives()) {
                findPartTwoQuietParts();
                if (global_partTwoStateChange) findPartTwoSoundParts();
                findPartTwoMusicStop();
                findPartTwoShakeStop();
                findPartTwoPagePop();
            }
        }
        global_speedrunFound = global_partTwoTable && findPartTwoSpeedrun();
        global_creditsFound = global_partTwoTable && findPartTwoCredits();
        global_padFound = global_gameInfoGetter && findPartTwoPad();
        if (findPartTwoPrompt() && !installPromptFiles())
            global_promptPartsFound = 0;
        if (!loaderHookFunction("ScriptManager::ListenerUpdate",
                                listenerUpdateSignature, letsGetOnWithItTick,
                                nullptr)) {
            global_partTwo = 0;
            writeLog("the loader refused the hook on "
                     "ScriptManager::ListenerUpdate, so Let's Get On With It "
                     "does nothing");
            return 1;
        }
        if (global_partTwoTable && findPartTwoPauseMenu()) installPauseMenuSkip();
        return 1;
    }

    global_game = 1;
    global_speedrunFound = 1;
    global_timePlayingFound = 1;
    const uint64_t found = loaderFindFunction("GameTaskSubnode::SkipTo",
                                              skipToSignature);
    GET_ON_GUARD_TRY { global_skipToFunction = found ? entryOfFunction(found) : 0; }
    GET_ON_GUARD_EXCEPT { global_skipToFunction = 0; }
    if (!global_skipToFunction)
        writeLog("GameTaskSubnode::SkipTo was not found, so the skip key makes "
                 "no skips to a task");

    fillPartOnePrompt();
    installPromptFiles();
    fillPartOneCredits();
    fillPartOnePad();

    if (!loaderHookFunction("ScriptManager::ListenerUpdate",
                            listenerUpdateSignature, letsGetOnWithItTick, nullptr)) {
        writeLog("the loader refused the hook on ScriptManager::ListenerUpdate, "
                 "so Let's Get On With It does nothing");
        return 1;
    }
    if (global_skipToFunction) {
        fillPartOnePauseSites();
        installPauseMenuSkip();
    }
    return 1;
}

BOOL APIENTRY DllMain(HMODULE self, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(self);

    char folder[MAX_PATH];
    const DWORD length = GetModuleFileNameA(self, folder, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return TRUE;
    char* slash = strrchr(folder, '\\');
    if (slash) *slash = 0;
    pathsFrom(folder);

    CloseHandle(CreateThread(nullptr, 0, standalone, nullptr, 0, nullptr));
    return TRUE;
}
