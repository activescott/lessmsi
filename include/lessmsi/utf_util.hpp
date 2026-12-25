#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace lessmsi {

// UTF-8 / UTF-16 / Windows codepage conversion utilities (fixes #316 non-ASCII names, #89 UNC/long paths)
std::string utf16_to_utf8(const uint16_t* data, size_t len);
std::string utf16_to_utf8(const std::u16string& s);
std::u16string utf8_to_utf16(const std::string& s);

#ifdef _WIN32
std::wstring utf8_to_wstring(const std::string& s);
std::string wstring_to_utf8(const std::wstring& s);
// Converts a UTF-8 path into a Windows long-path-safe extended path (\\?\... or \\?\UNC\...)
std::wstring to_win32_long_path(const std::string& utf8_path);
#endif

// Convert raw bytes from an MSI codepage (e.g. 1252, 65001, 1250..1258, 932, etc.) to UTF-8.
std::string codepage_to_utf8(const uint8_t* data, size_t len, uint16_t codepage);

// Case-insensitive ASCII comparison helpers
std::string to_lower_ascii(const std::string& s);
bool iequals_ascii(const std::string& a, const std::string& b);
bool ends_with_ci(const std::string& str, const std::string& suffix);

// Escape control characters (0x00-0x1F, 0x7F) for safe error/log output (fixes #323)
std::string escape_control_chars(const std::string& s);

// Cross-platform filesystem helpers with Win32 \\?\ long path & UNC support (#89)
std::filesystem::path fs_path_from_utf8(const std::string& utf8);
std::string utf8_from_fs_path(const std::filesystem::path& p);
bool create_directories_long(const std::string& utf8_dir, std::string& err);
bool write_file_long(const std::string& utf8_path, const uint8_t* data, size_t size,
                     uint16_t dos_date, uint16_t dos_time, uint16_t dos_attribs,
                     std::string& err);
bool file_exists_long(const std::string& utf8_path);
bool read_entire_file_long(const std::string& utf8_path, std::vector<uint8_t>& out, std::string& err);

} // namespace lessmsi
