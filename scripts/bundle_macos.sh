#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP_SRC_DIR="$ROOT_DIR/app"
DIST_DIR="$ROOT_DIR/dist"
APP_BUNDLE="$DIST_DIR/SpatterShot.app"
CONTENTS_DIR="$APP_BUNDLE/Contents"
MACOS_DIR="$CONTENTS_DIR/MacOS"
RES_DIR="$CONTENTS_DIR/Resources"
BLOOD_BIN="${BLOOD_BIN:-$HOME/.local/blood/blood}"
VERSION="1.0.0"

if [[ ! -x "$BLOOD_BIN" ]]; then
  echo "error: blood compiler not found at $BLOOD_BIN (set BLOOD_BIN)" >&2
  exit 1
fi

echo "==> Building SpatterShot $VERSION (release)..."
(cd "$APP_SRC_DIR" && "$BLOOD_BIN" build --release -o app)

echo "==> Assembling $APP_BUNDLE..."
rm -rf "$APP_BUNDLE"
mkdir -p "$MACOS_DIR" "$RES_DIR"
cp "$APP_SRC_DIR/app" "$MACOS_DIR/SpatterShot"
chmod +x "$MACOS_DIR/SpatterShot"

echo "==> Verifying 0-Network binary linkage..."
OTOOL_OUT="$(otool -L "$MACOS_DIR/SpatterShot")"
if echo "$OTOOL_OUT" | grep -Eqi '(CFNetwork|Network\.framework|WebKit|NSURLSession|libcurl|libssl)'; then
  echo "error: unexpected network framework linked into SpatterShot binary:" >&2
  echo "$OTOOL_OUT" >&2
  exit 1
fi

echo "==> Generating AppIcon.icns..."
TMP_ICON_DIR="$(mktemp -d "${TMPDIR:-/tmp}/spattershot_icon.XXXXXX")"
trap 'rm -rf "$TMP_ICON_DIR"' EXIT

cat > "$TMP_ICON_DIR/gen_icon.m" <<'OBJC'
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <math.h>

