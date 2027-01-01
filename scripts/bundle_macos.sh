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
VERSION="1.1.5"
# The Blood compiler builds for this version. Info.plist, the cask, and the README name it too.
MIN_MACOS="15.0"

if [[ ! -x "$BLOOD_BIN" ]]; then
  echo "error: blood compiler not found at $BLOOD_BIN (set BLOOD_BIN)" >&2
  exit 1
fi

echo "==> Fetching verified Blood dependencies..."
(cd "$ROOT_DIR" && "$BLOOD_BIN" pkg fetch)

echo "==> Building SpatterShot $VERSION (release)..."
(cd "$APP_SRC_DIR" && "$BLOOD_BIN" build --release -o app)

echo "==> Assembling $APP_BUNDLE..."
rm -rf "$APP_BUNDLE"
mkdir -p "$MACOS_DIR" "$RES_DIR"
cp "$APP_SRC_DIR/app" "$MACOS_DIR/SpatterShot"
chmod +x "$MACOS_DIR/SpatterShot"

echo "==> Verifying that the binary cannot use the network..."
"$ROOT_DIR/scripts/check_network.sh" "$MACOS_DIR/SpatterShot"

echo "==> Verifying the lowest macOS version..."
BINARY_MIN="$(otool -l "$MACOS_DIR/SpatterShot" | awk '$1 == "minos" { print $2; exit }')"
if [[ "$BINARY_MIN" != "$MIN_MACOS" ]]; then
  echo "error: the binary needs macOS ${BINARY_MIN:-?}, but Info.plist says $MIN_MACOS" >&2
  exit 1
fi

echo "==> Generating AppIcon.icns..."
TMP_ICON_DIR="$(mktemp -d "${TMPDIR:-/tmp}/spattershot_icon.XXXXXX")"
trap 'rm -rf "$TMP_ICON_DIR"' EXIT

ICONSET_DIR="$TMP_ICON_DIR/AppIcon.iconset"
mkdir -p "$ICONSET_DIR"

if [[ -f "$ROOT_DIR/assets/AppIcon.png" ]]; then
  echo "    Using custom artwork: assets/AppIcon.png"
  SRC_ICON="$ROOT_DIR/assets/AppIcon.png"
  for spec in "16:icon_16x16.png" "32:icon_16x16@2x.png" "32:icon_32x32.png" "64:icon_32x32@2x.png" "128:icon_128x128.png" "256:icon_128x128@2x.png" "256:icon_256x256.png" "512:icon_256x256@2x.png" "512:icon_512x512.png" "1024:icon_512x512@2x.png"; do
    sz="${spec%%:*}"
    name="${spec##*:}"
    sips -z "$sz" "$sz" "$SRC_ICON" --out "$ICONSET_DIR/$name" >/dev/null
  done
  iconutil -c icns "$ICONSET_DIR" -o "$RES_DIR/AppIcon.icns"
