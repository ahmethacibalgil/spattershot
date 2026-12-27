// Real local Windows OCR implementation via C++/WinRT (Windows.Media.Ocr).
// Built either:
//   1) As standalone native wrapper DLL `SpatterShotOcr.dll`
//      (-DSPATTER_ENABLE_WINRT_OCR -DSPATTER_BUILD_OCR_DLL, linked against windowsapp.lib + ole32.lib)
//      loaded at runtime by windows/bridge_ocr.c with safe DLL search flags.
//   2) Or statically linked (-DSPATTER_ENABLE_WINRT_OCR).
// Zero network access — uses only installed local OS OCR language packs.

#ifdef SPATTER_ENABLE_WINRT_OCR

#include <windows.h>
#include <objbase.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef SPATTER_BUILD_OCR_DLL
#define SPATTER_OCR_API __declspec(dllexport)
#else
#define SPATTER_OCR_API
#endif

#define SPATTER_WINRT_OCR_ABI_VERSION 1u

using namespace winrt;
using namespace Windows::Globalization;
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

static bool starts_with_ci_ascii(const std::string &s, const char *prefix) {
    size_t i = 0;
    while (prefix[i]) {
        if (i >= s.size()) return false;
        unsigned char a = static_cast<unsigned char>(s[i]);
        unsigned char b = static_cast<unsigned char>(prefix[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + 32);
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b + 32);
        if (a != b) return false;
        ++i;
    }
    return true;
}

static OcrEngine create_best_local_ocr_engine() {
    OcrEngine engine = OcrEngine::TryCreateFromUserProfileLanguages();
    if (engine) return engine;

    // Fallback: pick any installed local OCR pack (preferring Turkish, then English).
    auto langs = OcrEngine::AvailableRecognizerLanguages();
    if (langs.Size() == 0) return OcrEngine{ nullptr };

    Language preferred{ nullptr };
    for (auto const &lang : langs) {
        std::string tag = wide_to_utf8(lang.LanguageTag());
        if (starts_with_ci_ascii(tag, "tr")) {
            preferred = lang;
            break;
        }
        if (!preferred && starts_with_ci_ascii(tag, "en")) {
            preferred = lang;
        }
    }
    if (preferred) {
        engine = OcrEngine::TryCreateFromLanguage(preferred);
        if (engine) return engine;
    }
    return OcrEngine::TryCreateFromLanguage(langs.GetAt(0));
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
        try {
            init_apartment(apartment_type::multi_threaded);
        } catch (winrt::hresult_error const &e) {
            if (e.code() != RPC_E_CHANGED_MODE) throw;
        }

        OcrEngine engine = create_best_local_ocr_engine();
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

struct StaBridgeCtx {
    const uint8_t *rgba_ptr;
    uint64_t rgba_len;
    uint64_t w;
    uint64_t h;
    char *result;
};

static DWORD WINAPI sta_bridge_thread_proc(LPVOID param) {
    auto *ctx = static_cast<StaBridgeCtx *>(param);
    ctx->result = run_winrt_ocr_body(ctx->rgba_ptr, ctx->rgba_len, ctx->w, ctx->h);
    return 0;
}

extern "C" SPATTER_OCR_API uint32_t spatter_winrt_ocr_version(void) {
    return SPATTER_WINRT_OCR_ABI_VERSION;
}

extern "C" SPATTER_OCR_API char *spatter_winrt_ocr_rgba(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h
) {
    // WinRT RecognizeAsync().get() cannot block safely on an STA thread (e.g. sync call from UI).
    // Hop onto a short-lived MTA worker thread only when the caller is already STA.
    APTTYPE apt = APTTYPE_CURRENT;
    APTTYPEQUALIFIER qual = APTTYPEQUALIFIER_NONE;
    if (SUCCEEDED(CoGetApartmentType(&apt, &qual)) && (apt == APTTYPE_STA || apt == APTTYPE_MAINSTA)) {
        StaBridgeCtx ctx{ rgba_ptr, rgba_len, w, h, nullptr };
        HANDLE th = CreateThread(nullptr, 0, sta_bridge_thread_proc, &ctx, 0, nullptr);
        if (th) {
            WaitForSingleObject(th, INFINITE);
            CloseHandle(th);
            return ctx.result ? ctx.result : dup_cstr("[]");
        }
    }
    return run_winrt_ocr_body(rgba_ptr, rgba_len, w, h);
}

extern "C" SPATTER_OCR_API void spatter_winrt_ocr_free(char *ptr) {
    if (ptr) std::free(ptr);
}

#endif // SPATTER_ENABLE_WINRT_OCR
