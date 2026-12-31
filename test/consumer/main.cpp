#include <bzlib.hpp>

int main()
{
    const bz::Bytes data(1000, 'x');
    const auto packed = bz::compress(data);
    if (!packed)
        return 1;
    const auto back = bz::decompress(*packed, data.size());
    return back && *back == data ? 0 : 1;
}