else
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

    // Subtle VHS horizontal scanlines across viewfinder interior
    CGContextSaveGState(ctx);
    [squircle addClip];
    if (s >= 64.0) {
        CGFloat step = fmax(2.0, s * 0.022);
        CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 0.028);
        for (CGFloat yy = box.origin.y; yy < CGRectGetMaxY(box); yy += step * 2.0) {
            CGContextFillRect(ctx, CGRectMake(box.origin.x, yy, box.size.width, fmax(1.0, step * 0.55)));
        }
    }

    // Subtle deep crimson ambient glow behind the blood spatter
    CGFloat glowComps[8] = {
        0.86, 0.09, 0.19, 0.34,
        0.52, 0.02, 0.08, 0.0
    };
    CGGradientRef glow = CGGradientCreateWithColorComponents(cs, glowComps, locs, 2);
    CGPoint center = CGPointMake(s * 0.50, s * 0.50);
    CGContextDrawRadialGradient(ctx, glow, center, 0.0, center, s * 0.43, 0);
    CGGradientRelease(glow);
    CGContextRestoreGState(ctx);

    // Inner glass border
    NSBezierPath *border = [NSBezierPath bezierPathWithRoundedRect:CGRectInset(box, s * 0.008, s * 0.008)
                                                           xRadius:rad * 0.96
                                                           yRadius:rad * 0.96];
    [[NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.15] setStroke];
    [border setLineWidth:fmax(1.0, s * 0.014)];
    [border stroke];

    // Police VHS camcorder viewfinder corner brackets
    CGFloat vf = s * 0.19;
    CGFloat vfLen = s * 0.115;
    CGFloat lw = fmax(1.5, s * 0.030);
    [[NSColor colorWithSRGBRed:0.90 green:0.93 blue:0.98 alpha:0.88] setStroke];
    CGContextSetLineWidth(ctx, lw);
    CGContextSetLineCap(ctx, kCGLineCapSquare);
    CGContextSetLineJoin(ctx, kCGLineJoinMiter);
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

    // Subtle VHS REC indicator dot (top-left inside viewfinder)
    if (s >= 32.0) {
        CGPoint recPt = CGPointMake(s * 0.295, s * 0.725);
        CGFloat recR = fmax(1.8, s * 0.026);
        CGFloat recGlowComps[8] = {
            1.0, 0.18, 0.24, 0.65,
            1.0, 0.10, 0.18, 0.0
        };
        CGGradientRef recGlow = CGGradientCreateWithColorComponents(cs, recGlowComps, locs, 2);
        CGContextDrawRadialGradient(ctx, recGlow, recPt, 0.0, recPt, recR * 2.8, 0);
        CGGradientRelease(recGlow);
        [[NSColor colorWithSRGBRed:1.0 green:0.20 blue:0.26 alpha:0.98] setFill];
        [[NSBezierPath bezierPathWithOvalInRect:CGRectMake(recPt.x - recR, recPt.y - recR, recR * 2.0, recR * 2.0)] fill];

        // Minimal VHS timecode tick bars beside REC dot (only visible at >=64px)
        if (s >= 64.0) {
            [[NSColor colorWithSRGBRed:0.88 green:0.92 blue:0.98 alpha:0.78] setFill];
            CGFloat barH = fmax(1.5, s * 0.018);
            CGFloat barY = recPt.y - barH * 0.5;
            CGContextFillRect(ctx, CGRectMake(s * 0.345, barY, s * 0.055, barH));
            CGContextFillRect(ctx, CGRectMake(s * 0.415, barY, s * 0.026, barH));
        }
    }

    // Clean Dexter-style microscope glass slide inside police VHS viewfinder
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, s * 0.50, s * 0.465);
    CGContextRotateCTM(ctx, -0.075);

    // Soft glass slide shadow
    CGFloat slShCol[4] = {0.0, 0.0, 0.0, 0.52};
    CGColorRef slSh = CGColorCreate(cs, slShCol);
    CGContextSetShadowWithColor(ctx, CGSizeMake(0, -s * 0.014), s * 0.028, slSh);
    CGColorRelease(slSh);

    CGRect slideRect = CGRectMake(-s * 0.265, -s * 0.125, s * 0.53, s * 0.25);
    NSBezierPath *slide = [NSBezierPath bezierPathWithRoundedRect:slideRect xRadius:s * 0.022 yRadius:s * 0.022];
    CGContextSaveGState(ctx);
    [slide addClip];
    CGFloat glassComps[8] = {
        0.86, 0.93, 1.0, 0.18,
        0.65, 0.78, 0.94, 0.09
    };
    CGGradientRef gGrad = CGGradientCreateWithColorComponents(cs, glassComps, locs, 2);
    CGContextDrawLinearGradient(ctx, gGrad,
        CGPointMake(slideRect.origin.x, CGRectGetMaxY(slideRect)),
        CGPointMake(CGRectGetMaxX(slideRect), slideRect.origin.y), 0);
    CGGradientRelease(gGrad);
    // Subtle glossy glass reflection streak
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 0.08);
    CGContextFillRect(ctx, CGRectMake(-s * 0.265, s * 0.045, s * 0.53, s * 0.040));
    // Frosted label area on left end of microscope slide
    CGContextSetRGBFillColor(ctx, 0.92, 0.95, 1.0, 0.13);
    CGContextFillRect(ctx, CGRectMake(-s * 0.265, -s * 0.125, s * 0.115, s * 0.25));
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 0.20);
    CGContextFillRect(ctx, CGRectMake(-s * 0.150, -s * 0.125, s * 0.004, s * 0.25));
    CGContextRestoreGState(ctx);

    // Crisp slide glass border
    CGContextSetShadowWithColor(ctx, CGSizeZero, 0, NULL);
    [[NSColor colorWithSRGBRed:0.90 green:0.95 blue:1.0 alpha:0.46] setStroke];
    [slide setLineWidth:fmax(1.2, s * 0.012)];
    [slide stroke];

    // Slightly flattened, organic blood specimen resting cleanly inside the clear glass area
    CGPoint dc = CGPointMake(s * 0.048, -s * 0.004);
    CGFloat rx = s * 0.098;
    CGFloat ry = s * 0.072;
    const int dLobes = 12;
    CGFloat dScale[12] = { 1.04, 0.96, 1.02, 0.95, 1.05, 0.97, 1.03, 0.96, 1.06, 0.98, 1.01, 0.95 };
    CGPoint dPts[12];
    for (int i = 0; i < dLobes; i++) {
        double a = (double)i * (2.0 * M_PI / (double)dLobes) + 0.14;
        dPts[i] = CGPointMake(dc.x + (CGFloat)cos(a) * rx * dScale[i], dc.y + (CGFloat)sin(a) * ry * dScale[i]);
    }
    NSBezierPath *drop = [NSBezierPath bezierPath];
    CGPoint dFirstMid = CGPointMake((dPts[dLobes - 1].x + dPts[0].x) * 0.5, (dPts[dLobes - 1].y + dPts[0].y) * 0.5);
    [drop moveToPoint:dFirstMid];
    for (int i = 0; i < dLobes; i++) {
        CGPoint p = dPts[i];
        CGPoint next = dPts[(i + 1) % dLobes];
        CGPoint mid = CGPointMake((p.x + next.x) * 0.5, (p.y + next.y) * 0.5);
        [drop curveToPoint:mid controlPoint1:p controlPoint2:p];
    }
    [drop closePath];

    CGContextSaveGState(ctx);
    [drop addClip];
    // Flat wet specimen gradient: deep meniscus rim, richer ruby center
    CGFloat bloodComps[12] = {
        0.92, 0.14, 0.22, 0.98,
        0.70, 0.04, 0.11, 0.98,
        0.34, 0.012, 0.045, 0.99
    };
    CGFloat bloodLocs[3] = {0.0, 0.62, 1.0};
    CGGradientRef bloodGrad = CGGradientCreateWithColorComponents(cs, bloodComps, bloodLocs, 3);
    CGContextDrawRadialGradient(ctx, bloodGrad,
        CGPointMake(dc.x - rx * 0.24, dc.y + ry * 0.22), 0.0,
        dc, rx * 1.12, kCGGradientDrawsAfterEndLocation);
    CGGradientRelease(bloodGrad);

    // Subtle flattened wet sheen (avoids glassy sphere look)
    CGContextSetRGBFillColor(ctx, 1.0, 0.86, 0.88, 0.26);
    NSBezierPath *gloss = [NSBezierPath bezierPathWithOvalInRect:CGRectMake(dc.x - rx * 0.56, dc.y + ry * 0.22, rx * 0.58, ry * 0.26)];
    NSAffineTransform *gt = [NSAffineTransform transform];
    [gt translateXBy:dc.x - rx * 0.27 yBy:dc.y + ry * 0.35];
    [gt rotateByRadians:-0.26];
    [gt translateXBy:-(dc.x - rx * 0.27) yBy:-(dc.y + ry * 0.35)];
    [gloss transformUsingAffineTransform:gt];
    [gloss fill];
    CGContextRestoreGState(ctx);

    // Crisp dark capillary meniscus rim
    [[NSColor colorWithSRGBRed:0.24 green:0.01 blue:0.04 alpha:0.68] setStroke];
    [drop setLineWidth:fmax(1.0, s * 0.006)];
    [drop stroke];
    CGContextRestoreGState(ctx);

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

clang -O2 -fobjc-arc -framework AppKit -framework CoreGraphics "$TMP_ICON_DIR/gen_icon.m" -o "$TMP_ICON_DIR/gen_icon"
"$TMP_ICON_DIR/gen_icon" "$ICONSET_DIR"
iconutil -c icns "$ICONSET_DIR" -o "$RES_DIR/AppIcon.icns"
fi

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
    <key>NSHumanReadableCopyright</key>
    <string>Copyright © 2026 Ahmet Faruk Hacıbalgil</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleExecutable</key>
    <string>SpatterShot</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>LSMinimumSystemVersion</key>
    <string>$MIN_MACOS</string>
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

if [[ -n "${CODESIGN_IDENTITY:-}" ]]; then
  SIGN_IDENTITY="$CODESIGN_IDENTITY"
elif security find-identity -v -p codesigning 2>/dev/null | grep -q '"SpatterShot Local Dev"'; then
  SIGN_IDENTITY="SpatterShot Local Dev"
else
  SIGN_IDENTITY="-"
fi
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
