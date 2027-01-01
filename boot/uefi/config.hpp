#pragma once
#include <xc/boot/archive.hpp>

namespace efi {
struct Config {
    char16_t kernel[96]{};
    char16_t archive[96]{};
    char init[32]{};

    bool parse(xc::Bytes bytes, bool embedded = false) {
        xc::usize at = 0;
        while (at < bytes.size) {
            auto begin = at;
            while (at < bytes.size && bytes.data[at] != '\n')
                ++at;
            auto end = at;
            if (at < bytes.size)
                ++at;
            if (end > begin && bytes.data[end - 1] == '\r')
                --end;
            if (begin == end || bytes.data[begin] == '#')
                continue;
            auto field = [&](const char *prefix, auto &out) {
                auto p = begin;
                while (*prefix)
                    if (p == end || bytes.data[p++] != *prefix++)
                        return false;
                if (out[0] || p == end || end - p >= sizeof(out) / sizeof(out[0]))
                    return false;
                for (xc::usize i = 0; p < end; ++p, ++i) {
                    if (bytes.data[p] < 33 || bytes.data[p] > 126)
                        return false;
                    out[i] = bytes.data[p];
                }
                return true;
            };
            if (!field("kernel=", kernel) && !field("archive=", archive) && !field("init=", init))
                return false;
        }
        return init[0] && (embedded || (kernel[0] && archive[0]));
    }

    xc::Bytes root(xc::Bytes payload) const {
        const auto files = xc::boot::Archive::view(payload);
        if (!files.valid())
            return {};
        const auto index = files.find(init);
        return index < 0 ? xc::Bytes{} : files.file(index);
    }
};
} // namespace efi
