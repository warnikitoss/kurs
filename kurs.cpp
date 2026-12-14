#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <boost/multiprecision/cpp_int.hpp>

using Bytes = std::vector<std::uint8_t>;
using BigInt = boost::multiprecision::cpp_int;

namespace util {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

Bytes fromHex(const std::string& hex) {
    std::string s;
    for (char c : hex) if (!std::isspace(static_cast<unsigned char>(c)) && c != ':') s += c;
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.erase(0, 2);
    if (s.size() % 2) throw std::runtime_error("hex-строка должна содержать чётное число символов");
    Bytes out;
    out.reserve(s.size() / 2);
    for (std::size_t i = 0; i < s.size(); i += 2) {
        unsigned value = 0;
        std::istringstream ss(s.substr(i, 2));
        ss >> std::hex >> value;
        if (ss.fail() || value > 255) throw std::runtime_error("некорректная hex-строка");
        out.push_back(static_cast<std::uint8_t>(value));
    }
    return out;
}

std::string toHex(const Bytes& data) {
    std::ostringstream ss;
    ss << std::hex << std::setfill('0');
    for (auto b : data) ss << std::setw(2) << static_cast<unsigned>(b);
    return ss.str();
}

Bytes randomBytes(std::size_t n) {

    std::random_device rd;
    Bytes out(n);
    for (auto& b : out) b = static_cast<std::uint8_t>(rd() & 0xffu);
    return out;
}

std::uint64_t readU64BE(const Bytes& b, std::size_t off) {
    if (off + 8 > b.size()) throw std::runtime_error("повреждённый заголовок: не хватает uint64");
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | b[off + i];
    return v;
}

void appendU64BE(Bytes& b, std::uint64_t v) {
    for (int i = 7; i >= 0; --i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xff));
}

void appendU16BE(Bytes& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v >> 8));
    b.push_back(static_cast<std::uint8_t>(v));
}

std::uint16_t readU16BE(const Bytes& b, std::size_t off) {
    if (off + 2 > b.size()) throw std::runtime_error("повреждённый заголовок: не хватает uint16");
    return static_cast<std::uint16_t>((b[off] << 8) | b[off + 1]);
}

Bytes readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("не удалось открыть файл для чтения: " + path);
    f.seekg(0, std::ios::end);
    auto n = f.tellg();
    if (n < 0) throw std::runtime_error("не удалось определить размер файла: " + path);
    f.seekg(0, std::ios::beg);
    Bytes data(static_cast<std::size_t>(n));
    if (!data.empty()) f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!f && !data.empty()) throw std::runtime_error("ошибка чтения файла: " + path);
    return data;
}

void writeFile(const std::string& path, const Bytes& data) {
    const std::filesystem::path filePath(path);
    const std::filesystem::path parentPath = filePath.parent_path();

    if (!parentPath.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parentPath, ec);
        if (ec) {
            throw std::runtime_error("не удалось создать папку " + parentPath.string() + ": " + ec.message());
        }
        if (!std::filesystem::is_directory(parentPath, ec) || ec) {
            throw std::runtime_error("путь не является папкой: " + parentPath.string());
        }
    }

    std::ofstream f(filePath, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("не удалось открыть файл для записи: " + path);
    if (!data.empty()) {
        f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    if (!f) throw std::runtime_error("ошибка записи файла: " + path);
}

Bytes readFileAsync(const std::string& path) {
    return std::async(std::launch::async, [path] { return readFile(path); }).get();
}

void writeFileAsync(const std::string& path, Bytes data) {
    auto task = std::async(std::launch::async, [path, data = std::move(data)] { writeFile(path, data); });
    task.get();
}

void parallelFor(std::size_t count, unsigned threads, const std::function<void(std::size_t)>& fn) {
    if (count == 0) return;
    if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
    threads = static_cast<unsigned>(std::min<std::size_t>(threads, count));
    if (threads <= 1 || count < 2) {
        for (std::size_t i = 0; i < count; ++i) fn(i);
        return;
    }
    std::atomic<std::size_t> next{0};
    std::atomic<bool> stop{false};
    std::exception_ptr error;
    std::mutex errorMutex;
    std::vector<std::thread> pool;
    pool.reserve(threads);
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            try {
                while (!stop.load(std::memory_order_relaxed)) {
                    auto i = next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= count) break;
                    fn(i);
                }
            } catch (...) {
                stop.store(true, std::memory_order_relaxed);
                std::lock_guard<std::mutex> lock(errorMutex);
                if (!error) error = std::current_exception();
            }
        });
    }
    for (auto& th : pool) th.join();
    if (error) std::rethrow_exception(error);
}

void xorInto(Bytes& a, const Bytes& b) {
    if (a.size() != b.size()) throw std::runtime_error("внутренняя ошибка: размеры XOR не совпадают");
    for (std::size_t i = 0; i < a.size(); ++i) a[i] ^= b[i];
}

Bytes xorBytes(Bytes a, const Bytes& b) { xorInto(a, b); return a; }

void addCounter(Bytes& counter, const Bytes& delta) {
    if (counter.size() != delta.size()) throw std::runtime_error("размер счётчика не совпадает с delta");
    unsigned carry = 0;
    for (std::size_t k = counter.size(); k-- > 0;) {
        unsigned v = counter[k] + delta[k] + carry;
        counter[k] = static_cast<std::uint8_t>(v & 0xffu);
        carry = v >> 8;
    }
}

Bytes counterAt(const Bytes& initial, const Bytes& delta, std::uint64_t index) {
    Bytes product(delta.size(), 0);
    boost::multiprecision::uint128_t carry = 0;
    for (std::size_t k = delta.size(); k-- > 0;) {
        boost::multiprecision::uint128_t v = boost::multiprecision::uint128_t(delta[k]) * index + carry;
        product[k] = static_cast<std::uint8_t>((v & 0xff).convert_to<unsigned>());
        carry = v >> 8;
    }
    Bytes result = initial;
    addCounter(result, product);
    return result;
}

}

class BlockCipher {
public:
    virtual ~BlockCipher() = default;
    virtual std::size_t blockSize() const = 0;
    virtual Bytes encryptBlock(const Bytes& block) const = 0;
    virtual Bytes decryptBlock(const Bytes& block) const = 0;
};

