#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lessmsi {

struct CabFileEntry {
    std::string filename;
    uint32_t uncompressed_size = 0;
    uint32_t folder_offset = 0;
    uint16_t folder_index = 0;
    uint16_t dos_date = 0;
    uint16_t dos_time = 0;
    uint16_t attribs = 0;
};

struct CabHeaderInfo {
    uint32_t cabinet_size = 0;
    uint32_t files_offset = 0;
    uint8_t version_minor = 0;
    uint8_t version_major = 0;
    uint16_t num_folders = 0;
    uint16_t num_files = 0;
    uint16_t flags = 0;
    uint16_t set_id = 0;
    uint16_t cab_index = 0;
    std::string prev_cabinet;
    std::string prev_disk;
    std::string next_cabinet;
    std::string next_disk;
};

struct CabVolumeInput {
    std::string name; // Source name (e.g. "disk1.cab")
    std::vector<uint8_t> data;
};

// Pure C/C++ Microsoft Cabinet (.cab) decompressor.
// Supports NONE (0), MSZIP / Deflate (1), Quantum (2, window bits 10..21),
// and LZX (3, window bits 15..21), multi-volume cabinet sets,
// low-memory streaming extraction, and multi-threaded folder decompression.
class CabArchive {
public:
    static bool peek_header(const uint8_t* data, size_t size, CabHeaderInfo& out);
    static bool has_folders(const uint8_t* data, size_t size);

    bool open_volumes(const std::vector<const CabVolumeInput*>& volumes, std::string& error);

    const std::vector<CabFileEntry>& files() const { return files_; }
    size_t folder_count() const { return folders_.size(); }

    // Decompress and deliver each selected file to callback.
    // Uses low-memory streaming window (discards finished folder prefix bytes)
    // and optional multi-threading across independent CFFOLDERs (num_threads=0 => auto).
    bool extract_files(
        const std::function<bool(const CabFileEntry&)>& should_extract,
        const std::function<bool(const CabFileEntry&, const uint8_t*, size_t)>& on_file_data,
        std::string& error,
        int num_threads = 1) const;

    // True chunked streaming extraction: calls on_chunk(entry, bytes, len, is_final)
    // as CFDATA blocks decompress (zero full-file buffering for huge files!).
    bool extract_files_streaming(
        const std::function<bool(const CabFileEntry&)>& should_extract,
        const std::function<bool(const CabFileEntry&, const uint8_t*, size_t, bool)>& on_chunk,
        std::string& error,
        int num_threads = 1) const;

private:
    struct InternalFolder {
        uint16_t comp_type = 0; // low 4 bits = method, high bits = params
        struct DataSlice {
            size_t volume_idx = 0;
            uint32_t data_offset = 0;
            uint16_t compressed_size = 0;
            uint16_t uncompressed_size = 0;
        };
        std::vector<DataSlice> blocks;
    };

    struct MergedFile {
        CabFileEntry entry;
        size_t merged_folder_index = 0;
    };

    bool decompress_folder_streaming(
        size_t fi,
        const std::vector<size_t>& wanted,
        const std::function<bool(const CabFileEntry&, const uint8_t*, size_t, bool)>& on_chunk,
        std::string& error) const;

    std::vector<const CabVolumeInput*> volumes_;
    std::vector<InternalFolder> folders_;
    std::vector<CabFileEntry> files_;
    std::vector<MergedFile> merged_files_;
};

} // namespace lessmsi
