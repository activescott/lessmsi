#include <lessmsi/cfbf.hpp>
#include <lessmsi/utf_util.hpp>

#include <cstdio>
#include <cstring>
#include <ctime>

namespace lessmsi {

namespace {

constexpr uint32_t kEndOfChain = 0xFFFFFFFEu;
constexpr uint32_t kFreeSect   = 0xFFFFFFFFu;
constexpr uint32_t kNoStream   = 0xFFFFFFFFu;

uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t rd64(const uint8_t* p) {
    return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32);
}

// MSI 6-bit Base64 stream name alphabet
char msi_b64_char(uint32_t v) {
    if (v < 10) return static_cast<char>('0' + v);
    if (v < 36) return static_cast<char>('A' + (v - 10));
    if (v < 62) return static_cast<char>('a' + (v - 36));
    if (v == 62) return '.';
    return '_';
}

std::string filetime_to_iso8601(uint64_t ft) {
    if (ft == 0) return {};
    // Windows FILETIME (100ns since 1601-01-01) -> Unix epoch (1970-01-01)
    constexpr uint64_t kEpochDiff = 116444736000000000ULL;
    if (ft < kEpochDiff) return {};
    time_t secs = static_cast<time_t>((ft - kEpochDiff) / 10000000ULL);
    struct tm tm_utc{};
#ifdef _WIN32
    gmtime_s(&tm_utc, &secs);
#else
    gmtime_r(&secs, &tm_utc);
#endif
    char buf[80];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d UTC",
                  tm_utc.tm_year + 1900, tm_utc.tm_mon + 1, tm_utc.tm_mday,
                  tm_utc.tm_hour, tm_utc.tm_min, tm_utc.tm_sec);
    return buf;
}

} // namespace

std::string CfbfReader::decode_msi_name(const std::u16string& raw, bool& is_table) {
    is_table = false;
    std::string out;
    out.reserve(raw.size() * 2);
    for (char16_t ch : raw) {
        uint16_t u = static_cast<uint16_t>(ch);
        if (u >= 0x3800u && u < 0x4800u) {
            uint32_t v = u - 0x3800u;
            out.push_back(msi_b64_char(v & 0x3Fu));
            out.push_back(msi_b64_char((v >> 6) & 0x3Fu));
        } else if (u >= 0x4800u && u < 0x4840u) {
            out.push_back(msi_b64_char(u - 0x4800u));
        } else if (u == 0x4840u) {
            is_table = true;
        } else {
            // Regular UTF-16 character
            out += utf16_to_utf8(&u, 1);
        }
    }
    return out;
}

std::u16string CfbfReader::encode_msi_name(const std::string& name, bool is_table) {
    auto b64_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'Z') return 10 + (c - 'A');
        if (c >= 'a' && c <= 'z') return 36 + (c - 'a');
        if (c == '.') return 62;
        if (c == '_') return 63;
        return -1;
    };
    std::u16string out;
    if (is_table) out.push_back(static_cast<char16_t>(0x4840u));
    size_t i = 0;
    while (i < name.size()) {
        int v1 = b64_val(name[i]);
        if (v1 >= 0) {
            if (i + 1 < name.size()) {
                int v2 = b64_val(name[i + 1]);
                if (v2 >= 0) {
                    out.push_back(static_cast<char16_t>(0x3800u + v1 + (v2 << 6)));
                    i += 2;
                    continue;
                }
            }
            out.push_back(static_cast<char16_t>(0x4800u + v1));
            ++i;
        } else {
            out.push_back(static_cast<char16_t>(static_cast<unsigned char>(name[i++])));
        }
    }
    return out;
}

bool CfbfReader::open(const std::string& file_path, std::string& error) {
    std::vector<uint8_t> buf;
    if (!read_entire_file_long(file_path, buf, error)) {
        return false;
    }
    return open_memory(std::move(buf), error);
}

