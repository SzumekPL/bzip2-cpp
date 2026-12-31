#pragma once
// C++17/C++23 RAII wrapper for libbzip2 1.0.8: one-shot compress/decompress to std::vector and streaming
// Compressor/Decompressor. Errors carry the library's BZ_* code as std::error_code (bz::errc).

#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX // bzlib.h includes <windows.h>, whose min/max macros break std::min(a, b)
#endif
#include <bzlib.h>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace bz {

// errc, category(), Error, Bytes, Step and Action are shared by the C++17 and C++23 variants below: one
// category object, so error codes compare equal in a program that mixes both standards.

// The BZ_* error codes of bzlib.h, as std::error_code: e.code == bz::errc::data_error.
enum class errc {
    sequence_error = BZ_SEQUENCE_ERROR,
    param_error = BZ_PARAM_ERROR,
    mem_error = BZ_MEM_ERROR,
    data_error = BZ_DATA_ERROR,
    data_error_magic = BZ_DATA_ERROR_MAGIC,
    io_error = BZ_IO_ERROR,
    unexpected_eof = BZ_UNEXPECTED_EOF,
    outbuff_full = BZ_OUTBUFF_FULL,
    config_error = BZ_CONFIG_ERROR,
};

} // namespace bz

template <>
struct std::is_error_code_enum<bz::errc> : std::true_type {};

namespace bz {

// bzip2 has texts only for a BZFILE (BZ2_bzerror, and only the names), so they come from this table.
inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "bzip2"; }
        std::string message(int c) const override
        {
            switch (c) {
            case BZ_SEQUENCE_ERROR: return "function called in the wrong order";
            case BZ_PARAM_ERROR: return "invalid parameter";
            case BZ_MEM_ERROR: return "out of memory";
            case BZ_DATA_ERROR: return "compressed data is corrupt";
            case BZ_DATA_ERROR_MAGIC: return "not bzip2 data";
            case BZ_IO_ERROR: return "I/O error";
            case BZ_UNEXPECTED_EOF: return "compressed data ends unexpectedly";
            case BZ_OUTBUFF_FULL: return "output does not fit";
            case BZ_CONFIG_ERROR: return "library built for the wrong platform";
            default: return "unknown bzip2 error";
            }
        }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }

struct Error {
    std::error_code code; // compare: e.code == bz::errc::data_error
    std::string message;  // code.message(): bzip2 gives no text of its own for these codes
};

using Bytes = std::vector<std::uint8_t>;

// What one streaming call did.
struct Step {
    std::size_t read;    // bytes taken from the front of `in`
    std::size_t written; // bytes put at the front of `out`
    int code;            // the C result (BZ_RUN_OK, BZ_FLUSH_OK, BZ_FINISH_OK, BZ_OK or BZ_STREAM_END)
};

