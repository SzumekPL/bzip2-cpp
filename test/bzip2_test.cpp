#undef NDEBUG // keep asserts in Release builds
#define BZ2_bzDecompressInit spiedDecompressInit // the wrapper calls this one, defined below
#include <bzlib.hpp>
#undef BZ2_bzDecompressInit

#include <algorithm>
#include <cassert>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#ifdef _MSC_VER
#include <crtdbg.h>
#include <cstdlib>
#endif
#ifndef _WIN32
#include <sys/mman.h>
#endif

// The wrapper must behave exactly like the C API, above all on bad input. libbzip2 does not use
// errno, so the BZ_* return code (and the bytes written) is all there is to compare: every error
// must carry the C code in bz::category(), with that code's message.
// Deliberate differences (fixes):
//  1. compress() of an empty span with a NULL data(): C rejects a NULL source with BZ_PARAM_ERROR
//     even when its length is 0; the wrapper compresses the empty input.
//  2. compress() of more than UINT_MAX bytes: C's unsigned length wraps and it silently compresses
//     the remainder; the wrapper returns BZ_PARAM_ERROR.
//  3. Streaming in/out over UINT_MAX bytes: used up to UINT_MAX instead of wrapping, the same as C
//     given UINT_MAX. So decompress() takes input of any size. Flush and Finish refuse such input with
//     BZ_PARAM_ERROR: cut to UINT_MAX, C could end the stream and the rest would be lost silently.
//  4. Decompressor after an error: C resumes its state machine and can overrun memory (bzip2 1.0.8
//     decompress.c, selector loop); the wrapper frees the stream and returns BZ_PARAM_ERROR.
//     The test never makes that C call.
//  5. decompress() reads every stream, as `bzip2 -d` does; C's BZ2_bzBuffToBuffDecompress stops
//     after the first. It is compared with cDecompressAll, a raw C loop over the streams.
//  6. No verbosity (always 0: above 0 C only prints debug text to stderr) and small is a bool, so
//     the values C rejects with BZ_PARAM_ERROR (verbosity 5, small 2) cannot be passed.
//  7. The compress action is bz::Action, so the values C rejects (-1, 3) need a cast; cast ones still
//     behave as in C.
//  8. On Windows the header sets NOMINMAX before bzlib.h pulls in <windows.h>: std::min(a, b) works.

static_assert(std::max(1, 2) == 2); // fix 8: does not compile if max is still a macro

static_assert(int(bz::errc::sequence_error) == BZ_SEQUENCE_ERROR && int(bz::errc::param_error) == BZ_PARAM_ERROR &&
              int(bz::errc::mem_error) == BZ_MEM_ERROR && int(bz::errc::data_error) == BZ_DATA_ERROR &&
              int(bz::errc::data_error_magic) == BZ_DATA_ERROR_MAGIC && int(bz::errc::io_error) == BZ_IO_ERROR &&
              int(bz::errc::unexpected_eof) == BZ_UNEXPECTED_EOF && int(bz::errc::outbuff_full) == BZ_OUTBUFF_FULL &&
              int(bz::errc::config_error) == BZ_CONFIG_ERROR);

// lessMemory changes no result, only memory and time, so the test looks at what reaches C as `small`.
extern "C" {
BZ_EXTERN int BZ_API(BZ2_bzDecompressInit)(bz_stream*, int, int);
static int lastSmall = -1;
int BZ_API(spiedDecompressInit)(bz_stream* s, int verbosity, int less)
{
    lastSmall = less;
    return BZ2_bzDecompressInit(s, verbosity, less);
}
}

namespace {

using Bytes = std::vector<std::uint8_t>;

int compared = 0, errors = 0;
const std::uint8_t kNone = 0;
constexpr std::uint8_t kFill = 0xEE; // output buffers start with this, one guard byte past the room

char* chars(const std::uint8_t* p) { return const_cast<char*>(reinterpret_cast<const char*>(p)); }
// C gets a real pointer even for empty input; the wrapper gets the span as it is (fix 1).
char* cIn(bz::span<const std::uint8_t> s) { return chars(s.empty() ? &kNone : s.data()); }

Bytes bytes(std::string_view s) { return Bytes(s.begin(), s.end()); }

Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes all;
    for (const Bytes& p : parts)
        all.insert(all.end(), p.begin(), p.end());
    return all;
}

