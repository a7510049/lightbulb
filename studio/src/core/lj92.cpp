// ITU-T T.81 Lossless JPEG (SOF3 / LJ92) encoder & decoder for Adobe CinemaDNG.
// Exact 2-component Bayer layout (width = W/2, height = H, Nf = 2, Predictor Ss = 1)
// used by Blackmagic CinemaDNG, Magic Lantern, DaVinci Resolve, LibRaw, and dcraw.
#include "core/lj92.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <queue>
#include <utility>

namespace lb {

namespace {

// Category SSSS (0..16) for a Lossless JPEG prediction residual (ITU-T T.81 Table H.2).
// For precision == 16, diff is wrapped modulo 65536 into [-32768, 32767]; diff == -32768 -> cat 16.
inline uint8_t lj92_category(int32_t diff) {
  if (diff == 0) return 0;
  uint32_t a = static_cast<uint32_t>(diff < 0 ? -diff : diff);
  if (a >= 32768U) return 16;
  return static_cast<uint8_t>(32 - __builtin_clz(a));
}

struct HuffCode {
  uint16_t code = 0;
  uint8_t  len  = 0;
};

// Build a canonical JPEG Huffman table (lengths <= 16, no all-1s codeword) from
// frequency counts of symbols 0..16 (17 symbols).
void build_jpeg_huffman(const std::array<uint64_t, 17>& freq,
                        std::array<uint8_t, 16>& bits_out,
                        std::vector<uint8_t>& huffval_out,
                        std::array<HuffCode, 17>& enc_out) {
  bits_out.fill(0);
  huffval_out.clear();
  enc_out.fill({});

  // JPEG Annex K algorithm (with dummy symbol 17 of freq 1 to prevent any valid symbol
  // from receiving the all-1s codeword!)
  constexpr int kNumSym = 18;  // 0..16 real, 17 = dummy reserve for all-1s
  std::array<uint64_t, kNumSym> f{};
  for (int i = 0; i < 17; ++i) f[i] = freq[i];
  f[17] = 1;  // dummy ensures no real symbol gets all-1s

  // Ensure at least one real symbol has non-zero frequency
  bool any = false;
  for (int i = 0; i < 17; ++i) if (f[i] > 0) { any = true; break; }
  if (!any) f[0] = 1;

  // Classic Huffman tree over <= 18 leaves (max depth <= 17; clamp to 16 per Annex K.2)
  struct Node {
    uint64_t w;
    int left, right;
  };
  std::vector<Node> nodes;
  nodes.reserve(kNumSym * 2);
  auto cmp = [&](int a, int b) { return nodes[a].w > nodes[b].w; };
  std::priority_queue<int, std::vector<int>, decltype(cmp)> pq(cmp);
  for (int i = 0; i < kNumSym; ++i) {
    nodes.push_back({f[i], -1, -1});
    if (f[i] > 0) pq.push(i);
  }
  while (pq.size() > 1) {
    int a = pq.top(); pq.pop();
    int b = pq.top(); pq.pop();
    int id = static_cast<int>(nodes.size());
    nodes.push_back({nodes[a].w + nodes[b].w, a, b});
    pq.push(id);
  }
  std::array<int, kNumSym> depth{};
  auto walk = [&](auto&& self, int u, int d) -> void {
    if (nodes[u].left < 0) {
      depth[u] = std::max(1, d);
      return;
    }
    self(self, nodes[u].left, d + 1);
    self(self, nodes[u].right, d + 1);
  };
  walk(walk, pq.top(), 0);

  // Count symbols at each bit length (1..32) and length-limit to 16 (ITU-T T.81 Fig K.3)
  std::array<int, 33> cnt{};
  for (int i = 0; i < kNumSym; ++i) {
    if (f[i] > 0) cnt[std::min(32, depth[i])]++;
  }
  for (int i = 32; i > 16; --i) {
    while (cnt[i] > 0) {
      int j = i - 2;
      while (j > 0 && cnt[j] == 0) --j;
      cnt[i] -= 2;
      cnt[i - 1] += 1;
      cnt[j + 1] += 2;
      cnt[j] -= 1;
    }
  }
  // Remove the single longest code slot (belongs to dummy all-1s reserve!)
  int longest = 16;
  while (longest > 0 && cnt[longest] == 0) --longest;
  if (longest > 0) cnt[longest]--;

  // Sort active real symbols (0..16) by descending frequency so most frequent get shortest codes
  std::vector<uint8_t> syms;
  syms.reserve(17);
  for (int i = 0; i < 17; ++i) if (freq[i] > 0 || (!any && i == 0)) syms.push_back(static_cast<uint8_t>(i));
  std::sort(syms.begin(), syms.end(), [&](uint8_t a, uint8_t b) {
    return freq[a] != freq[b] ? freq[a] > freq[b] : a < b;
  });

  // Assign lengths & canonical MSB-first codes
  for (int l = 1; l <= 16; ++l) bits_out[l - 1] = static_cast<uint8_t>(cnt[l]);
  huffval_out = syms;

  uint32_t code = 0;
  size_t idx = 0;
  for (int l = 1; l <= 16; ++l) {
    for (int k = 0; k < cnt[l] && idx < syms.size(); ++k) {
      uint8_t s = syms[idx++];
      enc_out[s] = {static_cast<uint16_t>(code), static_cast<uint8_t>(l)};
      ++code;
    }
    code <<= 1;
  }
}

struct JpegBitWriter {
  std::vector<uint8_t>& out;
  uint64_t acc = 0;
  int nbits = 0;