namespace des_impl {

constexpr int IP[64] = {
  58,50,42,34,26,18,10,2, 60,52,44,36,28,20,12,4,
  62,54,46,38,30,22,14,6, 64,56,48,40,32,24,16,8,
  57,49,41,33,25,17,9,1, 59,51,43,35,27,19,11,3,
  61,53,45,37,29,21,13,5, 63,55,47,39,31,23,15,7
};
constexpr int FP[64] = {
  40,8,48,16,56,24,64,32, 39,7,47,15,55,23,63,31,
  38,6,46,14,54,22,62,30, 37,5,45,13,53,21,61,29,
  36,4,44,12,52,20,60,28, 35,3,43,11,51,19,59,27,
  34,2,42,10,50,18,58,26, 33,1,41,9,49,17,57,25
};
constexpr int E[48] = {
  32,1,2,3,4,5, 4,5,6,7,8,9, 8,9,10,11,12,13,
  12,13,14,15,16,17, 16,17,18,19,20,21, 20,21,22,23,24,25,
  24,25,26,27,28,29, 28,29,30,31,32,1
};
constexpr int P[32] = {
  16,7,20,21,29,12,28,17, 1,15,23,26,5,18,31,10,
  2,8,24,14,32,27,3,9, 19,13,30,6,22,11,4,25
};
constexpr int PC1[56] = {
  57,49,41,33,25,17,9, 1,58,50,42,34,26,18, 10,2,59,51,43,35,27,
  19,11,3,60,52,44,36, 63,55,47,39,31,23,15, 7,62,54,46,38,30,22,
  14,6,61,53,45,37,29, 21,13,5,28,20,12,4
};
constexpr int PC2[48] = {
  14,17,11,24,1,5, 3,28,15,6,21,10, 23,19,12,4,26,8,
  16,7,27,20,13,2, 41,52,31,37,47,55, 30,40,51,45,33,48,
  44,49,39,56,34,53, 46,42,50,36,29,32
};
constexpr int SHIFTS[16] = {1,1,2,2,2,2,2,2,1,2,2,2,2,2,2,1};
constexpr int S[8][4][16] = {
{{14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7},{0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8},{4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0},{15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13}},
{{15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10},{3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5},{0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15},{13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9}},
{{10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8},{13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1},{13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7},{1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12}},
{{7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15},{13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9},{10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4},{3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14}},
{{2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9},{14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6},{4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14},{11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3}},
{{12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11},{10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8},{9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6},{4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13}},
{{4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1},{13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6},{1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2},{6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12}},
{{13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7},{1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2},{7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8},{2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11}}
};

std::uint64_t load64(const Bytes& b) {
    if (b.size() != 8) throw std::runtime_error("DES требует блок ровно 8 байт");
    std::uint64_t v = 0;
    for (auto x : b) v = (v << 8) | x;
    return v;
}

Bytes store64(std::uint64_t v) {
    Bytes b(8);
    for (int i = 7; i >= 0; --i) { b[i] = static_cast<std::uint8_t>(v); v >>= 8; }
    return b;
}

std::uint64_t permute(std::uint64_t in, int inBits, const int* table, int outBits) {
    std::uint64_t out = 0;
    for (int i = 0; i < outBits; ++i) {
        out <<= 1;
        out |= (in >> (inBits - table[i])) & 1ULL;
    }
    return out;
}

std::uint32_t rol28(std::uint32_t x, int n) {
    x &= 0x0fffffffU;
    return ((x << n) | (x >> (28 - n))) & 0x0fffffffU;
}

std::uint32_t f(std::uint32_t r, std::uint64_t key) {
    std::uint64_t x = permute(r, 32, E, 48) ^ key;
    std::uint32_t sOut = 0;
    for (int i = 0; i < 8; ++i) {
        unsigned six = static_cast<unsigned>((x >> (42 - 6 * i)) & 0x3f);
        unsigned row = ((six & 0x20) >> 4) | (six & 1);
        unsigned col = (six >> 1) & 0x0f;
        sOut = (sOut << 4) | static_cast<unsigned>(S[i][row][col]);
    }
    return static_cast<std::uint32_t>(permute(sOut, 32, P, 32));
}

class DES : public BlockCipher {
    std::array<std::uint64_t, 16> subkeys_{};
public:
    explicit DES(const Bytes& key) {
        if (key.size() != 8) throw std::runtime_error("ключ DES должен иметь длину 8 байт");
        std::uint64_t k = load64(key);
        std::uint64_t p = permute(k, 64, PC1, 56);
        std::uint32_t c = static_cast<std::uint32_t>((p >> 28) & 0x0fffffffU);
        std::uint32_t d = static_cast<std::uint32_t>(p & 0x0fffffffU);
        for (int i = 0; i < 16; ++i) {
            c = rol28(c, SHIFTS[i]); d = rol28(d, SHIFTS[i]);
            std::uint64_t cd = (static_cast<std::uint64_t>(c) << 28) | d;
            subkeys_[i] = permute(cd, 56, PC2, 48);
        }
    }
    std::size_t blockSize() const override { return 8; }
    Bytes encryptBlock(const Bytes& block) const override { return crypt(block, false); }
    Bytes decryptBlock(const Bytes& block) const override { return crypt(block, true); }
    Bytes crypt(const Bytes& block, bool reverse) const {
        std::uint64_t x = permute(load64(block), 64, IP, 64);
        std::uint32_t l = static_cast<std::uint32_t>(x >> 32), r = static_cast<std::uint32_t>(x);
        for (int i = 0; i < 16; ++i) {
            auto oldR = r;
            r = l ^ f(r, subkeys_[reverse ? 15 - i : i]);
            l = oldR;
        }
        std::uint64_t pre = (static_cast<std::uint64_t>(r) << 32) | l;
        return store64(permute(pre, 64, FP, 64));
    }
};

Bytes checkedKeyPart(const Bytes& key, std::size_t offset, std::size_t length) {
    if (offset + length > key.size()) throw std::runtime_error("ключ TripleDES должен иметь длину 16 или 24 байта");
    return Bytes(key.begin() + static_cast<std::ptrdiff_t>(offset), key.begin() + static_cast<std::ptrdiff_t>(offset + length));
}

class TripleDES : public BlockCipher {
    DES k1_, k2_, k3_;
public:
    explicit TripleDES(const Bytes& key)
        : k1_(checkedKeyPart(key, 0, 8)),
          k2_(checkedKeyPart(key, 8, 8)),
          k3_(key.size() == 24 ? checkedKeyPart(key, 16, 8) : checkedKeyPart(key, 0, 8)) {
        if (key.size() != 16 && key.size() != 24) throw std::runtime_error("ключ TripleDES должен иметь длину 16 или 24 байта");
    }
    std::size_t blockSize() const override { return 8; }
    Bytes encryptBlock(const Bytes& b) const override { return k3_.encryptBlock(k2_.decryptBlock(k1_.encryptBlock(b))); }
    Bytes decryptBlock(const Bytes& b) const override { return k1_.decryptBlock(k2_.encryptBlock(k3_.decryptBlock(b))); }
};

class DEAL : public BlockCipher {
    std::vector<DES> desKeys_;
public:
    explicit DEAL(const Bytes& key) {
        if (key.size() != 16 && key.size() != 24 && key.size() != 32)
            throw std::runtime_error("ключ DEAL должен иметь длину 16, 24 или 32 байта");
        const Bytes fixed = util::fromHex("0123456789abcdef");
        DES keyGenerator(fixed);
        std::vector<Bytes> k;
        for (std::size_t i = 0; i < key.size(); i += 8) k.emplace_back(key.begin() + i, key.begin() + i + 8);
        const int rounds = key.size() == 32 ? 8 : 6;
        Bytes prev(8, 0);
        for (int i = 0; i < rounds; ++i) {
            Bytes input(8, 0);
            if (key.size() == 16) {
                input = k[i % 2];
                if (i > 0) util::xorInto(input, prev);
                if (i >= 2) input[7] ^= static_cast<std::uint8_t>(i - 1);
            } else if (key.size() == 24) {
                input = k[i % 3];
                if (i > 0) util::xorInto(input, prev);
                if (i >= 3) input[7] ^= static_cast<std::uint8_t>(i - 2);
            } else {
                input = k[i % 4];
                if (i > 0) util::xorInto(input, prev);
                if (i >= 4) input[7] ^= static_cast<std::uint8_t>(i - 3);
            }
            prev = keyGenerator.encryptBlock(input);
            desKeys_.emplace_back(prev);
        }
    }
    std::size_t blockSize() const override { return 16; }
    Bytes encryptBlock(const Bytes& b) const override {
        if (b.size() != 16) throw std::runtime_error("DEAL требует блок ровно 16 байт");
        Bytes x(b.begin(), b.begin() + 8), y(b.begin() + 8, b.end());
        for (std::size_t i = 0; i < desKeys_.size(); ++i) {
            if ((i % 2) == 0) util::xorInto(y, desKeys_[i].encryptBlock(x));
            else util::xorInto(x, desKeys_[i].encryptBlock(y));
        }
        x.insert(x.end(), y.begin(), y.end());
        return x;
    }
    Bytes decryptBlock(const Bytes& b) const override {
        if (b.size() != 16) throw std::runtime_error("DEAL требует блок ровно 16 байт");
        Bytes x(b.begin(), b.begin() + 8), y(b.begin() + 8, b.end());
        for (std::size_t j = desKeys_.size(); j-- > 0;) {
            if ((j % 2) == 0) util::xorInto(y, desKeys_[j].encryptBlock(x));
            else util::xorInto(x, desKeys_[j].encryptBlock(y));
        }
        x.insert(x.end(), y.begin(), y.end());
        return x;
    }
};

}

namespace rijndael_impl {

int polynomialDegree(std::uint16_t x) {
    int degree = -1;
    while (x != 0) { ++degree; x >>= 1; }
    return degree;
}

std::uint16_t polyMod(std::uint16_t a, std::uint16_t b) {
    if (b == 0) throw std::runtime_error("деление на нулевой полином");
    int db = polynomialDegree(b);
    while (a && polynomialDegree(a) >= db) {
        int da = polynomialDegree(a);
        a ^= static_cast<std::uint16_t>(b << (da - db));
    }
    return a;
}

bool isIrreducible(std::uint16_t p) {
    if (p < 0x100 || p > 0x1ff) return false;

    for (int degree = 1; degree <= 4; ++degree) {
        const int first = (1 << degree);
        const int end = 1 << (degree + 1);
        for (int q = first; q < end; ++q) {
            if (polyMod(p, static_cast<std::uint16_t>(q)) == 0) return false;
        }
    }
    return true;
}

std::vector<std::uint16_t> irreduciblePolynomials() {
    std::vector<std::uint16_t> v;
    for (std::uint16_t p = 0x100; p <= 0x1ff; ++p) if (isIrreducible(p)) v.push_back(p);
    return v;
}

std::uint8_t gfMul(std::uint8_t a, std::uint8_t b, std::uint16_t polynomial) {
    std::uint8_t result = 0;
    const std::uint8_t reduction = static_cast<std::uint8_t>(polynomial & 0xff);
    for (int i = 0; i < 8; ++i) {
        if (b & 1) result ^= a;
        const bool high = (a & 0x80) != 0;
        a = static_cast<std::uint8_t>(a << 1);
        if (high) a ^= reduction;
        b >>= 1;
    }
    return result;
}

std::uint8_t gfPow(std::uint8_t a, unsigned e, std::uint16_t polynomial) {
    std::uint8_t r = 1;
    while (e) {
        if (e & 1) r = gfMul(r, a, polynomial);
        a = gfMul(a, a, polynomial);
        e >>= 1;
    }
    return r;
}

std::uint8_t rotl8(std::uint8_t x, int n) {
    return static_cast<std::uint8_t>((x << n) | (x >> (8 - n)));
}

class Rijndael : public BlockCipher {
    int nb_;
    int nk_;
    int nr_;
    std::uint16_t poly_;
    std::vector<std::array<std::uint8_t, 4>> words_;
    std::array<std::uint8_t, 256> sbox_{};
    std::array<std::uint8_t, 256> invSbox_{};

