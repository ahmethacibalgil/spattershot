// Real local Windows OCR implementation via C++/WinRT (Windows.Media.Ocr).
// Enabled when compiled with MSVC / Clang-cl and `-DSPATTER_ENABLE_WINRT_OCR`
// alongside Windows 10/11 SDK headers (cppwinrt).
// Zero network access — uses only installed local OS OCR language packs.

#ifdef SPATTER_ENABLE_WINRT_OCR

#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace winrt;
using namespace Windows::Graphics::Imaging;
using namespace Windows::Media::Ocr;
using namespace Windows::Security::Cryptography;

static std::string escape_json(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

// Locale-independent JSON float formatting (never emits Turkish/European ',' decimal separator).
static void append_json_double(std::string &out, double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    for (char *p = buf; *p; ++p) {
        if (*p == ',') *p = '.';
    }
    out += buf;
}

static std::string wide_to_utf8(const winrt::hstring &hs) {
    if (hs.empty()) return {};
    int needed = WideCharToMultiByte(
        CP_UTF8, 0, hs.c_str(), static_cast<int>(hs.size()), nullptr, 0, nullptr, nullptr
    );
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, hs.c_str(), static_cast<int>(hs.size()), out.data(), needed, nullptr, nullptr
    );
    return out;
}

static char *dup_cstr(const std::string &s) {
    char *buf = static_cast<char *>(std::malloc(s.size() + 1));
    if (!buf) return nullptr;
    std::memcpy(buf, s.data(), s.size());
    buf[s.size()] = '\0';
    return buf;
}

static char *run_winrt_ocr_body(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) {
        return dup_cstr("[]");
    }
    uint64_t needed = w * h * 4u;
    if (rgba_len < needed || needed > 0x7FFFFFFFull) {
        return dup_cstr("[]");
    }

    try {
        // Tolerate threads already initialized in STA or MTA mode.
        try {
            init_apartment(apartment_type::multi_threaded);
        } catch (winrt::hresult_error const &e) {
            if (e.code() != RPC_E_CHANGED_MODE) throw;
        }

        OcrEngine engine = OcrEngine::TryCreateFromUserProfileLanguages();
        if (!engine) {
            return dup_cstr("[]");
        }

        std::vector<uint8_t> raw(rgba_ptr, rgba_ptr + static_cast<size_t>(needed));
        auto ibuf = CryptographicBuffer::CreateFromByteArray(
            winrt::array_view<uint8_t const>(raw.data(), static_cast<uint32_t>(raw.size()))
        );

        SoftwareBitmap bmp = SoftwareBitmap::CreateCopyFromBuffer(
            ibuf,
            BitmapPixelFormat::Rgba8,
            static_cast<int32_t>(w),
            static_cast<int32_t>(h),
            BitmapAlphaMode::Straight
        );

        OcrResult result = engine.RecognizeAsync(bmp).get();
        double inv_w = 1.0 / static_cast<double>(w);
        double inv_h = 1.0 / static_cast<double>(h);

        std::string out;
        out.reserve(1024);
        out += "[";
        bool first_line = true;

        for (auto const &line : result.Lines()) {
            if (!first_line) out += ",";
            first_line = false;

            std::string line_text = escape_json(wide_to_utf8(line.Text()));
            double lx = 1.0, ly = 1.0, rx = 0.0, ry = 0.0;
            bool has_box = false;

            std::string toks = "[";
            bool first_tok = true;

            for (auto const &word : line.Words()) {
                auto r = word.BoundingRect();
                double wx = r.X * inv_w;
                double wy = 1.0 - ((r.Y + r.Height) * inv_h); // match Apple Vision bottom-left origin
                double ww = r.Width * inv_w;
                double wh = r.Height * inv_h;

                if (!has_box) {
                    lx = wx; ly = wy; rx = wx + ww; ry = wy + wh;
                    has_box = true;
                } else {
                    if (wx < lx) lx = wx;
                    if (wy < ly) ly = wy;
                    if (wx + ww > rx) rx = wx + ww;
                    if (wy + wh > ry) ry = wy + wh;
                }

                if (!first_tok) toks += ",";
                first_tok = false;
                toks += "{\"text\":\"";
                toks += escape_json(wide_to_utf8(word.Text()));
                toks += "\",\"x\":"; append_json_double(toks, wx);
                toks += ",\"y\":";   append_json_double(toks, wy);
                toks += ",\"w\":";   append_json_double(toks, ww);
                toks += ",\"h\":";   append_json_double(toks, wh);
                toks += "}";
            }
            toks += "]";

            if (!has_box) {
                lx = ly = 0.0;
                rx = ry = 0.0;
            }
            out += "{\"text\":\"";
            out += line_text;
            out += "\",\"x\":"; append_json_double(out, lx);
            out += ",\"y\":";   append_json_double(out, ly);
            out += ",\"w\":";   append_json_double(out, rx - lx);
            out += ",\"h\":";   append_json_double(out, ry - ly);
            out += ",\"tokens\":";
            out += toks;
            out += "}";
        }
        out += "]";
        return dup_cstr(out);
    } catch (...) {
        return dup_cstr("[]");
    }
}

extern "C" char *spatter_winrt_ocr_rgba(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h
) {
    return run_winrt_ocr_body(rgba_ptr, rgba_len, w, h);
}

#endif // SPATTER_ENABLE_WINRT_OCR
