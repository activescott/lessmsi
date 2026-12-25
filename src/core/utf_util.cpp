#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <utime.h>
#endif

namespace lessmsi {

static void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back('?');
    }
}

std::string utf16_to_utf8(const uint16_t* data, size_t len) {
    std::string out;
    out.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        uint32_t ch = data[i];
        if (ch >= 0xD800u && ch <= 0xDBFFu && i + 1 < len) {
            uint32_t lo = data[i + 1];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                ch = 0x10000u + (((ch - 0xD800u) << 10) | (lo - 0xDC00u));
                ++i;
            }
        }
        append_utf8(out, ch);
    }
    return out;
}

std::string utf16_to_utf8(const std::u16string& s) {
    return utf16_to_utf8(reinterpret_cast<const uint16_t*>(s.data()), s.size());
}

std::u16string utf8_to_utf16(const std::string& s) {
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        uint32_t cp = 0;
        if (c < 0x80u) {
            cp = c;
            ++i;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < s.size()) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            cp = ((c & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < s.size()) {
            cp = ((c & 0x07u) << 18) |
                 ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(s[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            cp = 0xFFFDu;
            ++i;
        }
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char16_t>(cp));
        } else {
            cp -= 0x10000u;
            out.push_back(static_cast<char16_t>(0xD800u | (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00u | (cp & 0x3FFu)));
        }
    }
    return out;
}

#ifdef _WIN32
std::wstring utf8_to_wstring(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        auto u16 = utf8_to_utf16(s);
        return std::wstring(u16.begin(), u16.end());
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wstring_to_utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring to_win32_long_path(const std::string& utf8_path) {
    std::wstring w = utf8_to_wstring(utf8_path);
    for (auto& ch : w) {
        if (ch == L'/') ch = L'\\';
    }
    // Resolve relative paths via GetFullPathNameW first so \\?\ prefix works properly (#89)
    if (w.size() >= 4 && w.compare(0, 4, L"\\\\?\\") == 0) {
        return w;
    }
    DWORD full_len = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (full_len > 0) {
        std::wstring full(full_len, L'\0');
        DWORD written = GetFullPathNameW(w.c_str(), full_len, full.data(), nullptr);
        if (written > 0 && written < full_len) {
            full.resize(written);
            w = std::move(full);
        }
    }
    if (w.size() >= 4 && w.compare(0, 4, L"\\\\?\\") == 0) {
        return w;
    }
    // UNC network path: \\server\share -> \\?\UNC\server\share (#89)
    if (w.size() >= 2 && w[0] == L'\\' && w[1] == L'\\') {
        return L"\\\\?\\UNC\\" + w.substr(2);
    }
    if (w.size() >= 2 && w[1] == L':') {
        return L"\\\\?\\" + w;
    }
    return w;
}
#endif

// Windows-1252 0x80..0x9F mapping table
static const uint16_t kCp1252Extra[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
};

static bool is_valid_utf8(const uint8_t* data, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t c = data[i];
        if (c < 0x80u) {
            ++i;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1 >= len || (data[i + 1] & 0xC0u) != 0x80u || c < 0xC2u) return false;
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2 >= len || (data[i + 1] & 0xC0u) != 0x80u || (data[i + 2] & 0xC0u) != 0x80u) return false;
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (i + 3 >= len || (data[i + 1] & 0xC0u) != 0x80u || (data[i + 2] & 0xC0u) != 0x80u || (data[i + 3] & 0xC0u) != 0x80u) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

std::string codepage_to_utf8(const uint8_t* data, size_t len, uint16_t codepage) {
    if (len == 0) return {};
    if (codepage == 65001) {
        return std::string(reinterpret_cast<const char*>(data), len);
    }
    // Check if pure ASCII fast path
    bool ascii = true;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] >= 0x80u) {
            ascii = false;
            break;
        }
    }
    if (ascii) {
        return std::string(reinterpret_cast<const char*>(data), len);
    }

    // If codepage is unspecified (0) and the bytes are already valid UTF-8, keep as UTF-8 on all platforms
    if (codepage == 0 && is_valid_utf8(data, len)) {
        return std::string(reinterpret_cast<const char*>(data), len);
    }