static void render_icon(int px, NSString *outPath) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:px
                      pixelsHigh:px
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace
                     bytesPerRow:px * 4
                    bitsPerPixel:32];
    NSGraphicsContext *gctx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:gctx];
    CGContextRef ctx = gctx.CGContext;

    CGFloat s = (CGFloat)px;
    CGFloat pad = s * 0.085;
    CGRect box = CGRectMake(pad, pad, s - 2.0 * pad, s - 2.0 * pad);
    CGFloat rad = box.size.width * 0.225;

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();

    // Soft outer shadow
    CGContextSaveGState(ctx);
    CGFloat shadowCol[4] = {0.0, 0.0, 0.0, 0.42};
    CGColorRef sc = CGColorCreate(cs, shadowCol);
    CGContextSetShadowWithColor(ctx, CGSizeMake(0, -s * 0.018), s * 0.04, sc);
    NSBezierPath *squircle = [NSBezierPath bezierPathWithRoundedRect:box xRadius:rad yRadius:rad];
    [[NSColor colorWithSRGBRed:0.06 green:0.07 blue:0.11 alpha:1.0] setFill];
    [squircle fill];
    CGColorRelease(sc);
    CGContextRestoreGState(ctx);

    // Clip to squircle for gradient background
    CGContextSaveGState(ctx);
    [squircle addClip];
    CGFloat bgComps[8] = {
        0.10, 0.12, 0.19, 1.0,
        0.04, 0.05, 0.08, 1.0
    };
    CGFloat locs[2] = {0.0, 1.0};
    CGGradientRef bgGrad = CGGradientCreateWithColorComponents(cs, bgComps, locs, 2);
    CGContextDrawLinearGradient(ctx, bgGrad,
        CGPointMake(box.origin.x, CGRectGetMaxY(box)),
        CGPointMake(CGRectGetMaxX(box), box.origin.y), 0);
    CGGradientRelease(bgGrad);

    // Subtle crimson radial glow
    CGFloat glowComps[8] = {
        0.92, 0.22, 0.28, 0.30,
        0.92, 0.22, 0.28, 0.0
    };
    CGGradientRef glow = CGGradientCreateWithColorComponents(cs, glowComps, locs, 2);
    CGPoint center = CGPointMake(s * 0.50, s * 0.50);
    CGContextDrawRadialGradient(ctx, glow, center, 0.0, center, s * 0.42, 0);
    CGGradientRelease(glow);
    CGContextRestoreGState(ctx);

    // Inner glass border
    NSBezierPath *border = [NSBezierPath bezierPathWithRoundedRect:CGRectInset(box, s * 0.008, s * 0.008)
                                                           xRadius:rad * 0.96
                                                           yRadius:rad * 0.96];
    [[NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.14] setStroke];
    [border setLineWidth:fmax(1.0, s * 0.014)];
    [border stroke];

    // Viewfinder corner brackets (screenshot studio)
    CGFloat vf = s * 0.22;
    CGFloat vfLen = s * 0.115;
    CGFloat lw = fmax(1.5, s * 0.036);
    [[NSColor colorWithSRGBRed:0.93 green:0.95 blue:0.98 alpha:0.92] setStroke];
    CGContextSetLineWidth(ctx, lw);
    CGContextSetLineCap(ctx, kCGLineCapRound);
    CGContextSetLineJoin(ctx, kCGLineJoinRound);
    CGFloat x0 = vf, y0 = vf, x1 = s - vf, y1 = s - vf;
    CGPoint corners[4][3] = {
        {{x0, y0 + vfLen}, {x0, y0}, {x0 + vfLen, y0}},
        {{x1 - vfLen, y0}, {x1, y0}, {x1, y0 + vfLen}},
        {{x1, y1 - vfLen}, {x1, y1}, {x1 - vfLen, y1}},
        {{x0 + vfLen, y1}, {x0, y1}, {x0, y1 - vfLen}}
    };
    for (int i = 0; i < 4; i++) {
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, corners[i][0].x, corners[i][0].y);
        CGContextAddLineToPoint(ctx, corners[i][1].x, corners[i][1].y);
        CGContextAddLineToPoint(ctx, corners[i][2].x, corners[i][2].y);
        CGContextStrokePath(ctx);
    }

    // Crimson redaction pill bar across center
    CGRect bar = CGRectMake(s * 0.28, s * 0.41, s * 0.44, s * 0.18);
    NSBezierPath *barPath = [NSBezierPath bezierPathWithRoundedRect:bar xRadius:s * 0.05 yRadius:s * 0.05];
    CGContextSaveGState(ctx);
    [barPath addClip];
    CGFloat redComps[8] = {
        0.96, 0.28, 0.34, 1.0,
        0.82, 0.14, 0.22, 1.0
    };
    CGGradientRef redGrad = CGGradientCreateWithColorComponents(cs, redComps, locs, 2);
    CGContextDrawLinearGradient(ctx, redGrad,
        CGPointMake(bar.origin.x, CGRectGetMaxY(bar)),
        CGPointMake(CGRectGetMaxX(bar), bar.origin.y), 0);
    CGGradientRelease(redGrad);
    CGContextRestoreGState(ctx);

    // Three crisp "masked secret" dots inside the crimson pill
    [[NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.95] setFill];
    CGFloat dotR = s * 0.030;
    for (int d = -1; d <= 1; d++) {
        CGFloat cx = s * 0.50 + d * (s * 0.105);
        CGFloat cy = s * 0.50;
        NSBezierPath *dot = [NSBezierPath bezierPathWithOvalInRect:CGRectMake(cx - dotR, cy - dotR, dotR * 2, dotR * 2)];
        [dot fill];
    }

    CGColorSpaceRelease(cs);
    [NSGraphicsContext restoreGraphicsState];

    NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    [png writeToFile:outPath atomically:YES];
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc < 2) return 1;
        NSString *dir = [NSString stringWithUTF8String:argv[1]];
        struct { int px; const char *name; } specs[] = {
            {16, "icon_16x16.png"},
            {32, "icon_16x16@2x.png"},
            {32, "icon_32x32.png"},
            {64, "icon_32x32@2x.png"},
            {128, "icon_128x128.png"},
            {256, "icon_128x128@2x.png"},
            {256, "icon_256x256.png"},
            {512, "icon_256x256@2x.png"},
            {512, "icon_512x512.png"},
            {1024, "icon_512x512@2x.png"}
        };
        for (size_t i = 0; i < sizeof(specs)/sizeof(specs[0]); i++) {
            NSString *p = [dir stringByAppendingPathComponent:[NSString stringWithUTF8String:specs[i].name]];
            render_icon(specs[i].px, p);
        }
    }
    return 0;
}
OBJC

