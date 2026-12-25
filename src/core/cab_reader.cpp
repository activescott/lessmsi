#include <lessmsi/cab_reader.hpp>
#include <lessmsi/utf_util.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace lessmsi {

namespace {

uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string read_cstr(const uint8_t* data, size_t size, size_t& pos) {
    std::string s;
    while (pos < size && data[pos] != 0) {
        s.push_back(static_cast<char>(data[pos++]));
    }
    if (pos < size) ++pos; // consume NUL
    return s;
}

// ============================================================================
// Pure C++ RFC 1951 Inflate (MSZIP) with persistent 32KB sliding window
// ============================================================================

struct DeflateHuff {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::vector<int> symbols;

    bool build(const uint8_t* lengths, int num_syms) {
        count.fill(0);
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            count[lengths[i]]++;
        }
        if (count[0] == num_syms) {
            symbols.clear();
            return true;
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        std::array<int, kMaxBits + 1> offs{};
        offs[1] = 0;
        for (int len = 1; len < kMaxBits; ++len) {
            offs[len + 1] = offs[len] + count[len];
        }
        symbols.assign(static_cast<size_t>(num_syms), 0);
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] != 0) {
                symbols[static_cast<size_t>(offs[lengths[i]]++)] = i;
            }
        }
        return true;
    }
};

struct DeflateBits {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint32_t bitbuf = 0;
    int bitcnt = 0;

    uint32_t read_bits(int n) {
        while (bitcnt < n) {
            if (pos >= size) return 0;
            bitbuf |= static_cast<uint32_t>(data[pos++]) << bitcnt;
            bitcnt += 8;
        }
        uint32_t v = bitbuf & ((1u << n) - 1u);
        bitbuf >>= n;
        bitcnt -= n;
        return v;
    }

    void align_byte() {
        int drop = bitcnt & 7;
        bitbuf >>= drop;
        bitcnt -= drop;
    }

    uint16_t read_u16_aligned() {
        align_byte();
        uint16_t lo = static_cast<uint16_t>(read_bits(8));
        uint16_t hi = static_cast<uint16_t>(read_bits(8));
        return static_cast<uint16_t>(lo | (hi << 8));
    }