    void buildSboxes() {
        for (int x = 0; x < 256; ++x) {
            std::uint8_t inv = x == 0 ? 0 : gfPow(static_cast<std::uint8_t>(x), 254, poly_);
            std::uint8_t s = static_cast<std::uint8_t>(inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^ rotl8(inv, 3) ^ rotl8(inv, 4) ^ 0x63);
            sbox_[x] = s;
            invSbox_[s] = static_cast<std::uint8_t>(x);
        }
    }

    void expandKey(const Bytes& key) {
        words_.resize(static_cast<std::size_t>(nb_ * (nr_ + 1)));
        for (int i = 0; i < nk_; ++i)
            for (int r = 0; r < 4; ++r) words_[i][r] = key[static_cast<std::size_t>(4 * i + r)];
        std::uint8_t rcon = 1;
        for (int i = nk_; i < static_cast<int>(words_.size()); ++i) {
            auto temp = words_[i - 1];
            if (i % nk_ == 0) {
                std::rotate(temp.begin(), temp.begin() + 1, temp.end());
                for (auto& x : temp) x = sbox_[x];
                temp[0] ^= rcon;
                rcon = gfMul(rcon, 2, poly_);
            } else if (nk_ > 6 && i % nk_ == 4) {
                for (auto& x : temp) x = sbox_[x];
            }
            for (int r = 0; r < 4; ++r) words_[i][r] = static_cast<std::uint8_t>(words_[i - nk_][r] ^ temp[r]);
        }
    }

    void addRoundKey(Bytes& state, int round) const {
        for (int c = 0; c < nb_; ++c)
            for (int r = 0; r < 4; ++r)
                state[static_cast<std::size_t>(4 * c + r)] ^= words_[round * nb_ + c][r];
    }

    void subBytes(Bytes& s, bool inverse) const {
        for (auto& x : s) x = inverse ? invSbox_[x] : sbox_[x];
    }

    int shiftForRow(int r) const {
        if (r == 0) return 0;
        if (nb_ == 8) return (r == 1 ? 1 : (r == 2 ? 3 : 4));
        return r;
    }

    void shiftRows(Bytes& s, bool inverse) const {
        Bytes copy = s;
        for (int r = 0; r < 4; ++r) {
            int shift = shiftForRow(r);
            for (int c = 0; c < nb_; ++c) {
                int src = inverse ? (c - shift + nb_) % nb_ : (c + shift) % nb_;
                s[static_cast<std::size_t>(4 * c + r)] = copy[static_cast<std::size_t>(4 * src + r)];
            }
        }
    }

    void mixColumns(Bytes& s, bool inverse) const {
        for (int c = 0; c < nb_; ++c) {
            auto i = static_cast<std::size_t>(4 * c);
            std::uint8_t a = s[i], b = s[i + 1], d = s[i + 2], e = s[i + 3];
            if (!inverse) {
                s[i]     = gfMul(a,2,poly_) ^ gfMul(b,3,poly_) ^ d ^ e;
                s[i + 1] = a ^ gfMul(b,2,poly_) ^ gfMul(d,3,poly_) ^ e;
                s[i + 2] = a ^ b ^ gfMul(d,2,poly_) ^ gfMul(e,3,poly_);
                s[i + 3] = gfMul(a,3,poly_) ^ b ^ d ^ gfMul(e,2,poly_);
            } else {
                s[i]     = gfMul(a,14,poly_) ^ gfMul(b,11,poly_) ^ gfMul(d,13,poly_) ^ gfMul(e,9,poly_);
                s[i + 1] = gfMul(a,9,poly_) ^ gfMul(b,14,poly_) ^ gfMul(d,11,poly_) ^ gfMul(e,13,poly_);
                s[i + 2] = gfMul(a,13,poly_) ^ gfMul(b,9,poly_) ^ gfMul(d,14,poly_) ^ gfMul(e,11,poly_);
                s[i + 3] = gfMul(a,11,poly_) ^ gfMul(b,13,poly_) ^ gfMul(d,9,poly_) ^ gfMul(e,14,poly_);
            }
        }
    }

public:
    Rijndael(const Bytes& key, int blockBits, std::uint16_t polynomial)
        : nb_(blockBits / 32), nk_(static_cast<int>(key.size() / 4)), nr_(std::max(nb_, nk_) + 6), poly_(polynomial) {
        if (blockBits != 128 && blockBits != 192 && blockBits != 256)
            throw std::runtime_error("размер блока Rijndael должен быть 128, 192 или 256 бит");
        if (key.size() != 16 && key.size() != 24 && key.size() != 32)
            throw std::runtime_error("ключ Rijndael должен иметь длину 16, 24 или 32 байта");
        if (!isIrreducible(poly_)) throw std::runtime_error("полином GF(2^8) должен быть неприводимым полиномом степени 8");
        buildSboxes();
        expandKey(key);
    }

    std::size_t blockSize() const override { return static_cast<std::size_t>(4 * nb_); }

    Bytes encryptBlock(const Bytes& block) const override {
        if (block.size() != blockSize()) throw std::runtime_error("неверный размер блока Rijndael");
        Bytes s = block;
        addRoundKey(s, 0);
        for (int round = 1; round < nr_; ++round) {
            subBytes(s, false); shiftRows(s, false); mixColumns(s, false); addRoundKey(s, round);
        }
        subBytes(s, false); shiftRows(s, false); addRoundKey(s, nr_);
        return s;
    }

    Bytes decryptBlock(const Bytes& block) const override {
        if (block.size() != blockSize()) throw std::runtime_error("неверный размер блока Rijndael");
        Bytes s = block;
        addRoundKey(s, nr_);
        for (int round = nr_ - 1; round > 0; --round) {
            shiftRows(s, true); subBytes(s, true); addRoundKey(s, round); mixColumns(s, true);
        }
        shiftRows(s, true); subBytes(s, true); addRoundKey(s, 0);
        return s;
    }
};

}

