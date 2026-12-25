#pragma once

#include <lessmsi/msi_db.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lessmsi {

enum class ExtractionMode {
    PreserveDirectories, // x  : preserve directory tree, disambiguate duplicates (.duplicate1)
    Overwrite,           // xo : preserve directory tree, overwrite duplicates
    OverwriteFlat,       // xfo: flat into one folder, overwrite duplicates
    RenameFlat           // xfr: flat into one folder, rename duplicates (_1, _2, ...)
};

enum class ExtractionActivity {
    Initializing,
    Uncompressing,
    ExtractingFile,
    Complete
};

struct MsiDirectoryEntry {
    std::string id;
    std::string parent_id;
    std::string default_dir;
    std::string target_name;
    std::string source_name;
    std::string short_name;
    int parent_index = -1;
};

struct MsiFileEntry {
    std::string file_key;       // File.File primary key (also CAB member name)
    std::string component;      // File.Component_
    std::string short_name;     // 8.3 short filename
    std::string long_name;      // Long filename
    std::string relative_dir;   // Resolved directory path (e.g. "SourceDir/PFiles/...")
    int32_t file_size = 0;
    std::string version;
    int32_t attributes = 0;     // File.Attributes (0x4000 = uncompressed, 0x2000 = compressed)
    int32_t sequence = 0;       // File.Sequence
};

struct ExtractionProgressInfo {
    ExtractionActivity activity = ExtractionActivity::Initializing;
    std::string current_file;
    int files_extracted = 0;
    int total_files = 0;
};

enum class ErrorAction {
    Abort,
    Continue,
    IgnoreAll
};

struct ExtractionOptions {
    ExtractionMode mode = ExtractionMode::PreserveDirectories;
    // File filters: exact filename, relative path (#130), glob wildcard (*, ?) or regex (#186)
    std::vector<std::string> file_filters;
    bool filters_are_regex = false;
    // Allow extraction to continue on individual file errors (#116)
    bool continue_on_error = false;
    // Allow extraction when some external CAB files are missing (#175)
    bool ignore_missing_cabs = false;
    // Expand standard Windows Installer directory properties like msiexec /a (#290)
    bool msiexec_layout = false;
    // Recursively extract embedded .msi / .cab payloads found inside extracted files
    bool recursive = false;
    // Number of threads for parallel CAB folder decompression (0 = auto, 1 = single-threaded)
    int num_threads = 0;
    // Progress callback (optional)
    std::function<void(const ExtractionProgressInfo&)> progress_cb;
    // Interactive error callback (optional, e.g. for GUI Abort/Continue/Ignore All dialog #116)
    std::function<ErrorAction(const std::string& file_name, const std::string& error_msg)> error_cb;
};

struct ExtractionResult {
    bool success = false;
    int files_extracted = 0;
    int total_expected = 0;
    int nested_extracted = 0;
    bool used_binary_fallback = false;
    std::vector<std::string> warnings;
    std::vector<std::string> errors;
    std::string fatal_error;
};

struct VerifyFileResult {
    std::string file_key;
    std::string long_name;
    std::string relative_dir;
    uint64_t expected_size = 0;
    uint64_t actual_size = 0;
    std::string sha256;
    std::string md5;
    bool size_ok = true;
    bool md5_checked = false;
    bool md5_ok = true;
};

struct VerifyResult {
    bool success = false;
    int files_checked = 0;
    int files_failed = 0;
    int msi_hash_verified = 0;
    std::vector<VerifyFileResult> files;
    std::vector<std::string> errors;
};

class MsiExtractor {
public:
    // Build directory table and validate against parent cycles (#321, #330).
    static bool load_directories(const MsiDatabase& db,
                                 std::vector<MsiDirectoryEntry>& dirs,
                                 std::string& error);

    // Resolve the relative path for directory index, detecting cycles (#321) and hardening path segments (#318).
    static bool resolve_directory_path(const std::vector<MsiDirectoryEntry>& dirs,
                                       int dir_index,
                                       std::string& rel_path_out,
                                       std::string& error,
                                       bool msiexec_layout = false);

    // Load all files from the File/Component/Directory tables (validates cycles and filenames).
    static bool load_files(const MsiDatabase& db,
                           std::vector<MsiFileEntry>& files_out,
                           std::string& error,
                           bool msiexec_layout = false);

    // Check if an MSI file matches a filter (supports bare name, full relative path #130, glob *, ?, and regex #186).
    static bool matches_filter(const MsiFileEntry& file, const std::string& pattern, bool use_regex);

    // Extract files from an MSI/MSM/MSP database to output_dir.
    static ExtractionResult extract(const MsiDatabase& db,
                                    const std::string& output_dir,
                                    const ExtractionOptions& options = {});

    // Convenience overload opening by file path.
    static ExtractionResult extract_file(const std::string& msi_path,
                                         const std::string& output_dir,
                                         const ExtractionOptions& options = {});

    // Directly extract all Binary and Icon table streams on ANY MSI (#20).
    static ExtractionResult extract_binary_and_icons(const MsiDatabase& db,
                                                     const std::string& output_dir,
                                                     bool recursive = false);

    // Verify all CAB payloads in memory without writing to disk (checks sizes + MsiFileHash MD5 + SHA-256).
    static VerifyResult verify_integrity(const MsiDatabase& db, int num_threads = 0);

    // Split MSI "short|long" filename safely (fixes #301 bounds check)
    static void split_msi_filename(const std::string& raw, std::string& short_out, std::string& long_out);

    // Validate/harden a relative path segment against traversal/control chars (#318, #323)
    static bool validate_path_component(const std::string& comp, std::string& error);
    static std::string sanitize_binary_stream_name(const std::string& name);
};

} // namespace lessmsi
