#include <lessmsi/msi_editor.hpp>
#include <lessmsi/cab_reader.hpp>
#include <lessmsi/cfbf.hpp>
#include <lessmsi/msi_extractor.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <unordered_map>

namespace lessmsi {

namespace {

void wr16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void wr24(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
}

void wr32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

// ============================================================================
// Pure C++ MS-CAB Checksum + Fixed-Huffman LZ77 Deflate (MSZIP) Encoder
// ============================================================================

uint32_t cab_csum(const uint8_t* pv, size_t cb, uint32_t seed) {
    size_t c_ulong = cb / 4;
    uint32_t csum = seed;
    const uint8_t* pb = pv;
    while (c_ulong-- > 0) {
        uint32_t ul = static_cast<uint32_t>(pb[0]) |
                      (static_cast<uint32_t>(pb[1]) << 8) |
                      (static_cast<uint32_t>(pb[2]) << 16) |
                      (static_cast<uint32_t>(pb[3]) << 24);
        csum ^= ul;
        pb += 4;
    }
    uint32_t ul = 0;
    switch (cb & 3u) {
        case 3: ul |= static_cast<uint32_t>(*pb++) << 16; [[fallthrough]];
        case 2: ul |= static_cast<uint32_t>(*pb++) << 8;  [[fallthrough]];
        case 1: ul |= static_cast<uint32_t>(*pb++); break;
        default: break;
    }
    return csum ^ ul;
}

struct BitWriter {
    std::vector<uint8_t> out;
    uint32_t buf = 0;
    int cnt = 0;

    void put_bits(uint32_t val, int n) {
        buf |= (val << cnt);
        cnt += n;
        while (cnt >= 8) {
            out.push_back(static_cast<uint8_t>(buf & 0xFFu));
            buf >>= 8;
            cnt -= 8;
        }
    }

    void put_rev_bits(uint32_t val, int n) {
        uint32_t r = 0;
        for (int i = 0; i < n; ++i) {
            r = (r << 1) | (val & 1u);
            val >>= 1;
        }
        put_bits(r, n);
    }

    void flush() {
        if (cnt > 0) {
            out.push_back(static_cast<uint8_t>(buf & 0xFFu));
            buf = 0;
            cnt = 0;
        }
    }
};

void emit_fixed_litlen(BitWriter& bw, int sym) {
    if (sym <= 143)      bw.put_rev_bits(static_cast<uint32_t>(0x30 + sym), 8);
    else if (sym <= 255) bw.put_rev_bits(static_cast<uint32_t>(0x190 + (sym - 144)), 9);
    else if (sym <= 279) bw.put_rev_bits(static_cast<uint32_t>(sym - 256), 7);
    else                 bw.put_rev_bits(static_cast<uint32_t>(0xC0 + (sym - 280)), 8);
}

// Compress a <=32768-byte block into MSZIP ('CK' + RFC 1951 deflate; falls back to stored block if larger)
std::vector<uint8_t> mszip_compress_block(const uint8_t* in, size_t len) {
    static const uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };

    BitWriter bw;
    bw.out.reserve(len + 16);
    bw.out.push_back('C');
    bw.out.push_back('K');

    // Final block (1), Fixed Huffman (01)
    bw.put_bits(1, 1);
    bw.put_bits(1, 2);

    // Fast 3-byte hash table for LZ77 within the block
    std::array<int32_t, 4096> head;
    head.fill(-1);
    std::vector<int32_t> prev(len, -1);

    auto hash3 = [&](size_t pos) -> size_t {
        uint32_t v = (static_cast<uint32_t>(in[pos]) << 16) |
                     (static_cast<uint32_t>(in[pos + 1]) << 8) |
                     static_cast<uint32_t>(in[pos + 2]);
        return ((v * 2654435761u) >> 20) & 4095u;
    };