#ifdef _WIN32
    UINT cp = (codepage == 0) ? 1252u : static_cast<UINT>(codepage);
    int wlen = MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(data), static_cast<int>(len), nullptr, 0);
    if (wlen > 0) {
        std::wstring ws(static_cast<size_t>(wlen), L'\0');
        MultiByteToWideChar(cp, 0, reinterpret_cast<const char*>(data), static_cast<int>(len), ws.data(), wlen);
        return wstring_to_utf8(ws);
    }
#endif

    // Default / CP1252 / Latin-1 fallback on POSIX
    std::string out;
    out.reserve(len + len / 4);
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        if (b < 0x80u) {
            out.push_back(static_cast<char>(b));
        } else if (b < 0xA0u) {
            append_utf8(out, kCp1252Extra[b - 0x80u]);
        } else {
            append_utf8(out, b);
        }
    }
    return out;
}

std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

bool iequals_ascii(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

bool ends_with_ci(const std::string& str, const std::string& suffix) {
    if (suffix.size() > str.size()) return false;
    return iequals_ascii(str.substr(str.size() - suffix.size()), suffix);
}

std::string escape_control_chars(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c < 0x20u || c == 0x7Fu) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\x%02X", static_cast<unsigned>(c));
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::filesystem::path fs_path_from_utf8(const std::string& utf8) {
#ifdef _WIN32
    return std::filesystem::path(utf8_to_wstring(utf8));
#else
    return std::filesystem::path(utf8);
#endif
}

std::string utf8_from_fs_path(const std::filesystem::path& p) {
#ifdef _WIN32
    return wstring_to_utf8(p.wstring());
#else
    return p.string();
#endif
}

bool create_directories_long(const std::string& utf8_dir, std::string& err) {
    if (utf8_dir.empty()) return true;
#ifdef _WIN32
    std::wstring lp = to_win32_long_path(utf8_dir);
    // Create iteratively from root
    size_t start = 0;
    if (lp.compare(0, 8, L"\\\\?\\UNC\\") == 0) {
        // Skip \\?\UNC\server\share
        size_t s1 = lp.find(L'\\', 8);
        if (s1 != std::wstring::npos) {
            size_t s2 = lp.find(L'\\', s1 + 1);
            start = (s2 == std::wstring::npos) ? lp.size() : s2 + 1;
        } else {
            start = lp.size();
        }
    } else if (lp.compare(0, 4, L"\\\\?\\") == 0) {
        start = (lp.size() >= 7) ? 7 : lp.size(); // Skip \\?\C:\.
    }

    for (size_t pos = start; pos <= lp.size(); ++pos) {
        if (pos == lp.size() || lp[pos] == L'\\') {
            std::wstring sub = lp.substr(0, pos);
            if (!sub.empty() && sub.back() != L':') {
                if (!CreateDirectoryW(sub.c_str(), nullptr)) {
                    DWORD gle = GetLastError();
                    if (gle != ERROR_ALREADY_EXISTS) {
                        err = "CreateDirectoryW failed (error " + std::to_string(gle) + ") for '" + utf8_dir + "'";
                        return false;
                    }
                }
            }
        }
    }
    return true;
#else
    std::error_code ec;
    std::filesystem::create_directories(fs_path_from_utf8(utf8_dir), ec);
    if (ec) {
        err = "Failed to create directory '" + utf8_dir + "': " + ec.message();
        return false;
    }
    return true;
#endif
}

bool file_exists_long(const std::string& utf8_path) {
#ifdef _WIN32
    std::wstring lp = to_win32_long_path(utf8_path);
    DWORD attr = GetFileAttributesW(lp.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
#else
    std::error_code ec;
    return std::filesystem::is_regular_file(fs_path_from_utf8(utf8_path), ec);
#endif
}

bool read_entire_file_long(const std::string& utf8_path, std::vector<uint8_t>& out, std::string& err) {
#ifdef _WIN32
    std::wstring lp = to_win32_long_path(utf8_path);
    HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Cannot open file '" + utf8_path + "' (Win32 error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li)) {
        DWORD gle = GetLastError();
        CloseHandle(h);
        err = "Cannot stat file '" + utf8_path + "' (Win32 error " + std::to_string(gle) + ")";
        return false;
    }
    out.resize(static_cast<size_t>(li.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - offset, 64 * 1024 * 1024));
        DWORD got = 0;
        if (!ReadFile(h, out.data() + offset, chunk, &got, nullptr)) {
            DWORD gle = GetLastError();
            CloseHandle(h);
            err = "Read error on '" + utf8_path + "' (Win32 error " + std::to_string(gle) + ")";
            return false;
        }
        if (got == 0) break;
        offset += got;
    }
    CloseHandle(h);
    out.resize(offset);
    return true;
#else
    std::ifstream f(fs_path_from_utf8(utf8_path), std::ios::binary | std::ios::ate);
    if (!f) {
        err = "Cannot open file '" + utf8_path + "'";
        return false;
    }
    auto sz = f.tellg();
    if (sz < 0) {
        err = "Cannot determine size of '" + utf8_path + "'";
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    f.seekg(0, std::ios::beg);
    if (sz > 0 && !f.read(reinterpret_cast<char*>(out.data()), sz)) {
        err = "Failed reading '" + utf8_path + "'";
        return false;
    }
    return true;
#endif
}

bool write_file_long(const std::string& utf8_path, const uint8_t* data, size_t size,
                     uint16_t dos_date, uint16_t dos_time, uint16_t dos_attribs,
                     std::string& err) {
#ifdef _WIN32
    std::wstring lp = to_win32_long_path(utf8_path);
    // Clear read-only attribute if overwriting an existing read-only file
    DWORD existing_attr = GetFileAttributesW(lp.c_str());
    if (existing_attr != INVALID_FILE_ATTRIBUTES && (existing_attr & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(lp.c_str(), existing_attr & ~FILE_ATTRIBUTE_READONLY);
    }

    HANDLE h = CreateFileW(lp.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Cannot create file '" + utf8_path + "' (Win32 error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    size_t offset = 0;
    while (offset < size) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 64 * 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(h, data + offset, chunk, &written, nullptr) || written != chunk) {
            DWORD gle = GetLastError();
            CloseHandle(h);
            err = "Write error on '" + utf8_path + "' (Win32 error " + std::to_string(gle) + ")";
            return false;
        }
        offset += written;
    }
    if (dos_date != 0 || dos_time != 0) {
        FILETIME local_ft{}, utc_ft{};
        if (DosDateTimeToFileTime(dos_date, dos_time, &local_ft)) {
            if (LocalFileTimeToFileTime(&local_ft, &utc_ft)) {
                SetFileTime(h, &utc_ft, &utc_ft, &utc_ft);
            }
        }
    }
    CloseHandle(h);
    if (dos_attribs != 0) {
        DWORD win_attr = FILE_ATTRIBUTE_ARCHIVE;
        if (dos_attribs & 0x01) win_attr |= FILE_ATTRIBUTE_READONLY;
        if (dos_attribs & 0x02) win_attr |= FILE_ATTRIBUTE_HIDDEN;
        if (dos_attribs & 0x04) win_attr |= FILE_ATTRIBUTE_SYSTEM;
        SetFileAttributesW(lp.c_str(), win_attr);
    }
    return true;
#else
    (void)dos_attribs;
    std::ofstream f(fs_path_from_utf8(utf8_path), std::ios::binary | std::ios::trunc);
    if (!f) {
        err = "Cannot create file '" + utf8_path + "'";
        return false;
    }
    if (size > 0) {
        f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!f) {
            err = "Failed writing file '" + utf8_path + "'";
            return false;
        }
    }
    f.close();
    if (dos_date != 0 || dos_time != 0) {
        struct tm t{};
        t.tm_year = ((dos_date >> 9) & 0x7F) + 80;
        t.tm_mon  = ((dos_date >> 5) & 0x0F) - 1;
        t.tm_mday = (dos_date & 0x1F);
        t.tm_hour = (dos_time >> 11) & 0x1F;
        t.tm_min  = (dos_time >> 5) & 0x3F;
        t.tm_sec  = (dos_time & 0x1F) * 2;
        t.tm_isdst = -1;
        time_t tt = std::mktime(&t);
        if (tt != static_cast<time_t>(-1)) {
            struct utimbuf ut{tt, tt};
            ::utime(utf8_path.c_str(), &ut);
        }
    }
    return true;
#endif
}

} // namespace lessmsi
