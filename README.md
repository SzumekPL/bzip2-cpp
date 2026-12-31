<p align="center">
  <img width="490" src="docs/logo.svg" alt="bzip2-cpp: bzip2 for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-e11d48?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/bzip2-1.0.8-fb923c?style=flat-square" alt="bzip2 1.0.8">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 22 lines in C, 3 with bzip2-cpp">

**The bzip2 you know, without the pain of C.**

A small C++17/C++23 wrapper for [bzip2](https://sourceware.org/bzip2/) 1.0.8 (libbzip2), the C library that compresses data with the Burrows–Wheeler algorithm.

- **Easy:** one line to pack, one line to unpack.
- **Safe:** `bz_stream` closes itself, and a size limit protects you from zip bombs.
- **Clear:** errors are values (`std::expected`), or exceptions with `bz::orThrow`.
- **Small:** one header, C++17 or C++23.
- **Tested:** 40442 cases compared with the C library.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(bzip2-cpp)
target_link_libraries(my_app PRIVATE bzip2_cpp::bzip2_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(bzip2_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE bzip2_cpp::bzip2_cpp)
```

The install puts `bzlib.h`, `libbz2` and the two C++17 headers in `bzip2_cpp` subfolders, so it does not overwrite the files of a system bzip2.

</details>

### Step 2. Use it

```cpp
#include <bzlib.hpp>
#include <iostream>
#include <string>

int main()
{
    std::string text;
    for (int i = 0; i < 1000; ++i)
        text += "The cat sat. ";

    auto packed = bz::compress(text);
    if (!packed) {
        std::cerr << "compress: " << packed.error().message << '\n';
        return 1;
    }
    auto back = bz::decompress(*packed, 1 << 20); // at most 1 MiB of output: protects from a zip bomb
    if (!back) {
        std::cerr << "decompress: " << back.error().message << '\n';
        return 1;
    }
    std::cout << text.size() << " -> " << packed->size() << " bytes: " << bz::asText(*back).substr(0, 12) << '\n';
}
```

In parts, when the data is not all in memory, here with exceptions (`bz::orThrow` throws `std::system_error`):

```cpp
auto c = bz::orThrow(bz::Compressor::create()); // blockSize100k = 9
std::vector<std::uint8_t> out, buf(64 * 1024);
for (bz::Input rest = text;;) {
    const bz::Step s = bz::orThrow(c.compress(rest, buf, rest.empty() ? bz::Action::Finish : bz::Action::Run));
    out.insert(out.end(), buf.begin(), buf.begin() + s.written);
    rest = rest.subspan(s.read);
    if (s.code == BZ_STREAM_END)
        break;
}

auto d = bz::orThrow(bz::Decompressor::create()); // one stream; bz::decompress reads all of them
std::vector<std::uint8_t> back;
for (bz::Input rest = out;;) {
    const bz::Step s = bz::orThrow(d.decompress(rest, buf));
    back.insert(back.end(), buf.begin(), buf.begin() + s.written);
    rest = rest.subspan(s.read);
    if (s.code == BZ_STREAM_END)
        break;
    if (s.read == 0 && s.written == 0) // the data was cut
        throw std::system_error(bz::errc::unexpected_eof);
}
```

## 📖 API

| Call | What it does |
|---|---|
| `bz::compress(src, blockSize100k = 9, workFactor = 0)` | Compresses all of `src` into one bzip2 stream (`BZ2_bzBuffToBuffCompress`) and returns `bz::Bytes`. At most `UINT_MAX` bytes, use `Compressor` for more. |
| `bz::decompress(src, maxSize, lessMemory = false)` | Unpacks all streams from `src`, one after another, like `bzip2 -d`, and returns `bz::Bytes`. A result longer than `maxSize` is the error `outbuff_full`. |
| `bz::Compressor::create(blockSize100k = 9, workFactor = 0)` | Creates a compressor for data in parts (`BZ2_bzCompressInit`). |
| `Compressor::compress(in, out, action)` | One call of `BZ2_bzCompress`; `action` is `bz::Action::Run`, `Flush` or `Finish` (in C `BZ_RUN`, `BZ_FLUSH`, `BZ_FINISH`). |
| `bz::Decompressor::create(lessMemory = false)` | Creates a decompressor for one stream (`BZ2_bzDecompressInit`). |
| `Decompressor::decompress(in, out)` | One call of `BZ2_bzDecompress`. |
| `bz::Step` | The result of one call with a part of the data: `read` (how many bytes were taken from the start of `in`), `written` (how many were written at the start of `out`), `code` (the C code: `BZ_RUN_OK`, `BZ_FLUSH_OK`, `BZ_FINISH_OK`, `BZ_OK` or `BZ_STREAM_END`). |
| `bz::Bytes` | `std::vector<std::uint8_t>` |
| `bz::Result<T>` | `bz::expected<T, bz::Error>` |
| `bz::expected`, `bz::span` | `std::expected` and `std::span` when the standard library has them (C++23, C++20); in C++17 `tl::expected` and `nonstd::span` (span-lite) with almost the same interface. |
| `bz::orThrow(result)` | Returns the value or throws `std::system_error` with the same code. |

<details>
<summary><b>Good to know: parameters, limits, streams</b></summary>
<br>

- The input can be any `std::string`, `std::string_view`, string literal, or a `std::vector`, `std::array` or `span` of bytes, without a cast, and `bz::asText(bytes)` shows the result as text (`std::string_view`). A constant `char` array counts as a whole, without one zero at the end. `out` is a `bz::span<std::uint8_t>`.
- `blockSize100k` is 1–9 (a block of 100–900 kB), `workFactor` 0–250 (0 means the default 30). `lessMemory = true` (`small` in C) uses about half of the memory and works slower.
- After the first stream `decompress` skips bytes that do not start a new stream, like `bzip2 -d` ("trailing garbage after EOF ignored"). A next stream that is cut or damaged is an error.
- `maxSize` also limits the memory: a zip bomb ends with the error `outbuff_full`. Because the vector grows, the memory at the peak is up to about 3 × `maxSize`.
- `Compressor` and `Decompressor` free the stream themselves (`BZ2_bzCompressEnd`, `BZ2_bzDecompressEnd`). You can move them, but you cannot copy them. An object after a move returns `param_error`, like C for `NULL`.
- Repeat a call with the rest of `in` (`in.subspan(step.read)`): `Run` until the rest is empty (`BZ_RUN_OK` comes after every call and does not mean the end), `Flush` until `BZ_RUN_OK`, and `Finish` and decompression until `BZ_STREAM_END`. When unpacking, `read` stops at the end of the stream, so the next stream starts there (a new `Decompressor`).
- After any error `Decompressor` frees the stream, and later calls return `param_error`: create a new one.

</details>

## 🚨 Errors

`result.error()` is `bz::Error { std::error_code code; std::string message; }`. `code` has the value of the `BZ_*` code from C and the category `bz::category()` with the name `"bzip2"`. Compare it with `bz::errc`: `e.code == bz::errc::data_error`. `message` is `code.message()`, because bzip2 has no texts of its own for these codes. `bz::orThrow` throws `std::system_error(code)`.

| `bz::errc` | C code | When |
|---|---|---|
| `param_error` | `BZ_PARAM_ERROR` | a wrong parameter; `compress`, `Flush` or `Finish` with data over `UINT_MAX` bytes; a `Run` that has nothing to do (e.g. an empty `in`); an object after a move, or a `Decompressor` after an error |
| `sequence_error` | `BZ_SEQUENCE_ERROR` | a call in the wrong state: another `in` during `Flush`/`Finish`, another action during them, a call after the end of the stream, a `Finish` that has nothing to do (e.g. no space in `out`) |
| `outbuff_full` | `BZ_OUTBUFF_FULL` | the result of `decompress` is longer than `maxSize`; `compress` for data that cannot be compressed, just below `UINT_MAX` bytes (use `Compressor`) |
| `unexpected_eof` | `BZ_UNEXPECTED_EOF` | `src` ends too early (`decompress`) |
| `data_error_magic` | `BZ_DATA_ERROR_MAGIC` | this is not bzip2 data |
| `data_error` | `BZ_DATA_ERROR` | the data is damaged (e.g. a wrong CRC checksum) |
| `mem_error` | `BZ_MEM_ERROR` | bzip2 did not get memory |

`io_error` and `config_error` are in `bz::errc` to make it complete, but this API does not return them.

## 🔍 Differences from the C API

The wrapper returns exactly the same as the C API. The test checks this mostly on bad data: in 40442 cases (3337 of them end with an error) it compares the error code with the code from C, the counters and every byte of the result. It uses wrong parameters, data cut in every place, every byte damaged, foreign data, many streams, garbage after a stream, a `maxSize` limit too small by one, and wrong sequences of calls. The differences below are there on purpose. They are fixes:

<details>
<summary><b>Show all 6 differences</b></summary>
<br>

1. **An empty `bz::span` with `data() == nullptr`** (`compress`). C rejects a `NULL` source with `BZ_PARAM_ERROR` even when the length is 0, and an empty `std::vector` may have it or not. The wrapper compresses empty data.
2. **`src` over `UINT_MAX` bytes** (`compress`). In C the length of type `unsigned int` wraps around, and the library silently takes only the rest. The wrapper returns `param_error`.
3. **`in`/`out` over `UINT_MAX` bytes** (data in parts). The wrapper uses the first `UINT_MAX` bytes instead of a length that wraps around, and takes the rest in the next calls. So `decompress` accepts data of any length. `Flush` and `Finish` with such a long `in` are `param_error`: C could end the stream, and the rest of the data would be lost.
4. **`Decompressor` after an error.** In C the next call of `BZ2_bzDecompress` after `BZ_DATA_ERROR` continues decoding after the check that reported the error, and it can write outside an array on the stack (bzip2 1.0.8, `decompress.c`, the selector loop). After any error the wrapper frees the stream and returns `param_error`.
5. **Many streams.** `BZ2_bzBuffToBuffDecompress` reads only the first stream and silently skips the rest, but `pbzip2` and `lbzip2` write files with many streams. `decompress` reads all of them, like `bzip2 -d`. The test compares it with a loop over the streams on raw `BZ2_bzDecompress`.
6. **No `verbosity`, and `small` is `bool lessMemory`.** `verbosity` over 0 only prints debug text to stderr, so it is always 0. You cannot give values that C rejects with `BZ_PARAM_ERROR` (`verbosity` 5, `small` 2).

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer and a compiler with C++17 or newer. CMake downloads bzip2 with FetchContent (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`). bzip2 has no CMake files, so `CMakeLists.txt` builds a static library `bz2` from the same `.c` files as the `Makefile` of bzip2. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer bzip2 release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: the file API (`BZ2_bzReadOpen`, `BZ2_bzWriteOpen`, `BZ2_bzopen` and the rest on `FILE*`/`BZFILE*`), your own allocators (`bzalloc`/`bzfree`) and `BZ2_bzlibVersion`.
- On Windows `bzlib.h` includes `<windows.h>`. Before it, `bzlib.hpp` defines `NOMINMAX` (if it is not defined), so there are no `min` and `max` macros. If you need these macros, include `<windows.h>` before `bzlib.hpp`; then write `std::min<T>(a, b)` in your code.
- Give an `in` longer than `UINT_MAX` bytes with `Action::Run`; `Flush` and `Finish` take at most `UINT_MAX`.
- `bz::Bytes` is a normal `std::vector`: when there is no memory for the result, it throws `std::bad_alloc`.

## 📄 License

libbzip2 has its own BSD-style license (file `LICENSE` in the bzip2 source) and is linked statically here. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
