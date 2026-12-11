// advapi32_crypto.cpp - the ADVAPI32 hashing half of the CryptoAPI.
//
// Games hash data with CryptCreateHash/CryptHashData/CryptGetHashParam
// to check their files; the algorithms asked for are MD5 (CALG_MD5) and
// SHA-1 (CALG_SHA1). Both are computed here from the collected bytes. The
// symmetric-key half (CryptGenKey/ImportKey/Encrypt/Decrypt) is not
// implemented yet: those calls are named failures with the documented
// NTE_BAD_ALGID result rather than silent stubs, so a later save/load path
// that needs them stops visibly instead of writing wrong ciphertext.
#include "imports.h"
#include "memory.h"
#include "win32.h"
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

namespace {

constexpr uint32_t kCalgMd5 = 0x8003;
constexpr uint32_t kCalgSha1 = 0x8004;
constexpr uint32_t kHpHashVal = 2;
constexpr uint32_t kHpHashSize = 4;
constexpr uint32_t kNteBadAlgid = 0x80090008u;
constexpr uint32_t kNteBadHash = 0x80090003u;
constexpr uint32_t kNteBadLen = 0x80090005u;

struct HashContext {
    uint32_t algid = 0;
    std::vector<uint8_t> bytes;
};

std::mutex g_hash_mutex;
std::map<uint32_t, HashContext> g_hashes;
uint32_t g_next_hash = 0x48534131; // 'HSA1', an opaque handle to the guest

uint32_t digest_size(uint32_t algid) {
    return algid == kCalgMd5 ? 16u : algid == kCalgSha1 ? 20u : 0u;
}

inline uint32_t rotl32(uint32_t v, int n) {
    return (v << n) | (v >> (32 - n));
}

void sha1(const uint8_t *data, size_t n, uint8_t out[20]) {
    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476, h4 = 0xc3d2e1f0;
    const uint64_t bits = (uint64_t)n * 8;
    std::vector<uint8_t> m(data, data + n);
    m.push_back(0x80);
    while (m.size() % 64 != 56)
        m.push_back(0);
    for (int i = 7; i >= 0; --i)
        m.push_back((uint8_t)(bits >> (i * 8)));
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)m[off + i * 4] << 24 | (uint32_t)m[off + i * 4 + 1] << 16 |
                   (uint32_t)m[off + i * 4 + 2] << 8 | (uint32_t)m[off + i * 4 + 3];
        for (int i = 16; i < 80; ++i)
            w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5a827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ed9eba1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8f1bbcdcu;
            } else {
                f = b ^ c ^ d;
                k = 0xca62c1d6u;
            }
            const uint32_t t = rotl32(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl32(b, 30);
            b = a;
            a = t;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }
    const uint32_t h[5] = {h0, h1, h2, h3, h4};
    for (int i = 0; i < 5; ++i) {
        out[i * 4] = (uint8_t)(h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)h[i];
    }
}

void md5(const uint8_t *data, size_t n, uint8_t out[16]) {
    static const uint32_t k[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613,
        0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193,
        0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d,
        0x02441453, 0xd8a1e681, 0xe7d3fbc8, 0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
        0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122,
        0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
        0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665, 0xf4292244,
        0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb,
        0xeb86d391};
    static const uint32_t r[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                   5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                   4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                   6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
    uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;
    const uint64_t bits = (uint64_t)n * 8;
    std::vector<uint8_t> m(data, data + n);
    m.push_back(0x80);
    while (m.size() % 64 != 56)
        m.push_back(0);
    for (int i = 0; i < 8; ++i)
        m.push_back((uint8_t)(bits >> (i * 8)));
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[16];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t)m[off + i * 4] | (uint32_t)m[off + i * 4 + 1] << 8 |
                   (uint32_t)m[off + i * 4 + 2] << 16 | (uint32_t)m[off + i * 4 + 3] << 24;
        uint32_t a = h0, b = h1, c = h2, d = h3;
        for (int i = 0; i < 64; ++i) {
            uint32_t f, g;
            if (i < 16) {
                f = (b & c) | (~b & d);
                g = (uint32_t)i;
            } else if (i < 32) {
                f = (d & b) | (~d & c);
                g = (uint32_t)(5 * i + 1) & 15;
            } else if (i < 48) {
                f = b ^ c ^ d;
                g = (uint32_t)(3 * i + 5) & 15;
            } else {
                f = c ^ (b | ~d);
                g = (uint32_t)(7 * i) & 15;
            }
            const uint32_t t = d;
            d = c;
            c = b;
            b = b + rotl32(a + f + k[i] + w[g], (int)r[i]);
            a = t;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
    }
    const uint32_t h[4] = {h0, h1, h2, h3};
    for (int i = 0; i < 4; ++i) {
        out[i * 4] = (uint8_t)h[i];
        out[i * 4 + 1] = (uint8_t)(h[i] >> 8);
        out[i * 4 + 2] = (uint8_t)(h[i] >> 16);
        out[i * 4 + 3] = (uint8_t)(h[i] >> 24);
    }
}

std::vector<uint8_t> digest(const HashContext &ctx) {
    std::vector<uint8_t> out(digest_size(ctx.algid));
    if (ctx.algid == kCalgMd5)
        md5(ctx.bytes.data(), ctx.bytes.size(), out.data());
    else if (ctx.algid == kCalgSha1)
        sha1(ctx.bytes.data(), ctx.bytes.size(), out.data());
    return out;
}