    size_t i = 0;
    while (i < len) {
        int best_len = 0;
        int best_dist = 0;
        if (i + 3 <= len) {
            size_t h = hash3(i);
            int32_t cur = head[h];
            prev[i] = cur;
            head[h] = static_cast<int32_t>(i);
            int chain = 0;
            while (cur >= 0 && chain++ < 32) {
                size_t dist = i - static_cast<size_t>(cur);
                if (dist > 32768) break;
                size_t max_l = std::min<size_t>(258, len - i);
                size_t ml = 0;
                while (ml < max_l && in[static_cast<size_t>(cur) + ml] == in[i + ml]) ++ml;
                if (static_cast<int>(ml) > best_len && ml >= 3) {
                    best_len = static_cast<int>(ml);
                    best_dist = static_cast<int>(dist);
                    if (best_len >= 64) break;
                }
                cur = prev[static_cast<size_t>(cur)];
            }
        }

        if (best_len >= 3) {
            int li = 28;
            for (int k = 0; k < 28; ++k) {
                if (best_len < kLenBase[k + 1]) { li = k; break; }
            }
            emit_fixed_litlen(bw, 257 + li);
            if (kLenExtra[li] > 0) bw.put_bits(static_cast<uint32_t>(best_len - kLenBase[li]), kLenExtra[li]);

            int di = 29;
            for (int k = 0; k < 29; ++k) {
                if (best_dist < kDistBase[k + 1]) { di = k; break; }
            }
            bw.put_rev_bits(static_cast<uint32_t>(di), 5);
            if (kDistExtra[di] > 0) bw.put_bits(static_cast<uint32_t>(best_dist - kDistBase[di]), kDistExtra[di]);

            for (int step = 1; step < best_len; ++step) {
                if (i + static_cast<size_t>(step) + 3 <= len) {
                    size_t h = hash3(i + static_cast<size_t>(step));
                    prev[i + static_cast<size_t>(step)] = head[h];
                    head[h] = static_cast<int32_t>(i + static_cast<size_t>(step));
                }
            }
            i += static_cast<size_t>(best_len);
        } else {
            emit_fixed_litlen(bw, in[i]);
            ++i;
        }
    }
    emit_fixed_litlen(bw, 256); // End of block
    bw.flush();

    // If compressed output is >= stored deflate size (len + 7), emit stored deflate block instead!
    if (bw.out.size() >= len + 7) {
        std::vector<uint8_t> stored;
        stored.reserve(len + 7);
        stored.push_back('C');
        stored.push_back('K');
        stored.push_back(0x01u); // BFINAL=1, BTYPE=00 (stored)
        uint16_t ulen = static_cast<uint16_t>(len);
        uint16_t nlen = static_cast<uint16_t>(~ulen);
        stored.push_back(static_cast<uint8_t>(ulen & 0xFFu));
        stored.push_back(static_cast<uint8_t>((ulen >> 8) & 0xFFu));
        stored.push_back(static_cast<uint8_t>(nlen & 0xFFu));
        stored.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFFu));
        stored.insert(stored.end(), in, in + len);
        return stored;
    }
    return bw.out;
}

// ============================================================================
// Pure C++ OLE2/CFBF v3 (512-byte sector) Container Writer
// ============================================================================

struct CfbfWriteStream {
    std::u16string raw_name_u16;
    std::vector<uint8_t> data;
};