Bytes pseudoRandom(std::size_t n, std::uint32_t seed)
{
    Bytes v(n);
    for (auto& b : v) {
        seed = seed * 1664525u + 1013904223u;
        b = static_cast<std::uint8_t>(seed >> 24);
    }
    return v;
}

std::size_t bound(std::size_t n) { return n + n / 100 + 600; } // bzip2 manual, BZ2_bzBuffToBuffCompress

// The wrapper's error is exactly the C return code, in the bzip2 category, with its message.
bool is(const bz::Error& e, int raw) { return e.code == std::error_code(raw, bz::category()) && e.message == e.code.message(); }

Bytes compressed(const Bytes& src, int blockSize = 9)
{
    Bytes out(bound(src.size()));
    unsigned n = static_cast<unsigned>(out.size());
    const int r = BZ2_bzBuffToBuffCompress(chars(out.data()), &n, cIn(src), static_cast<unsigned>(src.size()),
                                           blockSize, 0, 0);
    assert(r == BZ_OK);
    out.resize(n);
    return out;
}

void sameCompress(const Bytes& src, int blockSize, int workFactor)
{
    ++compared;
    Bytes a(bound(src.size()));
    unsigned n = static_cast<unsigned>(a.size());
    const int raw = BZ2_bzBuffToBuffCompress(chars(a.data()), &n, cIn(src), static_cast<unsigned>(src.size()),
                                             blockSize, 0, workFactor);
    const auto ours = bz::compress(src, blockSize, workFactor);
    if (raw != BZ_OK) {
        ++errors;
        assert(!ours && is(ours.error(), raw));
        return;
    }
    a.resize(n);
    assert(ours && *ours == a);
}

// What `bzip2 -d` does (bzip2.c uncompressStream), in raw C: one BZ2_bzDecompress per stream with
// all the input and maxSize + 1 bytes of room. After the first stream, BZ_DATA_ERROR_MAGIC is
// trailing garbage and ends the output. More than maxSize bytes is BZ_OUTBUFF_FULL.
// Returns BZ_OK (out holds the result) or the error.
int cDecompressAll(const Bytes& src, std::size_t maxSize, bool small, Bytes& out)
{
    out.assign(maxSize + 1, kFill);
    std::size_t in = 0, used = 0;
    for (bool first = true; first || in < src.size(); first = false) {
        bz_stream s{};
        int r = BZ2_bzDecompressInit(&s, 0, small);
        assert(r == BZ_OK);
        s.next_in = cIn(bz::span<const std::uint8_t>(src).subspan(in));
        s.avail_in = static_cast<unsigned>(src.size() - in);
        s.next_out = chars(out.data() + used);
        s.avail_out = static_cast<unsigned>(out.size() - used);
        r = BZ2_bzDecompress(&s);
        in = src.size() - s.avail_in;
        used = out.size() - s.avail_out;
        BZ2_bzDecompressEnd(&s);
        if (r == BZ_DATA_ERROR_MAGIC && !first)
            break;
        if (r < 0)
            return r;
        if (used > maxSize)
            return BZ_OUTBUFF_FULL;
        if (r == BZ_OK) // stopped with room left: the input ran out
            return BZ_UNEXPECTED_EOF;
    }
    out.resize(used);
    return BZ_OK;
}

void sameDecompress(const Bytes& src, std::size_t maxSize, bool small)
{
    ++compared;
    Bytes want;
    const int raw = cDecompressAll(src, maxSize, small, want);
    lastSmall = -1;
    const auto ours = bz::decompress(src, maxSize, small);
    assert(lastSmall == int(small));
    if (raw != BZ_OK) {
        ++errors;
        assert(!ours && is(ours.error(), raw));
        return;
    }
    assert(ours && *ours == want);
}

// What one streaming call did on the C side.
struct Did {
    int code;
    std::size_t read, written;
};