    int decode(const DeflateHuff& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= DeflateHuff::kMaxBits; ++len) {
            code |= static_cast<int>(read_bits(1));
            int c = h.count[len];
            if (code - c < first) {
                return h.symbols[static_cast<size_t>(index + (code - first))];
            }
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

class MszipDecoder {
public:
    MszipDecoder() : window_(32768, 0), win_pos_(0) {}

    bool decompress_block(const uint8_t* in, size_t in_len, uint8_t* out, size_t out_len, std::string& error) {
        if (in_len < 2 || in[0] != 'C' || in[1] != 'K') {
            error = "Invalid MSZIP block signature (expected 'CK').";
            return false;
        }
        DeflateBits bits{in + 2, in_len - 2, 0, 0, 0};
        size_t produced = 0;

        static const uint16_t kLenBase[29] = {
            3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
            35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
        };
        static const uint8_t kLenExtra[29] = {
            0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
            3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
        };
        static const uint16_t kDistBase[30] = {
            1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
            257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
        };
        static const uint8_t kDistExtra[30] = {
            0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
            7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
        };
        static const uint8_t kOrder[19] = {
            16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
        };

        auto emit_byte = [&](uint8_t b) {
            if (produced < out_len) out[produced] = b;
            ++produced;
            window_[win_pos_] = b;
            win_pos_ = (win_pos_ + 1) & 32767u;
        };

        bool bfinal = false;
        while (!bfinal) {
            bfinal = (bits.read_bits(1) != 0);
            uint32_t btype = bits.read_bits(2);
            if (btype == 0) {
                uint16_t len = bits.read_u16_aligned();
                uint16_t nlen = bits.read_u16_aligned();
                if ((len ^ 0xFFFFu) != nlen) {
                    error = "MSZIP stored block length mismatch.";
                    return false;
                }
                for (uint16_t i = 0; i < len; ++i) {
                    emit_byte(static_cast<uint8_t>(bits.read_bits(8)));
                }
            } else if (btype == 1 || btype == 2) {
                DeflateHuff litlen_h, dist_h;
                if (btype == 1) {
                    uint8_t ll[288], dl[32];
                    for (int i = 0; i <= 143; ++i) ll[i] = 8;
                    for (int i = 144; i <= 255; ++i) ll[i] = 9;
                    for (int i = 256; i <= 279; ++i) ll[i] = 7;
                    for (int i = 280; i <= 287; ++i) ll[i] = 8;
                    for (int i = 0; i < 32; ++i) dl[i] = 5;
                    litlen_h.build(ll, 288);
                    dist_h.build(dl, 32);
                } else {
                    int hlit = static_cast<int>(bits.read_bits(5)) + 257;
                    int hdist = static_cast<int>(bits.read_bits(5)) + 1;
                    int hclen = static_cast<int>(bits.read_bits(4)) + 4;
                    if (hlit > 286 || hdist > 30) {
                        error = "MSZIP invalid dynamic Huffman counts.";
                        return false;
                    }
                    uint8_t clen[19]{};
                    for (int i = 0; i < hclen; ++i) {
                        clen[kOrder[i]] = static_cast<uint8_t>(bits.read_bits(3));
                    }
                    DeflateHuff code_h;
                    if (!code_h.build(clen, 19)) {
                        error = "MSZIP invalid code-length Huffman tree.";
                        return false;
                    }
                    std::vector<uint8_t> lens(static_cast<size_t>(hlit + hdist), 0);
                    int idx = 0;
                    while (idx < hlit + hdist) {
                        int sym = bits.decode(code_h);
                        if (sym < 0) {
                            error = "MSZIP corrupt code-length symbol.";
                            return false;
                        }
                        if (sym < 16) {
                            lens[static_cast<size_t>(idx++)] = static_cast<uint8_t>(sym);
                        } else if (sym == 16) {
                            if (idx == 0) { error = "MSZIP repeat without prior length."; return false; }
                            int rep = static_cast<int>(bits.read_bits(2)) + 3;
                            uint8_t prev = lens[static_cast<size_t>(idx - 1)];
                            while (rep-- > 0 && idx < hlit + hdist) lens[static_cast<size_t>(idx++)] = prev;
                        } else if (sym == 17) {
                            int rep = static_cast<int>(bits.read_bits(3)) + 3;
                            while (rep-- > 0 && idx < hlit + hdist) lens[static_cast<size_t>(idx++)] = 0;
                        } else if (sym == 18) {
                            int rep = static_cast<int>(bits.read_bits(7)) + 11;
                            while (rep-- > 0 && idx < hlit + hdist) lens[static_cast<size_t>(idx++)] = 0;
                        }
                    }
                    if (!litlen_h.build(lens.data(), hlit) || !dist_h.build(lens.data() + hlit, hdist)) {
                        error = "MSZIP invalid dynamic Huffman tree.";
                        return false;
                    }
                }

                for (;;) {
                    int sym = bits.decode(litlen_h);
                    if (sym < 0) {
                        error = "MSZIP corrupt literal/length symbol.";
                        return false;
                    }
                    if (sym < 256) {
                        emit_byte(static_cast<uint8_t>(sym));
                    } else if (sym == 256) {
                        break;
                    } else {
                        int li = sym - 257;
                        if (li < 0 || li >= 29) {
                            error = "MSZIP invalid length symbol.";
                            return false;
                        }
                        int length = kLenBase[li] + static_cast<int>(bits.read_bits(kLenExtra[li]));
                        int di = bits.decode(dist_h);
                        if (di < 0 || di >= 30) {
                            error = "MSZIP invalid distance symbol.";
                            return false;
                        }
                        int dist = kDistBase[di] + static_cast<int>(bits.read_bits(kDistExtra[di]));
                        for (int k = 0; k < length; ++k) {
                            uint8_t b = window_[(win_pos_ - static_cast<size_t>(dist)) & 32767u];
                            emit_byte(b);
                        }
                    }
                }
            } else {
                error = "MSZIP invalid block type 3.";
                return false;
            }
        }
        if (produced != out_len) {
            error = "MSZIP uncompressed size mismatch (got " + std::to_string(produced) +
                    ", expected " + std::to_string(out_len) + ").";
            return false;
        }
        return true;
    }

private:
    std::vector<uint8_t> window_;
    size_t win_pos_;
};

// ============================================================================
// Pure C++ Microsoft LZX Decompressor (window bits 15..21, CAB framing)
// ============================================================================

class LzxDecoder {
public:
    static constexpr int kNumChars = 256;
    static constexpr int kNumPrimaryLengths = 7;
    static constexpr int kNumSecondaryLengths = 249;
    static constexpr int kPretreeNumElements = 20;
    static constexpr int kAlignedNumElements = 8;
    static constexpr int kMaxHuffmanBits = 16;

    bool init(int window_bits, std::string& error) {
        if (window_bits < 15 || window_bits > 21) {
            error = "Unsupported LZX window size bits: " + std::to_string(window_bits);
            return false;
        }
        window_bits_ = window_bits;
        window_size_ = 1u << window_bits;
        window_.assign(window_size_, 0);
        window_pos_ = 0;

        static const int kPosSlots[7] = {30, 32, 34, 36, 38, 42, 50};
        num_pos_slots_ = kPosSlots[window_bits - 15];
        main_elements_ = kNumChars + num_pos_slots_ * 8;

        extra_bits_.resize(static_cast<size_t>(num_pos_slots_));
        pos_base_.resize(static_cast<size_t>(num_pos_slots_));
        uint32_t base = 0;
        for (int i = 0; i < num_pos_slots_; ++i) {
            int eb = (i < 4) ? 0 : ((i < 38) ? ((i / 2) - 1) : 17);
            extra_bits_[static_cast<size_t>(i)] = static_cast<uint8_t>(eb);
            pos_base_[static_cast<size_t>(i)] = base;
            base += (1u << eb);
        }

        main_lens_.assign(static_cast<size_t>(main_elements_), 0);
        len_lens_.assign(kNumSecondaryLengths, 0);
        aligned_lens_.assign(kAlignedNumElements, 0);

        r0_ = 1;
        r1_ = 1;
        r2_ = 1;
        header_read_ = false;
        intel_filesize_ = 0;
        intel_curpos_ = 0;
        frame_count_ = 0;
        block_type_ = 0;
        block_remaining_ = 0;
        return true;
    }

    bool decompress_frame(const uint8_t* in, size_t in_len, uint8_t* out, size_t out_len, std::string& error) {
        in_ = in;
        in_len_ = in_len;
        in_pos_ = 0;
        bitbuf_ = 0;
        bits_left_ = 0;

        if (!header_read_) {
            header_read_ = true;
            uint32_t intel_flag = read_bits(1);
            if (intel_flag) {
                uint32_t lo = read_bits(16);
                uint32_t hi = read_bits(16);
                intel_filesize_ = static_cast<int32_t>((lo << 16) | hi);
            }
        }

        size_t togo = out_len;
        size_t out_pos = 0;

        while (togo > 0) {
            if (block_remaining_ == 0) {
                // If previous block was uncompressed and odd length, skip pad byte
                if (block_type_ == 3 && (block_length_ & 1u) != 0) {
                    if (in_pos_ < in_len_) ++in_pos_;
                }
                block_type_ = static_cast<int>(read_bits(3));
                uint32_t hi = read_bits(16);
                uint32_t lo = read_bits(8);
                block_length_ = (hi << 8) | lo;
                block_remaining_ = block_length_;

                if (block_type_ == 1 || block_type_ == 2) {
                    if (block_type_ == 2) {
                        for (int i = 0; i < kAlignedNumElements; ++i) {
                            aligned_lens_[static_cast<size_t>(i)] = static_cast<uint8_t>(read_bits(3));
                        }
                        if (!aligned_tree_.build(aligned_lens_.data(), kAlignedNumElements)) {
                            error = "LZX invalid aligned Huffman table.";
                            return false;
                        }
                    }
                    if (!read_lengths(main_lens_, 0, 256, error) ||
                        !read_lengths(main_lens_, 256, main_elements_, error) ||
                        !read_lengths(len_lens_, 0, kNumSecondaryLengths, error)) {
                        return false;
                    }
                    if (!main_tree_.build(main_lens_.data(), main_elements_) ||
                        !len_tree_.build(len_lens_.data(), kNumSecondaryLengths)) {
                        error = "LZX invalid main/length Huffman table.";
                        return false;
                    }
                } else if (block_type_ == 3) {
                    // Align to 16-bit boundary: if already on boundary (bits_left==0 or 16), discard 16 bits!
                    ensure_bits(16);
                    if (bits_left_ > 16) {
                        in_pos_ -= 2;
                    }
                    bitbuf_ = 0;
                    bits_left_ = 0;
                    if (in_pos_ + 12 > in_len_) {
                        error = "LZX truncated uncompressed block header.";
                        return false;
                    }
                    r0_ = rd32(in_ + in_pos_);
                    r1_ = rd32(in_ + in_pos_ + 4);
                    r2_ = rd32(in_ + in_pos_ + 8);
                    in_pos_ += 12;
                } else {
                    error = "LZX invalid block type: " + std::to_string(block_type_);
                    return false;
                }
            }

            size_t this_run = std::min<size_t>(togo, block_remaining_);
            if (block_type_ == 3) {
                if (in_pos_ + this_run > in_len_) {
                    error = "LZX truncated uncompressed block payload.";
                    return false;
                }
                for (size_t i = 0; i < this_run; ++i) {
                    uint8_t b = in_[in_pos_++];
                    window_[window_pos_] = b;
                    window_pos_ = (window_pos_ + 1) & (window_size_ - 1);
                    out[out_pos++] = b;
                }
                togo -= this_run;
                block_remaining_ -= static_cast<uint32_t>(this_run);
            } else {
                size_t run_left = this_run;
                while (run_left > 0) {
                    int main_sym = decode_sym(main_tree_);
                    if (main_sym < 0) {
                        error = "LZX corrupt main symbol.";
                        return false;
                    }
                    if (main_sym < kNumChars) {
                        uint8_t b = static_cast<uint8_t>(main_sym);
                        window_[window_pos_] = b;
                        window_pos_ = (window_pos_ + 1) & (window_size_ - 1);
                        out[out_pos++] = b;
                        --run_left;
                    } else {
                        int m = main_sym - kNumChars;
                        int length_header = m & 7;
                        int pos_slot = m >> 3;

                        uint32_t match_len = static_cast<uint32_t>(length_header);
                        if (length_header == kNumPrimaryLengths) {
                            int extra_len = decode_sym(len_tree_);
                            if (extra_len < 0) {
                                error = "LZX corrupt length symbol.";
                                return false;
                            }
                            match_len += static_cast<uint32_t>(extra_len);
                        }
                        match_len += 2;

                        uint32_t match_offset = 0;
                        if (pos_slot == 0) {
                            match_offset = r0_;
                        } else if (pos_slot == 1) {
                            match_offset = r1_;
                            r1_ = r0_;
                            r0_ = match_offset;
                        } else if (pos_slot == 2) {
                            match_offset = r2_;
                            r2_ = r0_;
                            r0_ = match_offset;
                        } else {
                            int eb = extra_bits_[static_cast<size_t>(pos_slot)];
                            uint32_t formatted_off = pos_base_[static_cast<size_t>(pos_slot)];
                            if (block_type_ == 2 && eb >= 3) {
                                uint32_t verbatim = (eb > 3) ? read_bits(eb - 3) : 0;
                                int aligned = decode_sym(aligned_tree_);
                                if (aligned < 0) {
                                    error = "LZX corrupt aligned offset symbol.";
                                    return false;
                                }
                                formatted_off += (verbatim << 3) + static_cast<uint32_t>(aligned);
                            } else if (eb > 0) {
                                formatted_off += read_bits(eb);
                            }
                            match_offset = formatted_off - 2;
                            r2_ = r1_;
                            r1_ = r0_;
                            r0_ = match_offset;
                        }

                        if (match_len > run_left) {
                            error = "LZX match exceeds block/frame boundary.";
                            return false;
                        }
                        uint32_t src_pos = (window_pos_ - match_offset) & (window_size_ - 1);
                        for (uint32_t k = 0; k < match_len; ++k) {
                            uint8_t b = window_[src_pos];
                            src_pos = (src_pos + 1) & (window_size_ - 1);
                            window_[window_pos_] = b;
                            window_pos_ = (window_pos_ + 1) & (window_size_ - 1);
                            out[out_pos++] = b;
                        }
                        run_left -= match_len;
                    }
                }
                togo -= this_run;
                block_remaining_ -= static_cast<uint32_t>(this_run);
            }
        }

        // Apply E8 Intel Call Translation if active (first 32768 frames, filesize != 0)
        if (intel_filesize_ != 0 && frame_count_ < 32768 && out_len > 10) {
            int32_t curpos = intel_curpos_;
            int32_t filesize = intel_filesize_;
            size_t limit = out_len - 10;
            for (size_t i = 0; i < limit; ++i) {
                if (out[i] == 0xE8) {
                    int32_t abs_off = static_cast<int32_t>(rd32(out + i + 1));
                    int32_t pos_here = curpos + static_cast<int32_t>(i);
                    if (abs_off >= -pos_here && abs_off < filesize) {
                        int32_t rel_off = (abs_off >= 0) ? (abs_off - pos_here) : (abs_off + filesize);
                        out[i + 1] = static_cast<uint8_t>(rel_off & 0xFF);
                        out[i + 2] = static_cast<uint8_t>((rel_off >> 8) & 0xFF);
                        out[i + 3] = static_cast<uint8_t>((rel_off >> 16) & 0xFF);
                        out[i + 4] = static_cast<uint8_t>((rel_off >> 24) & 0xFF);
                    }
                    i += 4;
                }
            }
        }
        intel_curpos_ += static_cast<int32_t>(out_len);
        ++frame_count_;
        return true;
    }

private:
    struct LzxHuff {
        static constexpr int kFastBits = 10;
        std::vector<int16_t> fast_sym;
        std::vector<uint8_t> fast_len;
        std::array<uint32_t, kMaxHuffmanBits + 2> max_code{};
        std::array<int32_t, kMaxHuffmanBits + 2> val_offset{};
        std::vector<int16_t> symbols;
        bool empty = true;

        bool build(const uint8_t* lens, int num_syms) {
            std::array<int, kMaxHuffmanBits + 1> bl_count{};
            int max_len = 0;
            for (int i = 0; i < num_syms; ++i) {
                if (lens[i] > kMaxHuffmanBits) return false;
                bl_count[lens[i]]++;
                if (lens[i] > max_len) max_len = lens[i];
            }
            if (max_len == 0) {
                empty = true;
                return true;
            }
            empty = false;
            bl_count[0] = 0; // Length-0 symbols are unused and must not shift canonical codes!

            std::array<uint32_t, kMaxHuffmanBits + 1> next_code{};
            uint32_t code = 0;
            int total_syms = 0;
            for (int bits = 1; bits <= kMaxHuffmanBits; ++bits) {
                code = (code + static_cast<uint32_t>(bl_count[bits - 1])) << 1;
                next_code[bits] = code;
                if (bl_count[bits] > 0) {
                    val_offset[bits] = total_syms - static_cast<int32_t>(code);
                    max_code[bits] = code + static_cast<uint32_t>(bl_count[bits]);
                    total_syms += bl_count[bits];
                } else {
                    val_offset[bits] = 0;
                    max_code[bits] = 0;
                }
            }

            symbols.assign(static_cast<size_t>(total_syms), -1);
            fast_sym.assign(1u << kFastBits, -1);
            fast_len.assign(1u << kFastBits, 0);

            std::array<int, kMaxHuffmanBits + 1> cur_idx{};
            int pos = 0;
            for (int bits = 1; bits <= kMaxHuffmanBits; ++bits) {
                cur_idx[bits] = pos;
                pos += bl_count[bits];
            }

            for (int s = 0; s < num_syms; ++s) {
                int len = lens[s];
                if (len == 0) continue;
                uint32_t c = next_code[len]++;
                if (cur_idx[len] < total_syms) {
                    symbols[static_cast<size_t>(cur_idx[len]++)] = static_cast<int16_t>(s);
                }
                if (len <= kFastBits) {
                    uint32_t fill_shift = static_cast<uint32_t>(kFastBits - len);
                    uint32_t start = c << fill_shift;
                    uint32_t count = 1u << fill_shift;
                    if (start + count > fast_sym.size()) return false;
                    for (uint32_t k = 0; k < count; ++k) {
                        fast_sym[start + k] = static_cast<int16_t>(s);
                        fast_len[start + k] = static_cast<uint8_t>(len);
                    }
                }
            }
            return true;
        }
    };

    void ensure_bits(int n) {
        while (bits_left_ < n) {
            uint16_t w = 0;
            if (in_pos_ + 1 < in_len_) {
                w = rd16(in_ + in_pos_);
                in_pos_ += 2;
            } else if (in_pos_ < in_len_) {
                w = in_[in_pos_++];
            }
            bitbuf_ |= (static_cast<uint64_t>(w) << (48 - bits_left_));
            bits_left_ += 16;
        }
    }

    uint32_t peek_bits(int n) {
        ensure_bits(n);
        return static_cast<uint32_t>(bitbuf_ >> (64 - n));
    }

    void remove_bits(int n) {
        bitbuf_ <<= n;
        bits_left_ -= n;
    }

    uint32_t read_bits(int n) {
        if (n == 0) return 0;
        uint32_t v = peek_bits(n);
        remove_bits(n);
        return v;
    }

    int decode_sym(const LzxHuff& h) {
        if (h.empty) return -1;
        ensure_bits(kMaxHuffmanBits);
        uint32_t fast_idx = static_cast<uint32_t>(bitbuf_ >> (64 - LzxHuff::kFastBits));
        if (h.fast_len[fast_idx] != 0) {
            int sym = h.fast_sym[fast_idx];
            remove_bits(h.fast_len[fast_idx]);
            return sym;
        }
        for (int len = LzxHuff::kFastBits + 1; len <= kMaxHuffmanBits; ++len) {
            uint32_t c = static_cast<uint32_t>(bitbuf_ >> (64 - len));
            if (c < h.max_code[len]) {
                remove_bits(len);
                int idx = static_cast<int>(c) + h.val_offset[len];
                if (idx >= 0 && static_cast<size_t>(idx) < h.symbols.size()) {
                    return h.symbols[static_cast<size_t>(idx)];
                }
                return -1;
            }
        }
        return -1;
    }

    bool read_lengths(std::vector<uint8_t>& lens, int first, int last, std::string& error) {
        uint8_t pre_lens[kPretreeNumElements];
        for (int i = 0; i < kPretreeNumElements; ++i) {
            pre_lens[i] = static_cast<uint8_t>(read_bits(4));
        }
        LzxHuff pre_tree;
        if (!pre_tree.build(pre_lens, kPretreeNumElements)) {
            error = "LZX invalid pretree Huffman table.";
            return false;
        }
        int x = first;
        while (x < last) {
            int z = decode_sym(pre_tree);
            if (z < 0) {
                error = "LZX corrupt pretree symbol.";
                return false;
            }
            if (z == 17) {
                int run = static_cast<int>(read_bits(4)) + 4;
                while (run-- > 0 && x < last) lens[static_cast<size_t>(x++)] = 0;
            } else if (z == 18) {
                int run = static_cast<int>(read_bits(5)) + 20;
                while (run-- > 0 && x < last) lens[static_cast<size_t>(x++)] = 0;
            } else if (z == 19) {
                int run = static_cast<int>(read_bits(1)) + 4;
                int z2 = decode_sym(pre_tree);
                if (z2 < 0 || z2 > 16) {
                    error = "LZX corrupt pretree RLE symbol.";
                    return false;
                }
                int val = (static_cast<int>(lens[static_cast<size_t>(x)]) - z2 + 17) % 17;
                while (run-- > 0 && x < last) lens[static_cast<size_t>(x++)] = static_cast<uint8_t>(val);
            } else {
                int val = (static_cast<int>(lens[static_cast<size_t>(x)]) - z + 17) % 17;
                lens[static_cast<size_t>(x++)] = static_cast<uint8_t>(val);
            }
        }
        return true;
    }

    int window_bits_ = 15;
    uint32_t window_size_ = 32768;
    std::vector<uint8_t> window_;
    uint32_t window_pos_ = 0;

    int num_pos_slots_ = 30;
    int main_elements_ = 0;
    std::vector<uint8_t> extra_bits_;
    std::vector<uint32_t> pos_base_;

    std::vector<uint8_t> main_lens_;
    std::vector<uint8_t> len_lens_;
    std::vector<uint8_t> aligned_lens_;
    LzxHuff main_tree_;
    LzxHuff len_tree_;
    LzxHuff aligned_tree_;

    uint32_t r0_ = 1, r1_ = 1, r2_ = 1;
    bool header_read_ = false;
    int32_t intel_filesize_ = 0;
    int32_t intel_curpos_ = 0;
    uint32_t frame_count_ = 0;

    int block_type_ = 0;
    uint32_t block_length_ = 0;
    uint32_t block_remaining_ = 0;

    const uint8_t* in_ = nullptr;
    size_t in_len_ = 0;
    size_t in_pos_ = 0;
    uint64_t bitbuf_ = 0;
    int bits_left_ = 0;
};

// ============================================================================
// Pure C++ Microsoft Quantum (0x0002) Arithmetic-Coded LZ77 Decompressor
// ============================================================================

class QuantumDecoder {
public:
    bool init(int window_bits, std::string& error) {
        if (window_bits < 10 || window_bits > 21) {
            error = "Unsupported Quantum window bits: " + std::to_string(window_bits);
            return false;
        }
        window_size_ = 1u << window_bits;
        window_.assign(window_size_, 0);
        window_pos_ = 0;

        int max_pos_slots = window_bits * 2;
        init_model(m0_, 0, 64);
        init_model(m1_, 64, 64);
        init_model(m2_, 128, 64);
        init_model(m3_, 192, 64);
        init_model(m4_, 0, std::min(max_pos_slots, 24));
        init_model(m5_, 0, std::min(max_pos_slots, 36));
        init_model(m6len_, 0, 27);
        init_model(m6pos_, 0, std::min(max_pos_slots, 42));
        init_model(m7_, 0, 7);
        return true;
    }

    bool decompress_frame(const uint8_t* in, size_t in_len, uint8_t* out, size_t out_len, std::string& error) {
        static const uint32_t kPosBase[42] = {
            0,1,2,3,4,6,8,12,16,24,32,48,64,96,128,192,256,384,512,768,1024,1536,
            2048,3072,4096,6144,8192,12288,16384,24576,32768,49152,65536,98304,
            131072,196608,262144,393216,524288,786432,1048576,1572864
        };
        static const uint8_t kPosExtra[42] = {
            0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,
            14,14,15,15,16,16,17,17,18,18,19,19
        };
        static const uint16_t kLenBase[27] = {
            0,1,2,3,4,5,6,8,10,12,14,18,22,26,30,38,46,54,62,78,94,110,126,158,190,222,254
        };
        static const uint8_t kLenExtra[27] = {
            0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
        };

        in_ = in;
        in_len_ = in_len;
        in_pos_ = 0;
        bitbuf_ = 0;
        bits_left_ = 0;

        uint16_t H = 0xFFFFu;
        uint16_t L = 0x0000u;
        uint16_t C = static_cast<uint16_t>(read_bits(16));

        auto decode_arith = [&](Model& m) -> int {
            uint32_t range = static_cast<uint32_t>(H - L) + 1u;
            uint32_t total = m.syms[0].cumfreq;
            if (total == 0) return -1;
            uint32_t symf = (((static_cast<uint32_t>(C - L) + 1u) * total) - 1u) / range;
            int i = 1;
            while (i < m.entries && m.syms[static_cast<size_t>(i)].cumfreq > symf) ++i;
            --i;
            uint16_t sym = m.syms[static_cast<size_t>(i)].sym;
            H = static_cast<uint16_t>(L + (range * m.syms[static_cast<size_t>(i)].cumfreq) / total - 1u);
            L = static_cast<uint16_t>(L + (range * m.syms[static_cast<size_t>(i + 1)].cumfreq) / total);

            // Update adaptive frequency table
            for (int k = i; k >= 0; --k) m.syms[static_cast<size_t>(k)].cumfreq += 8;
            if (m.syms[0].cumfreq > 3800) {
                if (--m.shiftsleft > 0) {
                    for (int k = m.entries - 1; k >= 0; --k) {
                        uint16_t f = static_cast<uint16_t>((m.syms[static_cast<size_t>(k)].cumfreq -
                                                            m.syms[static_cast<size_t>(k + 1)].cumfreq + 1) >> 1);
                        if (f == 0) f = 1;
                        m.syms[static_cast<size_t>(k)].cumfreq =
                            static_cast<uint16_t>(m.syms[static_cast<size_t>(k + 1)].cumfreq + f);
                    }
                } else {
                    m.shiftsleft = 50;
                    for (int k = 0; k < m.entries; ++k) {
                        m.syms[static_cast<size_t>(k)].cumfreq = static_cast<uint16_t>(
                            (m.syms[static_cast<size_t>(k)].cumfreq - m.syms[static_cast<size_t>(k + 1)].cumfreq + 1) >> 1);
                    }
                    // Sort descending by frequency
                    for (int a = 0; a < m.entries - 1; ++a) {
                        for (int b = a + 1; b < m.entries; ++b) {
                            if (m.syms[static_cast<size_t>(a)].cumfreq < m.syms[static_cast<size_t>(b)].cumfreq) {
                                std::swap(m.syms[static_cast<size_t>(a)], m.syms[static_cast<size_t>(b)]);
                            }
                        }
                    }
                    uint16_t acc = 0;
                    for (int k = m.entries - 1; k >= 0; --k) {
                        acc = static_cast<uint16_t>(acc + m.syms[static_cast<size_t>(k)].cumfreq);
                        m.syms[static_cast<size_t>(k)].cumfreq = acc;
                    }
                }
            }

            // Renormalize arithmetic coding window
            for (;;) {
                if ((L & 0x8000u) != (H & 0x8000u)) {
                    if ((L & 0x4000u) && !(H & 0x4000u)) {
                        C ^= 0x4000u;
                        L &= 0x3FFFu;
                        H |= 0x4000u;
                    } else {
                        break;
                    }
                }
                L <<= 1;
                H = static_cast<uint16_t>((H << 1) | 1u);
                C = static_cast<uint16_t>((C << 1) | read_bits(1));
            }
            return sym;
        };

        size_t out_pos = 0;
        while (out_pos < out_len) {
            int sel = decode_arith(m7_);
            if (sel < 0) {
                error = "Quantum corrupt selector symbol.";
                return false;
            }
            if (sel < 4) {
                Model& ml = (sel == 0) ? m0_ : (sel == 1) ? m1_ : (sel == 2) ? m2_ : m3_;
                int lit = decode_arith(ml);
                if (lit < 0) { error = "Quantum corrupt literal."; return false; }
                uint8_t b = static_cast<uint8_t>(lit);
                window_[window_pos_] = b;
                window_pos_ = (window_pos_ + 1) & (window_size_ - 1);
                out[out_pos++] = b;
            } else {
                uint32_t match_len = 0;
                int pos_slot = 0;
                if (sel == 4) {
                    match_len = 3;
                    pos_slot = decode_arith(m4_);
                } else if (sel == 5) {
                    match_len = 4;
                    pos_slot = decode_arith(m5_);
                } else {
                    int lsym = decode_arith(m6len_);
                    if (lsym < 0 || lsym >= 27) { error = "Quantum corrupt match length."; return false; }
                    match_len = 5u + kLenBase[lsym] + read_bits(kLenExtra[lsym]);
                    pos_slot = decode_arith(m6pos_);
                }
                if (pos_slot < 0 || pos_slot >= 42) { error = "Quantum corrupt match position."; return false; }
                uint32_t match_off = kPosBase[pos_slot] + read_bits(kPosExtra[pos_slot]) + 1u;
                if (out_pos + match_len > out_len) {
                    error = "Quantum match exceeds frame boundary.";
                    return false;
                }
                uint32_t src = (window_pos_ - match_off) & (window_size_ - 1);
                for (uint32_t k = 0; k < match_len; ++k) {
                    uint8_t b = window_[src];
                    src = (src + 1) & (window_size_ - 1);
                    window_[window_pos_] = b;
                    window_pos_ = (window_pos_ + 1) & (window_size_ - 1);
                    out[out_pos++] = b;
                }
            }
        }
        return true;
    }

private:
    struct ModelSym { uint16_t sym = 0; uint16_t cumfreq = 0; };
    struct Model {
        int entries = 0;
        int shiftsleft = 4;
        std::vector<ModelSym> syms;
    };

    static void init_model(Model& m, int start, int len) {
        m.entries = len;
        m.shiftsleft = 4;
        m.syms.resize(static_cast<size_t>(len + 1));
        for (int i = 0; i < len; ++i) {
            m.syms[static_cast<size_t>(i)].sym = static_cast<uint16_t>(start + i);
            m.syms[static_cast<size_t>(i)].cumfreq = static_cast<uint16_t>((len - i) * 1);
        }
        m.syms[static_cast<size_t>(len)].cumfreq = 0;
    }

    uint32_t read_bits(int n) {
        if (n == 0) return 0;
        while (bits_left_ < n) {
            uint8_t b = (in_pos_ < in_len_) ? in_[in_pos_++] : 0;
            bitbuf_ = (bitbuf_ << 8) | b;
            bits_left_ += 8;
        }
        bits_left_ -= n;
        return static_cast<uint32_t>((bitbuf_ >> bits_left_) & ((1ULL << n) - 1ULL));
    }

    uint32_t window_size_ = 1024;
    std::vector<uint8_t> window_;
    uint32_t window_pos_ = 0;
    Model m0_, m1_, m2_, m3_, m4_, m5_, m6len_, m6pos_, m7_;
    const uint8_t* in_ = nullptr;
    size_t in_len_ = 0;
    size_t in_pos_ = 0;
    uint64_t bitbuf_ = 0;
    int bits_left_ = 0;
};

} // namespace

// ============================================================================
// CabArchive implementation
// ============================================================================

bool CabArchive::peek_header(const uint8_t* data, size_t size, CabHeaderInfo& out) {
    if (!data || size < 36) return false;
    if (data[0] != 'M' || data[1] != 'S' || data[2] != 'C' || data[3] != 'F') return false;

    out = CabHeaderInfo{};
    out.cabinet_size = rd32(data + 8);
    out.files_offset = rd32(data + 16);
    out.version_minor = data[24];
    out.version_major = data[25];
    out.num_folders = rd16(data + 26);
    out.num_files = rd16(data + 28);
    out.flags = rd16(data + 30);
    out.set_id = rd16(data + 32);
    out.cab_index = rd16(data + 34);

    size_t pos = 36;
    if (out.flags & 0x0004u) { // RESERVE_PRESENT
        if (pos + 4 > size) return false;
        uint16_t cb_cfheader = rd16(data + pos);
        pos += 4 + cb_cfheader;
        if (pos > size) return false;
    }
    if (out.flags & 0x0001u) { // PREV_CABINET
        out.prev_cabinet = read_cstr(data, size, pos);
        out.prev_disk = read_cstr(data, size, pos);
    }
    if (out.flags & 0x0002u) { // NEXT_CABINET
        out.next_cabinet = read_cstr(data, size, pos);
        out.next_disk = read_cstr(data, size, pos);
    }
    return true;
}

bool CabArchive::has_folders(const uint8_t* data, size_t size) {
    CabHeaderInfo hdr;
    return peek_header(data, size, hdr) && hdr.num_folders > 0;
}

bool CabArchive::open_volumes(const std::vector<const CabVolumeInput*>& volumes, std::string& error) {
    volumes_ = volumes;
    folders_.clear();
    files_.clear();
    merged_files_.clear();

    if (volumes.empty()) {
        error = "No cabinet volumes supplied.";
        return false;
    }

    for (size_t vi = 0; vi < volumes.size(); ++vi) {
        const auto& vol = *volumes[vi];
        const uint8_t* d = vol.data.data();
        size_t sz = vol.data.size();
        CabHeaderInfo hdr;
        if (!peek_header(d, sz, hdr)) {
            error = "Invalid MSCF cabinet header in '" + vol.name + "'.";
            return false;
        }
        size_t pos = 36;
        uint8_t cb_cffolder = 0;
        uint8_t cb_cfdata = 0;
        if (hdr.flags & 0x0004u) {
            if (pos + 4 > sz) {
                error = "Truncated cabinet reserve header in '" + vol.name + "'.";
                return false;
            }
            uint16_t cb_cfheader = rd16(d + pos);
            cb_cffolder = d[pos + 2];
            cb_cfdata = d[pos + 3];
            pos += 4 + cb_cfheader;
        }
        if (hdr.flags & 0x0001u) {
            (void)read_cstr(d, sz, pos);
            (void)read_cstr(d, sz, pos);
        }
        if (hdr.flags & 0x0002u) {
            (void)read_cstr(d, sz, pos);
            (void)read_cstr(d, sz, pos);
        }

        // Parse CFFOLDER entries for this volume
        std::vector<size_t> vol_folder_map(hdr.num_folders, 0);
        for (uint16_t fi = 0; fi < hdr.num_folders; ++fi) {
            if (pos + 8 + cb_cffolder > sz) {
                error = "Truncated CFFOLDER table in '" + vol.name + "'.";
                return false;
            }
            uint32_t data_off = rd32(d + pos);
            uint16_t num_blocks = rd16(d + pos + 4);
            uint16_t comp_type = rd16(d + pos + 6);
            pos += 8 + cb_cffolder;

            bool continues_prev = (vi > 0 && fi == 0 && (hdr.flags & 0x0001u) && !folders_.empty());
            size_t target_folder_idx = 0;
            if (continues_prev) {
                target_folder_idx = folders_.size() - 1;
            } else {
                target_folder_idx = folders_.size();
                folders_.emplace_back();
                folders_.back().comp_type = comp_type;
            }
            vol_folder_map[fi] = target_folder_idx;

            size_t dpos = data_off;
            for (uint16_t bi = 0; bi < num_blocks; ++bi) {
                if (dpos + 8 + cb_cfdata > sz) {
                    break; // Truncated trailing folder; keep intact blocks/folders already parsed
                }
                uint16_t cb_comp = rd16(d + dpos + 4);
                uint16_t cb_uncomp = rd16(d + dpos + 6);
                uint32_t payload_off = static_cast<uint32_t>(dpos + 8 + cb_cfdata);
                if (payload_off + cb_comp > sz) {
                    break; // Truncated trailing CFDATA block
                }
                InternalFolder::DataSlice slice;
                slice.volume_idx = vi;
                slice.data_offset = payload_off;
                slice.compressed_size = cb_comp;
                slice.uncompressed_size = cb_uncomp;
                folders_[target_folder_idx].blocks.push_back(slice);
                dpos = payload_off + cb_comp;
            }
        }

        // Parse CFFILE entries for this volume
        size_t fpos = hdr.files_offset;
        for (uint16_t fi = 0; fi < hdr.num_files; ++fi) {
            if (fpos + 16 > sz) {
                error = "Truncated CFFILE entry in '" + vol.name + "'.";
                return false;
            }
            CabFileEntry fe;
            fe.uncompressed_size = rd32(d + fpos);
            fe.folder_offset = rd32(d + fpos + 4);
            fe.folder_index = rd16(d + fpos + 8);
            fe.dos_date = rd16(d + fpos + 10);
            fe.dos_time = rd16(d + fpos + 12);
            fe.attribs = rd16(d + fpos + 14);
            fpos += 16;
            std::string raw_name = read_cstr(d, sz, fpos);
            if (fe.attribs & 0x0080u) {
                fe.filename = raw_name;
            } else {
                fe.filename = codepage_to_utf8(reinterpret_cast<const uint8_t*>(raw_name.data()),
                                               raw_name.size(), 1252);
            }

            if (fe.folder_index == 0xFFFDu || fe.folder_index == 0xFFFFu) {
                if (vi > 0) continue;
                if (vol_folder_map.empty()) continue;
                files_.push_back(fe);
                merged_files_.push_back({fe, vol_folder_map[0]});
            } else if (fe.folder_index == 0xFFFEu) {
                if (vol_folder_map.empty()) continue;
                size_t last_f = vol_folder_map.back();
                files_.push_back(fe);
                merged_files_.push_back({fe, last_f});
            } else if (fe.folder_index < vol_folder_map.size()) {
                files_.push_back(fe);
                merged_files_.push_back({fe, vol_folder_map[fe.folder_index]});
            }
        }
    }

    return true;
}

bool CabArchive::decompress_folder_streaming(
    size_t fi,
    const std::vector<size_t>& wanted,
    const std::function<bool(const CabFileEntry&, const uint8_t*, size_t, bool)>& on_chunk,
    std::string& error) const {

    const auto& folder = folders_[fi];
    uint16_t method = folder.comp_type & 0x000Fu;

    // Sort wanted file indices by folder_offset so we stream sequentially with O(1) memory overhead!
    std::vector<size_t> ordered = wanted;
    std::sort(ordered.begin(), ordered.end(), [&](size_t a, size_t b) {
        return merged_files_[a].entry.folder_offset < merged_files_[b].entry.folder_offset;
    });

    uint64_t max_needed = 0;
    for (size_t idx : ordered) {
        const auto& fe = merged_files_[idx].entry;
        uint64_t end_off = static_cast<uint64_t>(fe.folder_offset) + fe.uncompressed_size;
        if (end_off > max_needed) max_needed = end_off;
    }

    MszipDecoder mszip;
    LzxDecoder lzx;
    QuantumDecoder quantum;
    if (method == 2) {
        int win_bits = (folder.comp_type >> 8) & 0x1F;
        if (!quantum.init(win_bits, error)) return false;
    } else if (method == 3) {
        int win_bits = (folder.comp_type >> 8) & 0x1F;
        if (!lzx.init(win_bits, error)) return false;
    } else if (method != 0 && method != 1) {
        error = "Unsupported CAB compression method: " + std::to_string(method);
        return false;
    }

    // Track per-file progress so overlapping offsets (rare) and zero-byte files both work seamlessly
    std::vector<uint64_t> delivered(ordered.size(), 0);
    std::vector<bool> finished(ordered.size(), false);

    auto emit_zero_byte_files = [&](uint64_t current_stream_pos) -> bool {
        for (size_t k = 0; k < ordered.size(); ++k) {
            if (finished[k]) continue;
            const auto& fe = merged_files_[ordered[k]].entry;
            if (fe.uncompressed_size == 0 && fe.folder_offset <= current_stream_pos) {
                finished[k] = true;
                if (!on_chunk(fe, nullptr, 0, true)) return false;
            }
        }
        return true;
    };

    if (!emit_zero_byte_files(0)) return false;

    uint64_t stream_pos = 0;
    std::vector<uint8_t> partial_comp;
    std::vector<uint8_t> blk_out;

    for (const auto& blk : folder.blocks) {
        if (stream_pos >= max_needed && partial_comp.empty()) break;

        const auto& vdata = volumes_[blk.volume_idx]->data;
        const uint8_t* ptr = vdata.data() + blk.data_offset;
        size_t clen = blk.compressed_size;

        if (blk.uncompressed_size == 0) {
            partial_comp.insert(partial_comp.end(), ptr, ptr + clen);
            continue;
        }

        const uint8_t* comp_ptr = ptr;
        size_t comp_len = clen;
        if (!partial_comp.empty()) {
            partial_comp.insert(partial_comp.end(), ptr, ptr + clen);
            comp_ptr = partial_comp.data();
            comp_len = partial_comp.size();
        }

        blk_out.resize(blk.uncompressed_size);
        bool ok = false;
        if (method == 0) {
            if (comp_len != blk.uncompressed_size) {
                error = "CAB uncompressed block size mismatch.";
                return false;
            }
            std::memcpy(blk_out.data(), comp_ptr, comp_len);
            ok = true;
        } else if (method == 1) {
            ok = mszip.decompress_block(comp_ptr, comp_len, blk_out.data(), blk.uncompressed_size, error);
        } else if (method == 2) {
            ok = quantum.decompress_frame(comp_ptr, comp_len, blk_out.data(), blk.uncompressed_size, error);
        } else if (method == 3) {
            ok = lzx.decompress_frame(comp_ptr, comp_len, blk_out.data(), blk.uncompressed_size, error);
        }
        partial_comp.clear();
        if (!ok) return false;

        uint64_t blk_start = stream_pos;
        uint64_t blk_end = stream_pos + blk.uncompressed_size;

        // Deliver slices intersecting [blk_start, blk_end)
        for (size_t k = 0; k < ordered.size(); ++k) {
            if (finished[k]) continue;
            const auto& fe = merged_files_[ordered[k]].entry;
            uint64_t fstart = fe.folder_offset;
            uint64_t fend = fstart + fe.uncompressed_size;
            if (fstart >= blk_end) break; // ordered by folder_offset
            if (fend <= blk_start) continue;

            uint64_t lo = std::max(blk_start, fstart);
            uint64_t hi = std::min(blk_end, fend);
            size_t slice_off = static_cast<size_t>(lo - blk_start);
            size_t slice_len = static_cast<size_t>(hi - lo);
            delivered[k] += slice_len;
            bool is_final = (delivered[k] >= fe.uncompressed_size);
            if (is_final) finished[k] = true;
            if (!on_chunk(fe, blk_out.data() + slice_off, slice_len, is_final)) {
                return false;
            }
        }

        stream_pos = blk_end;
        if (!emit_zero_byte_files(stream_pos)) return false;
    }

    // Verify all requested files completed cleanly
    for (size_t k = 0; k < ordered.size(); ++k) {
        if (!finished[k]) {
            const auto& fe = merged_files_[ordered[k]].entry;
            error = "CAB file '" + fe.filename + "' extends beyond decompressed folder bounds.";
            return false;
        }
    }
    return true;
}

bool CabArchive::extract_files_streaming(
    const std::function<bool(const CabFileEntry&)>& should_extract,
    const std::function<bool(const CabFileEntry&, const uint8_t*, size_t, bool)>& on_chunk,
    std::string& error,
    int num_threads) const {

    std::vector<std::vector<size_t>> files_by_folder(folders_.size());
    std::vector<size_t> active_folders;
    for (size_t i = 0; i < merged_files_.size(); ++i) {
        if (should_extract(merged_files_[i].entry)) {
            size_t fi = merged_files_[i].merged_folder_index;
            if (files_by_folder[fi].empty()) active_folders.push_back(fi);
            files_by_folder[fi].push_back(i);
        }
    }
    if (active_folders.empty()) return true;

    int threads = num_threads;
    if (threads <= 0) {
        unsigned hc = std::thread::hardware_concurrency();
        threads = hc > 0 ? static_cast<int>(hc) : 1;
    }
    if (threads > static_cast<int>(active_folders.size())) {
        threads = static_cast<int>(active_folders.size());
    }

    if (threads <= 1) {
        bool any_err = false;
        std::string first_err;
        for (size_t fi : active_folders) {
            bool cancelled = false;
            auto wrapped_cb = [&](const CabFileEntry& fe, const uint8_t* ptr, size_t len, bool is_final) -> bool {
                if (!on_chunk(fe, ptr, len, is_final)) {
                    cancelled = true;
                    return false;
                }
                return true;
            };
            std::string local_err;
            if (!decompress_folder_streaming(fi, files_by_folder[fi], wrapped_cb, local_err)) {
                if (cancelled) {
                    error = local_err;
                    return false;
                }
                if (!any_err) {
                    any_err = true;
                    first_err = local_err;
                }
            }
        }
        if (any_err) {
            error = first_err;
            return false;
        }
        return true;
    }

    // Parallel folder decompression with mutex-serialized delivery callback.
    // A corrupt/truncated folder records an error without aborting healthy sibling folders;
    // only an explicit false return from on_chunk cancels all workers.
    std::mutex cb_mutex;
    std::atomic<size_t> next_job{0};
    std::atomic<bool> cancelled{false};
    std::atomic<bool> has_error{false};
    std::string first_error;

    auto worker = [&]() {
        while (!cancelled.load()) {
            size_t j = next_job.fetch_add(1);
            if (j >= active_folders.size()) break;
            size_t fi = active_folders[j];
            std::string local_err;
            bool local_cancel = false;
            auto locked_cb = [&](const CabFileEntry& fe, const uint8_t* ptr, size_t len, bool is_final) -> bool {
                std::lock_guard<std::mutex> lk(cb_mutex);
                if (cancelled.load()) return false;
                if (!on_chunk(fe, ptr, len, is_final)) {
                    local_cancel = true;
                    cancelled.store(true);
                    return false;
                }
                return true;
            };
            if (!decompress_folder_streaming(fi, files_by_folder[fi], locked_cb, local_err)) {
                if (!local_cancel) {
                    std::lock_guard<std::mutex> lk(cb_mutex);
                    if (!has_error.exchange(true)) {
                        first_error = local_err;
                    }
                }
            }
        }
    };

    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(threads));
    for (int t = 0; t < threads; ++t) pool.emplace_back(worker);
    for (auto& th : pool) th.join();

