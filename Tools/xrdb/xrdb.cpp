// xrdb: list, extract, create and modify X-Ray .db/.xdb archives (S.T.A.L.K.E.R.:
// Shadow of Chernobyl, 1.0000 to 1.0006, Russian and worldwide editions).
//
// One file, C++17, no dependencies:
//   Linux:   g++ -O2 -std=c++17 -o xrdb xrdb.cpp
//   Windows: i686-w64-mingw32-g++ -O2 -std=c++17 -static -o xrdb.exe xrdb.cpp   (or MSVC: cl /O2 /std:c++17 /EHsc xrdb.cpp)
//
// Archive layout (what xrCore's CLocatorAPI::ProcessArchive reads):
//   chunk 0  : the files' data, back to back
//   chunk 1  : the file table, LZ-compressed (LzHuf, flag 0x80000000 on the chunk id)
//              and, in the retail archives, scrambled with the edition's key
//   chunk    = u32 id, u32 size, data
//   table    = entries of: u16 n, u32 size_real, u32 size_compressed, u32 crc32,
//              name (n-16 bytes, no terminator, '\' separators), u32 offset in the file
//   folders are entries of their own, named with a trailing '\', all fields 0.
//   size_real != size_compressed means the data is LZO1X-compressed.

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using bytes = std::vector<u8>;

[[noreturn]] static void fail(const std::string& msg) { throw std::runtime_error(msg); }

// --------------------------------------------------------------------------
// Files (archives can be over 2 GiB)

#ifdef _WIN32
#	define xr_fseek _fseeki64
#	define xr_ftell _ftelli64
#else
#	define xr_fseek fseeko
#	define xr_ftell ftello
#endif

struct File {
	FILE* f = nullptr;
	std::string name;
	File(const fs::path& p, const char* mode) : name(p.string()) {
#ifdef _WIN32
		std::wstring wmode(mode, mode + strlen(mode));
		f = _wfopen(p.wstring().c_str(), wmode.c_str());
#else
		f = fopen(p.c_str(), mode);
#endif
		if (!f) fail("cannot open " + name + ": " + strerror(errno));
	}
	~File() { if (f) fclose(f); }
	File(const File&) = delete;
	File& operator=(const File&) = delete;
	void seek(u64 pos) { if (xr_fseek(f, (int64_t)pos, SEEK_SET)) fail("cannot seek in " + name); }
	u64 tell() { return (u64)xr_ftell(f); }
	u64 size() { xr_fseek(f, 0, SEEK_END); u64 s = tell(); seek(0); return s; }
	void read(void* d, size_t n) { if (n && fread(d, 1, n, f) != n) fail("cannot read " + name + " (truncated?)"); }
	void write(const void* d, size_t n) { if (n && fwrite(d, 1, n, f) != n) fail("cannot write " + name + " (disk full?)"); }
	void close() { if (f && fclose(f)) { f = nullptr; fail("cannot write " + name); } f = nullptr; }
};

static bytes read_file(const fs::path& p) {
	File f(p, "rb");
	u64 n = f.size();
	if (n > 0xFFFFFFFFull) fail(p.string() + " is over 4 GiB");
	bytes d((size_t)n);
	f.read(d.data(), d.size());
	return d;
}

static u32 rd32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }
static u16 rd16(const u8* p) { return (u16)(p[0] | (p[1] << 8)); }
static void put32(bytes& b, u32 v) { for (int i = 0; i < 4; ++i) b.push_back((u8)(v >> (8 * i))); }
static void put16(bytes& b, u16 v) { b.push_back((u8)v); b.push_back((u8)(v >> 8)); }

// --------------------------------------------------------------------------
// CRC-32 (xrCore/crc32.cpp: the PKZip one)