  inline void put(uint32_t val, int len) {
    acc = (acc << len) | (val & ((1ULL << len) - 1ULL));
    nbits += len;
    while (nbits >= 8) {
      nbits -= 8;
      uint8_t b = static_cast<uint8_t>((acc >> nbits) & 0xFFU);
      out.push_back(b);
      if (b == 0xFFU) out.push_back(0x00U);  // JPEG byte stuffing
    }
  }
  void flush() {
    if (nbits > 0) {
      int pad = 8 - nbits;
      uint8_t b = static_cast<uint8_t>(((acc << pad) | ((1U << pad) - 1U)) & 0xFFU);
      out.push_back(b);
      if (b == 0xFFU) out.push_back(0x00U);
      acc = 0;
      nbits = 0;
    }
  }
};

void wr_be16(std::vector<uint8_t>& o, uint16_t v) {
  o.push_back(static_cast<uint8_t>(v >> 8));
  o.push_back(static_cast<uint8_t>(v & 0xFFU));
}

}  // namespace

Result<std::vector<uint8_t>> lj92_encode_bayer(const uint16_t* samples,
                                               uint32_t width,
                                               uint32_t height,
                                               uint8_t precision) {
  if (!samples || width < 2 || height < 2 || (width & 1U)) {
    return err("LJ92: Bayer dimensions must be even and >= 2x2");
  }
  if (precision < 8 || precision > 16) {
    return err("LJ92: precision must be 8..16");
  }
  const uint32_t cols2 = width / 2U;
  if (cols2 > 65535U || height > 65535U) {
    return err("LJ92: image exceeds 16-bit JPEG SOF3 dimensions");
  }

  const int32_t init_pred = 1 << (precision - 1);
  const uint32_t mask = (precision == 16) ? 0xFFFFU : ((1U << precision) - 1U);

  auto wrap_diff = [&](int32_t cur, int32_t pred) -> int32_t {
    int32_t d = cur - pred;
    if (precision == 16) {
      // ITU-T T.81 Annex H: 16-bit differences wrap modulo 65536 into [-32768, 32767]
      d = static_cast<int16_t>(static_cast<uint16_t>(d));
    }
    return d;
  };

  // Pass 1: count category frequencies for optimal canonical Huffman table
  std::array<uint64_t, 17> freq{};
  for (uint32_t y = 0; y < height; ++y) {
    const uint16_t* row = samples + static_cast<size_t>(y) * width;
    const uint16_t* prev = (y > 0) ? (row - width) : nullptr;
    int32_t p0 = prev ? static_cast<int32_t>(prev[0] & mask) : init_pred;
    int32_t p1 = prev ? static_cast<int32_t>(prev[1] & mask) : init_pred;
    for (uint32_t x = 0; x < width; x += 2) {
      int32_t v0 = static_cast<int32_t>(row[x] & mask);
      int32_t v1 = static_cast<int32_t>(row[x + 1] & mask);
      freq[lj92_category(wrap_diff(v0, p0))]++;
      freq[lj92_category(wrap_diff(v1, p1))]++;
      p0 = v0;
      p1 = v1;
    }
  }

  std::array<uint8_t, 16> bits{};
  std::vector<uint8_t> huffval;
  std::array<HuffCode, 17> enc{};
  build_jpeg_huffman(freq, bits, huffval, enc);

  std::vector<uint8_t> out;
  out.reserve(static_cast<size_t>(width) * height + 1024U);

  // SOI
  out.push_back(0xFF); out.push_back(0xD8);

  // SOF3 (Lossless sequential, Huffman, 2 components interleaved)
  out.push_back(0xFF); out.push_back(0xC3);
  wr_be16(out, 8 + 3 * 2);                  // Lf = 14
  out.push_back(precision);                 // P
  wr_be16(out, static_cast<uint16_t>(height));
  wr_be16(out, static_cast<uint16_t>(cols2));
  out.push_back(2);                         // Nf = 2 components (even col, odd col)
  out.push_back(0); out.push_back(0x11); out.push_back(0);  // Comp 0: 1x1, Tq=0
  out.push_back(1); out.push_back(0x11); out.push_back(0);  // Comp 1: 1x1, Tq=0

  // DHT (DC table 0)
  out.push_back(0xFF); out.push_back(0xC4);
  wr_be16(out, static_cast<uint16_t>(2 + 1 + 16 + huffval.size()));
  out.push_back(0x00);                      // Tc=0 (DC), Th=0
  out.insert(out.end(), bits.begin(), bits.end());
  out.insert(out.end(), huffval.begin(), huffval.end());

  // SOS (2 components, Predictor Ss=1, Se=0, Ah/Al=0)
  out.push_back(0xFF); out.push_back(0xDA);
  wr_be16(out, 6 + 2 * 2);                  // Ls = 10
  out.push_back(2);                         // Ns = 2
  out.push_back(0); out.push_back(0x00);    // Comp 0 -> table 0
  out.push_back(1); out.push_back(0x00);    // Comp 1 -> table 0
  out.push_back(1);                         // Ss = Predictor 1 (Ra)
  out.push_back(0);                         // Se = 0
  out.push_back(0);                         // Ah/Al = 0

  // Pass 2: entropy-coded scan
  JpegBitWriter bw{out};
  for (uint32_t y = 0; y < height; ++y) {
    const uint16_t* row = samples + static_cast<size_t>(y) * width;
    const uint16_t* prev = (y > 0) ? (row - width) : nullptr;
    int32_t p0 = prev ? static_cast<int32_t>(prev[0] & mask) : init_pred;
    int32_t p1 = prev ? static_cast<int32_t>(prev[1] & mask) : init_pred;
    for (uint32_t x = 0; x < width; x += 2) {
      int32_t v0 = static_cast<int32_t>(row[x] & mask);
      int32_t d0 = wrap_diff(v0, p0);
      uint8_t s0 = lj92_category(d0);
      bw.put(enc[s0].code, enc[s0].len);
      if (s0 > 0 && s0 < 16) {
        uint32_t extra = (d0 >= 0) ? static_cast<uint32_t>(d0)
                                   : static_cast<uint32_t>(d0 + (1 << s0) - 1);
        bw.put(extra, s0);
      }
      p0 = v0;

      int32_t v1 = static_cast<int32_t>(row[x + 1] & mask);
      int32_t d1 = wrap_diff(v1, p1);
      uint8_t s1 = lj92_category(d1);
      bw.put(enc[s1].code, enc[s1].len);
      if (s1 > 0 && s1 < 16) {
        uint32_t extra = (d1 >= 0) ? static_cast<uint32_t>(d1)
                                   : static_cast<uint32_t>(d1 + (1 << s1) - 1);
        bw.put(extra, s1);
      }
      p1 = v1;
    }
  }
  bw.flush();

  // EOI
  out.push_back(0xFF); out.push_back(0xD9);
  return out;
}

Result<std::vector<uint16_t>> lj92_decode_bayer(const uint8_t* data,
                                                size_t len,
                                                uint32_t expected_width,
                                                uint32_t expected_height,
                                                uint8_t* precision_out) {
  if (!data || len < 16 || data[0] != 0xFF || data[1] != 0xD8) {
    return err("LJ92: missing SOI marker");
  }
  auto rd_be16 = [&](size_t o) -> uint16_t {
    return static_cast<uint16_t>((static_cast<uint16_t>(data[o]) << 8) | data[o + 1]);
  };

  uint8_t precision = 0;
  uint32_t h = 0, w2 = 0, nf = 0;
  std::array<uint8_t, 16> bits{};
  std::vector<uint8_t> huffval;
  bool have_sof = false, have_dht = false;
  size_t pos = 2;
  size_t scan_start = 0;

  while (pos + 4 <= len) {
    if (data[pos] != 0xFF) return err("LJ92: expected marker");
    while (pos < len && data[pos] == 0xFF) ++pos;
    if (pos >= len) return err("LJ92: truncated marker");
    uint8_t m = data[pos++];
    if (m == 0xD9) break;
    if (pos + 2 > len) return err("LJ92: truncated segment length");
    uint16_t slen = rd_be16(pos);
    if (slen < 2 || pos + slen > len) return err("LJ92: invalid segment length");
    if (m == 0xC3) {
      if (slen < 8) return err("LJ92: short SOF3");
      precision = data[pos + 2];
      h = rd_be16(pos + 3);
      w2 = rd_be16(pos + 5);
      nf = data[pos + 7];
      have_sof = true;
    } else if (m == 0xC4) {
      if (slen < 19) return err("LJ92: short DHT");
      size_t q = pos + 2;
      if (data[q++] != 0x00) return err("LJ92: unsupported DHT table id");
      size_t total = 0;
      for (int i = 0; i < 16; ++i) { bits[i] = data[q++]; total += bits[i]; }
      if (q + total > pos + slen) return err("LJ92: truncated DHT symbols");
      huffval.assign(data + q, data + q + total);
      have_dht = true;
    } else if (m == 0xDA) {
      scan_start = pos + slen;
      break;
    }
    pos += slen;
  }

  if (!have_sof || !have_dht || scan_start == 0) return err("LJ92: incomplete headers");
  if (nf != 2 || w2 * 2U != expected_width || h != expected_height) {
    return err("LJ92: geometry mismatch");
  }
  if (precision_out) *precision_out = precision;

  // Build fast canonical decode tables (maxcode/valptr per bit length 1..16)
  std::array<int32_t, 17> maxcode{};
  std::array<int32_t, 17> mincode{};
  std::array<int32_t, 17> valptr{};
  int32_t code = 0;
  size_t idx = 0;
  for (int l = 1; l <= 16; ++l) {
    if (bits[l - 1] == 0) {
      maxcode[l] = -1;
    } else {
      valptr[l] = static_cast<int32_t>(idx);
      mincode[l] = code;
      idx += bits[l - 1];
      code += bits[l - 1];
      maxcode[l] = code - 1;
    }
    code <<= 1;
  }

  // Byte-unstuffing MSB-first bit reader
  uint64_t acc = 0;
  int nbits = 0;
  size_t sp = scan_start;
  auto refill = [&]() {
    while (nbits <= 56 && sp < len) {
      uint8_t b = data[sp++];
      if (b == 0xFF) {
        if (sp < len && data[sp] == 0x00) {
          ++sp;  // stuffed 0xFF
        } else {
          // marker reached (EOI): stop reading scan bytes
          sp = len;
          break;
        }
      }
      acc = (acc << 8) | b;
      nbits += 8;
    }
  };
  auto get_bits = [&](int k, uint32_t& v) -> bool {
    if (k == 0) { v = 0; return true; }
    if (nbits < k) refill();
    if (nbits < k) return false;
    nbits -= k;
    v = static_cast<uint32_t>((acc >> nbits) & ((1ULL << k) - 1ULL));
    return true;
  };
  auto decode_diff = [&](int32_t& d_out) -> bool {
    int32_t c = 0;
    int l = 1;
    for (; l <= 16; ++l) {
      uint32_t bit = 0;
      if (!get_bits(1, bit)) return false;
      c = (c << 1) | static_cast<int32_t>(bit);
      if (maxcode[l] >= 0 && c <= maxcode[l]) break;
    }
    if (l > 16) return false;
    uint8_t s = huffval[static_cast<size_t>(valptr[l] + c - mincode[l])];
    if (s == 0) { d_out = 0; return true; }
    if (s == 16) { d_out = -32768; return true; }
    if (s > 16) return false;
    uint32_t extra = 0;
    if (!get_bits(s, extra)) return false;
    if (extra < (1U << (s - 1))) {
      d_out = static_cast<int32_t>(extra) - ((1 << s) - 1);
    } else {
      d_out = static_cast<int32_t>(extra);
    }
    return true;
  };

  std::vector<uint16_t> out(static_cast<size_t>(expected_width) * expected_height);
  const int32_t init_pred = 1 << (precision - 1);
  const uint32_t mask = (precision == 16) ? 0xFFFFU : ((1U << precision) - 1U);

  for (uint32_t y = 0; y < expected_height; ++y) {
    uint16_t* row = out.data() + static_cast<size_t>(y) * expected_width;
    const uint16_t* prev = (y > 0) ? (row - expected_width) : nullptr;
    int32_t p0 = prev ? static_cast<int32_t>(prev[0]) : init_pred;
    int32_t p1 = prev ? static_cast<int32_t>(prev[1]) : init_pred;
    for (uint32_t x = 0; x < expected_width; x += 2) {
      int32_t d0 = 0, d1 = 0;
      if (!decode_diff(d0) || !decode_diff(d1)) return err("LJ92: truncated entropy stream");
      int32_t v0 = static_cast<int32_t>(static_cast<uint32_t>(p0 + d0) & mask);
      int32_t v1 = static_cast<int32_t>(static_cast<uint32_t>(p1 + d1) & mask);
      row[x]     = static_cast<uint16_t>(v0);
      row[x + 1] = static_cast<uint16_t>(v1);
      p0 = v0;
      p1 = v1;
    }
  }
  return out;
}

}  // namespace lb