ICONSET_DIR="$TMP_ICON_DIR/AppIcon.iconset"
mkdir -p "$ICONSET_DIR"
clang -O2 -fobjc-arc -framework AppKit -framework CoreGraphics "$TMP_ICON_DIR/gen_icon.m" -o "$TMP_ICON_DIR/gen_icon"
"$TMP_ICON_DIR/gen_icon" "$ICONSET_DIR"
iconutil -c icns "$ICONSET_DIR" -o "$RES_DIR/AppIcon.icns"

echo "==> Writing Contents/Info.plist..."
cat > "$CONTENTS_DIR/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>SpatterShot</string>
    <key>CFBundleDisplayName</key>
    <string>SpatterShot</string>
    <key>CFBundleIdentifier</key>
    <string>com.spattershot.app</string>
    <key>CFBundleVersion</key>
    <string>$VERSION</string>
    <key>CFBundleShortVersionString</key>
    <string>$VERSION</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleExecutable</key>
    <string>SpatterShot</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>LSMinimumSystemVersion</key>
    <string>13.0</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.productivity</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSSupportsAutomaticGraphicsSwitching</key>
    <true/>
    <key>NSScreenCaptureUsageDescription</key>
    <string>SpatterShot captures screen areas locally to auto-redact secrets. Zero network access.</string>
    <key>NSAccessibilityUsageDescription</key>
    <string>SpatterShot optionally posts scroll wheel events during automatic scrolling capture. Manual scrolling capture works without this permission.</string>
    <key>CFBundleDocumentTypes</key>
    <array>
        <dict>
            <key>CFBundleTypeName</key>
            <string>Image</string>
            <key>CFBundleTypeRole</key>
            <string>Editor</string>
            <key>LSHandlerRank</key>
            <string>Alternate</string>
            <key>LSItemContentTypes</key>
            <array>
                <string>public.png</string>
                <string>public.jpeg</string>
                <string>public.tiff</string>
                <string>org.webmproject.webp</string>
                <string>public.heic</string>
            </array>
        </dict>
    </array>
</dict>
</plist>
EOF

SIGN_IDENTITY="${CODESIGN_IDENTITY:--}"
echo "==> Code signing $APP_BUNDLE (identity: $SIGN_IDENTITY, Hardened Runtime + 0-Network entitlements)..."
codesign --force --deep --options runtime --entitlements "$ROOT_DIR/scripts/entitlements.plist" --sign "$SIGN_IDENTITY" "$APP_BUNDLE"
codesign --verify --deep --strict "$APP_BUNDLE"

if [[ -n "${NOTARY_PROFILE:-}" && "$SIGN_IDENTITY" != "-" ]]; then
  echo "==> Submitting $APP_BUNDLE for Apple notarization (profile: $NOTARY_PROFILE)..."
  NOTARY_ZIP="$TMP_ICON_DIR/SpatterShot-notary.zip"
  ditto -c -k --keepParent "$APP_BUNDLE" "$NOTARY_ZIP"
  xcrun notarytool submit "$NOTARY_ZIP" --keychain-profile "$NOTARY_PROFILE" --wait
  xcrun stapler staple "$APP_BUNDLE"
fi

echo "==> Done: $APP_BUNDLE"
"$MACOS_DIR/SpatterShot" --version
ls -lh "$MACOS_DIR/SpatterShot" "$RES_DIR/AppIcon.icns"