// The same streaming call on a raw bz_stream and through the wrapper: same code, counts and bytes.
// Appends the bytes written to out.
template <class RawCall, class OursCall>
Did sameStep(bz_stream& raw, RawCall rawCall, OursCall oursCall, bz::span<const std::uint8_t> in,
             std::size_t room, Bytes& out)
{
    ++compared;
    Bytes a(room + 1, kFill), b(room + 1, kFill);
    raw.next_in = cIn(in);
    raw.avail_in = static_cast<unsigned>(in.size());
    raw.next_out = chars(a.data());
    raw.avail_out = static_cast<unsigned>(room);
    const int r = rawCall(&raw);
    const bz::Result<bz::Step> o = oursCall(in, bz::span<std::uint8_t>(b.data(), room));
    assert(a == b && a.back() == kFill);
    if (r < 0) {
        ++errors;
        assert(!o && is(o.error(), r));
        return {r, 0, 0};
    }
    const Did d{r, in.size() - raw.avail_in, room - raw.avail_out};
    assert(o && o->code == r && o->read == d.read && o->written == d.written);
    out.insert(out.end(), a.begin(), a.begin() + static_cast<std::ptrdiff_t>(d.written));
    return d;
}

// Streaming compression side by side: `src` in pieces of inStep bytes, `room` bytes of output per
// call, BZ_RUN until all input is read, then BZ_FINISH until BZ_STREAM_END. Returns the output.
Bytes sameStreamCompress(const Bytes& src, int blockSize, int workFactor, std::size_t inStep, std::size_t room)
{
    bz_stream raw{};
    const int init = BZ2_bzCompressInit(&raw, blockSize, 0, workFactor);
    auto ours = bz::Compressor::create(blockSize, workFactor);
    ++compared;
    if (init != BZ_OK) {
        ++errors;
        assert(!ours && is(ours.error(), init));
        return {};
    }
    assert(ours);
    auto call = [&](bz::span<const std::uint8_t> in, bz::Action action, Bytes& out) {
        return sameStep(raw, [action](bz_stream* s) { return BZ2_bzCompress(s, static_cast<int>(action)); },
                        [&](auto i, auto o) { return ours->compress(i, o, action); }, in, room, out);
    };
    Bytes out;
    bz::span<const std::uint8_t> rest(src);
    while (!rest.empty()) {
        const Did d = call(rest.first(std::min<std::size_t>(inStep, rest.size())), bz::Action::Run, out);
        assert(d.code == BZ_RUN_OK);
        rest = rest.subspan(d.read);
    }
    for (Did d{}; d.code != BZ_STREAM_END;) {
        d = call({}, bz::Action::Finish, out);
        assert(d.code == BZ_FINISH_OK || d.code == BZ_STREAM_END);
    }
    Bytes none;
    assert(call({}, bz::Action::Finish, none).code == BZ_SEQUENCE_ERROR); // after the end, as in C
    assert(call(src, bz::Action::Run, none).code == BZ_SEQUENCE_ERROR);
    BZ2_bzCompressEnd(&raw);
    return out;
}

// Streaming decompression of one stream side by side, like sameStreamCompress. Stops at
// BZ_STREAM_END, an error, or when a call can do nothing more (input used up or no room).
// Returns the last C code.
int sameStreamDecompress(const Bytes& src, bool small, std::size_t inStep, std::size_t room, Bytes& out)
{
    bz_stream raw{};
    const int init = BZ2_bzDecompressInit(&raw, 0, small);
    auto ours = bz::Decompressor::create(small);
    assert(init == BZ_OK && ours);
    auto call = [&](bz::span<const std::uint8_t> in, Bytes& o) {
        return sameStep(raw, BZ2_bzDecompress, [&](auto i, auto ob) { return ours->decompress(i, ob); }, in, room, o);
    };
    bz::span<const std::uint8_t> rest(src);
    Did d{};
    do {
        d = call(rest.first(std::min<std::size_t>(inStep, rest.size())), out);
        rest = rest.subspan(d.read);
    } while (d.code == BZ_OK && (d.read || d.written));
    Bytes none(room);
    if (d.code < 0) // fix 4
        assert(is(ours->decompress(rest, none).error(), BZ_PARAM_ERROR));
    else
        call(rest, none); // one more call after the end or a stall: whatever C says
    BZ2_bzDecompressEnd(&raw);
    return d.code;
}