namespace modes {

enum class Mode : std::uint8_t { ECB = 1, CBC, PCBC, CFB, OFB, CTR, RandomDelta };
enum class Padding : std::uint8_t { Zeros = 1, X923, PKCS7, ISO10126 };
enum class Algorithm : std::uint8_t { DES = 1, TripleDES, DEAL, Rijndael };

std::string modeName(Mode m) {
    switch (m) {
        case Mode::ECB: return "ECB"; case Mode::CBC: return "CBC"; case Mode::PCBC: return "PCBC";
        case Mode::CFB: return "CFB"; case Mode::OFB: return "OFB"; case Mode::CTR: return "CTR";
        case Mode::RandomDelta: return "Random Delta";
    }
    return "?";
}
std::string paddingName(Padding p) {
    switch (p) {
        case Padding::Zeros: return "Zeros"; case Padding::X923: return "ANSI X9.23";
        case Padding::PKCS7: return "PKCS7"; case Padding::ISO10126: return "ISO 10126";
    }
    return "?";
}
std::string algorithmName(Algorithm a) {
    switch (a) {
        case Algorithm::DES: return "DES"; case Algorithm::TripleDES: return "TripleDES";
        case Algorithm::DEAL: return "DEAL"; case Algorithm::Rijndael: return "Rijndael";
    }
    return "?";
}

Mode parseMode(const std::string& s) {
    auto x = util::lower(s);
    if (x == "ecb") return Mode::ECB;
    if (x == "cbc") return Mode::CBC;
    if (x == "pcbc") return Mode::PCBC;
    if (x == "cfb") return Mode::CFB;
    if (x == "ofb") return Mode::OFB;
    if (x == "ctr") return Mode::CTR;
    if (x == "rd" || x == "random-delta" || x == "randomdelta") return Mode::RandomDelta;
    throw std::runtime_error("неизвестный режим шифрования: " + s);
}
Padding parsePadding(const std::string& s) {
    auto x = util::lower(s);
    if (x == "zeros" || x == "zero") return Padding::Zeros;
    if (x == "x923" || x == "ansi-x9.23" || x == "ansi") return Padding::X923;
    if (x == "pkcs7" || x == "pkcs#7") return Padding::PKCS7;
    if (x == "iso10126" || x == "iso-10126") return Padding::ISO10126;
    throw std::runtime_error("неизвестный режим набивки: " + s);
}
Algorithm parseAlgorithm(const std::string& s) {
    auto x = util::lower(s);
    if (x == "des") return Algorithm::DES;
    if (x == "3des" || x == "tripledes" || x == "triple-des") return Algorithm::TripleDES;
    if (x == "deal") return Algorithm::DEAL;
    if (x == "rijndael" || x == "aes") return Algorithm::Rijndael;
    throw std::runtime_error("неизвестный алгоритм: " + s);
}

std::shared_ptr<BlockCipher> makeCipher(Algorithm a, const Bytes& key, std::size_t blockSize, std::uint16_t poly) {
    switch (a) {
        case Algorithm::DES: return std::make_shared<des_impl::DES>(key);
        case Algorithm::TripleDES: return std::make_shared<des_impl::TripleDES>(key);
        case Algorithm::DEAL: return std::make_shared<des_impl::DEAL>(key);
        case Algorithm::Rijndael: return std::make_shared<rijndael_impl::Rijndael>(key, static_cast<int>(blockSize * 8), poly);
    }
    throw std::runtime_error("неподдерживаемый алгоритм");
}

Bytes applyPadding(const Bytes& input, std::size_t blockSize, Padding padding) {
    Bytes out = input;
    std::size_t rem = out.size() % blockSize;
    std::size_t n = (padding == Padding::Zeros) ? ((rem == 0) ? 0 : blockSize - rem)
                                                 : (blockSize - rem);
    if (n == 0) return out;
    const auto old = out.size();
    out.resize(old + n, 0);
    if (padding == Padding::X923) out.back() = static_cast<std::uint8_t>(n);
    else if (padding == Padding::PKCS7) std::fill(out.begin() + static_cast<std::ptrdiff_t>(old), out.end(), static_cast<std::uint8_t>(n));
    else if (padding == Padding::ISO10126) {
        if (n > 1) {
            auto rnd = util::randomBytes(n - 1);
            std::copy(rnd.begin(), rnd.end(), out.begin() + static_cast<std::ptrdiff_t>(old));
        }
        out.back() = static_cast<std::uint8_t>(n);
    }
    return out;
}

Bytes blockAt(const Bytes& data, std::size_t index, std::size_t blockSize) {
    auto begin = data.begin() + static_cast<std::ptrdiff_t>(index * blockSize);
    return Bytes(begin, begin + static_cast<std::ptrdiff_t>(blockSize));
}

Bytes transform(const BlockCipher& cipher, const Bytes& input, Mode mode, bool encrypt,
                const Bytes& iv, const Bytes& delta, unsigned threads) {
    const std::size_t b = cipher.blockSize();
    if (input.size() % b != 0) throw std::runtime_error("данные перед режимом шифрования должны быть выровнены по блоку");
    if (iv.size() != b || delta.size() != b) throw std::runtime_error("неверная длина IV или delta");
    const std::size_t blocks = input.size() / b;
    Bytes out(input.size());
    if (blocks == 0) return out;

    auto copyBlock = [&](std::size_t i, const Bytes& x) {
        std::copy(x.begin(), x.end(), out.begin() + static_cast<std::ptrdiff_t>(i * b));
    };
    auto getBlock = [&](std::size_t i) { return blockAt(input, i, b); };

    if (mode == Mode::ECB) {
        util::parallelFor(blocks, threads, [&](std::size_t i) {
            auto x = getBlock(i);
            copyBlock(i, encrypt ? cipher.encryptBlock(x) : cipher.decryptBlock(x));
        });
        return out;
    }

    if (mode == Mode::CBC && !encrypt) {
        util::parallelFor(blocks, threads, [&](std::size_t i) {
            auto c = getBlock(i);
            auto p = cipher.decryptBlock(c);
            const Bytes prev = (i == 0) ? iv : getBlock(i - 1);
            util::xorInto(p, prev);
            copyBlock(i, p);
        });
        return out;
    }

    if (mode == Mode::CTR || mode == Mode::RandomDelta) {
        Bytes step = delta;
        if (mode == Mode::CTR) {
            std::fill(step.begin(), step.end(), 0);
            step.back() = 1;
        }
        util::parallelFor(blocks, threads, [&](std::size_t i) {
            auto ctr = util::counterAt(iv, step, static_cast<std::uint64_t>(i));
            auto stream = cipher.encryptBlock(ctr);
            auto x = getBlock(i);
            util::xorInto(x, stream);
            copyBlock(i, x);
        });
        return out;
    }

    Bytes prevCipher = iv;
    Bytes prevPlain = iv;
    Bytes feedback = iv;
    for (std::size_t i = 0; i < blocks; ++i) {
        Bytes x = getBlock(i);
        if (mode == Mode::CBC) {
            if (encrypt) {
                util::xorInto(x, prevCipher);
                auto c = cipher.encryptBlock(x);
                copyBlock(i, c);
                prevCipher = c;
            }
        } else if (mode == Mode::PCBC) {
            if (encrypt) {
                util::xorInto(x, prevPlain);
                util::xorInto(x, prevCipher);
                auto c = cipher.encryptBlock(x);
                copyBlock(i, c);
                prevPlain = getBlock(i);
                prevCipher = c;
            } else {
                auto p = cipher.decryptBlock(x);
                util::xorInto(p, prevPlain);
                util::xorInto(p, prevCipher);
                copyBlock(i, p);
                prevPlain = p;
                prevCipher = x;
            }
        } else if (mode == Mode::CFB) {
            auto stream = cipher.encryptBlock(feedback);
            util::xorInto(x, stream);
            copyBlock(i, x);
            feedback = encrypt ? x : getBlock(i);
        } else if (mode == Mode::OFB) {
            feedback = cipher.encryptBlock(feedback);
            util::xorInto(x, feedback);
            copyBlock(i, x);
        } else {
            throw std::runtime_error("ошибка обработки режима");
        }
    }
    return out;
}

struct SymHeader {
    Algorithm algorithm{};
    Mode mode{};
    Padding padding{};
    std::size_t blockSize{};
    std::uint16_t polynomial{0x11b};
    std::uint64_t originalSize{};
    Bytes iv;
    Bytes delta;
};

Bytes serializeHeader(const SymHeader& h) {
    Bytes out{'C','L','B','1'};
    out.push_back(static_cast<std::uint8_t>(h.algorithm));
    out.push_back(static_cast<std::uint8_t>(h.mode));
    out.push_back(static_cast<std::uint8_t>(h.padding));
    out.push_back(static_cast<std::uint8_t>(h.blockSize));
    util::appendU16BE(out, h.polynomial);
    util::appendU64BE(out, h.originalSize);
    out.push_back(static_cast<std::uint8_t>(h.iv.size()));
    out.push_back(static_cast<std::uint8_t>(h.delta.size()));
    out.insert(out.end(), h.iv.begin(), h.iv.end());
    out.insert(out.end(), h.delta.begin(), h.delta.end());
    return out;
}

std::pair<SymHeader, Bytes> parseHeader(const Bytes& file) {
    if (file.size() < 22 || !std::equal(file.begin(), file.begin() + 4, std::array<std::uint8_t,4>{'C','L','B','1'}.begin()))
        throw std::runtime_error("файл не является контейнером CLB1");
    SymHeader h;
    if (file[4] < static_cast<std::uint8_t>(Algorithm::DES) || file[4] > static_cast<std::uint8_t>(Algorithm::Rijndael))
        throw std::runtime_error("неизвестный алгоритм в контейнере CLB1");
    if (file[5] < static_cast<std::uint8_t>(Mode::ECB) || file[5] > static_cast<std::uint8_t>(Mode::RandomDelta))
        throw std::runtime_error("неизвестный режим в контейнере CLB1");
    if (file[6] < static_cast<std::uint8_t>(Padding::Zeros) || file[6] > static_cast<std::uint8_t>(Padding::ISO10126))
        throw std::runtime_error("неизвестная набивка в контейнере CLB1");
    h.algorithm = static_cast<Algorithm>(file[4]);
    h.mode = static_cast<Mode>(file[5]);
    h.padding = static_cast<Padding>(file[6]);
    h.blockSize = file[7];
    if ((h.algorithm == Algorithm::DES || h.algorithm == Algorithm::TripleDES) && h.blockSize != 8)
        throw std::runtime_error("неверный размер блока DES/TripleDES в CLB1");
    if (h.algorithm == Algorithm::DEAL && h.blockSize != 16)
        throw std::runtime_error("неверный размер блока DEAL в CLB1");
    if (h.algorithm == Algorithm::Rijndael && h.blockSize != 16 && h.blockSize != 24 && h.blockSize != 32)
        throw std::runtime_error("неверный размер блока Rijndael в CLB1");
    h.polynomial = util::readU16BE(file, 8);
    h.originalSize = util::readU64BE(file, 10);
    std::size_t ivLen = file[18], deltaLen = file[19];
    std::size_t start = 20;
    if (ivLen > 32 || deltaLen > 32 || start + ivLen + deltaLen > file.size())
        throw std::runtime_error("повреждённый заголовок CLB1");
    h.iv.assign(file.begin() + static_cast<std::ptrdiff_t>(start), file.begin() + static_cast<std::ptrdiff_t>(start + ivLen));
    start += ivLen;
    h.delta.assign(file.begin() + static_cast<std::ptrdiff_t>(start), file.begin() + static_cast<std::ptrdiff_t>(start + deltaLen));
    start += deltaLen;
    if (h.blockSize == 0 || h.iv.size() != h.blockSize || h.delta.size() != h.blockSize)
        throw std::runtime_error("неверные параметры блока, IV или delta в CLB1");
    Bytes data(file.begin() + static_cast<std::ptrdiff_t>(start), file.end());
    if (data.size() % h.blockSize != 0 || h.originalSize > data.size())
        throw std::runtime_error("повреждённые данные контейнера CLB1");
    return {h, data};
}

Bytes encryptFile(Algorithm alg, const Bytes& key, Mode mode, Padding padding,
                  std::uint16_t poly, std::size_t blockSize, const Bytes& plain, unsigned threads) {
    auto cipher = makeCipher(alg, key, blockSize, poly);
    blockSize = cipher->blockSize();
    Bytes padded = applyPadding(plain, blockSize, padding);
    SymHeader h;
    h.algorithm = alg; h.mode = mode; h.padding = padding; h.blockSize = blockSize;
    h.polynomial = poly; h.originalSize = plain.size();
    h.iv = mode == Mode::ECB ? Bytes(blockSize, 0) : util::randomBytes(blockSize);
    h.delta.assign(blockSize, 0);
    if (mode == Mode::RandomDelta) {

        auto r = util::randomBytes(std::min<std::size_t>(8, blockSize));
        std::copy(r.begin(), r.end(), h.delta.end() - static_cast<std::ptrdiff_t>(r.size()));
        if (std::all_of(h.delta.begin(), h.delta.end(), [](std::uint8_t x) { return x == 0; })) h.delta.back() = 1;
    }
    Bytes encrypted = transform(*cipher, padded, mode, true, h.iv, h.delta, threads);
    Bytes header = serializeHeader(h);
    header.insert(header.end(), encrypted.begin(), encrypted.end());
    return header;
}

Bytes decryptFile(const Bytes& file, const Bytes& key, unsigned threads) {
    auto [h, encrypted] = parseHeader(file);
    auto cipher = makeCipher(h.algorithm, key, h.blockSize, h.polynomial);
    Bytes plain = transform(*cipher, encrypted, h.mode, false, h.iv, h.delta, threads);
    if (h.originalSize > plain.size()) throw std::runtime_error("некорректная исходная длина в контейнере");
    plain.resize(static_cast<std::size_t>(h.originalSize));
    return plain;
}

}

