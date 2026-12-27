// Real local Windows OCR implementation via C++/WinRT (Windows.Media.Ocr).
// Built either:
//   1) As standalone native wrapper DLL `SpatterShotOcr.dll`
//      (-DSPATTER_ENABLE_WINRT_OCR -DSPATTER_BUILD_OCR_DLL, linked against windowsapp.lib + ole32.lib)
//      loaded at runtime by windows/bridge_ocr.c with safe DLL search flags.
//   2) Or statically linked (-DSPATTER_ENABLE_WINRT_OCR).
// Zero network access — uses only installed local OS OCR language packs.

#ifdef SPATTER_ENABLE_WINRT_OCR

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>

#include <algorithm>
#include <cmath>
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

struct OcrTokenOut {
    std::string text;
    double x, y, w, h;
};

struct OcrLineOut {
    std::string text;
    double x, y, w, h;
    std::vector<OcrTokenOut> tokens;
};

// Preprocess a source subrect into enhanced RGBA8 grayscale:
//   - composites straight alpha over opaque white
//   - detects dark-mode UIs and auto-inverts so Windows.Media.Ocr sees dark text on light bg
//   - stretches percentile contrast [p2, p98] -> [0, 255]
//   - adaptively upscales (up to 2x) while staying strictly within max_dim
static std::vector<uint8_t> preprocess_ocr_tile(
    const uint8_t *src_rgba,
    uint64_t full_w,
    uint32_t tx,
    uint32_t ty,
    uint32_t tw,
    uint32_t th,
    uint32_t max_dim,
    uint32_t &out_w,
    uint32_t &out_h
) {
    uint64_t src_px = static_cast<uint64_t>(tw) * static_cast<uint64_t>(th);
    std::vector<uint8_t> luma(static_cast<size_t>(src_px));

    uint64_t hist[256] = {};
    uint64_t sum_lum = 0;

    for (uint32_t y = 0; y < th; ++y) {
        const uint8_t *row = src_rgba + (static_cast<uint64_t>(ty + y) * full_w + tx) * 4u;
        size_t dst_row = static_cast<size_t>(y) * tw;
        for (uint32_t x = 0; x < tw; ++x) {
            uint32_t r = row[x * 4u + 0];
            uint32_t g = row[x * 4u + 1];
            uint32_t b = row[x * 4u + 2];
            uint32_t a = row[x * 4u + 3];
            if (a < 255u) {
                // Composite straight alpha over white background
                r = (r * a + 255u * (255u - a) + 127u) / 255u;
                g = (g * a + 255u * (255u - a) + 127u) / 255u;
                b = (b * a + 255u * (255u - a) + 127u) / 255u;
            }
            uint8_t yv = static_cast<uint8_t>((54u * r + 183u * g + 19u * b) >> 8);
            luma[dst_row + x] = yv;
            hist[yv]++;
            sum_lum += yv;
        }
    }

    double avg_lum = src_px > 0 ? static_cast<double>(sum_lum) / static_cast<double>(src_px) : 255.0;
    bool invert_dark = (avg_lum < 110.0);

    // Rebuild histogram if inverted so percentile stretch operates in light-bg space
    uint64_t eff_hist[256] = {};
    if (invert_dark) {
        for (int i = 0; i < 256; ++i) eff_hist[255 - i] = hist[i];
    } else {
        std::memcpy(eff_hist, hist, sizeof(eff_hist));
    }

    uint64_t p2_target = static_cast<uint64_t>(src_px * 0.02);
    uint64_t p98_target = static_cast<uint64_t>(src_px * 0.98);
    uint64_t acc = 0;
    uint8_t p2 = 0, p98 = 255;
    bool found_lo = false, found_hi = false;
    for (int i = 0; i < 256; ++i) {
        acc += eff_hist[i];
        if (!found_lo && acc >= p2_target) { p2 = static_cast<uint8_t>(i); found_lo = true; }
        if (!found_hi && acc >= p98_target) { p98 = static_cast<uint8_t>(i); found_hi = true; }
    }

    bool do_stretch = (p98 > p2 + 23u) && (p2 > 12u || p98 < 243u);
    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) {
        int v = invert_dark ? (255 - i) : i;
        if (do_stretch) {
            if (v <= p2) v = 0;
            else if (v >= p98) v = 255;
            else v = (v - p2) * 255 / (p98 - p2);
        }
        lut[i] = static_cast<uint8_t>(std::max(0, std::min(255, v)));
    }
    for (size_t i = 0; i < luma.size(); ++i) {
        luma[i] = lut[luma[i]];
    }

    // Adaptive upscale factor bounded by OcrEngine::MaxImageDimension()
    uint32_t max_side = std::max(tw, th);
    uint32_t min_side = std::min(tw, th);
    double scale = 1.0;
    if (max_side > max_dim) {
        scale = static_cast<double>(max_dim) / static_cast<double>(max_side);
    } else if (max_side * 2u <= max_dim && min_side < 1600u) {
        scale = 2.0;
    } else if (static_cast<uint32_t>(std::floor(max_side * 1.5)) <= max_dim && min_side < 2000u) {
        scale = 1.5;
    }

    out_w = std::max(1u, std::min(max_dim, static_cast<uint32_t>(std::round(tw * scale))));
    out_h = std::max(1u, std::min(max_dim, static_cast<uint32_t>(std::round(th * scale))));

    uint64_t dst_px = static_cast<uint64_t>(out_w) * static_cast<uint64_t>(out_h);
    std::vector<uint8_t> out_rgba(static_cast<size_t>(dst_px * 4u));

    if (out_w == tw && out_h == th) {
        for (size_t i = 0; i < luma.size(); ++i) {
            uint8_t v = luma[i];
            out_rgba[i * 4u + 0] = v;
            out_rgba[i * 4u + 1] = v;
            out_rgba[i * 4u + 2] = v;
            out_rgba[i * 4u + 3] = 255u;
        }
    } else {
        double sx_step = static_cast<double>(tw) / static_cast<double>(out_w);
        double sy_step = static_cast<double>(th) / static_cast<double>(out_h);
        for (uint32_t dy = 0; dy < out_h; ++dy) {
            double sy = std::clamp((dy + 0.5) * sy_step - 0.5, 0.0, static_cast<double>(th - 1u));
            uint32_t y0 = static_cast<uint32_t>(std::floor(sy));
            uint32_t y1 = std::min(th - 1u, y0 + 1u);
            double fy = sy - y0;
            size_t r0 = static_cast<size_t>(y0) * tw;
            size_t r1 = static_cast<size_t>(y1) * tw;
            size_t dr = static_cast<size_t>(dy) * out_w * 4u;
            for (uint32_t dx = 0; dx < out_w; ++dx) {
                double sx = std::clamp((dx + 0.5) * sx_step - 0.5, 0.0, static_cast<double>(tw - 1u));
                uint32_t x0 = static_cast<uint32_t>(std::floor(sx));
                uint32_t x1 = std::min(tw - 1u, x0 + 1u);
                double fx = sx - x0;
                double v00 = luma[r0 + x0];
                double v10 = luma[r0 + x1];
                double v01 = luma[r1 + x0];
                double v11 = luma[r1 + x1];
                double v = (v00 * (1.0 - fx) + v10 * fx) * (1.0 - fy)
                         + (v01 * (1.0 - fx) + v11 * fx) * fy;
                uint8_t u = static_cast<uint8_t>(std::clamp(std::round(v), 0.0, 255.0));
                out_rgba[dr + dx * 4u + 0] = u;
                out_rgba[dr + dx * 4u + 1] = u;
                out_rgba[dr + dx * 4u + 2] = u;
                out_rgba[dr + dx * 4u + 3] = 255u;
            }
        }
    }
    return out_rgba;
}

