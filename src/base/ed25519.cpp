#include "base/ed25519.hpp"

#include "base/sha512.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace pi::crypto {

namespace {

// 16 位限幅表示（TweetNaCl 风格）。
using gf = std::array<std::int64_t, 16>;
using Point = std::array<gf, 4>;

constexpr gf kZero{};
constexpr gf kOne{1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
// 121665 = 0x1DB41
[[maybe_unused]] constexpr gf k121665{0xDB41, 1};
constexpr gf kD{0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
                0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203};
constexpr gf kD2{0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
                 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406};
constexpr gf kX{0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
                0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169};
constexpr gf kY{0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666};
constexpr gf kI{0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
                0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83};

// 群阶 L = 2^252 + 27742317777372353535851937790883648493 的小端字节。
constexpr std::array<std::uint8_t, 32> kL = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0,    0x10};

void copy(gf& out, const gf& in) {
  for (std::size_t i = 0; i < 16; ++i) {
    out[i] = in[i];
  }
}

void car25519(gf& o) {
  for (std::size_t i = 0; i < 16; ++i) {
    o[i] += (1LL << 16);
    const std::int64_t c = o[i] >> 16;
    // i==15 时把进位折叠回 2^256 = 38 (mod p)。
    o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
    o[i] -= c << 16;
  }
}

void sel25519(gf& p, gf& q, int b) {
  const std::int64_t c = ~(static_cast<std::int64_t>(b) - 1);
  for (std::size_t i = 0; i < 16; ++i) {
    const std::int64_t t = c & (p[i] ^ q[i]);
    p[i] ^= t;
    q[i] ^= t;
  }
}

void pack25519(std::uint8_t* out, const gf& n) {
  gf m;
  gf t;
  copy(t, n);
  car25519(t);
  car25519(t);
  car25519(t);
  for (int j = 0; j < 2; ++j) {
    m[0] = t[0] - 0xffed;
    for (int i = 1; i < 15; ++i) {
      m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
      m[i - 1] &= 0xffff;
    }
    m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
    const int b = static_cast<int>((m[15] >> 16) & 1);
    m[14] &= 0xffff;
    sel25519(t, m, 1 - b);
  }
  for (std::size_t i = 0; i < 16; ++i) {
    out[2 * i] = static_cast<std::uint8_t>(t[i] & 0xff);
    out[2 * i + 1] = static_cast<std::uint8_t>(t[i] >> 8);
  }
}

bool verify32(const std::uint8_t* a, const std::uint8_t* b) {
  std::uint32_t diff = 0;
  for (std::size_t i = 0; i < 32; ++i) {
    diff |= static_cast<std::uint32_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

bool neq25519(const gf& a, const gf& b) {
  std::array<std::uint8_t, 32> c{};
  std::array<std::uint8_t, 32> d{};
  pack25519(c.data(), a);
  pack25519(d.data(), b);
  return !verify32(c.data(), d.data());
}

std::uint8_t par25519(const gf& a) {
  std::array<std::uint8_t, 32> d{};
  pack25519(d.data(), a);
  return d[0] & 1;
}

void unpack25519(gf& out, const std::uint8_t* in) {
  for (std::size_t i = 0; i < 16; ++i) {
    out[i] = in[2 * i] + (static_cast<std::int64_t>(in[2 * i + 1]) << 8);
  }
  out[15] &= 0x7fff;
}

void add(gf& out, const gf& a, const gf& b) {
  for (std::size_t i = 0; i < 16; ++i) {
    out[i] = a[i] + b[i];
  }
}

void sub(gf& out, const gf& a, const gf& b) {
  for (std::size_t i = 0; i < 16; ++i) {
    out[i] = a[i] - b[i];
  }
}

void mul(gf& out, const gf& a, const gf& b) {
  std::array<std::int64_t, 31> t{};
  for (std::size_t i = 0; i < 16; ++i) {
    for (std::size_t j = 0; j < 16; ++j) {
      t[i + j] += a[i] * b[j];
    }
  }
  for (std::size_t i = 0; i < 15; ++i) {
    t[i] += 38 * t[i + 16];
  }
  for (std::size_t i = 0; i < 16; ++i) {
    out[i] = t[i];
  }
  car25519(out);
  car25519(out);
}

void square(gf& out, const gf& a) { mul(out, a, a); }

void invert(gf& out, const gf& in) {
  gf c;
  copy(c, in);
  for (int a = 253; a >= 0; --a) {
    square(c, c);
    if (a != 2 && a != 4) {
      mul(c, c, in);
    }
  }
  copy(out, c);
}

void pow2523(gf& out, const gf& in) {
  gf c;
  copy(c, in);
  for (int a = 250; a >= 0; --a) {
    square(c, c);
    if (a != 1) {
      mul(c, c, in);
    }
  }
  copy(out, c);
}

void point_add(Point& p, const Point& q) {
  gf a;
  gf b;
  gf c;
  gf d;
  gf t;
  gf e;
  gf f;
  gf g;
  gf h;
  sub(a, p[1], p[0]);
  sub(t, q[1], q[0]);
  mul(a, a, t);
  add(b, p[0], p[1]);
  add(t, q[0], q[1]);
  mul(b, b, t);
  mul(c, p[3], q[3]);
  mul(c, c, kD2);
  mul(d, p[2], q[2]);
  add(d, d, d);
  sub(e, b, a);
  sub(f, d, c);
  add(g, d, c);
  add(h, b, a);
  mul(p[0], e, f);
  mul(p[1], h, g);
  mul(p[2], g, f);
  mul(p[3], e, h);
}

void cswap(Point& p, Point& q, std::uint8_t b) {
  for (std::size_t i = 0; i < 4; ++i) {
    sel25519(p[i], q[i], b);
  }
}

void pack(std::uint8_t* out, const Point& p) {
  gf tx;
  gf ty;
  gf zi;
  invert(zi, p[2]);
  mul(tx, p[0], zi);
  mul(ty, p[1], zi);
  pack25519(out, ty);
  out[31] ^= static_cast<std::uint8_t>(par25519(tx) << 7);
}

void scalarmult(Point& p, Point& q, const std::uint8_t* s) {
  copy(p[0], kZero);
  copy(p[1], kOne);
  copy(p[2], kOne);
  copy(p[3], kZero);
  for (int i = 255; i >= 0; --i) {
    const std::uint8_t b = (s[i / 8] >> (i & 7)) & 1;
    cswap(p, q, b);
    point_add(q, p);
    point_add(p, p);
    cswap(p, q, b);
  }
}

void scalarbase(Point& p, const std::uint8_t* s) {
  Point q;
  copy(q[0], kX);
  copy(q[1], kY);
  copy(q[2], kOne);
  mul(q[3], kX, kY);
  scalarmult(p, q, s);
}

void mod_l(std::uint8_t* r, std::array<std::int64_t, 64>& x) {
  std::int64_t carry = 0;
  int j = 0;
  for (int i = 63; i >= 32; --i) {
    carry = 0;
    for (j = i - 32; j < i - 12; ++j) {
      x[j] += carry - 16 * x[i] * kL[j - (i - 32)];
      carry = (x[j] + 128) >> 8;
      x[j] -= carry << 8;
    }
    x[j] += carry;
    x[i] = 0;
  }
  carry = 0;
  for (j = 0; j < 32; ++j) {
    x[j] += carry - (x[31] >> 4) * kL[j];
    carry = x[j] >> 8;
    x[j] &= 255;
  }
  for (j = 0; j < 32; ++j) {
    x[j] -= carry * kL[j];
  }
  for (int i = 0; i < 32; ++i) {
    x[i + 1] += x[i] >> 8;
    r[i] = static_cast<std::uint8_t>(x[i] & 255);
  }
}

void reduce(std::uint8_t* r) {
  std::array<std::int64_t, 64> x{};
  for (std::size_t i = 0; i < 64; ++i) {
    x[i] = static_cast<std::uint8_t>(r[i]);
  }
  for (std::size_t i = 0; i < 64; ++i) {
    r[i] = 0;
  }
  mod_l(r, x);
}

bool unpack_neg(Point& r, const std::uint8_t* p) {
  gf t;
  gf chk;
  gf num;
  gf den;
  gf den2;
  gf den4;
  gf den6;
  copy(r[2], kOne);
  unpack25519(r[1], p);
  square(num, r[1]);
  mul(den, num, kD);
  sub(num, num, r[2]);
  add(den, r[2], den);

  square(den2, den);
  square(den4, den2);
  mul(den6, den4, den2);
  mul(t, den6, num);
  mul(t, t, den);

  pow2523(t, t);
  mul(t, t, num);
  mul(t, t, den);
  mul(t, t, den);
  mul(r[0], t, den);

  square(chk, r[0]);
  mul(chk, chk, den);
  if (neq25519(chk, num)) {
    mul(r[0], r[0], kI);
  }

  square(chk, r[0]);
  mul(chk, chk, den);
  if (neq25519(chk, num)) {
    return false;
  }

  if (par25519(r[0]) == (p[31] >> 7)) {
    sub(r[0], kZero, r[0]);
  }

  mul(r[3], r[0], r[1]);
  return true;
}

Ed25519KeyPair keypair_from_seed(std::string_view seed) {
  Ed25519KeyPair pair;
  const Digest512 digest = sha512(seed);
  std::array<std::uint8_t, 64> d{};
  std::copy(digest.begin(), digest.end(), d.begin());
  d[0] &= 248;
  d[31] &= 127;
  d[31] |= 64;

  Point p;
  scalarbase(p, d.data());
  pack(pair.public_key.data(), p);
  std::copy(seed.begin(), seed.end(), pair.secret_key.begin());
  return pair;
}

} // namespace

Ed25519KeyPair ed25519_keypair(std::string_view seed) {
  Ed25519KeyPair pair{};
  if (seed.size() != 32) {
    return pair;
  }
  return keypair_from_seed(seed);
}

Ed25519PublicKey ed25519_public_key(std::string_view seed) {
  if (seed.size() != 32) {
    return {};
  }
  return keypair_from_seed(seed).public_key;
}

Ed25519Signature ed25519_sign(std::string_view message, std::string_view seed) {
  Ed25519Signature signature{};
  if (seed.size() != 32) {
    return signature;
  }
  const Ed25519KeyPair pair = keypair_from_seed(seed);

  std::array<std::uint8_t, 64> d{};
  const Digest512 digest = sha512(seed);
  std::copy(digest.begin(), digest.end(), d.begin());
  d[0] &= 248;
  d[31] &= 127;
  d[31] |= 64;

  // r = SHA512(d[32..64] || message) mod L
  std::string prefix;
  prefix.reserve(32 + message.size());
  prefix.append(reinterpret_cast<const char*>(d.data() + 32), 32);
  prefix.append(message);
  std::array<std::uint8_t, 64> r{};
  const Digest512 r_digest = sha512(prefix);
  std::copy(r_digest.begin(), r_digest.end(), r.begin());
  reduce(r.data());

  Point p;
  scalarbase(p, r.data());
  pack(signature.data(), p);

  // h = SHA512(R || A || message) mod L
  std::string hashed;
  hashed.reserve(64 + 32 + message.size());
  hashed.append(reinterpret_cast<const char*>(signature.data()), 32);
  hashed.append(reinterpret_cast<const char*>(pair.public_key.data()), 32);
  hashed.append(message);
  std::array<std::uint8_t, 64> h{};
  const Digest512 h_digest = sha512(hashed);
  std::copy(h_digest.begin(), h_digest.end(), h.begin());
  reduce(h.data());

  std::array<std::int64_t, 64> x{};
  for (std::size_t i = 0; i < 32; ++i) {
    x[i] = r[i];
  }
  for (std::size_t i = 0; i < 32; ++i) {
    for (std::size_t j = 0; j < 32; ++j) {
      x[i + j] += static_cast<std::int64_t>(h[i]) * static_cast<std::int64_t>(d[j]);
    }
  }
  mod_l(signature.data() + 32, x);
  return signature;
}

bool ed25519_verify(const Ed25519PublicKey& public_key, std::string_view message,
                    const Ed25519Signature& signature) {
  Point q;
  if (!unpack_neg(q, public_key.data())) {
    return false;
  }

  // h = SHA512(R || A || message) mod L
  std::string hashed;
  hashed.reserve(64 + 32 + message.size());
  hashed.append(reinterpret_cast<const char*>(signature.data()), 32);
  hashed.append(reinterpret_cast<const char*>(public_key.data()), 32);
  hashed.append(message);
  std::array<std::uint8_t, 64> h{};
  const Digest512 h_digest = sha512(hashed);
  std::copy(h_digest.begin(), h_digest.end(), h.begin());
  reduce(h.data());

  Point p;
  scalarmult(p, q, h.data());
  scalarbase(q, signature.data() + 32);
  point_add(p, q);

  std::array<std::uint8_t, 32> expected{};
  pack(expected.data(), p);
  return verify32(signature.data(), expected.data());
}

} // namespace pi::crypto