namespace hash_impl {

std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

Bytes sha256(const Bytes& input) {
    static constexpr std::uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    std::uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    Bytes msg = input;
    const std::uint64_t bitLen = static_cast<std::uint64_t>(msg.size()) * 8;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    util::appendU64BE(msg, bitLen);
    for (std::size_t off = 0; off < msg.size(); off += 64) {
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            std::size_t j = off + static_cast<std::size_t>(4 * i);
            w[i] = (static_cast<std::uint32_t>(msg[j]) << 24) | (static_cast<std::uint32_t>(msg[j+1]) << 16) |
                   (static_cast<std::uint32_t>(msg[j+2]) << 8) | msg[j+3];
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
            std::uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        std::uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t S1=rotr(e,6)^rotr(e,11)^rotr(e,25);
            std::uint32_t ch=(e&f)^(~e&g);
            std::uint32_t t1=hh+S1+ch+K[i]+w[i];
            std::uint32_t S0=rotr(a,2)^rotr(a,13)^rotr(a,22);
            std::uint32_t maj=(a&b)^(a&c)^(b&c);
            std::uint32_t t2=S0+maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
    }
    Bytes out;
    for (auto x : h) for (int i=3;i>=0;--i) out.push_back(static_cast<std::uint8_t>(x >> (8*i)));
    return out;
}

Bytes mgf1(const Bytes& seed, std::size_t length) {
    Bytes out;
    for (std::uint32_t counter = 0; out.size() < length; ++counter) {
        Bytes x = seed;
        x.push_back(static_cast<std::uint8_t>(counter >> 24));
        x.push_back(static_cast<std::uint8_t>(counter >> 16));
        x.push_back(static_cast<std::uint8_t>(counter >> 8));
        x.push_back(static_cast<std::uint8_t>(counter));
        Bytes h = sha256(x);
        std::size_t take = std::min(h.size(), length - out.size());
        out.insert(out.end(), h.begin(), h.begin() + static_cast<std::ptrdiff_t>(take));
        if (counter == std::numeric_limits<std::uint32_t>::max() && out.size() < length)
            throw std::runtime_error("слишком длинная маска MGF1");
    }
    return out;
}

}