bool CfbfReader::open_memory(std::vector<uint8_t> data, std::string& error) {
    data_ = std::move(data);
    fat_.clear();
    minifat_.clear();
    mini_stream_.clear();
    entries_.clear();
    return parse(error);
}

bool CfbfReader::parse(std::string& error) {
    static const uint8_t kSig[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    if (data_.size() < 512 || std::memcmp(data_.data(), kSig, 8) != 0) {
        error = "Not a valid OLE2/CFBF compound file (bad header signature).";
        return false;
    }

    major_version_ = rd16(data_.data() + 0x1A);
    uint16_t byte_order = rd16(data_.data() + 0x1C);
    if (byte_order != 0xFFFEu) {
        error = "Unsupported CFBF byte order.";
        return false;
    }
    uint16_t sector_shift = rd16(data_.data() + 0x1E);
    uint16_t mini_shift = rd16(data_.data() + 0x20);
    if (sector_shift < 9 || sector_shift > 16 || mini_shift < 4 || mini_shift > sector_shift) {
        error = "Invalid CFBF sector shift values.";
        return false;
    }
    sector_size_ = 1u << sector_shift;
    mini_sector_size_ = 1u << mini_shift;

    uint32_t num_fat_sectors = rd32(data_.data() + 0x2C);
    first_dir_sector_ = rd32(data_.data() + 0x30);
    mini_cutoff_ = rd32(data_.data() + 0x38);
    first_minifat_sector_ = rd32(data_.data() + 0x3C);
    num_minifat_sectors_ = rd32(data_.data() + 0x40);
    first_difat_sector_ = rd32(data_.data() + 0x44);
    num_difat_sectors_ = rd32(data_.data() + 0x48);

    // 1. Collect FAT sector indices from header DIFAT (109 entries) + DIFAT chain
    std::vector<uint32_t> fat_sectors;
    fat_sectors.reserve(num_fat_sectors);
    for (size_t i = 0; i < 109; ++i) {
        uint32_t s = rd32(data_.data() + 0x4C + i * 4);
        if (s < 0xFFFFFFFAu) {
            fat_sectors.push_back(s);
        }
    }

    uint32_t difat_sec = first_difat_sector_;
    uint32_t difat_guard = 0;
    const uint32_t entries_per_sector = sector_size_ / 4;
    while (difat_sec < 0xFFFFFFFAu && difat_guard < num_difat_sectors_ + 16) {
        ++difat_guard;
        uint64_t off = (static_cast<uint64_t>(difat_sec) + 1) * sector_size_;
        if (off + sector_size_ > data_.size()) {
            error = "DIFAT sector out of bounds.";
            return false;
        }
        const uint8_t* p = data_.data() + off;
        for (uint32_t i = 0; i + 1 < entries_per_sector; ++i) {
            uint32_t s = rd32(p + i * 4);
            if (s < 0xFFFFFFFAu) {
                fat_sectors.push_back(s);
            }
        }
        difat_sec = rd32(p + (entries_per_sector - 1) * 4);
    }

    // 2. Build FAT table
    fat_.reserve(fat_sectors.size() * entries_per_sector);
    for (uint32_t sec : fat_sectors) {
        uint64_t off = (static_cast<uint64_t>(sec) + 1) * sector_size_;
        if (off + sector_size_ > data_.size()) {
            error = "FAT sector out of bounds.";
            return false;
        }
        const uint8_t* p = data_.data() + off;
        for (uint32_t i = 0; i < entries_per_sector; ++i) {
            fat_.push_back(rd32(p + i * 4));
        }
    }

    // 3. Build MiniFAT table
    if (first_minifat_sector_ < 0xFFFFFFFAu && num_minifat_sectors_ > 0) {
        std::vector<uint8_t> mf_bytes;
        uint64_t mf_size = static_cast<uint64_t>(num_minifat_sectors_) * sector_size_;
        if (read_sector_chain(first_minifat_sector_, mf_size, mf_bytes, error)) {
            size_t count = mf_bytes.size() / 4;
            minifat_.resize(count);
            for (size_t i = 0; i < count; ++i) {
                minifat_[i] = rd32(mf_bytes.data() + i * 4);
            }
        }
    }

    // 4. Read Directory stream
    std::vector<uint8_t> dir_bytes;
    if (!read_sector_chain(first_dir_sector_, 0, dir_bytes, error)) {
        error = "Failed reading CFBF directory stream: " + error;
        return false;
    }

    size_t num_entries = dir_bytes.size() / 128;
    entries_.resize(num_entries);
    std::vector<uint32_t> left_sib(num_entries, kNoStream);
    std::vector<uint32_t> right_sib(num_entries, kNoStream);
    std::vector<uint32_t> child_id(num_entries, kNoStream);

    for (size_t i = 0; i < num_entries; ++i) {
        const uint8_t* e = dir_bytes.data() + i * 128;
        CfbfEntry& out = entries_[i];
        out.id = static_cast<uint32_t>(i);
        out.object_type = e[0x42];
        if (out.object_type == 0) continue;

        uint16_t name_bytes = rd16(e + 0x40);
        if (name_bytes > 64) name_bytes = 64;
        size_t chars = name_bytes / 2;
        if (chars > 0 && rd16(e + (chars - 1) * 2) == 0) {
            --chars;
        }
        out.raw_name_u16.resize(chars);
        for (size_t c = 0; c < chars; ++c) {
            out.raw_name_u16[c] = static_cast<char16_t>(rd16(e + c * 2));
        }
        out.raw_name_utf8 = utf16_to_utf8(out.raw_name_u16);
        out.decoded_name = decode_msi_name(out.raw_name_u16, out.is_table);

        left_sib[i] = rd32(e + 0x44);
        right_sib[i] = rd32(e + 0x48);
        child_id[i] = rd32(e + 0x4C);
        out.start_sector = rd32(e + 0x74);
        if (major_version_ >= 4) {
            out.size = rd64(e + 0x78);
        } else {
            out.size = rd32(e + 0x78);
        }
    }

    // 5. Assign parent IDs via storage red-black trees
    std::vector<bool> visited(num_entries, false);
    auto walk_tree = [&](auto&& self, uint32_t node, int32_t parent) -> void {
        if (node >= num_entries || visited[node]) return;
        visited[node] = true;
        entries_[node].parent_id = parent;
        if (left_sib[node] != kNoStream) self(self, left_sib[node], parent);
        if (right_sib[node] != kNoStream) self(self, right_sib[node], parent);
        if ((entries_[node].object_type == 1 || entries_[node].object_type == 5) &&
            child_id[node] != kNoStream) {
            self(self, child_id[node], static_cast<int32_t>(node));
        }
    };
    if (!entries_.empty() && entries_[0].object_type == 5) {
        entries_[0].parent_id = -1;
        visited[0] = true;
        if (child_id[0] != kNoStream) {
            walk_tree(walk_tree, child_id[0], 0);
        }
    }

    // 6. Read Root Entry's MiniStream & CLSID if present
    if (!entries_.empty() && entries_[0].object_type == 5) {
        if (dir_bytes.size() >= 0x60) {
            std::memcpy(root_clsid_, dir_bytes.data() + 0x50, 16);
        }
        if (entries_[0].start_sector < 0xFFFFFFFAu && entries_[0].size > 0) {
            std::string ms_err;
            read_sector_chain(entries_[0].start_sector, entries_[0].size, mini_stream_, ms_err);
        }
    }

    return true;
}

bool CfbfReader::read_sector_chain(uint32_t start_sector, uint64_t expected_size,
                                   std::vector<uint8_t>& out, std::string& error) const {
    out.clear();
    if (start_sector == kEndOfChain || start_sector == kFreeSect) {
        return true;
    }
    if (expected_size > 0) {
        out.reserve(static_cast<size_t>(expected_size));
    }
    uint32_t sec = start_sector;
    size_t max_steps = fat_.size() + 1;
    size_t steps = 0;
    while (sec < 0xFFFFFFFAu) {
        if (++steps > max_steps) {
            error = "Cycle detected in FAT sector chain.";
            return false;
        }
        uint64_t off = (static_cast<uint64_t>(sec) + 1) * sector_size_;
        if (off >= data_.size()) {
            // File is truncated before the end of this stream; return the valid prefix read so far
            // if we have already read data (e.g. VBRuntime.msi Disk2.CAB whose trailing folder is cut off).
            if (!out.empty()) break;
            error = "Sector offset out of file bounds.";
            return false;
        }
        size_t avail = static_cast<size_t>(std::min<uint64_t>(sector_size_, data_.size() - off));
        out.insert(out.end(), data_.data() + off, data_.data() + off + avail);
        if (expected_size > 0 && out.size() >= expected_size) {
            out.resize(static_cast<size_t>(expected_size));
            return true;
        }
        if (sec >= fat_.size()) break;
        sec = fat_[sec];
    }
    if (expected_size > 0 && out.size() > expected_size) {
        out.resize(static_cast<size_t>(expected_size));
    }
    return true;
}

bool CfbfReader::read_mini_chain(uint32_t start_sector, uint64_t expected_size,
                                 std::vector<uint8_t>& out, std::string& error) const {
    out.clear();
    if (expected_size == 0 || start_sector == kEndOfChain || start_sector == kFreeSect) {
        return true;
    }
    out.reserve(static_cast<size_t>(expected_size));
    uint32_t sec = start_sector;
    size_t max_steps = minifat_.size() + 1;
    size_t steps = 0;
    while (sec < 0xFFFFFFFAu) {
        if (++steps > max_steps) {
            error = "Cycle detected in MiniFAT sector chain.";
            return false;
        }
        uint64_t off = static_cast<uint64_t>(sec) * mini_sector_size_;
        if (off >= mini_stream_.size()) {
            error = "Mini-sector offset out of bounds.";
            return false;
        }
        size_t avail = static_cast<size_t>(std::min<uint64_t>(mini_sector_size_, mini_stream_.size() - off));
        out.insert(out.end(), mini_stream_.data() + off, mini_stream_.data() + off + avail);
        if (out.size() >= expected_size) {
            out.resize(static_cast<size_t>(expected_size));
            return true;
        }
        if (sec >= minifat_.size()) break;
        sec = minifat_[sec];
    }
    if (out.size() > expected_size) {
        out.resize(static_cast<size_t>(expected_size));
    }
    return true;
}

bool CfbfReader::read_stream(const CfbfEntry& entry, std::vector<uint8_t>& out, std::string& error) const {
    if (entry.object_type != 2) {
        error = "CFBF entry '" + entry.decoded_name + "' is not a stream.";
        return false;
    }
    if (entry.size == 0) {
        out.clear();
        return true;
    }
    if (entry.size < mini_cutoff_ && !mini_stream_.empty()) {
        return read_mini_chain(entry.start_sector, entry.size, out, error);
    }
    return read_sector_chain(entry.start_sector, entry.size, out, error);
}

const CfbfEntry* CfbfReader::find_root_table(const std::string& table_name) const {
    for (const auto& e : entries_) {
        if (e.object_type == 2 && e.parent_id == 0 && e.is_table && e.decoded_name == table_name) {
            return &e;
        }
    }
    return nullptr;
}

const CfbfEntry* CfbfReader::find_root_stream(const std::string& stream_name) const {
    for (const auto& e : entries_) {
        if (e.object_type == 2 && e.parent_id == 0 && !e.is_table && e.decoded_name == stream_name) {
            return &e;
        }
    }
    return nullptr;
}

const CfbfEntry* CfbfReader::find_root_stream_ci(const std::string& stream_name) const {
    if (auto* exact = find_root_stream(stream_name)) return exact;
    for (const auto& e : entries_) {
        if (e.object_type == 2 && e.parent_id == 0 && !e.is_table && iequals_ascii(e.decoded_name, stream_name)) {
            return &e;
        }
    }
    return nullptr;
}

const CfbfEntry* CfbfReader::find_root_entry_raw(const std::string& raw_utf8_name) const {
    for (const auto& e : entries_) {
        if (e.object_type == 2 && e.parent_id == 0 && e.raw_name_utf8 == raw_utf8_name) {
            return &e;
        }
    }
    return nullptr;
}

std::vector<const CfbfEntry*> CfbfReader::list_user_streams() const {
    std::vector<const CfbfEntry*> res;
    for (const auto& e : entries_) {
        if (e.object_type == 2 && e.parent_id == 0 && !e.is_table) {
            if (!e.raw_name_u16.empty() && e.raw_name_u16[0] == 0x0005u) {
                continue; // skip \x05SummaryInformation / \x05DigitalSignature etc.
            }
            res.push_back(&e);
        }
    }
    return res;
}

std::vector<const CfbfEntry*> CfbfReader::list_substorages() const {
    std::vector<const CfbfEntry*> res;
    for (const auto& e : entries_) {
        if (e.object_type == 1 && e.parent_id == 0) {
            res.push_back(&e);
        }
    }
    return res;
}

std::vector<const CfbfEntry*> CfbfReader::list_all_streams() const {
    std::vector<const CfbfEntry*> res;
    for (const auto& e : entries_) {
        if (e.object_type == 2) {
            res.push_back(&e);
        }
    }
    return res;
}

std::vector<const CfbfEntry*> CfbfReader::list_children_of(int32_t parent_id) const {
    std::vector<const CfbfEntry*> res;
    for (const auto& e : entries_) {
        if ((e.object_type == 1 || e.object_type == 2) && e.parent_id == parent_id) {
            res.push_back(&e);
        }
    }
    return res;
}

bool CfbfReader::read_summary_info(SummaryInfo& info, std::string& error) const {
    const CfbfEntry* sum_entry = nullptr;
    for (const auto& e : entries_) {
        if (e.object_type == 2 && e.parent_id == 0 && !e.raw_name_u16.empty() &&
            e.raw_name_u16[0] == 0x0005u && e.decoded_name.find("SummaryInformation") != std::string::npos) {
            sum_entry = &e;
            break;
        }
    }
    if (!sum_entry) {
        error = "No SummaryInformation stream present.";
        return false;
    }

    std::vector<uint8_t> buf;
    if (!read_stream(*sum_entry, buf, error)) {
        return false;
    }
    if (buf.size() < 48) {
        error = "SummaryInformation stream too short.";
        return false;
    }
    uint32_t num_sections = rd32(buf.data() + 24);
    if (num_sections < 1) return true;
    uint32_t sec_offset = rd32(buf.data() + 44);
    if (sec_offset + 8 > buf.size()) return true;

    uint32_t prop_count = rd32(buf.data() + sec_offset + 4);
    if (sec_offset + 8 + prop_count * 8 > buf.size()) {
        prop_count = static_cast<uint32_t>((buf.size() - sec_offset - 8) / 8);
    }

    // First pass: find codepage (PID 1)
    for (uint32_t i = 0; i < prop_count; ++i) {
        uint32_t pid = rd32(buf.data() + sec_offset + 8 + i * 8);
        uint32_t poff = sec_offset + rd32(buf.data() + sec_offset + 12 + i * 8);
        if (pid == 1 && poff + 6 <= buf.size()) {
            uint32_t vt = rd32(buf.data() + poff);
            if ((vt == 2 || vt == 18) && poff + 6 <= buf.size()) { // VT_I2 / VT_UI2
                info.codepage = rd16(buf.data() + poff + 4);
            } else if (vt == 3 && poff + 8 <= buf.size()) { // VT_I4
                info.codepage = static_cast<uint16_t>(rd32(buf.data() + poff + 4) & 0xFFFFu);
            }
        }
    }

    static const std::map<uint32_t, std::string> kPidNames = {
        {1,  "Codepage"},
        {2,  "Title"},
        {3,  "Subject"},
        {4,  "Author"},
        {5,  "Keywords"},
        {6,  "Comments"},
        {7,  "Template"},
        {8,  "Last Saved By"},
        {9,  "Revision Number"},
        {12, "Create Time"},
        {13, "Last Saved Time"},
        {14, "Page Count (Installer Version)"},
        {15, "Word Count (Source Type)"},
        {16, "Character Count"},
        {18, "Creating Application"},
        {19, "Security"}
    };

    for (uint32_t i = 0; i < prop_count; ++i) {
        uint32_t pid = rd32(buf.data() + sec_offset + 8 + i * 8);
        uint32_t poff = sec_offset + rd32(buf.data() + sec_offset + 12 + i * 8);
        if (poff + 4 > buf.size()) continue;
        uint32_t vt = rd32(buf.data() + poff);
        std::string val_str;
        int32_t val_int = 0;

        if (vt == 30 && poff + 8 <= buf.size()) { // VT_LPSTR
            uint32_t slen = rd32(buf.data() + poff + 4);
            if (poff + 8 + slen <= buf.size()) {
                size_t actual = slen;
                while (actual > 0 && buf[poff + 8 + actual - 1] == 0) --actual;
                val_str = codepage_to_utf8(buf.data() + poff + 8, actual, info.codepage);
            }
        } else if (vt == 31 && poff + 8 <= buf.size()) { // VT_LPWSTR
            uint32_t wlen = rd32(buf.data() + poff + 4);
            if (poff + 8 + wlen * 2 <= buf.size()) {
                std::u16string u16(wlen, 0);
                for (uint32_t k = 0; k < wlen; ++k) {
                    u16[k] = static_cast<char16_t>(rd16(buf.data() + poff + 8 + k * 2));
                }
                while (!u16.empty() && u16.back() == 0) u16.pop_back();
                val_str = utf16_to_utf8(u16);
            }
        } else if (vt == 2 && poff + 6 <= buf.size()) { // VT_I2
            val_int = static_cast<int16_t>(rd16(buf.data() + poff + 4));
            val_str = std::to_string(static_cast<uint16_t>(val_int));
        } else if (vt == 3 && poff + 8 <= buf.size()) { // VT_I4
            val_int = static_cast<int32_t>(rd32(buf.data() + poff + 4));
            val_str = std::to_string(val_int);
        } else if (vt == 64 && poff + 12 <= buf.size()) { // VT_FILETIME
            uint64_t ft = rd64(buf.data() + poff + 4);
            val_str = filetime_to_iso8601(ft);
        } else {
            continue;
        }

        auto it = kPidNames.find(pid);
        std::string pname = (it != kPidNames.end()) ? it->second : ("PID_" + std::to_string(pid));
        info.all_properties[pname] = val_str;

        switch (pid) {
            case 2:  info.title = val_str; break;
            case 3:  info.subject = val_str; break;
            case 4:  info.author = val_str; break;
            case 5:  info.keywords = val_str; break;
            case 6:  info.comments = val_str; break;
            case 7:  info.template_val = val_str; break;
            case 8:  info.last_saved_by = val_str; break;
            case 9:  info.revision_number = val_str; break;
            case 12: info.create_time = val_str; break;
            case 13: info.last_save_time = val_str; break;
            case 14: info.page_count = val_int; break;
            case 15: info.word_count = val_int; break;
            case 16: info.char_count = val_int; break;
            case 18: info.creating_app = val_str; break;
            case 19: info.security = val_int; break;
            default: break;
        }
    }
    return true;
}

} // namespace lessmsi