static void append_dedup_line(std::vector<OcrLineOut> &all, OcrLineOut &&cand) {
    double cy = cand.y + cand.h * 0.5;
    for (auto const &ex : all) {
        if (ex.text == cand.text) {
            double ecy = ex.y + ex.h * 0.5;
            double tol = 0.5 * std::max(0.002, std::min(ex.h, cand.h));
            if (std::fabs(cy - ecy) <= tol && std::fabs(ex.x - cand.x) <= 0.05) {
                return;
            }
        }
    }
    all.push_back(std::move(cand));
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

        uint32_t max_dim = OcrEngine::MaxImageDimension();
        if (max_dim < 512u) max_dim = 4096u;

        // Single tile fast path when full image fits inside MaxImageDimension;
        // otherwise split into overlapping tiles (64px overlap) so tall scrolling / 5K images never drop text.
        uint32_t full_w = static_cast<uint32_t>(w);
        uint32_t full_h = static_cast<uint32_t>(h);
        uint32_t tile_cap = std::min(max_dim, 3200u);
        uint32_t overlap = 64u;
        bool use_tiling = (full_w > max_dim || full_h > max_dim);

        double inv_full_w = 1.0 / static_cast<double>(full_w);
        double inv_full_h = 1.0 / static_cast<double>(full_h);

        std::vector<OcrLineOut> lines_out;

        uint32_t step_y = use_tiling ? (tile_cap > overlap ? tile_cap - overlap : tile_cap) : full_h;
        uint32_t step_x = use_tiling ? (tile_cap > overlap ? tile_cap - overlap : tile_cap) : full_w;

        for (uint32_t ty = 0; ty < full_h; ty += step_y) {
            uint32_t th = use_tiling ? std::min(tile_cap, full_h - ty) : full_h;
            for (uint32_t tx = 0; tx < full_w; tx += step_x) {
                uint32_t tw = use_tiling ? std::min(tile_cap, full_w - tx) : full_w;

                uint32_t proc_w = 0, proc_h = 0;
                std::vector<uint8_t> tile_rgba = preprocess_ocr_tile(
                    rgba_ptr, w, tx, ty, tw, th, max_dim, proc_w, proc_h
                );
                if (tile_rgba.empty() || proc_w == 0 || proc_h == 0) continue;

                auto ibuf = CryptographicBuffer::CreateFromByteArray(
                    winrt::array_view<uint8_t const>(tile_rgba.data(), static_cast<uint32_t>(tile_rgba.size()))
                );

                SoftwareBitmap bmp = SoftwareBitmap::CreateCopyFromBuffer(
                    ibuf,
                    BitmapPixelFormat::Rgba8,
                    static_cast<int32_t>(proc_w),
                    static_cast<int32_t>(proc_h),
                    BitmapAlphaMode::Straight
                );

                OcrResult result = engine.RecognizeAsync(bmp).get();
                double sx_to_tile = static_cast<double>(tw) / static_cast<double>(proc_w);
                double sy_to_tile = static_cast<double>(th) / static_cast<double>(proc_h);

                for (auto const &line : result.Lines()) {
                    OcrLineOut lout;
                    lout.text = wide_to_utf8(line.Text());
                    double lx = 1.0, ly = 1.0, rx = 0.0, ry = 0.0;
                    bool has_box = false;

                    for (auto const &word : line.Words()) {
                        auto r = word.BoundingRect();
                        double full_x = static_cast<double>(tx) + r.X * sx_to_tile;
                        double full_y = static_cast<double>(ty) + r.Y * sy_to_tile;
                        double full_ww = r.Width * sx_to_tile;
                        double full_hh = r.Height * sy_to_tile;

                        double wx = full_x * inv_full_w;
                        double wy = 1.0 - ((full_y + full_hh) * inv_full_h); // Apple Vision bottom-left origin
                        double ww = full_ww * inv_full_w;
                        double wh = full_hh * inv_full_h;

                        if (!has_box) {
                            lx = wx; ly = wy; rx = wx + ww; ry = wy + wh;
                            has_box = true;
                        } else {
                            if (wx < lx) lx = wx;
                            if (wy < ly) ly = wy;
                            if (wx + ww > rx) rx = wx + ww;
                            if (wy + wh > ry) ry = wy + wh;
                        }

                        lout.tokens.push_back(OcrTokenOut{ wide_to_utf8(word.Text()), wx, wy, ww, wh });
                    }
                    if (!has_box) { lx = ly = 0.0; rx = ry = 0.0; }
                    lout.x = lx;
                    lout.y = ly;
                    lout.w = rx - lx;
                    lout.h = ry - ly;
                    if (use_tiling) {
                        append_dedup_line(lines_out, std::move(lout));
                    } else {
                        lines_out.push_back(std::move(lout));
                    }
                }
                if (!use_tiling || tx + tw >= full_w) break;
            }
            if (!use_tiling || ty + th >= full_h) break;
        }

        std::string out;
        out.reserve(1024);
        out += "[";
        for (size_t i = 0; i < lines_out.size(); ++i) {
            if (i > 0) out += ",";
            auto const &l = lines_out[i];
            out += "{\"text\":\"";
            out += escape_json(l.text);
            out += "\",\"x\":"; append_json_double(out, l.x);
            out += ",\"y\":";   append_json_double(out, l.y);
            out += ",\"w\":";   append_json_double(out, l.w);
            out += ",\"h\":";   append_json_double(out, l.h);
            out += ",\"tokens\":[";
            for (size_t j = 0; j < l.tokens.size(); ++j) {
                if (j > 0) out += ",";
                auto const &t = l.tokens[j];
                out += "{\"text\":\"";
                out += escape_json(t.text);
                out += "\",\"x\":"; append_json_double(out, t.x);
                out += ",\"y\":";   append_json_double(out, t.y);
                out += ",\"w\":";   append_json_double(out, t.w);
                out += ",\"h\":";   append_json_double(out, t.h);
                out += "}";
            }
            out += "]}";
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