namespace rsa_impl {

BigInt bytesToInt(const Bytes& b) {
    BigInt x = 0;
    for (auto c : b) { x <<= 8; x += c; }
    return x;
}

Bytes intToBytes(BigInt x, std::size_t len) {
    if (x < 0) throw std::runtime_error("отрицательное число не может быть сериализовано как RSA-блок");
    Bytes b(len, 0);
    for (std::size_t i = 0; i < len; ++i) {
        b[len - 1 - i] = static_cast<std::uint8_t>((x & 0xff).convert_to<unsigned>());
        x >>= 8;
    }
    if (x != 0) throw std::runtime_error("число не помещается в заданное число байт");
    return b;
}

BigInt parseBig(const std::string& s) {
    BigInt x = 0;
    if (s.empty()) throw std::runtime_error("пустое целое число в файле ключа RSA");
    for (char c : s) {
        if (c < '0' || c > '9') throw std::runtime_error("некорректное десятичное число в файле ключа RSA");
        x *= 10; x += c - '0';
    }
    return x;
}

std::string bigToString(const BigInt& x) { return x.convert_to<std::string>(); }

BigInt gcd(BigInt a, BigInt b) {
    while (b != 0) { BigInt t = a % b; a = b; b = t; }
    return a < 0 ? -a : a;
}

BigInt modPow(BigInt base, BigInt exp, const BigInt& mod) {
    if (mod <= 0 || exp < 0) throw std::runtime_error("некорректные параметры modPow");
    base %= mod;
    BigInt result = 1 % mod;
    while (exp > 0) {
        if ((exp & 1) != 0) result = (result * base) % mod;
        exp >>= 1;
        base = (base * base) % mod;
    }
    return result;
}

BigInt modInverse(BigInt a, BigInt m) {
    BigInt t = 0, newT = 1, r = m, newR = a % m;
    while (newR != 0) {
        BigInt q = r / newR;
        BigInt tmp = t - q * newT; t = newT; newT = tmp;
        tmp = r - q * newR; r = newR; newR = tmp;
    }
    if (r != 1) throw std::runtime_error("модульное обратное число не существует");
    if (t < 0) t += m;
    return t;
}

BigInt integerSqrt(const BigInt& n) {
    if (n < 0) throw std::runtime_error("квадратный корень из отрицательного числа");
    if (n < 2) return n;
    BigInt x = BigInt(1) << ((boost::multiprecision::msb(n) + 2) / 2);
    while (true) {
        BigInt y = (x + n / x) >> 1;
        if (y >= x) return x;
        x = y;
    }
}

BigInt randomBits(unsigned bits) {
    Bytes b = util::randomBytes((bits + 7) / 8);
    unsigned extra = static_cast<unsigned>(b.size() * 8 - bits);
    if (extra) b[0] &= static_cast<std::uint8_t>(0xffu >> extra);
    if (bits) b[0] |= static_cast<std::uint8_t>(1u << (7 - extra));
    return bytesToInt(b);
}

BigInt randomBelow(const BigInt& limit) {
    if (limit <= 0) throw std::runtime_error("предел случайного числа должен быть положительным");
    unsigned bits = boost::multiprecision::msb(limit) + 1;
    while (true) { BigInt x = randomBits(bits); if (x < limit) return x; }
}

bool isProbablePrime(const BigInt& n, int rounds = 40) {
    if (n < 2) return false;
    static const int smallPrimes[] = {2,3,5,7,11,13,17,19,23,29,31,37,41,43,47};
    for (int p : smallPrimes) {
        if (n == p) return true;
        if (n % p == 0) return false;
    }
    BigInt d = n - 1;
    unsigned s = 0;
    while ((d & 1) == 0) { d >>= 1; ++s; }
    for (int i = 0; i < rounds; ++i) {
        BigInt a = 2 + randomBelow(n - 3);
        BigInt x = modPow(a, d, n);
        if (x == 1 || x == n - 1) continue;
        bool composite = true;
        for (unsigned r = 1; r < s; ++r) {
            x = (x * x) % n;
            if (x == n - 1) { composite = false; break; }
        }
        if (composite) return false;
    }
    return true;
}

BigInt generatePrime(unsigned bits) {
    if (bits < 16) throw std::runtime_error("размер простого числа слишком мал");
    while (true) {
        BigInt p = randomBits(bits);
        p |= 1;
        if (isProbablePrime(p)) return p;
    }
}

struct RSAKey {
    BigInt n, e, d, p, q;
    bool hasPrivate() const { return d != 0; }
    std::size_t modulusBytes() const { return (boost::multiprecision::msb(n) + 8) / 8; }
};

RSAKey generateKey(unsigned bits) {
    if (bits < 1024 || bits > 8192 || bits % 2 != 0)
        throw std::runtime_error("для учебного генератора RSA задайте чётную длину от 1024 до 8192 бит");
    const BigInt e = 65537;
    while (true) {
        BigInt p = generatePrime(bits / 2);
        BigInt q = generatePrime(bits / 2);
        if (p == q) continue;
        BigInt n = p * q;
        if (boost::multiprecision::msb(n) + 1 != bits) continue;
        BigInt phi = (p - 1) * (q - 1);
        if (gcd(e, phi) != 1) continue;
        BigInt d = modInverse(e, phi);

        BigInt threshold = integerSqrt(integerSqrt(n)) / 3;
        if (d <= threshold) continue;
        return {n, e, d, p, q};
    }
}

void savePublicKey(const RSAKey& k, const std::string& path) {
    std::ofstream f(path);
    if (!f) throw std::runtime_error("не удалось сохранить открытый ключ RSA: " + path);
    f << "CRYPTOLAB-RSA-PUBLIC-1\n" << "n=" << bigToString(k.n) << "\n" << "e=" << bigToString(k.e) << "\n";
}
void savePrivateKey(const RSAKey& k, const std::string& path) {
    std::ofstream f(path);
    if (!f) throw std::runtime_error("не удалось сохранить закрытый ключ RSA: " + path);
    f << "CRYPTOLAB-RSA-PRIVATE-1\n" << "n=" << bigToString(k.n) << "\n" << "e=" << bigToString(k.e)
      << "\n" << "d=" << bigToString(k.d) << "\n" << "p=" << bigToString(k.p) << "\n" << "q=" << bigToString(k.q) << "\n";
}

RSAKey loadKey(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("не удалось открыть файл ключа RSA: " + path);
    std::string line;
    if (!std::getline(f, line) || (line != "CRYPTOLAB-RSA-PUBLIC-1" && line != "CRYPTOLAB-RSA-PRIVATE-1"))
        throw std::runtime_error("неизвестный формат файла ключа RSA");
    RSAKey k;
    while (std::getline(f, line)) {
        auto p = line.find('=');
        if (p == std::string::npos) continue;
        std::string name = line.substr(0, p), value = line.substr(p + 1);
        if (name == "n") k.n = parseBig(value);
        else if (name == "e") k.e = parseBig(value);
        else if (name == "d") k.d = parseBig(value);
        else if (name == "p") k.p = parseBig(value);
        else if (name == "q") k.q = parseBig(value);
    }
    if (k.n <= 0 || k.e <= 0) throw std::runtime_error("в файле RSA отсутствуют n или e");
    return k;
}

Bytes oaepEncode(const Bytes& message, std::size_t k) {
    const std::size_t h = 32;
    if (k < 2 * h + 2 || message.size() > k - 2 * h - 2)
        throw std::runtime_error("сообщение слишком длинное для RSA-OAEP блока");
    Bytes lHash = hash_impl::sha256({});
    Bytes db = lHash;
    db.resize(k - h - 1, 0);
    db[k - h - 1 - message.size() - 1] = 1;
    std::copy(message.begin(), message.end(), db.end() - static_cast<std::ptrdiff_t>(message.size()));
    Bytes seed = util::randomBytes(h);
    Bytes dbMask = hash_impl::mgf1(seed, k - h - 1);
    util::xorInto(db, dbMask);
    Bytes seedMask = hash_impl::mgf1(db, h);
    util::xorInto(seed, seedMask);
    Bytes em{0};
    em.insert(em.end(), seed.begin(), seed.end());
    em.insert(em.end(), db.begin(), db.end());
    return em;
}

Bytes oaepDecode(const Bytes& em) {
    const std::size_t h = 32;
    if (em.size() < 2 * h + 2 || em[0] != 0) throw std::runtime_error("ошибка RSA-OAEP: неверный блок");
    Bytes maskedSeed(em.begin() + 1, em.begin() + 1 + static_cast<std::ptrdiff_t>(h));
    Bytes maskedDB(em.begin() + 1 + static_cast<std::ptrdiff_t>(h), em.end());
    Bytes seedMask = hash_impl::mgf1(maskedDB, h);
    util::xorInto(maskedSeed, seedMask);
    Bytes dbMask = hash_impl::mgf1(maskedSeed, maskedDB.size());
    util::xorInto(maskedDB, dbMask);
    Bytes expected = hash_impl::sha256({});
    if (!std::equal(expected.begin(), expected.end(), maskedDB.begin()))
        throw std::runtime_error("ошибка RSA-OAEP: неверный label hash");
    std::size_t pos = h;
    while (pos < maskedDB.size() && maskedDB[pos] == 0) ++pos;
    if (pos >= maskedDB.size() || maskedDB[pos] != 1) throw std::runtime_error("ошибка RSA-OAEP: неверный разделитель");
    return Bytes(maskedDB.begin() + static_cast<std::ptrdiff_t>(pos + 1), maskedDB.end());
}

Bytes encryptFile(const RSAKey& key, const Bytes& plain, unsigned threads = 0) {
    const std::size_t k = key.modulusBytes();
    if (k < 66) throw std::runtime_error("модуль RSA слишком короткий для OAEP-SHA256");
    const std::size_t chunk = k - 66;
    const std::size_t blocks = (plain.size() + chunk - 1) / chunk;
    Bytes out{'C','R','S','A','1'};
    util::appendU64BE(out, plain.size());
    out.push_back(static_cast<std::uint8_t>((k >> 24) & 0xff));
    out.push_back(static_cast<std::uint8_t>((k >> 16) & 0xff));
    out.push_back(static_cast<std::uint8_t>((k >> 8) & 0xff));
    out.push_back(static_cast<std::uint8_t>(k & 0xff));
    const std::size_t payloadOffset = out.size();
    out.resize(payloadOffset + blocks * k);
    util::parallelFor(blocks, threads, [&](std::size_t i) {
        std::size_t pos = i * chunk;
        std::size_t n = std::min(chunk, plain.size() - pos);
        Bytes m(plain.begin() + static_cast<std::ptrdiff_t>(pos), plain.begin() + static_cast<std::ptrdiff_t>(pos + n));
        Bytes em = oaepEncode(m, k);
        BigInt c = modPow(bytesToInt(em), key.e, key.n);
        Bytes cb = intToBytes(c, k);
        std::copy(cb.begin(), cb.end(), out.begin() + static_cast<std::ptrdiff_t>(payloadOffset + i * k));
    });
    return out;
}

Bytes decryptFile(const RSAKey& key, const Bytes& enc, unsigned threads = 0) {
    if (!key.hasPrivate()) throw std::runtime_error("для расшифрования требуется закрытый RSA-ключ");
    if (enc.size() < 17 || !std::equal(enc.begin(), enc.begin() + 5, std::array<std::uint8_t,5>{'C','R','S','A','1'}.begin()))
        throw std::runtime_error("файл не является контейнером CRSA1");
    std::uint64_t original = util::readU64BE(enc, 5);
    std::size_t k = (static_cast<std::size_t>(enc[13]) << 24) | (static_cast<std::size_t>(enc[14]) << 16) |
                    (static_cast<std::size_t>(enc[15]) << 8) | enc[16];
    if (k != key.modulusBytes() || k < 66 || (enc.size() - 17) % k != 0)
        throw std::runtime_error("размер RSA-контейнера не соответствует ключу");
    const std::size_t chunk = k - 66;
    const std::size_t blocks = (enc.size() - 17) / k;
    if (original > static_cast<std::uint64_t>(blocks) * chunk || (original == 0 && blocks != 0) ||
        (original != 0 && blocks != (original + chunk - 1) / chunk))
        throw std::runtime_error("некорректная исходная длина RSA-контейнера");
    std::vector<Bytes> chunks(blocks);
    util::parallelFor(blocks, threads, [&](std::size_t i) {
        Bytes cb(enc.begin() + static_cast<std::ptrdiff_t>(17 + i * k), enc.begin() + static_cast<std::ptrdiff_t>(17 + (i + 1) * k));
        BigInt c = bytesToInt(cb);
        if (c >= key.n) throw std::runtime_error("RSA ciphertext block >= n");
        Bytes em = intToBytes(modPow(c, key.d, key.n), k);
        Bytes m = oaepDecode(em);
        std::size_t expected = (i + 1 == blocks) ? static_cast<std::size_t>(original) - i * chunk : chunk;
        if (m.size() != expected) throw std::runtime_error("неверная длина OAEP-блока");
        chunks[i] = std::move(m);
    });
    Bytes plain;
    plain.reserve(static_cast<std::size_t>(original));
    for (const auto& part : chunks) plain.insert(plain.end(), part.begin(), part.end());
    return plain;
}

struct WienerResult { bool success{false}; BigInt d{0}, p{0}, q{0}; };

WienerResult wienerAttack(const BigInt& n, const BigInt& e) {
    BigInt a = e, b = n;
    BigInt p0 = 0, p1 = 1, q0 = 1, q1 = 0;
    while (b != 0) {
        BigInt quotient = a / b;
        BigInt rem = a % b;
        BigInt p = quotient * p1 + p0;
        BigInt q = quotient * q1 + q0;
        if (q != 0 && p != 0) {
            BigInt edMinus1 = e * q - 1;
            if (edMinus1 % p == 0) {
                BigInt phi = edMinus1 / p;
                BigInt s = n - phi + 1;
                BigInt discriminant = s * s - 4 * n;
                if (discriminant >= 0) {
                    BigInt root = integerSqrt(discriminant);
                    if (root * root == discriminant && ((s + root) & 1) == 0) {
                        BigInt factor1 = (s + root) / 2;
                        BigInt factor2 = (s - root) / 2;
                        if (factor1 > 1 && factor2 > 1 && factor1 * factor2 == n)
                            return {true, q, factor1, factor2};
                    }
                }
            }
        }
        p0 = p1; p1 = p;
        q0 = q1; q1 = q;
        a = b; b = rem;
    }
    return {};
}

}

