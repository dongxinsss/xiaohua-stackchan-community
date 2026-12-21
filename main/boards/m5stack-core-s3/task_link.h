#pragma once
// Wi-Fi link security for the task panel. Pure C++ (no ESP-IDF) so the host test in
// tools/stackchan/test_link.cc runs the same code as the firmware.
//
// Pairing: over USB only, the Mac sends  SCK1:<32 hex key>*<CRC-16/CCITT-FALSE>\n
// (all-zero key = unpair). After pairing, every UDP datagram must be
//   SU1:<16 hex counter>:<16 hex tag>:<SC1/SC2 frame including its LF>
// tag = first 8 bytes of HMAC-SHA256(key, "<counter>:" + frame). The counter is the Mac's
// wall clock in milliseconds and must increase, so replayed datagrams are dropped.
// Unpaired robots keep accepting plain frames (2.2.9-2.2.12 behaviour) from private
// addresses, so an old Mac forwarder still works until it is paired.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace task_link {

class Sha256 {
public:
    Sha256() {
        static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::memcpy(h_, init, sizeof(h_));
    }
    void Update(const void* data, size_t len) {
        auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i) {
            block_[used_++] = p[i];
            if (used_ == 64) { Compress(); used_ = 0; }
        }
        bits_ += static_cast<uint64_t>(len) * 8;
    }
    void Final(uint8_t out[32]) {
        const uint64_t bits = bits_;
        const uint8_t pad = 0x80, zero = 0;
        Update(&pad, 1);
        while (used_ != 56) Update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
        Update(len, 8);
        for (int i = 0; i < 8; ++i)
            for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<uint8_t>(h_[i] >> (24 - 8 * j));
    }

private:
    static uint32_t Rot(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void Compress() {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)block_[i * 4] << 24 | (uint32_t)block_[i * 4 + 1] << 16 |
                   (uint32_t)block_[i * 4 + 2] << 8 | block_[i * 4 + 3];
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = Rot(w[i - 15], 7) ^ Rot(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = Rot(w[i - 2], 17) ^ Rot(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t t1 = h + (Rot(e, 6) ^ Rot(e, 11) ^ Rot(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (Rot(a, 2) ^ Rot(a, 13) ^ Rot(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
    }
    uint32_t h_[8];
    uint8_t block_[64] = {};
    size_t used_ = 0;
    uint64_t bits_ = 0;
};

inline void HmacSha256(const uint8_t* key, size_t key_len, const void* msg, size_t len, uint8_t out[32]) {
    uint8_t k[64] = {};
    if (key_len > 64) { Sha256 s; s.Update(key, key_len); s.Final(k); }
    else std::memcpy(k, key, key_len);
    uint8_t pad[64], inner[32];
    for (int i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x36;
    Sha256 in; in.Update(pad, 64); in.Update(msg, len); in.Final(inner);
    for (int i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x5c;
    Sha256 outer; outer.Update(pad, 64); outer.Update(inner, 32); outer.Final(out);
}

inline int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool ParseHex(const char* p, size_t digits, uint8_t* out) {
    for (size_t i = 0; i < digits / 2; ++i) {
        const int hi = Hex(p[2 * i]), lo = Hex(p[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    return true;
}

inline uint16_t Crc16(const char* p, size_t n) {
    uint16_t crc = 0xffff;
    for (size_t i = 0; i < n; ++i) {
        crc ^= static_cast<uint16_t>(static_cast<unsigned char>(p[i])) << 8;
        for (int bit = 0; bit < 8; ++bit) crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
    }
    return crc;
}

// Collects USB bytes and reports a valid pairing line. Ignores everything else.
class KeyLine {
public:
    // Returns true once per valid line; key gets 16 bytes (all zero = unpair).
    bool Feed(char ch, uint8_t key[16]) {
        if (ch != '\n') {
            if (len_ < sizeof(line_)) line_[len_++] = ch;
            else len_ = sizeof(line_) + 1;  // Too long: not a key line.
            return false;
        }
        const size_t n = len_;
        len_ = 0;
        if (n != 42 || std::memcmp(line_, "SCK1:", 5) || line_[37] != '*') return false;
        const uint16_t crc = Crc16(line_, 37);
        for (int i = 0; i < 4; ++i)
            if (line_[38 + i] != "0123456789ABCDEF"[(crc >> (12 - i * 4)) & 15]) return false;
        return ParseHex(line_ + 5, 32, key);
    }

private:
    char line_[42] = {};
    size_t len_ = 0;
};

class UdpAuth {
public:
    void SetKey(const uint8_t key[16]) {
        paired_ = false;
        for (int i = 0; i < 16; ++i) paired_ |= key[i] != 0;
        std::memcpy(key_, key, 16);
        last_counter_ = 0;
    }
    bool paired() const { return paired_; }

    // Returns the frame inside a datagram, or nullptr. frame_len gets its length.
    const char* Open(const char* data, size_t len, size_t* frame_len) {
        if (len >= 4 && !std::memcmp(data, "SU1:", 4)) {
            if (!paired_ || len < 39 || data[20] != ':' || data[37] != ':') return nullptr;
            uint8_t counter_bytes[8], tag[8], mac[32];
            if (!ParseHex(data + 4, 16, counter_bytes) || !ParseHex(data + 21, 16, tag)) return nullptr;
            uint64_t counter = 0;
            for (uint8_t b : counter_bytes) counter = counter << 8 | b;
            // Message = "<counter>:" + frame.
            uint8_t msg[160];
            const size_t body = len - 38;
            if (17 + body > sizeof(msg)) return nullptr;
            std::memcpy(msg, data + 4, 17);
            std::memcpy(msg + 17, data + 38, body);
            HmacSha256(key_, 16, msg, 17 + body, mac);
            uint8_t diff = 0;
            for (int i = 0; i < 8; ++i) diff |= mac[i] ^ tag[i];
            if (diff || counter <= last_counter_) return nullptr;
            last_counter_ = counter;
            *frame_len = body;
            return data + 38;
        }
        if (paired_) return nullptr;  // Paired: unsigned datagrams are refused.
        *frame_len = len;
        return data;
    }

private:
    uint8_t key_[16] = {};
    bool paired_ = false;
    uint64_t last_counter_ = 0;
};

}  // namespace task_link