// Official OLE2 CFBF directory name ordering: shorter length first, then uppercase UTF-16 compare
bool cfbf_name_less(const std::u16string& a, const std::u16string& b) {
    if (a.size() != b.size()) return a.size() < b.size();
    for (size_t i = 0; i < a.size(); ++i) {
        uint16_t ca = static_cast<uint16_t>(a[i]);
        uint16_t cb = static_cast<uint16_t>(b[i]);
        if (ca >= 'a' && ca <= 'z') ca = static_cast<uint16_t>(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z') cb = static_cast<uint16_t>(cb - 'a' + 'A');
        if (ca != cb) return ca < cb;
    }
    return false;
}

bool write_cfbf_v3(const uint8_t root_clsid[16],
                   std::vector<CfbfWriteStream> streams,
                   std::vector<uint8_t>& out,
                   std::string& error) {
    constexpr uint32_t kSectSize = 512;
    constexpr uint32_t kEndOfChain = 0xFFFFFFFEu;
    constexpr uint32_t kFreeSect   = 0xFFFFFFFFu;
    constexpr uint32_t kFatSect    = 0xFFFFFFFDu;
    constexpr uint32_t kDifatSect  = 0xFFFFFFFCu;
    constexpr uint32_t kNoStream   = 0xFFFFFFFFu;

    // Sort streams in canonical OLE2 order so balanced BST is 100% compliant with Windows StgOpenStorage
    std::sort(streams.begin(), streams.end(), [](const CfbfWriteStream& a, const CfbfWriteStream& b) {
        return cfbf_name_less(a.raw_name_u16, b.raw_name_u16);
    });

    // Sector storage & FAT table (store all streams in regular FAT sectors with mini_cutoff = 0 or standard 4096)
    // Using mini_cutoff = 4096 with MiniStream + MiniFAT for <4096 byte streams ensures 100% compatibility with Windows Installer msi.dll!
    std::vector<uint8_t> body;
    std::vector<uint32_t> fat;
    auto alloc_sectors = [&](const uint8_t* ptr, size_t len) -> uint32_t {
        if (len == 0) return kEndOfChain;
        uint32_t nsec = static_cast<uint32_t>((len + kSectSize - 1) / kSectSize);
        uint32_t first = static_cast<uint32_t>(fat.size());
        size_t old_sz = body.size();
        body.resize(old_sz + static_cast<size_t>(nsec) * kSectSize, 0);
        std::memcpy(body.data() + old_sz, ptr, len);
        for (uint32_t i = 0; i < nsec; ++i) {
            fat.push_back((i + 1 < nsec) ? (first + i + 1) : kEndOfChain);
        }
        return first;
    };

    // Build MiniStream & MiniFAT for streams < 4096 bytes
    std::vector<uint8_t> mini_stream;
    std::vector<uint32_t> minifat;
    std::vector<uint32_t> stream_start(streams.size(), kEndOfChain);

    for (size_t i = 0; i < streams.size(); ++i) {
        const auto& s = streams[i];
        if (s.data.empty()) {
            stream_start[i] = kEndOfChain;
        } else if (s.data.size() < 4096) {
            uint32_t nmini = static_cast<uint32_t>((s.data.size() + 63) / 64);
            uint32_t first = static_cast<uint32_t>(minifat.size());
            size_t old_sz = mini_stream.size();
            mini_stream.resize(old_sz + static_cast<size_t>(nmini) * 64, 0);
            std::memcpy(mini_stream.data() + old_sz, s.data.data(), s.data.size());
            for (uint32_t m = 0; m < nmini; ++m) {
                minifat.push_back((m + 1 < nmini) ? (first + m + 1) : kEndOfChain);
            }
            stream_start[i] = first;
        } else {
            stream_start[i] = alloc_sectors(s.data.data(), s.data.size());
        }
    }

    uint32_t mini_stream_start = alloc_sectors(mini_stream.data(), mini_stream.size());
    uint32_t first_minifat_sec = kEndOfChain;
    uint32_t num_minifat_secs = 0;
    if (!minifat.empty()) {
        // Pad minifat to full sectors
        while (minifat.size() % 128 != 0) minifat.push_back(kFreeSect);
        std::vector<uint8_t> mf_bytes(minifat.size() * 4);
        for (size_t i = 0; i < minifat.size(); ++i) wr32(mf_bytes.data() + i * 4, minifat[i]);
        first_minifat_sec = alloc_sectors(mf_bytes.data(), mf_bytes.size());
        num_minifat_secs = static_cast<uint32_t>(mf_bytes.size() / kSectSize);
    }

    // Build balanced binary tree for directory entries 1..streams.size()
    size_t n_entries = 1 + streams.size();
    std::vector<uint32_t> left_sib(n_entries, kNoStream);
    std::vector<uint32_t> right_sib(n_entries, kNoStream);
    std::vector<uint8_t> color(n_entries, 1); // 1 = black, 0 = red

    auto build_bst = [&](auto&& self, int lo, int hi, int depth) -> uint32_t {
        if (lo > hi) return kNoStream;
        int mid = lo + (hi - lo) / 2;
        uint32_t id = static_cast<uint32_t>(mid + 1);
        color[id] = (depth % 2 == 0) ? 1 : 0;
        left_sib[id] = self(self, lo, mid - 1, depth + 1);
        right_sib[id] = self(self, mid + 1, hi, depth + 1);
        return id;
    };
    uint32_t root_child = streams.empty() ? kNoStream : build_bst(build_bst, 0, static_cast<int>(streams.size()) - 1, 0);

    // Serialize Directory entries (128 bytes each, padded to multiple of 4 entries / 512 bytes)
    size_t dir_slots = ((n_entries + 3) / 4) * 4;
    std::vector<uint8_t> dir_bytes(dir_slots * 128, 0);

    auto write_dir_entry = [&](size_t idx, const std::u16string& name_u16, uint8_t obj_type,
                               uint8_t col, uint32_t ls, uint32_t rs, uint32_t ch,
                               const uint8_t* clsid16, uint32_t start_sec, uint32_t sz) {
        uint8_t* e = dir_bytes.data() + idx * 128;
        size_t chars = std::min<size_t>(name_u16.size(), 31);
        for (size_t c = 0; c < chars; ++c) wr16(e + c * 2, static_cast<uint16_t>(name_u16[c]));
        wr16(e + chars * 2, 0);
        wr16(e + 0x40, static_cast<uint16_t>((chars + 1) * 2));
        e[0x42] = obj_type;
        e[0x43] = col;
        wr32(e + 0x44, ls);
        wr32(e + 0x48, rs);
        wr32(e + 0x4C, ch);
        if (clsid16) std::memcpy(e + 0x50, clsid16, 16);
        wr32(e + 0x74, start_sec);
        wr32(e + 0x78, sz);
    };

    write_dir_entry(0, u"Root Entry", 5, 1, kNoStream, kNoStream, root_child,
                    root_clsid, mini_stream_start, static_cast<uint32_t>(mini_stream.size()));
    for (size_t i = 0; i < streams.size(); ++i) {
        uint32_t id = static_cast<uint32_t>(i + 1);
        write_dir_entry(id, streams[i].raw_name_u16, 2, color[id],
                        left_sib[id], right_sib[id], kNoStream, nullptr,
                        stream_start[i], static_cast<uint32_t>(streams[i].data.size()));
    }

    uint32_t first_dir_sec = alloc_sectors(dir_bytes.data(), dir_bytes.size());

    // Iteratively determine FAT + DIFAT sector count until fixed point
    uint32_t data_secs = static_cast<uint32_t>(fat.size());
    uint32_t num_fat_secs = 1;
    uint32_t num_difat_secs = 0;
    for (int iter = 0; iter < 16; ++iter) {
        uint32_t total = data_secs + num_fat_secs + num_difat_secs;
        uint32_t need_fat = (total + 127) / 128;
        uint32_t need_difat = (need_fat > 109) ? ((need_fat - 109 + 126) / 127) : 0;
        if (need_fat == num_fat_secs && need_difat == num_difat_secs) break;
        num_fat_secs = need_fat;
        num_difat_secs = need_difat;
    }

    std::vector<uint32_t> fat_sec_ids;
    std::vector<uint32_t> difat_sec_ids;
    for (uint32_t i = 0; i < num_fat_secs; ++i) {
        fat_sec_ids.push_back(static_cast<uint32_t>(fat.size()));
        fat.push_back(kFatSect);
    }
    for (uint32_t i = 0; i < num_difat_secs; ++i) {
        difat_sec_ids.push_back(static_cast<uint32_t>(fat.size()));
        fat.push_back(kDifatSect);
    }
    while (fat.size() < static_cast<size_t>(num_fat_secs) * 128) {
        fat.push_back(kFreeSect);
    }

    // Assemble final CFBF file: 512-byte header + body + FAT sectors + DIFAT sectors
    size_t total_file_bytes = kSectSize + body.size() +
                              static_cast<size_t>(num_fat_secs + num_difat_secs) * kSectSize;
    out.assign(total_file_bytes, 0);

    static const uint8_t kSig[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    std::memcpy(out.data(), kSig, 8);
    wr16(out.data() + 0x18, 0x003Eu); // minor version
    wr16(out.data() + 0x1A, 0x0003u); // major version 3
    wr16(out.data() + 0x1C, 0xFFFEu); // little-endian
    wr16(out.data() + 0x1E, 9);       // 512-byte sectors
    wr16(out.data() + 0x20, 6);       // 64-byte mini sectors
    wr32(out.data() + 0x2C, num_fat_secs);
    wr32(out.data() + 0x30, first_dir_sec);
    wr32(out.data() + 0x38, 4096);
    wr32(out.data() + 0x3C, first_minifat_sec);
    wr32(out.data() + 0x40, num_minifat_secs);
    wr32(out.data() + 0x44, difat_sec_ids.empty() ? kEndOfChain : difat_sec_ids[0]);
    wr32(out.data() + 0x48, num_difat_secs);

    // Header DIFAT (109 entries)
    for (size_t i = 0; i < 109; ++i) {
        wr32(out.data() + 0x4C + i * 4, (i < fat_sec_ids.size()) ? fat_sec_ids[i] : kFreeSect);
    }

    // Copy data sectors
    std::memcpy(out.data() + kSectSize, body.data(), body.size());

    // Write FAT sectors
    size_t fat_base_off = kSectSize + body.size();
    for (size_t i = 0; i < static_cast<size_t>(num_fat_secs) * 128; ++i) {
        wr32(out.data() + fat_base_off + i * 4, fat[i]);
    }

    // Write DIFAT chain sectors if > 109 FAT sectors
    size_t difat_base_off = fat_base_off + static_cast<size_t>(num_fat_secs) * kSectSize;
    size_t fidx = 109;
    for (size_t di = 0; di < num_difat_secs; ++di) {
        uint8_t* p = out.data() + difat_base_off + di * kSectSize;
        for (size_t j = 0; j < 127; ++j) {
            wr32(p + j * 4, (fidx < fat_sec_ids.size()) ? fat_sec_ids[fidx++] : kFreeSect);
        }
        uint32_t next_d = (di + 1 < num_difat_secs) ? difat_sec_ids[di + 1] : kEndOfChain;
        wr32(p + 127 * 4, next_d);
    }

    (void)error;
    return true;
}

bool load_all_root_streams(const CfbfReader& cfbf, std::vector<CfbfWriteStream>& streams, std::string& error) {
    streams.clear();
    for (const auto& e : cfbf.entries()) {
        if (e.object_type == 2 && e.parent_id == 0) {
            CfbfWriteStream ws;
            ws.raw_name_u16 = e.raw_name_u16;
            if (!cfbf.read_stream(e, ws.data, error)) return false;
            streams.push_back(std::move(ws));
        }
    }
    return true;
}

CfbfWriteStream* find_ws(std::vector<CfbfWriteStream>& streams, const std::u16string& raw_name) {
    for (auto& s : streams) {
        if (s.raw_name_u16 == raw_name) return &s;
    }
    return nullptr;
}

} // namespace

// ============================================================================
// MsiEditor::build_cab (pure C++ MS-CAB NONE / MSZIP builder)
// ============================================================================

bool MsiEditor::build_cab(const std::vector<CabWriteFile>& files, bool compress_mszip,
                          std::vector<uint8_t>& cab_out, std::string& error) {
    cab_out.clear();
    if (files.empty()) {
        error = "Cannot build empty CAB archive.";
        return false;
    }

    // Concatenate uncompressed stream and record CFFILE offsets
    std::vector<uint8_t> raw_folder;
    std::vector<uint32_t> file_offsets(files.size(), 0);
    size_t total_raw = 0;
    for (const auto& f : files) total_raw += f.data.size();
    raw_folder.reserve(total_raw);
    for (size_t i = 0; i < files.size(); ++i) {
        file_offsets[i] = static_cast<uint32_t>(raw_folder.size());
        raw_folder.insert(raw_folder.end(), files[i].data.begin(), files[i].data.end());
    }

    // Split into <=32768-byte CFDATA blocks
    struct EncBlock {
        uint16_t cb_uncomp = 0;
        std::vector<uint8_t> comp;
    };
    std::vector<EncBlock> blocks;
    if (raw_folder.empty()) {
        EncBlock eb;
        eb.cb_uncomp = 0;
        if (compress_mszip) eb.comp = mszip_compress_block(nullptr, 0);
        blocks.push_back(std::move(eb));
    } else {
        for (size_t off = 0; off < raw_folder.size(); off += 32768) {
            size_t chunk = std::min<size_t>(32768, raw_folder.size() - off);
            EncBlock eb;
            eb.cb_uncomp = static_cast<uint16_t>(chunk);
            if (compress_mszip) {
                eb.comp = mszip_compress_block(raw_folder.data() + off, chunk);
            } else {
                eb.comp.assign(raw_folder.data() + off, raw_folder.data() + off + chunk);
            }
            blocks.push_back(std::move(eb));
        }
    }

    // Compute section offsets: CFHEADER (36) + 1 CFFOLDER (8) + CFFILEs + CFDATAs
    uint32_t coff_files = 36 + 8;
    size_t files_bytes = 0;
    for (const auto& f : files) files_bytes += 16 + f.filename.size() + 1;
    uint32_t coff_data = static_cast<uint32_t>(coff_files + files_bytes);
    size_t data_bytes = 0;
    for (const auto& b : blocks) data_bytes += 8 + b.comp.size();
    uint32_t total_cab_size = static_cast<uint32_t>(coff_data + data_bytes);

    cab_out.resize(total_cab_size, 0);
    // CFHEADER
    cab_out[0] = 'M'; cab_out[1] = 'S'; cab_out[2] = 'C'; cab_out[3] = 'F';
    wr32(cab_out.data() + 8, total_cab_size);
    wr32(cab_out.data() + 16, coff_files);
    cab_out[24] = 3; // versionMinor
    cab_out[25] = 1; // versionMajor
    wr16(cab_out.data() + 26, 1); // cFolders
    wr16(cab_out.data() + 28, static_cast<uint16_t>(files.size())); // cFiles
    wr16(cab_out.data() + 30, 0); // flags
    wr16(cab_out.data() + 32, 0x1234); // setID
    wr16(cab_out.data() + 34, 0); // iCabinet

    // CFFOLDER
    wr32(cab_out.data() + 36, coff_data);
    wr16(cab_out.data() + 40, static_cast<uint16_t>(blocks.size()));
    wr16(cab_out.data() + 42, compress_mszip ? 0x0001u : 0x0000u);

    // CFFILE entries
    size_t pos = coff_files;
    for (size_t i = 0; i < files.size(); ++i) {
        const auto& f = files[i];
        wr32(cab_out.data() + pos, static_cast<uint32_t>(f.data.size()));
        wr32(cab_out.data() + pos + 4, file_offsets[i]);
        wr16(cab_out.data() + pos + 8, 0); // folder 0
        wr16(cab_out.data() + pos + 10, f.dos_date);
        wr16(cab_out.data() + pos + 12, f.dos_time);
        wr16(cab_out.data() + pos + 14, f.attribs);
        pos += 16;
        std::memcpy(cab_out.data() + pos, f.filename.data(), f.filename.size());
        cab_out[pos + f.filename.size()] = 0;
        pos += f.filename.size() + 1;
    }

    // CFDATA blocks
    for (const auto& b : blocks) {
        uint16_t cb_comp = static_cast<uint16_t>(b.comp.size());
        uint8_t hdr4[4];
        wr16(hdr4, cb_comp);
        wr16(hdr4 + 2, b.cb_uncomp);
        uint32_t cs = cab_csum(b.comp.data(), b.comp.size(), 0);
        cs = cab_csum(hdr4, 4, cs);
        wr32(cab_out.data() + pos, cs);
        wr16(cab_out.data() + pos + 4, cb_comp);
        wr16(cab_out.data() + pos + 6, b.cb_uncomp);
        std::memcpy(cab_out.data() + pos + 8, b.comp.data(), b.comp.size());
        pos += 8 + b.comp.size();
    }

    return true;
}

// ============================================================================
// MsiEditor::patch_no_impersonate (#2)
// ============================================================================

bool MsiEditor::patch_no_impersonate(const std::string& in_msi, const std::string& out_msi,
                                     int& patched_count, std::string& error) {
    patched_count = 0;
    MsiDatabase db;
    if (!db.open(in_msi, error)) return false;

    std::vector<CfbfWriteStream> streams;
    if (!load_all_root_streams(db.storage(), streams, error)) return false;

    if (db.table_exists("CustomAction")) {
        MsiTable ca;
        if (!db.read_table("CustomAction", ca, error)) return false;
        int c_type = ca.column_index("Type");
        if (c_type >= 0 && !ca.rows.empty()) {
            std::u16string raw_tbl = CfbfReader::encode_msi_name("CustomAction", true);
            CfbfWriteStream* ws = find_ws(streams, raw_tbl);
            if (ws) {
                size_t num_rows = ca.rows.size();
                size_t col_off = 0;
                for (int c = 0; c < c_type; ++c) col_off += num_rows * ca.columns[static_cast<size_t>(c)].byte_width;
                uint8_t w = ca.columns[static_cast<size_t>(c_type)].byte_width;

                for (size_t r = 0; r < num_rows; ++r) {
                    int32_t tval = ca.rows[r][static_cast<size_t>(c_type)].as_int();
                    if (tval & 0x0800) {
                        int32_t new_val = tval & ~0x0800;
                        uint8_t* ptr = ws->data.data() + col_off + r * w;
                        if (w == 2) {
                            wr16(ptr, static_cast<uint16_t>(new_val + 0x8000));
                        } else if (w == 4) {
                            wr32(ptr, static_cast<uint32_t>(new_val) ^ 0x80000000u);
                        }
                        ++patched_count;
                    }
                }
            }
        }
    }

    std::vector<uint8_t> out_bytes;
    if (!write_cfbf_v3(db.storage().root_clsid(), std::move(streams), out_bytes, error)) return false;
    return write_file_long(out_msi, out_bytes.data(), out_bytes.size(), 0, 0, 0, error);
}

// ============================================================================
// MsiEditor::set_property
// ============================================================================

bool MsiEditor::set_property(const std::string& in_msi, const std::string& out_msi,
                             const std::string& prop_name, const std::string& prop_value,
                             std::string& error) {
    MsiDatabase db;
    if (!db.open(in_msi, error)) return false;
    if (!db.table_exists("Property")) {
        error = "MSI database has no Property table.";
        return false;
    }

    MsiTable prop_tbl;
    if (!db.read_table("Property", prop_tbl, error)) return false;
    int c_prop = prop_tbl.column_index("Property");
    int c_val  = prop_tbl.column_index("Value");
    if (c_prop < 0 || c_val < 0) {
        error = "Property table missing Property/Value columns.";
        return false;
    }

    std::vector<CfbfWriteStream> streams;
    if (!load_all_root_streams(db.storage(), streams, error)) return false;

    auto* pool_ws = find_ws(streams, CfbfReader::encode_msi_name("_StringPool", true));
    auto* data_ws = find_ws(streams, CfbfReader::encode_msi_name("_StringData", true));
    auto* prop_ws = find_ws(streams, CfbfReader::encode_msi_name("Property", true));
    if (!pool_ws || !data_ws || !prop_ws) {
        error = "Missing _StringPool, _StringData, or Property stream.";
        return false;
    }

    bool long_refs = db.long_string_refs();
    uint8_t sw = long_refs ? 3 : 2;
    uint32_t next_sid = static_cast<uint32_t>(db.string_pool().size());

    auto append_string = [&](const std::string& s) -> uint32_t {
        uint32_t id = next_sid++;
        // Append to _StringPool (4 bytes: len_lo16, refcnt=1; or 8 bytes if >65535)
        if (s.size() <= 0xFFFFu) {
            uint8_t entry[4];
            wr16(entry, static_cast<uint16_t>(s.size()));
            wr16(entry + 2, 1);
            pool_ws->data.insert(pool_ws->data.end(), entry, entry + 4);
        } else {
            uint8_t entry[8];
            wr16(entry, 0);
            wr16(entry + 2, 1);
            wr32(entry + 4, static_cast<uint32_t>(s.size()));
            pool_ws->data.insert(pool_ws->data.end(), entry, entry + 8);
        }
        data_ws->data.insert(data_ws->data.end(), s.begin(), s.end());
        return id;
    };

    uint32_t new_val_sid = append_string(prop_value);
    size_t num_rows = prop_tbl.rows.size();
    int existing_row = -1;
    for (size_t r = 0; r < num_rows; ++r) {
        if (prop_tbl.rows[r][static_cast<size_t>(c_prop)].as_string() == prop_name) {
            existing_row = static_cast<int>(r);
            break;
        }
    }

    if (existing_row >= 0) {
        // Patch Value string ID in-place (column-major: col 0 = num_rows * sw, col 1 starts at num_rows * sw)
        size_t val_col_off = (c_val == 1) ? (num_rows * sw) : 0;
        uint8_t* ptr = prop_ws->data.data() + val_col_off + static_cast<size_t>(existing_row) * sw;
        if (sw == 3) wr24(ptr, new_val_sid);
        else wr16(ptr, static_cast<uint16_t>(new_val_sid));
    } else {
        // Insert new row into column-major Property stream
        uint32_t new_prop_sid = append_string(prop_name);
        std::vector<uint8_t> col0(prop_ws->data.begin(), prop_ws->data.begin() + static_cast<ptrdiff_t>(num_rows * sw));
        std::vector<uint8_t> col1(prop_ws->data.begin() + static_cast<ptrdiff_t>(num_rows * sw), prop_ws->data.end());
        auto push_sid = [&](std::vector<uint8_t>& col, uint32_t sid) {
            uint8_t b[3];
            if (sw == 3) { wr24(b, sid); col.insert(col.end(), b, b + 3); }
            else         { wr16(b, static_cast<uint16_t>(sid)); col.insert(col.end(), b, b + 2); }
        };
        if (c_prop == 0) { push_sid(col0, new_prop_sid); push_sid(col1, new_val_sid); }
        else             { push_sid(col0, new_val_sid);  push_sid(col1, new_prop_sid); }
        prop_ws->data = std::move(col0);
        prop_ws->data.insert(prop_ws->data.end(), col1.begin(), col1.end());
    }

    std::vector<uint8_t> out_bytes;
    if (!write_cfbf_v3(db.storage().root_clsid(), std::move(streams), out_bytes, error)) return false;
    return write_file_long(out_msi, out_bytes.data(), out_bytes.size(), 0, 0, 0, error);
}

// ============================================================================
// MsiEditor::replace_file (#110)
// ============================================================================

bool MsiEditor::replace_file(const std::string& in_msi, const std::string& out_msi,
                             const std::string& target_file_or_key,
                             const std::string& replacement_disk_path,
                             std::string& error) {
    std::vector<uint8_t> rep_bytes;
    if (!read_entire_file_long(replacement_disk_path, rep_bytes, error)) return false;

    MsiDatabase db;
    if (!db.open(in_msi, error)) return false;

    std::vector<CfbfWriteStream> streams;
    if (!load_all_root_streams(db.storage(), streams, error)) return false;

    // 1. Check if replacing a Binary table stream directly (e.g. "Binary.Foo" or "Foo" in Binary)
    if (auto* bin_ws = find_ws(streams, CfbfReader::encode_msi_name("Binary." + target_file_or_key, false))) {
        bin_ws->data = std::move(rep_bytes);
        std::vector<uint8_t> out_bytes;
        if (!write_cfbf_v3(db.storage().root_clsid(), std::move(streams), out_bytes, error)) return false;
        return write_file_long(out_msi, out_bytes.data(), out_bytes.size(), 0, 0, 0, error);
    }

    // 2. Find target in File table
    std::vector<MsiFileEntry> files;
    if (!MsiExtractor::load_files(db, files, error)) return false;
    std::string target_key;
    int target_row = -1;
    for (size_t i = 0; i < files.size(); ++i) {
        if (iequals_ascii(files[i].file_key, target_file_or_key) ||
            iequals_ascii(files[i].long_name, target_file_or_key)) {
            target_key = files[i].file_key;
            target_row = static_cast<int>(i);
            break;
        }
    }
    if (target_row < 0) {
        error = "Target file '" + target_file_or_key + "' not found in MSI File or Binary tables.";
        return false;
    }

    // 3. Find embedded CAB containing target_key, rebuild it with replacement bytes
    bool replaced_in_cab = false;
    for (auto& ws : streams) {
        if (!CabArchive::has_folders(ws.data.data(), ws.data.size())) continue;
        CabVolumeInput vol{"embedded", ws.data};
        CabArchive arch;
        std::string aerr;
        if (!arch.open_volumes({&vol}, aerr)) continue;

        bool has_target = false;
        for (const auto& fe : arch.files()) {
            if (iequals_ascii(fe.filename, target_key)) { has_target = true; break; }
        }
        if (!has_target) continue;

        std::vector<CabWriteFile> new_files;
        std::string cerr;
        bool ok = arch.extract_files(
            [](const CabFileEntry&) { return true; },
            [&](const CabFileEntry& ce, const uint8_t* ptr, size_t sz) {
                CabWriteFile wf;
                wf.filename = ce.filename;
                wf.dos_date = ce.dos_date;
                wf.dos_time = ce.dos_time;
                wf.attribs = ce.attribs;
                if (iequals_ascii(ce.filename, target_key)) {
                    wf.data = rep_bytes;
                } else if (sz > 0 && ptr) {
                    wf.data.assign(ptr, ptr + sz);
                }
                new_files.push_back(std::move(wf));
                return true;
            }, cerr, 1);
        if (!ok) {
            error = "Failed reading embedded CAB for replacement: " + cerr;
            return false;
        }
        std::vector<uint8_t> new_cab;
        if (!build_cab(new_files, true, new_cab, error)) return false;
        ws.data = std::move(new_cab);
        replaced_in_cab = true;
        break;
    }

    if (!replaced_in_cab) {
        error = "Target file '" + target_key + "' was not found in any embedded CAB stream.";
        return false;
    }

    // 4. Update File.FileSize in the File table stream
    MsiTable file_tbl;
    if (db.read_table("File", file_tbl, error)) {
        int c_size = file_tbl.column_index("FileSize");
        auto* file_ws = find_ws(streams, CfbfReader::encode_msi_name("File", true));
        if (c_size >= 0 && file_ws) {
            size_t num_rows = file_tbl.rows.size();
            size_t col_off = 0;
            for (int c = 0; c < c_size; ++c) col_off += num_rows * file_tbl.columns[static_cast<size_t>(c)].byte_width;
            uint8_t w = file_tbl.columns[static_cast<size_t>(c_size)].byte_width;
            uint8_t* ptr = file_ws->data.data() + col_off + static_cast<size_t>(target_row) * w;
            uint32_t new_sz = static_cast<uint32_t>(rep_bytes.size());
            if (w == 4) wr32(ptr, new_sz ^ 0x80000000u);
            else if (w == 2) wr16(ptr, static_cast<uint16_t>((new_sz & 0x7FFFu) + 0x8000u));
        }
    }

    std::vector<uint8_t> out_bytes;
    if (!write_cfbf_v3(db.storage().root_clsid(), std::move(streams), out_bytes, error)) return false;
    return write_file_long(out_msi, out_bytes.data(), out_bytes.size(), 0, 0, 0, error);
}

// ============================================================================
// MsiEditor::recompress (#151)
// ============================================================================

bool MsiEditor::recompress(const std::string& in_msi, const std::string& out_msi,
                           uint64_t& old_size, uint64_t& new_size,
                           std::string& error) {
    std::vector<uint8_t> orig_bytes;
    if (!read_entire_file_long(in_msi, orig_bytes, error)) return false;
    old_size = orig_bytes.size();

    MsiDatabase db;
    if (!db.open_memory(std::move(orig_bytes), in_msi, error)) return false;

    std::vector<CfbfWriteStream> streams;
    if (!load_all_root_streams(db.storage(), streams, error)) return false;

    // Recompress each standalone embedded CAB with MSZIP; keep whichever is smaller!
    for (auto& ws : streams) {
        CabHeaderInfo hdr;
        if (!CabArchive::peek_header(ws.data.data(), ws.data.size(), hdr)) continue;
        if (hdr.num_folders == 0 || (hdr.flags & 0x0003u) != 0) continue; // skip multi-volume splits

        CabVolumeInput vol{"embedded", ws.data};
        CabArchive arch;
        std::string aerr;
        if (!arch.open_volumes({&vol}, aerr)) continue;

        std::vector<CabWriteFile> files;
        std::string cerr;
        bool ok = arch.extract_files(
            [](const CabFileEntry&) { return true; },
            [&](const CabFileEntry& ce, const uint8_t* ptr, size_t sz) {
                CabWriteFile wf;
                wf.filename = ce.filename;
                wf.dos_date = ce.dos_date;
                wf.dos_time = ce.dos_time;
                wf.attribs = ce.attribs;
                if (sz > 0 && ptr) wf.data.assign(ptr, ptr + sz);
                files.push_back(std::move(wf));
                return true;
            }, cerr, 1);
        if (!ok || files.empty()) continue;

        std::vector<uint8_t> recomp;
        std::string berr;
        if (build_cab(files, true, recomp, berr) && recomp.size() < ws.data.size()) {
            ws.data = std::move(recomp);
        }
    }

    std::vector<uint8_t> out_bytes;
    if (!write_cfbf_v3(db.storage().root_clsid(), std::move(streams), out_bytes, error)) return false;
    new_size = out_bytes.size();
    return write_file_long(out_msi, out_bytes.data(), out_bytes.size(), 0, 0, 0, error);
}

} // namespace lessmsi