namespace dh_impl {

BigInt parseHexBig(const std::string& hex) {
    BigInt x = 0;
    for (char c : hex) {
        if (std::isspace(static_cast<unsigned char>(c))) continue;
        int v = -1;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = 10 + c - 'a';
        else if (c >= 'A' && c <= 'F') v = 10 + c - 'A';
        if (v < 0) throw std::runtime_error("ошибка hex-числа DH");
        x <<= 4; x += v;
    }
    return x;
}

void demo() {

    const std::string pHex =
        "FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD1"
        "29024E088A67CC74020BBEA63B139B22514A08798E3404DD"
        "EF9519B3CD3A431B302B0A6DF25F14374FE1356D6D51C245"
        "E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
        "EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3D"
        "C2007CB8A163BF0598DA48361C55D39A69163FA8FD24CF5F"
        "83655D23DCA3AD961C62F356208552BB9ED529077096966D"
        "670C354E4ABC9804F1746C08CA18217C32905E462E36CE3B"
        "E39E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9"
        "DE2BCBF6955817183995497CEA956AE515D2261898FA0510"
        "15728E5A8AACAA68FFFFFFFFFFFFFFFF";
    BigInt p = parseHexBig(pHex);
    if (boost::multiprecision::msb(p) + 1 != 2048) throw std::runtime_error("ошибка константы RFC 3526 group 14: ожидался 2048-битный модуль");
    const BigInt g = 2;
    BigInt a = rsa_impl::randomBits(256);
    BigInt b = rsa_impl::randomBits(256);
    BigInt A = rsa_impl::modPow(g, a, p);
    BigInt B = rsa_impl::modPow(g, b, p);
    BigInt sAlice = rsa_impl::modPow(B, a, p);
    BigInt sBob = rsa_impl::modPow(A, b, p);
    if (sAlice != sBob) throw std::runtime_error("ошибка согласования ключа Диффи—Хеллмана");
    Bytes shared = rsa_impl::intToBytes(sAlice, 256);
    Bytes digest = hash_impl::sha256(shared);
    Bytes aesKey(digest.begin(), digest.begin() + 16);
    Bytes demoBlock = util::fromHex("00112233445566778899aabbccddeeff");
    rijndael_impl::Rijndael aes(aesKey, 128, 0x11b);
    Bytes encrypted = aes.encryptBlock(demoBlock);
    Bytes decrypted = aes.decryptBlock(encrypted);
    std::cout << "Диффи—Хеллман (RFC 3526 group 14, g=2)\n";
    std::cout << "Открытый параметр p: " << (boost::multiprecision::msb(p) + 1) << " бит (MODP group 14)\n";
    std::cout << "Публичное значение Alice A = g^a mod p: " << rsa_impl::bigToString(A) << "\n";
    std::cout << "Публичное значение Bob   B = g^b mod p: " << rsa_impl::bigToString(B) << "\n";
    std::cout << "Совпадение общих секретов: " << (sAlice == sBob ? "да" : "нет") << "\n";
    std::cout << "Производный ключ AES-128 (SHA-256(shared), первые 16 байт): " << util::toHex(aesKey) << "\n";
    std::cout << "Тестовый блок: " << util::toHex(demoBlock) << "\n";
    std::cout << "Зашифрованный блок AES: " << util::toHex(encrypted) << "\n";
    std::cout << "Обратное преобразование успешно: " << (decrypted == demoBlock ? "да" : "нет") << "\n";
}

}

namespace tests {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error("Проверка не пройдена: " + message);
}