// What Compressor::compress does with its input (BZ_RUN, BZ_FLUSH, BZ_FINISH).
enum class Action { Run = BZ_RUN, Flush = BZ_FLUSH, Finish = BZ_FINISH };

} // namespace bz

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace bz { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace bz { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

// What every function reads: a std::string, std::string_view or literal (without its NUL), a std::vector, std::array
// or span of std::uint8_t. Does not own the bytes: like a std::string_view, it is for parameters.
class Input : public span<const std::uint8_t> {
    using Span = span<const std::uint8_t>;

public:
    Input() = default;

    template <class T, std::enable_if_t<std::is_convertible_v<const T&, Span>, int> = 0>
    Input(const T& data) : Span(data)
    {
    }

    // Not a char*: it may point to a buffer without a NUL. Say std::string_view(p) or std::string_view(p, n).
    template <class T, std::enable_if_t<!std::is_convertible_v<const T&, Span> &&
                                            std::is_convertible_v<const T&, std::string_view> &&
                                            !std::is_convertible_v<const T&, const char*>, int> = 0>
    Input(const T& text) : Input(std::string_view(text), 0)
    {
    }

    // So that f({ptr, size}) and f({first, last}) work as with a span. An empty range is not handed on:
    // span-lite dereferences its first iterator, which MSVC Debug refuses.
    template <class It, std::enable_if_t<std::is_constructible_v<Span, It, std::size_t>, int> = 0>
    Input(It first, std::size_t size) : Span(size == 0 ? Span() : Span(first, size))
    {
    }

    template <class It, class End, std::enable_if_t<!std::is_convertible_v<End, std::size_t> &&
                                                        std::is_constructible_v<Span, It, End>, int> = 0>
    Input(It first, End last) : Span(first == last ? Span() : Span(first, last))
    {
    }

    // A literal or a constant array: all of it, except one NUL at the end. So also what follows the text in a
    // const char field[64]: the text alone is std::string_view(field, length).
    template <std::size_t N>
    Input(const char (&text)[N]) : Input(std::string_view(text, text[N - 1] == '\0' ? N - 1 : N), 0)
    {
    }

    // A buffer, not text: say how much of it is data, std::string_view(buf, n).
    template <std::size_t N>
    Input(char (&)[N]) = delete;

private:
    Input(std::string_view s, int) : Span(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()) {}
};

// Decompressed bytes as text, without a copy: std::string s(asText(bytes)). Valid as long as the bytes.
inline std::string_view asText(span<const std::uint8_t> bytes) noexcept
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

namespace detail {

inline unexpected<Error> fail(int bzCode)
{
    const std::error_code code(bzCode, category());
    return unexpected<Error>(Error{code, code.message()});
}

inline unsigned clamp(std::size_t n) { return static_cast<unsigned>(std::min<std::size_t>(n, UINT_MAX)); }

// bzip2 takes char* for its input too; it never writes through it.
inline char* chars(const std::uint8_t* p) { return const_cast<char*>(reinterpret_cast<const char*>(p)); }

// One BZ2_bzCompress/BZ2_bzDecompress call on the spans. in/out longer than UINT_MAX are cut to
// UINT_MAX: the caller loops on Step anyway.
template <class Fn>
Result<Step> step(bz_stream* s, span<const std::uint8_t> in, span<std::uint8_t> out, Fn call)
{
    if (!s) // moved-from object, or a Decompressor after an error: what C says for a NULL stream
        return fail(BZ_PARAM_ERROR);
    const unsigned inN = clamp(in.size()), outN = clamp(out.size());
    s->next_in = chars(in.data());
    s->avail_in = inN;
    s->next_out = reinterpret_cast<char*>(out.data());
    s->avail_out = outN;
    const int r = call(s);
    if (r < 0)
        return fail(r);
    return Step{inN - s->avail_in, outN - s->avail_out, r};
}

} // namespace detail

// Streaming compressor. Owns a bz_stream (BZ2_bzCompressEnd on destruction); move-only.
class Compressor {
public:
    // Errors: BZ_PARAM_ERROR (blockSize100k not 1..9, workFactor not 0..250), BZ_MEM_ERROR.
    // workFactor 0 means the default, 30.
    static Result<Compressor> create(int blockSize100k = 9, int workFactor = 0)
    {
        auto s = std::make_unique<bz_stream>(); // zeroed: bzalloc/bzfree/opaque NULL = malloc/free
        if (const int r = BZ2_bzCompressInit(s.get(), blockSize100k, 0, workFactor); r != BZ_OK)
            return detail::fail(r); // a failed init frees what it allocated
        return Compressor(s.release());
    }

    // One BZ2_bzCompress call; call again with the part of `in` not yet read.
    // Action::Run gives BZ_RUN_OK each time: go on until all of `in` is read. Action::Flush gives BZ_FLUSH_OK until the flush is done (then
    // BZ_RUN_OK); Action::Finish gives BZ_FINISH_OK until BZ_STREAM_END. As in C: a call that can do
    // nothing is an error (BZ_PARAM_ERROR for Run, e.g. empty `in`; BZ_SEQUENCE_ERROR for Finish,
    // e.g. empty `out`), and while flushing or finishing `in` must be exactly the unread rest.
    // Flush and Finish take at most UINT_MAX bytes (BZ_PARAM_ERROR): cut to that, the call could
    // report the end of the stream with the rest of `in` left out. Feed more with Run first.
    Result<Step> compress(Input in, span<std::uint8_t> out, Action action)
    {
        if (in.size() > UINT_MAX && action != Action::Run)
            return detail::fail(BZ_PARAM_ERROR);
        return detail::step(s_.get(), in, out,
                            [action](bz_stream* s) { return BZ2_bzCompress(s, static_cast<int>(action)); });
    }

private:
    struct End {
        void operator()(bz_stream* s) const noexcept
        {
            BZ2_bzCompressEnd(s);
            delete s;
        }
    };
    explicit Compressor(bz_stream* s) noexcept : s_(s) {}
    std::unique_ptr<bz_stream, End> s_; // on the heap: bzip2 keeps a pointer back to the bz_stream
};

// Streaming decompressor for one bzip2 stream. Owns a bz_stream (BZ2_bzDecompressEnd on
// destruction); move-only.
class Decompressor {
public:
    // lessMemory (C's `small`, a macro in the Windows SDK): about half the memory, slower.
    // Errors: BZ_MEM_ERROR.
    static Result<Decompressor> create(bool lessMemory = false)
    {
        auto s = std::make_unique<bz_stream>();
        if (const int r = BZ2_bzDecompressInit(s.get(), 0, lessMemory); r != BZ_OK)
            return detail::fail(r);
        return Decompressor(s.release());
    }

    // One BZ2_bzDecompress call; call again with the part of `in` not yet read and more room.
    // BZ_OK: needs more input or room. BZ_STREAM_END: done; Step::read stops at the stream's end,
    // so the next stream starts there (a new Decompressor). Calls after that: BZ_SEQUENCE_ERROR.
    // Errors: BZ_DATA_ERROR_MAGIC, BZ_DATA_ERROR, BZ_MEM_ERROR, BZ_SEQUENCE_ERROR.
    // Fix: after any error the stream is freed and later calls give BZ_PARAM_ERROR. Calling
    // BZ2_bzDecompress again after BZ_DATA_ERROR can overrun memory in bzip2 1.0.8 (decompress.c
    // resumes the selector loop past its j >= nGroups check).
    Result<Step> decompress(Input in, span<std::uint8_t> out)
    {
        auto r = detail::step(s_.get(), in, out, BZ2_bzDecompress);
        if (!r)
            s_.reset();
        return r;
    }

private:
    struct End {
        void operator()(bz_stream* s) const noexcept
        {
            BZ2_bzDecompressEnd(s);
            delete s;
        }
    };
    explicit Decompressor(bz_stream* s) noexcept : s_(s) {}
    std::unique_ptr<bz_stream, End> s_;
};

// Compresses all of src into one bzip2 stream (BZ2_bzBuffToBuffCompress).
// Errors: BZ_PARAM_ERROR (blockSize100k not 1..9, workFactor not 0..250, src over UINT_MAX bytes:
// use Compressor), BZ_MEM_ERROR, BZ_OUTBUFF_FULL (only for incompressible src within 1% of
// UINT_MAX, whose output does not fit C's unsigned length: use Compressor). Like any std::vector,
// the output can throw std::bad_alloc.
inline Result<Bytes> compress(Input src, int blockSize100k = 9, int workFactor = 0)
{
    if (src.size() > UINT_MAX) // fix: C's unsigned length would wrap and silently drop data
        return detail::fail(BZ_PARAM_ERROR);
    Bytes out(src.size() + src.size() / 100 + 600); // always enough (bzip2 manual), up to UINT_MAX
    unsigned n = detail::clamp(out.size());
    const std::uint8_t none = 0; // fix: C rejects a NULL source even with length 0
    const int r = BZ2_bzBuffToBuffCompress(reinterpret_cast<char*>(out.data()), &n,
                                           detail::chars(src.empty() ? &none : src.data()),
                                           static_cast<unsigned>(src.size()), blockSize100k, 0, workFactor);
    if (r != BZ_OK)
        return detail::fail(r);
    out.resize(n);
    out.shrink_to_fit(); // the buffer was sized for the input; the output is usually far smaller
    return out;
}

// Decompresses every bzip2 stream in src, one after another, as `bzip2 -d` does (pbzip2 and lbzip2
// write files of many streams). After the first stream, bytes that do not start a stream are
// ignored, as `bzip2 -d` does ("trailing garbage after EOF ignored").
// maxSize caps the output, and so the memory a decompression bomb can take (vector growth: up to
// about 3 x maxSize at the peak): more output is BZ_OUTBUFF_FULL.
// Errors: BZ_OUTBUFF_FULL, BZ_UNEXPECTED_EOF (src cut short), BZ_DATA_ERROR_MAGIC (not bzip2),
// BZ_DATA_ERROR (corrupt), BZ_MEM_ERROR. lessMemory: about half the memory, slower.
inline Result<Bytes> decompress(Input src, std::size_t maxSize, bool lessMemory = false)
{
    const std::size_t limit = maxSize == SIZE_MAX ? SIZE_MAX : maxSize + 1; // one byte over: "too big"
    Bytes out;
    std::size_t used = 0; // out grows only when full: growing it for every stream would be quadratic
    for (bool first = true; first || !src.empty(); first = false) {
        auto d = Decompressor::create(lessMemory);
        if (!d)
            return unexpected<Error>(d.error());
        for (;;) {
            if (used == out.size())
                out.resize(used + std::min<std::size_t>(std::max<std::size_t>(used, 64 * 1024), limit - used));
            const auto s = d->decompress(src, span<std::uint8_t>(out).subspan(used));
            if (!s && !first && s.error().code == errc::data_error_magic) {
                src = {}; // trailing garbage
                break;
            }
            if (!s)
                return unexpected<Error>(s.error());
            used += s->written;
            if (used > maxSize)
                return detail::fail(BZ_OUTBUFF_FULL);
            src = src.subspan(s->read);
            if (s->code == BZ_STREAM_END)
                break;
            if (s->read == 0 && s->written == 0) // there is always room, so the input ran out
                return detail::fail(BZ_UNEXPECTED_EOF);
        }
    }
    out.resize(used);
    return out;
}

}} // namespace bz::cxx23 or bz::cxx17