// Zero-filled memory that the OS backs with RAM only where it is touched; nullptr if it cannot.
std::uint8_t* hugeZeros(std::size_t size)
{
#ifdef _WIN32
    return static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : static_cast<std::uint8_t*>(p);
#endif
}

void freeHuge(std::uint8_t* p, [[maybe_unused]] std::size_t size)
{
#ifdef _WIN32
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, size);
#endif
}

// Text goes in without a cast and gives what C gives for the same bytes.
void testText()
{
    using bz::Input;
    const std::string text = "plain text, plain text";
    const Bytes data = bytes(text);
    const char literal[] = "plain text, plain text"; // its NUL is not data
    const Bytes packed = compressed(data);
    for (const Input in : {Input(text), Input(std::string_view(text)), Input(literal), Input(data),
                           Input(bz::span<const std::uint8_t>(data))}) {
        assert(in.size() == text.size());
        assert(bz::orThrow(bz::compress(in)) == packed);
    }
    assert(bz::orThrow(bz::compress("plain text, plain text")) == packed);

    // What a span parameter took before still goes in: {ptr, size} and {first, last}.
    assert(bz::orThrow(bz::compress({data.data(), data.size()})) == packed);
    assert(bz::orThrow(bz::compress({data.begin(), data.end()})) == packed);
    assert(bz::orThrow(bz::compress({data.data(), 0})) == compressed({}));

    Bytes buf(1000);
    auto c = bz::orThrow(bz::Compressor::create());
    bz::Step s = bz::orThrow(c.compress(text, buf, bz::Action::Finish));
    assert(s.code == BZ_STREAM_END && s.read == text.size() && Bytes(buf.data(), buf.data() + s.written) == packed);
    auto d = bz::orThrow(bz::Decompressor::create());
    s = bz::orThrow(d.decompress(std::string(bz::asText(packed)), buf));
    assert(s.code == BZ_STREAM_END && s.read == packed.size() && Bytes(buf.data(), buf.data() + s.written) == data);
    const Bytes back = bz::orThrow(bz::decompress(bz::asText(packed), text.size()));
    assert(std::string(bz::asText(back)) == text && bz::asText(Bytes()).empty());

    const std::string zeros("a\0b", 3); // a NUL inside is data
    assert(Input(zeros).size() == 3 && Input(std::string()).empty() && Input().empty());
    assert(bz::orThrow(bz::compress(zeros)) == compressed({'a', 0, 'b'}));
    const struct {
        char text[3], after[2];
    } noNul = {{'a', 'b', 'c'}, {'d', '\0'}};
    assert(Input(noNul.text).size() == 3); // not read past its end
    assert(Input("a\0b").size() == 3 && Input("a\0").size() == 2 && Input("").empty()); // only the last NUL goes
    const Bytes none; // MSVC Debug: no look at the iterators of an empty vector
    assert(Input(none.begin(), none.end()).empty() && Input(none.begin(), none.size()).empty());
    static_assert(!std::is_constructible_v<Input, char*> && !std::is_constructible_v<Input, const char*> &&
                  !std::is_constructible_v<Input, std::nullptr_t>); // strlen on a buffer could read past its end
    static_assert(!std::is_constructible_v<Input, char (&)[8]> && std::is_constructible_v<Input, const char (&)[8]>);
    static_assert(!std::is_constructible_v<Input, std::vector<int>> && !std::is_constructible_v<Input, int>);
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif

    Bytes all256;
    for (int i = 0; i < 256; ++i)
        all256.push_back(static_cast<std::uint8_t>(i));
    const Bytes inputs[] = {
        {},                       // empty
        {0x00},                   // one byte
        bytes("hello"),           //
        all256,                   //
        Bytes(255, 'x'),          // the longest run one RLE entry holds (bzlib.c ADD_CHAR_TO_BLOCK)
        Bytes(256, 'x'),          // one over
        pseudoRandom(99981, 1),   // fills one blockSize100k=1 block (nblockMAX = 100000 - 19)
        pseudoRandom(99982, 2),   // one over: two blocks
        pseudoRandom(250000, 3),  // several blocks at blockSize100k=1
    };
    const int blockSizes[] = {INT_MIN, -1, 0, 1, 9, 10, INT_MAX};
    const int workFactors[] = {INT_MIN, -1, 0, 1, 250, 251, INT_MAX};

    // --- One-shot compress: every input x every parameter ---------------------------------------
    for (const Bytes& src : inputs) {
        assert(compressed(src, 1).size() <= bound(src.size()) && compressed(src, 9).size() <= bound(src.size()));
        for (int bs : blockSizes)
            for (int wf : workFactors)
                sameCompress(src, bs, wf);
    }

    // --- One-shot decompress: valid, cut, corrupt, foreign and multi-stream input ----------------
    std::vector<Bytes> streams;
    for (const Bytes& src : inputs) {
        streams.push_back(compressed(src, 9));
        streams.push_back(compressed(src, 1));
    }
    const Bytes text = bytes("hello hello hello, bzip2!");
    const Bytes z = compressed(text), big = compressed(inputs[7], 1), empty = compressed({});
    for (std::size_t n = 0; n < z.size(); ++n) // every cut, including empty, "B", "BZ", "BZh"
        streams.emplace_back(z.begin(), z.begin() + static_cast<std::ptrdiff_t>(n));
    for (std::size_t n : {big.size() / 2, big.size() - 1})
        streams.emplace_back(big.begin(), big.begin() + static_cast<std::ptrdiff_t>(n));
    for (std::size_t i = 0; i < z.size(); ++i) // every byte corrupted, two ways
        for (int mask : {0x01, 0xFF}) {
            Bytes c = z;
            c[i] = static_cast<std::uint8_t>(c[i] ^ mask);
            streams.push_back(std::move(c));
        }
    Bytes mid = big;
    mid[mid.size() / 2] ^= 0x10; // corrupt the middle of a multi-block stream
    streams.push_back(mid);
    for (char digit : {'0', ':'}) { // block size digit one under '1' and one over '9'
        Bytes c = z;
        c[3] = static_cast<std::uint8_t>(digit);
        streams.push_back(std::move(c));
    }
    streams.push_back(bytes("BZh9"));                  // header only
    streams.push_back(bytes("PK\x03\x04 not bzip2"));  // foreign data
    // Several streams (fix 5) and what may follow the last one.
    const Bytes half(z.begin(), z.begin() + static_cast<std::ptrdiff_t>(z.size() / 2));
    streams.push_back(cat({z, z}));
    streams.push_back(cat({big, compressed(all256), empty, z})); // block sizes 1 and 9, an empty stream
    streams.push_back(cat({empty, empty}));
    streams.push_back(cat({z, bytes("junk")}));        // trailing garbage: ignored, as bzip2 -d does
    streams.push_back(cat({z, Bytes(16, 0)}));         // zero padding: ignored
    streams.push_back(cat({z, bytes("BZh0")}));        // a bad header: ignored
    streams.push_back(cat({z, bytes("B")}));           // a cut header: BZ_UNEXPECTED_EOF
    streams.push_back(cat({z, bytes("BZh")}));
    streams.push_back(cat({z, half}));                 // a cut second stream
    streams.push_back(cat({z, mid}));                  // a corrupt second stream
    streams.push_back(cat({bytes("junk"), z}));        // garbage first: BZ_DATA_ERROR_MAGIC

    constexpr std::size_t kBig = 1 << 20; // more than any output here
    std::vector<std::size_t> sizes;       // output size of each stream, 64 if it fails
    for (const Bytes& src : streams) {
        Bytes out;
        sizes.push_back(cDecompressAll(src, kBig, false, out) == BZ_OK ? out.size() : 64);
    }
    for (std::size_t i = 0; i < streams.size(); ++i) {
        const std::size_t size = sizes[i];
        for (std::size_t maxSize : {std::size_t{0}, size - (size > 0), size, size + 1, kBig})
            for (bool small : {false, true})
                sameDecompress(streams[i], maxSize, small);
    }

    std::printf("one-shot same as C API: %d cases (%d errors)\n", compared, errors);

    // --- Streaming: every input in pieces, small and large output room --------------------------
    for (const Bytes& src : inputs)
        for (std::size_t inStep : {std::size_t{1}, std::size_t{4093}, SIZE_MAX})
            for (std::size_t room : {std::size_t{1}, std::size_t{4093}, bound(src.size())}) {
                if (src.size() > 1000 && (inStep == 1 || room == 1))
                    continue; // a call per byte: slow and adds nothing over the small inputs
                for (int bs : {1, 9}) {
                    // Not always the bytes of one-shot compress(): BZ_RUN closes a full block before
                    // the last RLE run, BZ_FINISH squeezes it in (bzlib.c handle_compress).
                    const Bytes out = sameStreamCompress(src, bs, 0, inStep, room);
                    Bytes back;
                    assert(sameStreamDecompress(out, bs == 1, inStep, room, back) == BZ_STREAM_END);
                    assert(back == src);
                }
            }
    for (int bs : blockSizes) // bad parameters
        for (int wf : workFactors)
            sameStreamCompress(inputs[2], bs, wf, SIZE_MAX, 100);
    for (std::size_t i = 0; i < streams.size(); ++i) {
        Bytes out;
        for (bool small : {false, true})
            sameStreamDecompress(streams[i], small, SIZE_MAX, sizes[i] + 1, out);
        for (std::size_t inStep : {std::size_t{1}, std::size_t{7}})
            if (streams[i].size() < 1000)
                sameStreamDecompress(streams[i], false, inStep, 3, out);
    }

    // Misuse, side by side: bad actions, changing the input while flushing or finishing.
    {
        bz_stream raw{};
        assert(BZ2_bzCompressInit(&raw, 9, 0, 0) == BZ_OK);
        auto ours = bz::Compressor::create();
        assert(ours);
        Bytes out;
        auto call = [&](bz::span<const std::uint8_t> in, std::size_t room, bz::Action action) {
            return sameStep(raw, [action](bz_stream* s) { return BZ2_bzCompress(s, static_cast<int>(action)); },
                            [&](auto i, auto o) { return ours->compress(i, o, action); }, in, room, out)
                .code;
        };
        using bz::Action;
        const Bytes abc = bytes("abcdef");
        assert(call({}, 100, Action::Run) == BZ_PARAM_ERROR); // nothing to do
        for (int action : {INT_MIN, -1, 3, INT_MAX}) // fix 7: only through a cast
            assert(call(abc, 100, static_cast<Action>(action)) == BZ_PARAM_ERROR);
        assert(call(abc, 100, Action::Run) == BZ_RUN_OK);
        assert(call(abc, 1, Action::Flush) == BZ_FLUSH_OK);
        const bz::span<const std::uint8_t> two(abc.data(), 2);
        assert(call(two, 100, Action::Flush) == BZ_SEQUENCE_ERROR); // flush with different input
        assert(call({}, 100, Action::Run) == BZ_SEQUENCE_ERROR);    // run while flushing
        assert(call({}, 100, Action::Finish) == BZ_SEQUENCE_ERROR); // finish while flushing
        assert(call({}, 100, Action::Flush) == BZ_RUN_OK);          // flush done
        assert(call(abc, 0, Action::Finish) == BZ_FINISH_OK);       // reads, no room to write
        assert(call({}, 0, Action::Finish) == BZ_SEQUENCE_ERROR);   // no room: nothing to do
        assert(call(two, 100, Action::Finish) == BZ_SEQUENCE_ERROR);
        assert(call({}, 100, Action::Flush) == BZ_SEQUENCE_ERROR);  // flush while finishing
        assert(call({}, 1000, Action::Finish) == BZ_STREAM_END);
        BZ2_bzCompressEnd(&raw);
        auto back = bz::decompress(out, 100);
        assert(back && *back == bytes("abcdefabcdefabcdef")); // read by BZ_RUN, BZ_FLUSH and BZ_FINISH
    }

    // Moved-from objects act like C given a NULL stream.
    {
        auto c = bz::Compressor::create();
        auto d = bz::Decompressor::create();
        assert(c && d);
        bz::Compressor c2 = std::move(*c);
        bz::Decompressor d2 = std::move(*d);
        Bytes buf(100);
        assert(BZ2_bzCompress(nullptr, BZ_RUN) == BZ_PARAM_ERROR && BZ2_bzDecompress(nullptr) == BZ_PARAM_ERROR);
        assert(is(c->compress(z, buf, bz::Action::Run).error(), BZ_PARAM_ERROR));
        assert(is(d->decompress(z, buf).error(), BZ_PARAM_ERROR));
        assert(c2.compress(z, buf, bz::Action::Run) && d2.decompress(z, buf));
    }

    // Step::read stops at the end of the first stream; a new Decompressor reads the next one.
    {
        const Bytes twice = cat({z, z});
        Bytes buf(100);
        auto d = bz::Decompressor::create();
        auto s = d->decompress(twice, buf);
        assert(s && s->code == BZ_STREAM_END && s->read == z.size() && s->written == text.size());
        auto d2 = bz::Decompressor::create();
        s = d2->decompress(bz::span<const std::uint8_t>(twice).subspan(z.size()), buf);
        assert(s && s->code == BZ_STREAM_END && s->read == z.size());
    }

    std::printf("all same as C API: %d cases (%d errors)\n", compared, errors);

    // --- Fix 1: empty span with NULL data(). C says BZ_PARAM_ERROR; the wrapper compresses it -----
    {
        unsigned n = 100;
        Bytes buf(100);
        assert(BZ2_bzBuffToBuffCompress(chars(buf.data()), &n, nullptr, 0, 9, 0, 0) == BZ_PARAM_ERROR);
        auto c = bz::compress(bz::span<const std::uint8_t>{});
        assert(c && *c == empty);
        auto d = bz::decompress(*c, 0);
        assert(d && d->empty());
    }

    // --- Fix 5: C's one-shot call stops after the first stream; decompress() reads them all -------
    {
        const Bytes twice = cat({z, z});
        Bytes buf(100);
        unsigned n = 100;
        assert(BZ2_bzBuffToBuffDecompress(chars(buf.data()), &n, chars(twice.data()),
                                          static_cast<unsigned>(twice.size()), 0, 0) == BZ_OK && n == text.size());
        auto d = bz::decompress(twice, 100);
        assert(d && *d == cat({text, text}));
    }

    // Many streams after a large output take about as long as each part alone. When every stream grew the
    // buffer again, the time went up with streams x output. Relative, as debug heaps are slow per stream.
    {
        const Bytes large = *bz::compress(Bytes(50'000'000)), none = *bz::compress({}, 1);
        Bytes many;
        for (int i = 0; i < 3000; ++i)
            many.insert(many.end(), none.begin(), none.end());
        const auto seconds = [](const Bytes& src, std::size_t size) {
            const auto start = std::chrono::steady_clock::now();
            const auto d = bz::decompress(src, 200'000'000);
            assert(d && d->size() == size);
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        };
        const double apart = seconds(large, 50'000'000) + seconds(many, 0);
        const double together = seconds(cat({large, many}), 50'000'000);
        std::printf("many streams: %.2f s apart, %.2f s together\n", apart, together);
        assert(together < 2 * apart + 1);
    }

    // --- Fixes 2 and 3: lengths over UINT_MAX ------------------------------------------------------
    if constexpr (sizeof(std::size_t) > sizeof(unsigned)) {
        const std::size_t huge = std::size_t{UINT_MAX} + 2; // wraps to 1 in C's unsigned length
        if (std::uint8_t* p = hugeZeros(huge)) {
            const bz::span<std::uint8_t> all(p, huge);
            Bytes buf(1000);
            // 2: C compresses 1 byte and reports success; the wrapper refuses.
            unsigned n = static_cast<unsigned>(buf.size());
            assert(BZ2_bzBuffToBuffCompress(chars(buf.data()), &n, chars(p), static_cast<unsigned>(huge), 9, 0, 0) == BZ_OK);
            const bz::span<std::uint8_t> oneOver = all.first(huge - 1); // wraps to 0
            assert(is(bz::compress(all).error(), BZ_PARAM_ERROR) && is(bz::compress(oneOver).error(), BZ_PARAM_ERROR));

            // 3, streaming: the same as C given UINT_MAX (here: reads one block of zeros, no room to write).
            bz_stream raw{};
            assert(BZ2_bzCompressInit(&raw, 1, 0, 0) == BZ_OK);
            raw.next_in = chars(p);
            raw.avail_in = UINT_MAX;
            raw.next_out = chars(buf.data());
            raw.avail_out = 0;
            assert(BZ2_bzCompress(&raw, BZ_RUN) == BZ_RUN_OK);
            BZ2_bzCompressEnd(&raw);
            auto c = bz::Compressor::create(1);
            auto s = c->compress(all, {}, bz::Action::Run);
            assert(s && s->code == BZ_RUN_OK && s->read == UINT_MAX - raw.avail_in && s->written == 0);
            for (auto action : {bz::Action::Flush, bz::Action::Finish})
                for (auto in : {all, oneOver})
                    assert(is(bz::Compressor::create(1)->compress(in, buf, action).error(), BZ_PARAM_ERROR));

            // 3, one-shot: a stream, then 4 GiB of zeros (trailing garbage). C sees 1 byte and says
            // BZ_UNEXPECTED_EOF; decompress() reads it all.
            std::copy(z.begin(), z.end(), p);
            n = static_cast<unsigned>(buf.size());
            assert(BZ2_bzBuffToBuffDecompress(chars(buf.data()), &n, chars(p), static_cast<unsigned>(huge), 0, 0) == BZ_UNEXPECTED_EOF);
            auto d = bz::decompress(all, 1000);
            assert(d && *d == text);

            // 3, streaming: out over UINT_MAX is the same as C given UINT_MAX.
            assert(BZ2_bzDecompressInit(&raw, 0, 0) == BZ_OK);
            raw.next_in = chars(z.data());
            raw.avail_in = static_cast<unsigned>(z.size());
            raw.next_out = chars(p);
            raw.avail_out = UINT_MAX;
            assert(BZ2_bzDecompress(&raw) == BZ_STREAM_END);
            BZ2_bzDecompressEnd(&raw);
            auto dd = bz::Decompressor::create();
            s = dd->decompress(z, all);
            assert(s && s->code == BZ_STREAM_END && s->read == z.size() && s->written == UINT_MAX - raw.avail_out);
            freeHuge(p, huge);
            std::puts("over UINT_MAX: checked");
        } else {
            std::puts("over UINT_MAX: SKIPPED, could not map 4 GiB of address space");
        }
    }

    testText();

    // --- Wrapper basics -----------------------------------------------------------------------------
    const Bytes& src = inputs[8];
    auto packed = bz::compress(src);
    assert(packed && packed->size() <= bound(src.size()));
    assert(bz::decompress(*packed, src.size()).value() == src);
    assert(bz::decompress(*packed, SIZE_MAX).value() == src);
    assert(is(bz::decompress(*packed, src.size() - 1).error(), BZ_OUTBUFF_FULL));
    assert(is(bz::decompress(bz::span<const std::uint8_t>(*packed).first(packed->size() - 1), src.size()).error(), BZ_UNEXPECTED_EOF));
    assert(is(bz::Compressor::create(10).error(), BZ_PARAM_ERROR));
    // A decompression bomb stops at maxSize: 2 MB of zeros pack into a few dozen bytes.
    auto bomb = bz::compress(Bytes(2'000'000, 0));
    assert(bomb && bomb->size() < 100);
    assert(is(bz::decompress(*bomb, 1 << 20).error(), BZ_OUTBUFF_FULL));

    // --- Errors: bz::errc, the "bzip2" category, orThrow --------------------------------------------
    for (int code = BZ_CONFIG_ERROR; code <= BZ_SEQUENCE_ERROR; ++code)
        assert(std::error_code(code, bz::category()).message() != "unknown bzip2 error");
    assert(std::error_code(BZ_CONFIG_ERROR - 1, bz::category()).message() == "unknown bzip2 error");
    const bz::Error e = bz::decompress(bytes("not bzip2"), 100).error();
    assert(e.code == bz::errc::data_error_magic && e.code.value() == BZ_DATA_ERROR_MAGIC);
    assert(e.code.category().name() == std::string_view("bzip2") && e.message == "not bzip2 data");
    assert(bz::orThrow(bz::compress(text)) == z);
    bool thrown = false;
    try {
        bz::orThrow(bz::decompress(bytes("not bzip2"), 100));
    } catch (const std::system_error& x) {
        thrown = x.code() == bz::errc::data_error_magic;
    }
    assert(thrown);
    std::printf("error: %s\n", e.message.c_str());

    std::puts("all tests passed");
}