void c_CryptCreateHash(X86 *c) {
    const uint32_t algid = arg(c, 1), out = arg(c, 4);
    if (!out || !gm_valid(out, 4)) {
        set_last_error(kNteBadHash);
        set_eax(c, 0);
        return;
    }
    if (!digest_size(algid)) {
        log_once("crypto:createhash", "ADVAPI32.dll!CryptCreateHash: unsupported ALG_ID %08x",
                 algid);
        set_last_error(kNteBadAlgid);
        set_eax(c, 0);
        return;
    }
    uint32_t handle;
    {
        std::lock_guard<std::mutex> lock(g_hash_mutex);
        handle = g_next_hash++;
        HashContext &ctx = g_hashes[handle];
        ctx.algid = algid;
    }
    wr32(out, handle);
    set_eax(c, 1);
}

void c_CryptHashData(X86 *c) {
    const uint32_t handle = arg(c, 0), data = arg(c, 1), len = arg(c, 2);
    std::lock_guard<std::mutex> lock(g_hash_mutex);
    auto it = g_hashes.find(handle);
    if (it == g_hashes.end()) {
        set_last_error(kNteBadHash);
        set_eax(c, 0);
        return;
    }
    if (len && (!data || !gm_valid(data, len))) {
        set_last_error(kNteBadLen);
        set_eax(c, 0);
        return;
    }
    const uint8_t *p = len ? reinterpret_cast<const uint8_t *>(gm_ptr(data)) : nullptr;
    it->second.bytes.insert(it->second.bytes.end(), p, p + len);
    set_eax(c, 1);
}

void c_CryptGetHashParam(X86 *c) {
    const uint32_t handle = arg(c, 0), param = arg(c, 1), out = arg(c, 2), out_len = arg(c, 3);
    std::lock_guard<std::mutex> lock(g_hash_mutex);
    auto it = g_hashes.find(handle);
    if (it == g_hashes.end()) {
        set_last_error(kNteBadHash);
        set_eax(c, 0);
        return;
    }
    uint32_t needed;
    if (param == kHpHashSize)
        needed = 4;
    else if (param == kHpHashVal)
        needed = digest_size(it->second.algid);
    else {
        log_once("crypto:gethashparam", "ADVAPI32.dll!CryptGetHashParam: unsupported param %u",
                 param);
        set_last_error(kNteBadAlgid);
        set_eax(c, 0);
        return;
    }
    if (!out_len || !gm_valid(out_len, 4)) {
        set_last_error(kNteBadLen);
        set_eax(c, 0);
        return;
    }
    const uint32_t cap = rd32(out_len);
    if (param == kHpHashSize) {
        if (!out || !gm_valid(out, 4) || cap < 4) {
            wr32(out_len, 4);
            set_last_error(kNteBadLen);
            set_eax(c, 0);
            return;
        }
        wr32(out, needed);
    } else {
        const std::vector<uint8_t> value = digest(it->second);
        if (!out || !gm_valid(out, needed) || cap < needed) {
            wr32(out_len, needed);
            set_last_error(kNteBadLen);
            set_eax(c, 0);
            return;
        }
        std::memcpy(gm_ptr(out), value.data(), needed);
    }
    wr32(out_len, needed);
    set_eax(c, 1);
}

void c_CryptDestroyHash(X86 *c) {
    const uint32_t handle = arg(c, 0);
    std::lock_guard<std::mutex> lock(g_hash_mutex);
    if (!g_hashes.erase(handle)) {
        set_last_error(kNteBadHash);
        set_eax(c, 0);
        return;
    }
    set_eax(c, 1);
}

// The symmetric-key half is a named gap: report the documented algorithm
// failure so the caller can disable encryption rather than persist ciphertext
// this runtime cannot produce.
void c_key_unsupported(X86 *c) {
    log_once("crypto:key", "ADVAPI32.dll!CryptoAPI symmetric keys are not implemented");
    set_last_error(kNteBadAlgid);
    set_eax(c, 0);
}

const ImportShim g_advapi32_crypto_shims[] = {
    {"ADVAPI32.dll", "CryptCreateHash", 5, c_CryptCreateHash},
    {"ADVAPI32.dll", "CryptHashData", 4, c_CryptHashData},
    {"ADVAPI32.dll", "CryptGetHashParam", 5, c_CryptGetHashParam},
    {"ADVAPI32.dll", "CryptDestroyHash", 1, c_CryptDestroyHash},
    {"ADVAPI32.dll", "CryptGenKey", 4, c_key_unsupported},
    {"ADVAPI32.dll", "CryptImportKey", 6, c_key_unsupported},
    {"ADVAPI32.dll", "CryptExportKey", 6, c_key_unsupported},
    {"ADVAPI32.dll", "CryptEncrypt", 7, c_key_unsupported},
    {"ADVAPI32.dll", "CryptDecrypt", 6, c_key_unsupported},
    {"ADVAPI32.dll", "CryptDestroyKey", 1, c_key_unsupported},
};

} // namespace

void advapi32_crypto_register() {
    imports_register(g_advapi32_crypto_shims,
                     sizeof(g_advapi32_crypto_shims) / sizeof(g_advapi32_crypto_shims[0]));
}