static u32 crc32(const u8* p, size_t n) {
	static u32 table[256];
	static bool ready = false;
	if (!ready) {
		for (u32 i = 0; i < 256; ++i) {
			u32 c = i;
			for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		ready = true;
	}
	u32 c = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

// --------------------------------------------------------------------------
// Header scrambling (xrEngine/trivial_encryptor.h)

struct Key {
	const char* name;
	u32 table_seed, table_iterations, encrypt_seed;
};
static const Key KEYS[] = {
	{"ww", 6011979, 1024, 24031979},   // worldwide: 1.0004+, Steam, GOG
	{"ru", 20091958, 2048, 20031955},  // Russian edition
};

struct Random32 {
	u32 seed;
	u32 random(u32 range) { seed = 0x08088405u * seed + 1; return (u32)(((u64)seed * range) >> 32); }
};

static void make_alphabet(const Key& k, u8 fwd[256], u8 back[256]) {
	for (int i = 0; i < 256; ++i) fwd[i] = (u8)i;
	Random32 r{k.table_seed};
	for (u32 i = 0; i < k.table_iterations; ++i) {
		u32 a = r.random(256), b = r.random(256);
		while (a == b) b = r.random(256);
		std::swap(fwd[a], fwd[b]);
	}
	for (int i = 0; i < 256; ++i) back[fwd[i]] = (u8)i;
}

static bytes descramble(const Key& k, const bytes& in) {
	u8 fwd[256], back[256];
	make_alphabet(k, fwd, back);
	Random32 r{k.encrypt_seed};
	bytes out(in.size());
	for (size_t i = 0; i < in.size(); ++i) out[i] = back[in[i] ^ (u8)(r.random(256) & 0xFF)];
	return out;
}

static bytes scramble(const Key& k, const bytes& in) {
	u8 fwd[256], back[256];
	make_alphabet(k, fwd, back);
	Random32 r{k.encrypt_seed};
	bytes out(in.size());
	for (size_t i = 0; i < in.size(); ++i) out[i] = fwd[in[i]] ^ (u8)(r.random(256) & 0xFF);
	return out;
}

// --------------------------------------------------------------------------
// LzHuf (xrCore/LzHuf.cpp: Okumura & Yoshizaki's LZHUF, 4-byte size prefix)

class LzHuf {
	enum { N = 4096, F = 60, THRESHOLD = 2, NIL = N, N_CHAR = 256 - THRESHOLD + F,
	       T = N_CHAR * 2 - 1, R = T - 1, MAX_FREQ = 0x4000 };

	unsigned freq[T + 1];
	int prnt[T + N_CHAR + 1];
	int son[T];
	u8 text_buf[N + F];
	int match_position = 0, match_length = 0, lson[N + 1], rson[N + 257], dad[N + 1];

	// bit I/O
	const u8* in = nullptr; size_t in_size = 0, in_pos = 0;
	unsigned getbuf = 0, getlen = 0, putbuf = 0, putlen = 0;
	bytes out;

	int getb() { return in_pos < in_size ? in[in_pos++] : -1; }
	int GetBit() {
		while (getlen <= 8) { int i = getb(); if (i < 0) i = 0; getbuf |= (unsigned)i << (8 - getlen); getlen += 8; }
		unsigned i = getbuf; getbuf <<= 1; getlen--;
		return (int)((i & 0x8000) >> 15);
	}
	int GetByte() {
		while (getlen <= 8) { int i = getb(); if (i < 0) i = 0; getbuf |= (unsigned)i << (8 - getlen); getlen += 8; }
		unsigned i = getbuf; getbuf <<= 8; getlen -= 8;
		return (int)((i & 0xff00) >> 8);
	}
	void PutCode(int l, unsigned c) {
		putbuf |= c >> putlen;
		if ((putlen += l) >= 8) {
			out.push_back((u8)(putbuf >> 8));
			if ((putlen -= 8) >= 8) {
				out.push_back((u8)putbuf);
				putlen -= 8;
				putbuf = c << (l - putlen);
			} else putbuf <<= 8;
		}
		putbuf &= 0xFFFF;  // the original kept this in a 16-bit unsigned (DOS); only the low 16 bits matter
	}
	void PutFlush() { if (putlen) out.push_back((u8)(putbuf >> 8)); }

	void InitTree() {
		for (int i = N + 1; i <= N + 256; i++) rson[i] = NIL;
		for (int i = 0; i < N; i++) dad[i] = NIL;
	}
	void InsertNode(int r) {
		int i, p, cmp = 1;
		u8* key = &text_buf[r];
		p = N + 1 + key[0];
		rson[r] = lson[r] = NIL;
		match_length = 0;
		for (;;) {
			if (cmp >= 0) { if (rson[p] != NIL) p = rson[p]; else { rson[p] = r; dad[r] = p; return; } }
			else          { if (lson[p] != NIL) p = lson[p]; else { lson[p] = r; dad[r] = p; return; } }
			for (i = 1; i < F; i++) if ((cmp = key[i] - text_buf[p + i]) != 0) break;
			if (i > THRESHOLD) {
				if (i > match_length) {
					match_position = ((r - p) & (N - 1)) - 1;
					if ((match_length = i) >= F) break;
				}
				if (i == match_length) {
					unsigned c = ((r - p) & (N - 1)) - 1;
					if (c < (unsigned)match_position) match_position = (int)c;
				}
			}
		}
		dad[r] = dad[p]; lson[r] = lson[p]; rson[r] = rson[p];
		dad[lson[p]] = r; dad[rson[p]] = r;
		if (rson[dad[p]] == p) rson[dad[p]] = r; else lson[dad[p]] = r;
		dad[p] = NIL;
	}
	void DeleteNode(int p) {
		int q;
		if (dad[p] == NIL) return;
		if (rson[p] == NIL) q = lson[p];
		else if (lson[p] == NIL) q = rson[p];
		else {
			q = lson[p];
			if (rson[q] != NIL) {
				do { q = rson[q]; } while (rson[q] != NIL);
				rson[dad[q]] = lson[q]; dad[lson[q]] = dad[q];
				lson[q] = lson[p]; dad[lson[p]] = q;
			}
			rson[q] = rson[p]; dad[rson[p]] = q;
		}
		dad[q] = dad[p];
		if (rson[dad[p]] == p) rson[dad[p]] = q; else lson[dad[p]] = q;
		dad[p] = NIL;
	}

	static const u8 p_len[64], p_code[64], d_code[256], d_len[256];

	void StartHuff() {
		int i, j;
		for (i = 0; i < N_CHAR; i++) { freq[i] = 1; son[i] = i + T; prnt[i + T] = i; }
		i = 0; j = N_CHAR;
		while (j <= R) { freq[j] = freq[i] + freq[i + 1]; son[j] = i; prnt[i] = prnt[i + 1] = j; i += 2; j++; }
		freq[T] = 0xffff; prnt[R] = 0;
	}
	void reconst() {
		int i, j, k; unsigned f, l;
		j = 0;
		for (i = 0; i < T; i++) if (son[i] >= T) { freq[j] = (freq[i] + 1) / 2; son[j] = son[i]; j++; }
		for (i = 0, j = N_CHAR; j < T; i += 2, j++) {
			k = i + 1;
			f = freq[j] = freq[i] + freq[k];
			for (k = j - 1; f < freq[k]; k--) {}
			k++;
			l = (unsigned)(j - k) * sizeof(unsigned);
			memmove(&freq[k + 1], &freq[k], l); freq[k] = f;
			memmove(&son[k + 1], &son[k], l); son[k] = i;
		}
		for (i = 0; i < T; i++) { if ((k = son[i]) >= T) prnt[k] = i; else prnt[k] = prnt[k + 1] = i; }
	}
	void update(int c) {
		int i, j, k, l;
		if (freq[R] == MAX_FREQ) reconst();
		c = prnt[c + T];
		do {
			k = (int)++freq[c];
			if ((unsigned)k > freq[l = c + 1]) {
				while ((unsigned)k > freq[++l]) {}
				l--;
				freq[c] = freq[l]; freq[l] = (unsigned)k;
				i = son[c]; prnt[i] = l; if (i < T) prnt[i + 1] = l;
				j = son[l]; son[l] = i;
				prnt[j] = c; if (j < T) prnt[j + 1] = c;
				son[c] = j;
				c = l;
			}
		} while ((c = prnt[c]) != 0);
	}
	void EncodeChar(unsigned c) {
		unsigned i = 0; int j = 0, k = prnt[c + T];
		do { i >>= 1; if (k & 1) i += 0x8000; j++; k = prnt[k]; } while (k != R);
		PutCode(j, i);
		update((int)c);
	}
	void EncodePosition(unsigned c) {
		unsigned i = c >> 6;
		PutCode(p_len[i], (unsigned)p_code[i] << 8);
		PutCode(6, (c & 0x3f) << 10);
	}
	int DecodeChar() {
		unsigned c = (unsigned)son[R];
		while (c < T) { c += (unsigned)GetBit(); c = (unsigned)son[c]; }
		c -= T;
		update((int)c);
		return (int)c;
	}
	int DecodePosition() {
		unsigned i = (unsigned)GetByte(), c = (unsigned)d_code[i] << 6, j = d_len[i];
		j -= 2;
		while (j--) i = (i << 1) + (unsigned)GetBit();
		return (int)(c | (i & 0x3f));
	}

public:
	bytes decode(const u8* src, size_t n) {
		in = src; in_size = n; in_pos = 0; getbuf = getlen = 0;
		out.clear();
		if (n < 4) return out;
		u32 textsize = rd32(src); in_pos = 4;
		if (!textsize) return out;
		out.reserve(textsize);
		StartHuff();
		for (int i = 0; i < N - F; i++) text_buf[i] = 0x20;
		int r = N - F;
		while (out.size() < textsize) {
			int c = DecodeChar();
			if (c < 256) { out.push_back((u8)c); text_buf[r++] = (u8)c; r &= (N - 1); }
			else {
				int i = (r - DecodePosition() - 1) & (N - 1), j = c - 255 + THRESHOLD;
				for (int k = 0; k < j; k++) {
					u8 b = text_buf[(i + k) & (N - 1)];
					out.push_back(b); text_buf[r++] = b; r &= (N - 1);
				}
			}
		}
		out.resize(textsize);  // the engine's decoder may write a few bytes past the end; it stops at textsize too
		return std::move(out);
	}

	bytes encode(const u8* src, size_t n) {
		in = src; in_size = n; in_pos = 0; putbuf = putlen = 0;
		out.clear();
		put32(out, (u32)n);
		if (!n) return out;
		StartHuff();
		InitTree();
		int i, c, len, r, s, last_match_length;
		s = 0; r = N - F;
		for (i = s; i < r; i++) text_buf[i] = 0x20;
		for (len = 0; len < F && (c = getb()) != -1; len++) text_buf[r + len] = (u8)c;
		for (i = 1; i <= F; i++) InsertNode(r - i);
		InsertNode(r);
		do {
			if (match_length > len) match_length = len;
			if (match_length <= THRESHOLD) { match_length = 1; EncodeChar(text_buf[r]); }
			else { EncodeChar((unsigned)(255 - THRESHOLD + match_length)); EncodePosition((unsigned)match_position); }
			last_match_length = match_length;
			for (i = 0; i < last_match_length && (c = getb()) != -1; i++) {
				DeleteNode(s);
				text_buf[s] = (u8)c;
				if (s < F - 1) text_buf[s + N] = (u8)c;
				s = (s + 1) & (N - 1); r = (r + 1) & (N - 1);
				InsertNode(r);
			}
			while (i++ < last_match_length) {
				DeleteNode(s);
				s = (s + 1) & (N - 1); r = (r + 1) & (N - 1);
				if (--len) InsertNode(r);
			}
		} while (len > 0);
		PutFlush();
		return std::move(out);
	}
};

const u8 LzHuf::p_len[64] = {
	0x03,0x04,0x04,0x04,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x06,0x06,0x06,0x06,
	0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,
	0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,
	0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08};
const u8 LzHuf::p_code[64] = {
	0x00,0x20,0x30,0x40,0x50,0x58,0x60,0x68,0x70,0x78,0x80,0x88,0x90,0x94,0x98,0x9C,
	0xA0,0xA4,0xA8,0xAC,0xB0,0xB4,0xB8,0xBC,0xC0,0xC2,0xC4,0xC6,0xC8,0xCA,0xCC,0xCE,
	0xD0,0xD2,0xD4,0xD6,0xD8,0xDA,0xDC,0xDE,0xE0,0xE2,0xE4,0xE6,0xE8,0xEA,0xEC,0xEE,
	0xF0,0xF1,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,0xF9,0xFA,0xFB,0xFC,0xFD,0xFE,0xFF};
const u8 LzHuf::d_code[256] = {
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,
	0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,
	0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,
	0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,
	0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,
	0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x09,0x09,0x09,0x09,0x09,0x09,0x09,0x09,
	0x0A,0x0A,0x0A,0x0A,0x0A,0x0A,0x0A,0x0A,0x0B,0x0B,0x0B,0x0B,0x0B,0x0B,0x0B,0x0B,
	0x0C,0x0C,0x0C,0x0C,0x0D,0x0D,0x0D,0x0D,0x0E,0x0E,0x0E,0x0E,0x0F,0x0F,0x0F,0x0F,
	0x10,0x10,0x10,0x10,0x11,0x11,0x11,0x11,0x12,0x12,0x12,0x12,0x13,0x13,0x13,0x13,
	0x14,0x14,0x14,0x14,0x15,0x15,0x15,0x15,0x16,0x16,0x16,0x16,0x17,0x17,0x17,0x17,
	0x18,0x18,0x19,0x19,0x1A,0x1A,0x1B,0x1B,0x1C,0x1C,0x1D,0x1D,0x1E,0x1E,0x1F,0x1F,
	0x20,0x20,0x21,0x21,0x22,0x22,0x23,0x23,0x24,0x24,0x25,0x25,0x26,0x26,0x27,0x27,
	0x28,0x28,0x29,0x29,0x2A,0x2A,0x2B,0x2B,0x2C,0x2C,0x2D,0x2D,0x2E,0x2E,0x2F,0x2F,
	0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F};
const u8 LzHuf::d_len[256] = {
	0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,
	0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,
	0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,
	0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,
	0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,0x04,
	0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,
	0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,
	0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,
	0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,
	0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,
	0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,
	0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,0x06,
	0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,
	0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,
	0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,0x07,
	0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08,0x08};

// --------------------------------------------------------------------------
// LZO1X decompression (the data of compressed entries; xrCore/rt_compressor.cpp)
// Bounds-checked: corrupt input is an error, never a read/write out of range.

static bytes lzo1x_decompress(const u8* in, size_t in_len, size_t out_len) {
	bytes out(out_len);
	size_t ip = 0, op = 0, t;
	int64_t m;  // match source, as an index into out
	auto need_in = [&](size_t n) { if (in_len - ip < n) fail("LZO: input overrun"); };
	auto need_out = [&](size_t n) { if (out_len - op < n) fail("LZO: output overrun"); };
	auto copy_lit = [&](size_t n) { need_in(n); need_out(n); memcpy(&out[op], in + ip, n); op += n; ip += n; };
	auto copy_match = [&](size_t n) {
		if (m < 0 || m >= (int64_t)op) fail("LZO: lookbehind overrun");
		need_out(n);
		for (size_t s = (size_t)m; n--;) out[op++] = out[s++];
	};
	auto run = [&](size_t base) { size_t v = 0; need_in(1); while (in[ip] == 0) { v += 255; ++ip; need_in(1); } return v + base + in[ip++]; };

	need_in(1);
	enum { LOOP, FIRST_LITERAL_RUN, MATCH, MATCH_NEXT } state = LOOP;
	if (in[ip] > 17) {
		t = in[ip++] - 17u;
		if (t < 4) state = MATCH_NEXT;
		else { copy_lit(t); state = FIRST_LITERAL_RUN; }
	}
	for (;;) {
		if (state == LOOP) {
			need_in(1);
			t = in[ip++];
			if (t >= 16) state = MATCH;
			else {
				if (t == 0) t = run(15);
				copy_lit(t + 3);
				state = FIRST_LITERAL_RUN;
			}
		}
		if (state == FIRST_LITERAL_RUN) {
			need_in(1);
			t = in[ip++];
			if (t < 16) {
				need_in(1);
				m = (int64_t)op - (1 + 0x0800) - (int64_t)(t >> 2) - ((int64_t)in[ip++] << 2);
				copy_match(3);
				t = in[ip - 2] & 3;
				if (t == 0) { state = LOOP; continue; }
				state = MATCH_NEXT;
			} else state = MATCH;
		}
		for (;;) {
			if (state == MATCH) {
				if (t >= 64) {
					need_in(1);
					m = (int64_t)op - 1 - (int64_t)((t >> 2) & 7) - ((int64_t)in[ip++] << 3);
					t = (t >> 5) - 1;
					copy_match(t + 2);
				} else if (t >= 32) {
					t &= 31;
					if (t == 0) t = run(31);
					need_in(2);
					m = (int64_t)op - 1 - (in[ip] >> 2) - ((int64_t)in[ip + 1] << 6);
					ip += 2;
					copy_match(t + 2);
				} else if (t >= 16) {
					m = (int64_t)op - ((int64_t)(t & 8) << 11);
					t &= 7;
					if (t == 0) t = run(7);
					need_in(2);
					m -= (in[ip] >> 2) + ((int64_t)in[ip + 1] << 6);
					ip += 2;
					if (m == (int64_t)op) {  // end of stream
						if (op != out_len) fail("LZO: output shorter than expected");
						return out;
					}
					m -= 0x4000;
					copy_match(t + 2);
				} else {
					need_in(1);
					m = (int64_t)op - 1 - (int64_t)(t >> 2) - ((int64_t)in[ip++] << 2);
					copy_match(2);
				}
				t = in[ip - 2] & 3;
				if (t == 0) break;
			}
			// MATCH_NEXT: 1 to 3 literals after a match
			copy_lit(t);
			need_in(1);
			t = in[ip++];
			state = MATCH;
		}
		state = LOOP;
	}
}

// --------------------------------------------------------------------------
// Archives

struct Entry {
	std::string name;  // as stored: '\' separators, folders end with '\'
	u32 size_real = 0, size_compressed = 0, crc = 0, offset = 0;
	bool is_dir() const { return !name.empty() && name.back() == '\\'; }
};

struct Archive {
	fs::path path;
	u64 size = 0;
	std::string key = "none";  // the table's key: ww, ru or none
	bool table_compressed = true;
	std::vector<Entry> entries;
};

static const u32 CHUNK_DATA = 0, CHUNK_HEADER = 1, COMPRESS_MARK = 0x80000000u;

static bool parse_table(const bytes& t, u64 archive_size, std::vector<Entry>* out) {
	if (t.empty()) return false;
	std::vector<Entry> v;
	size_t pos = 0;
	while (pos < t.size()) {
		if (t.size() - pos < 2) return false;
		u32 n = rd16(&t[pos]);
		pos += 2;
		if (n <= 16 || n >= 520 + 16 || t.size() - pos < n) return false;
		const u8* e = &t[pos];
		Entry x;
		x.size_real = rd32(e);
		x.size_compressed = rd32(e + 4);
		x.crc = rd32(e + 8);
		x.name.assign((const char*)e + 12, n - 16);
		x.offset = rd32(e + n - 4);
		for (unsigned char ch : x.name) if (ch < 0x20) return false;
		if (x.offset > archive_size || x.size_compressed > archive_size - x.offset) return false;
		v.push_back(std::move(x));
		pos += n;
	}
	if (out) *out = std::move(v);
	return true;
}

static Archive open_archive(const fs::path& p) {
	Archive a;
	a.path = p;
	File f(p, "rb");
	a.size = f.size();
	u64 pos = 0;
	bytes raw;
	u32 type = 0;
	bool found = false;
	while (pos + 8 <= a.size) {
		u8 h[8];
		f.seek(pos);
		f.read(h, 8);
		type = rd32(h);
		u32 sz = rd32(h + 4);
		if (pos + 8 + sz > a.size) fail(p.string() + ": truncated chunk at offset " + std::to_string(pos));
		if ((type & ~COMPRESS_MARK) == CHUNK_HEADER) {
			raw.resize(sz);
			f.read(raw.data(), sz);
			found = true;
			break;
		}
		pos += 8 + (u64)sz;
	}
	if (!found) fail(p.string() + ": no file table (chunk 1): not an X-Ray archive?");
	a.table_compressed = (type & COMPRESS_MARK) != 0;
	if (!a.table_compressed) {
		if (!parse_table(raw, a.size, &a.entries)) fail(p.string() + ": invalid file table");
		return a;
	}
	// Same order as the engine: the known keys, then no key
	std::vector<std::pair<std::string, bytes>> candidates;
	for (const Key& k : KEYS) candidates.emplace_back(k.name, descramble(k, raw));
	candidates.emplace_back("none", raw);
	LzHuf lz;
	for (auto& c : candidates) {
		if (c.second.size() < 4) continue;
		u32 claimed = rd32(c.second.data());
		if (!claimed || claimed > 128u * 1024 * 1024 || (u64)claimed > (u64)c.second.size() * 64) continue;
		bytes t = lz.decode(c.second.data(), c.second.size());
		if (parse_table(t, a.size, &a.entries)) { a.key = c.first; return a; }
	}
	fail(p.string() + ": the file table can't be decoded with any known key (unknown edition, or not a Shadow of Chernobyl archive)");
}

static bytes read_entry(File& f, const Entry& e) {
	bytes d(e.size_compressed);
	f.seek(e.offset);
	f.read(d.data(), d.size());
	if (e.size_real == e.size_compressed) return d;
	return lzo1x_decompress(d.data(), d.size(), e.size_real);
}

// Archive name ("a\b\c.ltx") -> safe relative path; refuses anything that could escape the output folder
static fs::path safe_relative(const std::string& name) {
	fs::path rel;
	size_t start = 0;
	std::string s = name;
	std::replace(s.begin(), s.end(), '/', '\\');
	while (start <= s.size()) {
		size_t end = s.find('\\', start);
		if (end == std::string::npos) end = s.size();
		std::string part = s.substr(start, end - start);
		if (!part.empty()) {
			if (part == "." || part == ".." || part.find(':') != std::string::npos)
				fail("unsafe name in archive, refused: " + name);
			rel /= part;
		}
		start = end + 1;
	}
	if (rel.empty()) fail("empty name in archive");
	return rel;
}

// Relative path on disk -> archive name: lower case, '\' separators
static std::string archive_name(const fs::path& rel) {
	std::string s;
	for (auto& part : rel) {
		std::string p = part.string();
		if (p.empty() || p == "." || p == "..") fail("invalid path: " + rel.string());
		if (!s.empty()) s += '\\';
		s += p;
	}
	for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	if (s.size() + 16 >= 520 + 16 || s.size() > 250) fail("name too long for the engine: " + s);
	return s;
}

// --------------------------------------------------------------------------
// Writing

struct Source {  // one file of a new archive
	std::string name;
	enum { DISK, ARCHIVE } kind = DISK;
	fs::path disk;            // DISK
	const Archive* from = nullptr;  // ARCHIVE: copied as is (still compressed if it was)
	Entry entry;
};

static const Key* key_by_name(const std::string& k) {
	if (k == "none") return nullptr;
	for (const Key& x : KEYS) if (k == x.name) return &x;
	fail("unknown key '" + k + "' (ww, ru or none)");
}

static void write_archive(const fs::path& out, std::map<std::string, Source>& files, const std::string& key, bool quiet) {
	fs::path tmp = out;
	tmp += ".tmp";
	std::vector<Entry> table;
	{
		File f(tmp, "wb");
		u8 h[8] = {0};
		f.write(h, 8);  // chunk 0 header, written at the end
		u64 pos = 8;
		std::map<std::string, std::unique_ptr<File>> readers;
		// identical files share their data, as in the original archives
		std::map<std::tuple<u32, u32, u32, u64>, u32> written;  // crc, sizes, FNV-1a 64 -> offset
		for (auto& [name, src] : files) {
			Entry e;
			e.name = name;
			bytes d;
			if (src.kind == Source::DISK) {
				d = read_file(src.disk);
				e.size_real = e.size_compressed = (u32)d.size();
				e.crc = crc32(d.data(), d.size());
			} else {
				auto& r = readers[src.from->path.string()];
				if (!r) r = std::make_unique<File>(src.from->path, "rb");
				d.resize(src.entry.size_compressed);
				r->seek(src.entry.offset);
				r->read(d.data(), d.size());
				e.size_real = src.entry.size_real;
				e.size_compressed = src.entry.size_compressed;
				e.crc = src.entry.crc;
			}
			u64 fnv = 1469598103934665603ull;
			for (u8 b : d) fnv = (fnv ^ b) * 1099511628211ull;
			auto id = std::make_tuple(e.crc, e.size_real, e.size_compressed, fnv);
			auto same = written.find(id);
			if (same != written.end() && !d.empty()) e.offset = same->second;
			else {
				if (pos + d.size() > 0xFFFFFFF0ull) fail("archive over 4 GiB: split the files into several archives");
				e.offset = (u32)pos;
				f.write(d.data(), d.size());
				pos += d.size();
				written[id] = e.offset;
			}
			table.push_back(e);
			if (!quiet) printf("  %s\n", name.c_str());
		}
		// folders, as the original archives have them
		std::set<std::string> dirs;
		for (auto& [name, src] : files)
			for (size_t i = name.find('\\'); i != std::string::npos; i = name.find('\\', i + 1)) dirs.insert(name.substr(0, i + 1));
		std::vector<Entry> all;
		for (auto& d : dirs) { Entry e; e.name = d; all.push_back(e); }
		all.insert(all.end(), table.begin(), table.end());

		bytes t;
		for (auto& e : all) {
			put16(t, (u16)(e.name.size() + 16));
			put32(t, e.size_real);
			put32(t, e.size_compressed);
			put32(t, e.crc);
			t.insert(t.end(), e.name.begin(), e.name.end());
			put32(t, e.offset);
		}
		LzHuf lz;
		bytes packed = lz.encode(t.data(), t.size());
		if (const Key* k = key_by_name(key)) packed = scramble(*k, packed);
		bytes ch;
		put32(ch, CHUNK_HEADER | COMPRESS_MARK);
		put32(ch, (u32)packed.size());
		f.write(ch.data(), ch.size());
		f.write(packed.data(), packed.size());
		bytes c0;
		put32(c0, CHUNK_DATA);
		put32(c0, (u32)(pos - 8));
		f.seek(0);
		f.write(c0.data(), c0.size());
		f.close();
	}
	// read it back before replacing anything
	Archive check = open_archive(tmp);
	size_t n = 0;
	for (auto& e : check.entries) n += !e.is_dir();
	if (n != files.size() || check.key != key) fail("internal error: " + tmp.string() + " does not read back as written (kept for inspection)");
	std::error_code ec;
	fs::rename(tmp, out, ec);
	if (ec) { fs::remove(out); fs::rename(tmp, out); }
}

// Files of a folder, by archive name
static void collect(const fs::path& dir, const std::string& prefix, std::map<std::string, Source>& files) {
	if (!fs::is_directory(dir)) fail(dir.string() + " is not a folder");
	for (auto it = fs::recursive_directory_iterator(dir); it != fs::recursive_directory_iterator(); ++it) {
		if (!it->is_regular_file()) continue;
		fs::path rel = fs::relative(it->path(), dir);
		Source s;
		s.name = archive_name(fs::path(prefix) / rel);
		s.disk = it->path();
		files[s.name] = s;
	}
}

// --------------------------------------------------------------------------
// Commands

static bool glob_match(const char* p, const char* s) {  // '*' and '?', case-insensitive, '/' == '\'
	auto eq = [](char a, char b) {
		if (a == '/') a = '\\';
		if (b == '/') b = '\\';
		return tolower((unsigned char)a) == tolower((unsigned char)b);
	};
	const char *star = nullptr, *ss = nullptr;
	while (*s) {
		if (*p == '*') { star = p++; ss = s; }
		else if (*p == '?' || eq(*p, *s)) { ++p; ++s; }
		else if (star) { p = star + 1; s = ++ss; }
		else return false;
	}
	while (*p == '*') ++p;
	return !*p;
}

static bool selected(const std::string& name, const std::vector<std::string>& patterns) {
	if (patterns.empty()) return true;
	for (auto& p : patterns) if (glob_match(p.c_str(), name.c_str())) return true;
	return false;
}

static void usage() {
	puts(
"xrdb: X-Ray archives (.db0-.dbd, .xdb) of S.T.A.L.K.E.R.: Shadow of Chernobyl\n"
"\n"
"  xrdb list    ARCHIVE...                       files of the archives\n"
"  xrdb info    ARCHIVE...                       edition key, file count, sizes\n"
"  xrdb extract ARCHIVE... -o DIR [-f PATTERN]   extract (later archives win, like the game)\n"
"  xrdb verify  ARCHIVE...                       check every file against its CRC\n"
"  xrdb pack    DIR -o ARCHIVE [--key K]         new archive from a folder (DIR = what goes in gamedata\\)\n"
"  xrdb add     ARCHIVE PATH... [--as NAME] [--prefix P] [--key K]\n"
"                                                add or replace files (a folder adds its contents)\n"
"  xrdb remove  ARCHIVE PATTERN... [--key K]     remove files\n"
"\n"
"  -f PATTERN  only names matching it ('*', '?'; e.g. -f 'config/*' -f '*.script'); repeatable\n"
"  --key K     how to scramble the file table: ww (worldwide: Steam, GOG, 1.0004+), ru (Russian\n"
"              edition) or none. pack: ww; add/remove: the archive's own key\n"
"  --as NAME   name in the archive of the one file given (e.g. config\\system.ltx)\n"
"  --prefix P  folder in the archive to put the given files/folders under (e.g. config\\weapons)\n"
"  -q          quiet\n"
"\n"
"Names are relative to gamedata\\ and lower case. Data is stored uncompressed (the engine reads\n"
"both); files copied from an existing archive keep their compression. An archive is always\n"
"written to a temporary file, read back, then renamed: a failure never leaves a broken archive.");
}

int main(int argc, char** argv) {
	try {
		if (argc < 2) { usage(); return 1; }
		std::string cmd = argv[1];
		std::vector<std::string> pos, patterns;
		std::string out, key, as, prefix;
		bool quiet = false;
		for (int i = 2; i < argc; ++i) {
			std::string a = argv[i];
			auto val = [&]() -> std::string { if (i + 1 >= argc) fail(a + " needs a value"); return argv[++i]; };
			if (a == "-o") out = val();
			else if (a == "-f") patterns.push_back(val());
			else if (a == "--key") key = val();
			else if (a == "--as") as = val();
			else if (a == "--prefix") prefix = val();
			else if (a == "-q") quiet = true;
			else if (a == "-h" || a == "--help") { usage(); return 0; }
			else if (a.size() > 1 && a[0] == '-') fail("unknown option " + a);
			else pos.push_back(a);
		}
		if (cmd == "-h" || cmd == "--help" || cmd == "help") { usage(); return 0; }

		if (cmd == "list" || cmd == "info" || cmd == "verify") {
			if (pos.empty()) fail("no archive given");
			int bad = 0;
			for (auto& p : pos) {
				Archive a = open_archive(p);
				size_t files = 0, compressed = 0; u64 real = 0;
				for (auto& e : a.entries) if (!e.is_dir()) { ++files; real += e.size_real; compressed += e.size_real != e.size_compressed; }
				if (cmd == "info") {
					printf("%s: key %s, %zu files (%zu compressed), %llu bytes unpacked\n", p.c_str(), a.key.c_str(), files, compressed, (unsigned long long)real);
				} else if (cmd == "list") {
					if (pos.size() > 1) printf("%s:\n", p.c_str());
					for (auto& e : a.entries)
						if (!e.is_dir() && selected(e.name, patterns))
							printf("%10u %10u %08x  %s\n", e.size_real, e.size_compressed, e.crc, e.name.c_str());
				} else {
					File f(a.path, "rb");
					size_t ok = 0;
					for (auto& e : a.entries) {
						if (e.is_dir() || !selected(e.name, patterns)) continue;
						try {
							bytes d = read_entry(f, e);
							if (crc32(d.data(), d.size()) != e.crc) { printf("CRC MISMATCH  %s\n", e.name.c_str()); ++bad; }
							else ++ok;
						} catch (std::exception& x) { printf("ERROR %s: %s\n", e.name.c_str(), x.what()); ++bad; }
					}
					printf("%s: key %s, %zu files OK\n", p.c_str(), a.key.c_str(), ok);
				}
			}
			return bad ? 2 : 0;
		}

		if (cmd == "extract") {
			if (pos.empty()) fail("no archive given");
			if (out.empty()) fail("extract needs -o DIR");
			// like the engine: archives in name order, a later one replaces a file of an earlier one
			std::sort(pos.begin(), pos.end(), [](const std::string& x, const std::string& y) {
				std::string a = fs::path(x).filename().string(), b = fs::path(y).filename().string();
				std::transform(a.begin(), a.end(), a.begin(), ::tolower);
				std::transform(b.begin(), b.end(), b.begin(), ::tolower);
				return a < b;
			});
			size_t n = 0;
			for (auto& p : pos) {
				Archive a = open_archive(p);
				File f(a.path, "rb");
				if (!quiet) printf("%s (key %s)\n", p.c_str(), a.key.c_str());
				for (auto& e : a.entries) {
					if (!selected(e.name, patterns)) continue;
					fs::path dst = fs::path(out) / safe_relative(e.name);
					if (e.is_dir()) { fs::create_directories(dst); continue; }
					bytes d = read_entry(f, e);
					if (crc32(d.data(), d.size()) != e.crc) fprintf(stderr, "warning: CRC mismatch: %s\n", e.name.c_str());
					fs::create_directories(dst.parent_path());
					File o(dst, "wb");
					o.write(d.data(), d.size());
					o.close();
					++n;
				}
			}
			if (!quiet) printf("%zu files extracted to %s\n", n, out.c_str());
			return 0;
		}

		if (cmd == "pack") {
			if (pos.size() != 1) fail("pack takes one folder");
			if (out.empty()) fail("pack needs -o ARCHIVE");
			std::map<std::string, Source> files;
			collect(pos[0], prefix, files);
			if (files.empty()) fail("no files in " + pos[0]);
			if (key.empty()) key = "ww";
			key_by_name(key);
			write_archive(out, files, key, quiet);
			printf("%s: %zu files, key %s\n", out.c_str(), files.size(), key.c_str());
			return 0;
		}

		if (cmd == "add" || cmd == "remove") {
			if (pos.size() < 2) fail(cmd + " needs an archive and at least one " + (cmd == "add" ? "file" : "pattern"));
			Archive a = open_archive(pos[0]);
			if (key.empty()) key = a.key;
			key_by_name(key);
			std::map<std::string, Source> files;
			for (auto& e : a.entries)
				if (!e.is_dir()) { Source s; s.name = e.name; s.kind = Source::ARCHIVE; s.from = &a; s.entry = e; files[e.name] = s; }
			size_t changed = 0;
			if (cmd == "add") {
				if (!as.empty() && (pos.size() != 2 || !fs::is_regular_file(pos[1]))) fail("--as takes exactly one file");
				for (size_t i = 1; i < pos.size(); ++i) {
					fs::path p = pos[i];
					std::map<std::string, Source> add;
					if (fs::is_directory(p)) collect(p, prefix, add);
					else if (fs::is_regular_file(p)) {
						Source s;
						s.disk = p;
						std::string n = as;
						std::replace(n.begin(), n.end(), '/', '\\');
						s.name = !as.empty() ? archive_name(safe_relative(n)) : archive_name(fs::path(prefix) / p.filename());
						add[s.name] = s;
					} else fail(p.string() + ": no such file or folder");
					for (auto& [n, s] : add) {
						if (!quiet) printf("%s %s\n", files.count(n) ? "replace" : "add    ", n.c_str());
						files[n] = s;
						++changed;
					}
				}
			} else {
				std::vector<std::string> pats(pos.begin() + 1, pos.end());
				for (auto it = files.begin(); it != files.end();)
					if (selected(it->first, pats)) { if (!quiet) printf("remove %s\n", it->first.c_str()); it = files.erase(it); ++changed; }
					else ++it;
				if (!changed) fail("no file matches");
			}
			write_archive(pos[0], files, key, true);
			printf("%s: %zu files, key %s (%zu changed)\n", pos[0].c_str(), files.size(), key.c_str(), changed);
			return 0;
		}

		fail("unknown command '" + cmd + "' (xrdb --help)");
	} catch (std::exception& e) {
		fprintf(stderr, "xrdb: %s\n", e.what());
		return 1;
	}
}