void run() {
    using namespace util;

    std::cout << "Проверка DES ";
    des_impl::DES des(fromHex("133457799bbcdff1"));
    Bytes desOut = des.encryptBlock(fromHex("0123456789abcdef"));
    require(toHex(desOut) == "85e813540f0ab405", "не совпал тестовый вектор DES");
    require(des.decryptBlock(desOut) == fromHex("0123456789abcdef"), "ошибка расшифрования DES");
    std::cout << "OK\n";

    std::cout << "Проверка Rijndael ";
    rijndael_impl::Rijndael aes(fromHex("000102030405060708090a0b0c0d0e0f"), 128, 0x11b);
    Bytes aesOut = aes.encryptBlock(fromHex("00112233445566778899aabbccddeeff"));
    require(toHex(aesOut) == "69c4e0d86a7b0430d8cdb78070b4c55a", "не совпал тестовый вектор AES-128");
    require(aes.decryptBlock(aesOut) == fromHex("00112233445566778899aabbccddeeff"), "ошибка расшифрования AES-128");
    auto aes192 = rijndael_impl::Rijndael(fromHex("000102030405060708090a0b0c0d0e0f1011121314151617"), 128, 0x11b);
    require(toHex(aes192.encryptBlock(fromHex("00112233445566778899aabbccddeeff"))) == "dda97ca4864cdfe06eaf70a0ec0d7191", "не совпал тестовый вектор AES-192");
    auto aes256 = rijndael_impl::Rijndael(fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"), 128, 0x11b);
    require(toHex(aes256.encryptBlock(fromHex("00112233445566778899aabbccddeeff"))) == "8ea2b7ca516745bfeafc49904b496089", "не совпал тестовый вектор AES-256");
    std::cout << "OK\n";

    std::cout << "Проверка TripleDES и DEAL ";
    des_impl::TripleDES tdes(fromHex("0123456789abcdeffedcba9876543210"));
    Bytes block8 = fromHex("0123456789abcdef");
    require(toHex(tdes.encryptBlock(block8)) == "1a4d672dca6cb335", "не совпал тестовый вектор TripleDES");
    require(tdes.decryptBlock(tdes.encryptBlock(block8)) == block8, "ошибка расшифрования TripleDES");
    for (const auto& keyHex : {"00112233445566778899aabbccddeeff",
                               "00112233445566778899aabbccddeeff0001020304050607",
                               "00112233445566778899aabbccddeeff000102030405060708090a0b0c0d0e0f"}) {
        des_impl::DEAL deal(fromHex(keyHex));
        Bytes block16 = fromHex("00112233445566778899aabbccddeeff");
        require(deal.decryptBlock(deal.encryptBlock(block16)) == block16, "ошибка расшифрования DEAL");
    }
    std::cout << "OK\n";

    std::cout << "Проверка размеров блока и ключа Rijndael ";
    for (int blockBits : {128,192,256}) {
        for (int keyBits : {128,192,256}) {
            Bytes key(static_cast<std::size_t>(keyBits / 8));
            Bytes block(static_cast<std::size_t>(blockBits / 8));
            for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(i * 7 + 3);
            for (std::size_t i = 0; i < block.size(); ++i) block[i] = static_cast<std::uint8_t>(i * 11 + 9);
            rijndael_impl::Rijndael r(key, blockBits, 0x11b);
            require(r.decryptBlock(r.encryptBlock(block)) == block, "ошибка при проверке размера блока или ключа Rijndael");
        }
    }
    std::cout << "OK\n";

    std::cout << "Проверка режимов шифрования и набивок ";
    Bytes sample = fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c");
    struct CipherCase { modes::Algorithm alg; Bytes key; std::size_t blockSize; };
    std::vector<CipherCase> cases = {
        {modes::Algorithm::DES, fromHex("133457799bbcdff1"), 8},
        {modes::Algorithm::TripleDES, fromHex("0123456789abcdeffedcba9876543210"), 8},
        {modes::Algorithm::DEAL, fromHex("00112233445566778899aabbccddeeff"), 16},
        {modes::Algorithm::Rijndael, fromHex("000102030405060708090a0b0c0d0e0f"), 16}
    };
    for (const auto& cc : cases) {
        for (auto mode : {modes::Mode::ECB,modes::Mode::CBC,modes::Mode::PCBC,modes::Mode::CFB,modes::Mode::OFB,modes::Mode::CTR,modes::Mode::RandomDelta}) {
            for (auto pad : {modes::Padding::Zeros,modes::Padding::X923,modes::Padding::PKCS7,modes::Padding::ISO10126}) {
                Bytes file = modes::encryptFile(cc.alg, cc.key, mode, pad, 0x11b, cc.blockSize, sample, 3);
                Bytes back = modes::decryptFile(file, cc.key, 3);
                require(back == sample, "ошибка при проверке " + modes::algorithmName(cc.alg) + ", режим " +
                        modes::modeName(mode) + ", набивка " + modes::paddingName(pad));
            }
        }
    }
    std::cout << "OK\n";

    std::cout << "Проверка SHA-256 ";
    Bytes abc{'a','b','c'};
    require(toHex(hash_impl::sha256(abc)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "не совпал тестовый вектор SHA-256");
    std::cout << "OK\n";

    std::cout << "Проверка атаки Винера и неприводимых полиномов ";
    BigInt p = 1009, q = 1013, n = p * q, phi = (p - 1) * (q - 1), d = 5, e = rsa_impl::modInverse(d, phi);
    auto attack = rsa_impl::wienerAttack(n, e);
    require(attack.success && attack.d == d, "не удалось восстановить закрытый показатель при атаке Винера");
    auto polys = rijndael_impl::irreduciblePolynomials();
    require(polys.size() == 30, "количество неприводимых полиномов степени 8 должно быть равно 30");
    require(rijndael_impl::isIrreducible(0x11b), "полином AES должен быть неприводимым");
    Bytes polyKey = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes polyBlock = fromHex("00112233445566778899aabbccddeeff");
    for (auto poly : polys) {
        rijndael_impl::Rijndael r(polyKey, 128, poly);
        require(r.decryptBlock(r.encryptBlock(polyBlock)) == polyBlock, "ошибка работы Rijndael с полиномом " + std::to_string(poly));
    }
    std::cout << "OK\n";

    std::cout << "Проверка генерации ключей RSA и шифрования файлов ";
    auto rsaKey = rsa_impl::generateKey(1024);
    require(rsaKey.d > rsa_impl::integerSqrt(rsa_impl::integerSqrt(rsaKey.n)) / 3, "закрытый показатель RSA слишком мал");
    require(!rsa_impl::wienerAttack(rsaKey.n, rsaKey.e).success, "атака Винера не должна восстанавливать сгенерированный ключ");
    Bytes rsaSample = util::randomBytes(175);
    Bytes rsaEncrypted = rsa_impl::encryptFile(rsaKey, rsaSample, 3);
    Bytes rsaDecrypted = rsa_impl::decryptFile(rsaKey, rsaEncrypted, 3);
    require(rsaDecrypted == rsaSample, "ошибка расшифрования файла RSA-OAEP");
    std::cout << "OK\n";

    std::cout << "Все проверки пройдены.\n";
}

}

namespace cli {

void printHelp() {
    std::cout << R"HELP(
Симметричное шифрование:
  cryptolab encrypt <des|3des|deal|rijndael> <input> <output> <key-hex> <mode> <padding> [--threads N] [--poly HEX] [--block-bits 128|192|256]
  cryptolab decrypt <input.clb> <output> <key-hex> [--threads N]

Режимы: ECB, CBC, PCBC, CFB, OFB, CTR, Random Delta
Набивки: Zeros, X923, PKCS7, ISO10126
Полином Rijndael по умолчанию: 0x11B.

RSA:
  cryptolab rsa-gen <bits-even-1024..8192> <private.key> <public.key>
  cryptolab rsa-encrypt <public.key> <input> <output> [--threads N]
  cryptolab rsa-decrypt <private.key> <input> <output> [--threads N]
  cryptolab wiener <public.key>

Другие команды:
  cryptolab dh-demo       - демонстрация Диффи—Хеллмана
  cryptolab polynomials   - список неприводимых полиномов
  cryptolab selftest      - проверка работы алгоритмов
  cryptolab help          - эта справка
)HELP";
}

unsigned parseUnsigned(const std::string& s, const std::string& what) {
    try {
        std::size_t pos = 0;
        unsigned long value = std::stoul(s, &pos, 0);
        if (pos != s.size() || value > std::numeric_limits<unsigned>::max()) throw std::runtime_error("");
        return static_cast<unsigned>(value);
    } catch (...) { throw std::runtime_error("некорректное значение " + what + ": " + s); }
}

struct Options { unsigned threads{0}; std::uint16_t poly{0x11b}; std::size_t blockBits{128}; };
Options parseOptions(int argc, char** argv, int start) {
    Options o;
    for (int i = start; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--threads" && i + 1 < argc) o.threads = parseUnsigned(argv[++i], "threads");
        else if (arg.rfind("--threads=", 0) == 0) o.threads = parseUnsigned(arg.substr(10), "threads");
        else if (arg == "--poly" && i + 1 < argc) {
            unsigned v = parseUnsigned(argv[++i], "poly");
            if (v > 0x1ff) throw std::runtime_error("--poly должен быть в диапазоне 0x100..0x1FF");
            o.poly = static_cast<std::uint16_t>(v);
        }
        else if (arg.rfind("--poly=", 0) == 0) {
            unsigned v = parseUnsigned(arg.substr(7), "poly");
            if (v > 0x1ff) throw std::runtime_error("--poly должен быть в диапазоне 0x100..0x1FF");
            o.poly = static_cast<std::uint16_t>(v);
        }
        else if (arg == "--block-bits" && i + 1 < argc) o.blockBits = parseUnsigned(argv[++i], "block-bits");
        else if (arg.rfind("--block-bits=", 0) == 0) o.blockBits = parseUnsigned(arg.substr(13), "block-bits");
        else throw std::runtime_error("неизвестный параметр: " + arg);
    }
    if (o.blockBits != 128 && o.blockBits != 192 && o.blockBits != 256)
        throw std::runtime_error("--block-bits должен быть 128, 192 или 256");
    if (o.poly > 0x1ff || o.poly < 0x100) throw std::runtime_error("--poly должен задавать полином вида 0x100..0x1FF");
    return o;
}

int run(int argc, char** argv) {
    if (argc < 2) { printHelp(); return 0; }
    std::string cmd = util::lower(argv[1]);
    if (cmd == "help" || cmd == "--help" || cmd == "-h") { printHelp(); return 0; }
    if (cmd == "selftest") { tests::run(); return 0; }
    if (cmd == "polynomials") {
        auto v = rijndael_impl::irreduciblePolynomials();
        std::cout << "Неприводимые монические полиномы степени 8 над GF(2), всего " << v.size() << ":\n";
        for (auto p : v) std::cout << "0x" << std::hex << std::uppercase << p << std::dec << " ";
        std::cout << "\nПолином AES: 0x11B\n";
        return 0;
    }
    if (cmd == "dh-demo") { dh_impl::demo(); return 0; }
    if (cmd == "encrypt") {
        if (argc < 8) { printHelp(); throw std::runtime_error("недостаточно аргументов команды encrypt"); }
        auto alg = modes::parseAlgorithm(argv[2]);
        std::string inPath = argv[3], outPath = argv[4];
        Bytes key = util::fromHex(argv[5]);
        auto mode = modes::parseMode(argv[6]);
        auto padding = modes::parsePadding(argv[7]);
        Options o = parseOptions(argc, argv, 8);
        std::size_t blockSize = alg == modes::Algorithm::Rijndael ? o.blockBits / 8 :
                                (alg == modes::Algorithm::DEAL ? 16 : 8);
        Bytes plain = util::readFileAsync(inPath);
        Bytes encrypted = modes::encryptFile(alg,key,mode,padding,o.poly,blockSize,plain,o.threads);
        util::writeFileAsync(outPath,std::move(encrypted));
        std::cout << "Зашифровано: " << plain.size() << " байт, алгоритм " << modes::algorithmName(alg)
                  << ", режим " << modes::modeName(mode) << ", набивка " << modes::paddingName(padding) << "\n";
        return 0;
    }
    if (cmd == "decrypt") {
        if (argc < 5) { printHelp(); throw std::runtime_error("недостаточно аргументов команды decrypt"); }
        std::string inPath=argv[2], outPath=argv[3];
        Bytes key=util::fromHex(argv[4]);
        Options o=parseOptions(argc,argv,5);
        Bytes file=util::readFileAsync(inPath);
        auto header=modes::parseHeader(file).first;
        Bytes plain=modes::decryptFile(file,key,o.threads);
        util::writeFileAsync(outPath,std::move(plain));
        std::cout << "Расшифровано: алгоритм " << modes::algorithmName(header.algorithm) << ", режим "
                  << modes::modeName(header.mode) << ", исходный размер " << header.originalSize << " байт\n";
        return 0;
    }
    if (cmd == "rsa-gen") {
        if (argc != 5) throw std::runtime_error("использование: cryptolab rsa-gen <bits> <private.key> <public.key>");
        unsigned bits=parseUnsigned(argv[2],"RSA bits");
        auto key=rsa_impl::generateKey(bits);
        rsa_impl::savePrivateKey(key,argv[3]);
        rsa_impl::savePublicKey(key,argv[4]);
        std::cout << "RSA-ключ " << bits << " бит создан. n=" << rsa_impl::bigToString(key.n).substr(0,40) << "...\n";
        std::cout << "Закрытый показатель d удовлетворяет проверке против атаки Винера.\n";
        return 0;
    }
    if (cmd == "rsa-encrypt") {
        if (argc < 5) throw std::runtime_error("использование: cryptolab rsa-encrypt <public.key> <input> <output> [--threads N]");
        auto key=rsa_impl::loadKey(argv[2]);
        Options o=parseOptions(argc,argv,5);
        Bytes in=util::readFileAsync(argv[3]);
        Bytes out=rsa_impl::encryptFile(key,in,o.threads);
        util::writeFileAsync(argv[4],std::move(out));
        std::cout << "RSA-OAEP: файл " << in.size() << " байт зашифрован.\n";
        return 0;
    }
    if (cmd == "rsa-decrypt") {
        if (argc < 5) throw std::runtime_error("использование: cryptolab rsa-decrypt <private.key> <input> <output> [--threads N]");
        auto key=rsa_impl::loadKey(argv[2]);
        Options o=parseOptions(argc,argv,5);
        Bytes in=util::readFileAsync(argv[3]);
        Bytes out=rsa_impl::decryptFile(key,in,o.threads);
        const auto plainSize=out.size();
        util::writeFileAsync(argv[4],std::move(out));
        std::cout << "RSA-OAEP: файл расшифрован, размер " << plainSize << " байт.\n";
        return 0;
    }
    if (cmd == "wiener") {
        if (argc != 3) throw std::runtime_error("использование: cryptolab wiener <public.key>");
        auto key=rsa_impl::loadKey(argv[2]);
        auto r=rsa_impl::wienerAttack(key.n,key.e);
        if (r.success) {
            std::cout << "Атака Винера успешна!\nd=" << rsa_impl::bigToString(r.d)
                      << "\np=" << rsa_impl::bigToString(r.p) << "\nq=" << rsa_impl::bigToString(r.q) << "\n";
        } else std::cout << "Атака Винера не успешна.\n";
        return 0;
    }
    throw std::runtime_error("неизвестная команда: " + cmd);
}

}

int main(int argc, char** argv) {
    try {
        return cli::run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "Ошибка: " << e.what() << "\n";
        return 1;
    }
}