    if (cancelled.load() || has_error.load()) {
        error = first_error;
        return false;
    }
    return true;
}

bool CabArchive::extract_files(
    const std::function<bool(const CabFileEntry&)>& should_extract,
    const std::function<bool(const CabFileEntry&, const uint8_t*, size_t)>& on_file_data,
    std::string& error,
    int num_threads) const {

    // Assemble each individual file (never holds the whole folder in RAM, only the active file!)
    std::mutex map_mtx;
    std::unordered_map<std::string, std::vector<uint8_t>> inflight;

    return extract_files_streaming(
        should_extract,
        [&](const CabFileEntry& fe, const uint8_t* chunk, size_t len, bool is_final) -> bool {
            // Fast path: single-chunk file (most files <= 32KB) needs zero copy!
            std::string key = fe.filename + "#" + std::to_string(fe.folder_index) + ":" + std::to_string(fe.folder_offset);
            if (is_final && len == fe.uncompressed_size) {
                return on_file_data(fe, chunk, len);
            }
            std::vector<uint8_t> completed;
            bool ready = false;
            {
                std::lock_guard<std::mutex> lk(map_mtx);
                auto& buf = inflight[key];
                if (buf.empty() && fe.uncompressed_size > 0) buf.reserve(fe.uncompressed_size);
                if (len > 0 && chunk) buf.insert(buf.end(), chunk, chunk + len);
                if (is_final) {
                    completed = std::move(buf);
                    inflight.erase(key);
                    ready = true;
                }
            }
            if (ready) {
                return on_file_data(fe, completed.empty() ? nullptr : completed.data(), completed.size());
            }
            return true;
        },
        error, num_threads);
}

} // namespace lessmsi
