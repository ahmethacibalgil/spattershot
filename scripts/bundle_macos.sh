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

    // Subtle microscope glass slide behind the blood spatter (Dexter analysis slide motif)
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, s * 0.50, s * 0.475);
    CGContextRotateCTM(ctx, -0.09);
    CGRect slideRect = CGRectMake(-s * 0.245, -s * 0.115, s * 0.49, s * 0.23);
    NSBezierPath *slide = [NSBezierPath bezierPathWithRoundedRect:slideRect xRadius:s * 0.020 yRadius:s * 0.020];
    [[NSColor colorWithSRGBRed:0.78 green:0.88 blue:0.98 alpha:0.10] setFill];
    [slide fill];
    [[NSColor colorWithSRGBRed:0.88 green:0.94 blue:1.0 alpha:0.32] setStroke];
    [slide setLineWidth:fmax(1.0, s * 0.012)];
    [slide stroke];
    // Slide glass specular streak
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 0.07);
    CGContextFillRect(ctx, CGRectMake(-s * 0.20, s * 0.035, s * 0.40, s * 0.028));
    CGContextRestoreGState(ctx);

    // Subtle forensic crosshair behind spatter
    if (s >= 64.0) {
        CGContextSaveGState(ctx);
        [[NSColor colorWithSRGBRed:0.90 green:0.94 blue:1.0 alpha:0.16] setStroke];
        CGContextSetLineWidth(ctx, fmax(1.0, s * 0.007));
        CGFloat ch = s * 0.215;
        CGContextBeginPath(ctx);
        CGContextMoveToPoint(ctx, s * 0.50 - ch, s * 0.48);
        CGContextAddLineToPoint(ctx, s * 0.50 + ch, s * 0.48);
        CGContextMoveToPoint(ctx, s * 0.50, s * 0.48 - ch);
        CGContextAddLineToPoint(ctx, s * 0.50, s * 0.48 + ch);
        CGContextStrokePath(ctx);
        CGContextRestoreGState(ctx);
    }

    // Organic arterial blood spatter + satellite cast-off droplets (Dexter analysis slide motif)
    CGContextSaveGState(ctx);
    CGFloat spShadowCol[4] = {0.0, 0.0, 0.0, 0.55};
    CGColorRef spShadow = CGColorCreate(cs, spShadowCol);
    CGContextSetShadowWithColor(ctx, CGSizeMake(0, -s * 0.010), s * 0.022, spShadow);
    CGColorRelease(spShadow);

    NSBezierPath *spatter = [NSBezierPath bezierPath];
    CGPoint spCenter = CGPointMake(s * 0.495, s * 0.48);
    // Asymmetric, natural blood pool with stretched cast-off fingers
    const int lobes = 16;
    CGFloat radii[16] = {
        0.102, 0.148, 0.088, 0.118, 0.094, 0.172, 0.092, 0.124,
        0.084, 0.156, 0.096, 0.132, 0.086, 0.162, 0.095, 0.112
    };
    CGFloat angleJitter[16] = {
        0.00, 0.08, -0.05, 0.10, -0.06, 0.05, -0.09, 0.04,
        -0.04, 0.11, -0.07, 0.06, -0.08, 0.09, -0.04, 0.05
    };
    CGPoint pts[16];
    for (int i = 0; i < lobes; i++) {
        double a = (double)i * (2.0 * M_PI / (double)lobes) + angleJitter[i] - 0.25;
        CGFloat rr = radii[i] * s;
        pts[i] = CGPointMake(spCenter.x + (CGFloat)cos(a) * rr, spCenter.y + (CGFloat)sin(a) * rr);
    }
    CGPoint firstMid = CGPointMake((pts[lobes - 1].x + pts[0].x) * 0.5, (pts[lobes - 1].y + pts[0].y) * 0.5);
    [spatter moveToPoint:firstMid];
    for (int i = 0; i < lobes; i++) {
        CGPoint p = pts[i];
        CGPoint next = pts[(i + 1) % lobes];
        CGPoint mid = CGPointMake((p.x + next.x) * 0.5, (p.y + next.y) * 0.5);
        [spatter curveToPoint:mid controlPoint1:p controlPoint2:p];
    }
    [spatter closePath];

    // Tear-shaped / elongated satellite droplets fanning out radially
    struct { CGFloat dx, dy, rx, ry, rot; } drops[] = {
        {  0.195,  0.145, 0.032, 0.017,  0.64 },
        {  0.250,  0.185, 0.014, 0.009,  0.64 },
        {  0.232,  0.058, 0.018, 0.011,  0.24 },
        {  0.178, -0.132, 0.034, 0.018, -0.64 },
        {  0.242, -0.182, 0.015, 0.010, -0.64 },
        { -0.186,  0.105, 0.029, 0.016, -0.52 },
        { -0.240,  0.145, 0.013, 0.009, -0.52 },
        { -0.168, -0.142, 0.031, 0.017,  0.72 },
        { -0.220, -0.192, 0.013, 0.009,  0.72 },
        { -0.052,  0.212, 0.022, 0.012,  1.32 },
        {  0.048, -0.215, 0.026, 0.013, -1.36 },
        {  0.128,  0.198, 0.015, 0.010,  0.96 },
        { -0.112, -0.212, 0.014, 0.010,  1.02 },
        {  0.255, -0.018, 0.011, 0.009, -0.08 }
    };
    for (size_t i = 0; i < sizeof(drops)/sizeof(drops[0]); i++) {
        CGFloat dx = drops[i].dx * s, dy = drops[i].dy * s;
        CGFloat rx = drops[i].rx * s, ry = drops[i].ry * s;
        NSAffineTransform *tx = [NSAffineTransform transform];
        [tx translateXBy:spCenter.x + dx yBy:spCenter.y + dy];
        [tx rotateByRadians:drops[i].rot];
        NSBezierPath *dPath = [NSBezierPath bezierPathWithOvalInRect:CGRectMake(-rx, -ry, rx * 2.0, ry * 2.0)];
        [dPath transformUsingAffineTransform:tx];
        [spatter appendBezierPath:dPath];
    }

    // Fill spatter with wet deep crimson-to-arterial-ruby radial gradient (startRadius 0.0!)
    CGContextSaveGState(ctx);
    [spatter addClip];
    CGFloat bloodComps[12] = {
        0.96, 0.16, 0.25, 1.0,
        0.74, 0.05, 0.12, 1.0,
        0.34, 0.015, 0.05, 1.0
    };
    CGFloat bloodLocs[3] = {0.0, 0.56, 1.0};
    CGGradientRef bloodGrad = CGGradientCreateWithColorComponents(cs, bloodComps, bloodLocs, 3);
    CGContextDrawRadialGradient(ctx, bloodGrad,
        CGPointMake(spCenter.x - s * 0.032, spCenter.y + s * 0.035), 0.0,
        spCenter, s * 0.26, kCGGradientDrawsAfterEndLocation);
    CGGradientRelease(bloodGrad);

    // Subtle wet specular highlight (no hole artifact)
    CGContextSetRGBFillColor(ctx, 1.0, 0.86, 0.88, 0.22);
    NSBezierPath *gloss = [NSBezierPath bezierPathWithOvalInRect:CGRectMake(spCenter.x - s * 0.070, spCenter.y + s * 0.018, s * 0.064, s * 0.030)];
    NSAffineTransform *gt = [NSAffineTransform transform];
    [gt translateXBy:spCenter.x - s * 0.038 yBy:spCenter.y + s * 0.033];
    [gt rotateByRadians:-0.48];
    [gt translateXBy:-(spCenter.x - s * 0.038) yBy:-(spCenter.y + s * 0.033)];
    [gloss transformUsingAffineTransform:gt];
    [gloss fill];
    CGContextRestoreGState(ctx);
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
