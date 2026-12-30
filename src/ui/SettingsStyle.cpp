#include "ui/SettingsStyle.h"

#include <QCache>
#include <QEnterEvent>
#include <QImage>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace SettingsStyle {
namespace {
struct LinearColor
{
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

const std::array<float, 256> &srgbToLinearLut()
{
    static const std::array<float, 256> lut = [] {
        std::array<float, 256> table{};
        for (int i = 0; i < 256; ++i) {
            const float c = static_cast<float>(i) / 255.0f;
            table[i] = c <= 0.04045f ? c / 12.92f
                                     : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return table;
    }();
    return lut;
}

inline float linearToSrgb(float l)
{
    const float c = std::clamp(l, 0.0f, 1.0f);
    return c <= 0.0031308f ? c * 12.92f
                           : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

inline LinearColor toLinear(const QColor &c)
{
    const auto &lut = srgbToLinearLut();
    const float a = static_cast<float>(c.alpha()) / 255.0f;
    return {lut[c.red()], lut[c.green()], lut[c.blue()], a};
}

inline LinearColor premul(const LinearColor &c)
{
    return {c.r * c.a, c.g * c.a, c.b * c.a, c.a};
}

inline LinearColor srcOverPremul(const LinearColor &dst, const LinearColor &srcPremul)
{
    const float inv = 1.0f - srcPremul.a;
    return {
        srcPremul.r + dst.r * inv,
        srcPremul.g + dst.g * inv,
        srcPremul.b + dst.b * inv,
        srcPremul.a + dst.a * inv,
    };
}

inline LinearColor lerpLinear(const LinearColor &a, const LinearColor &b, float t)
{
    const float u = 1.0f - t;
    return {a.r * u + b.r * t, a.g * u + b.g * t, a.b * u + b.b * t, a.a * u + b.a * t};
}

inline QRgb packPremulSrgb(const LinearColor &p, int x, int y)
{
    if (p.a <= 1e-5f) {
        return qRgba(0, 0, 0, 0);
    }
    const float a = std::clamp(p.a, 0.0f, 1.0f);
    const float invA = 1.0f / a;
    // Tiny deterministic ordered dither (±0.35 LSB) prevents 8-bit gradient banding.
    const float bayer = ((x & 1) + 2 * (y & 1) - 1.5f) * (0.24f / 255.0f);
    const float sr = std::clamp(linearToSrgb(p.r * invA) + bayer, 0.0f, 1.0f);
    const float sg = std::clamp(linearToSrgb(p.g * invA) + bayer, 0.0f, 1.0f);
    const float sb = std::clamp(linearToSrgb(p.b * invA) + bayer, 0.0f, 1.0f);
    const int ai = std::clamp(qRound(a * 255.0f), 0, 255);
    const int ri = std::clamp(qRound(sr * ai), 0, ai);
    const int gi = std::clamp(qRound(sg * ai), 0, ai);
    const int bi = std::clamp(qRound(sb * ai), 0, ai);
    return qRgba(ri, gi, bi, ai);
}

struct SdfSample
{
    float sd = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
};

// Taubin-normalized rounded-superellipse SDF: exact Euclidean distance on
// straight edges and true circles (p == 2), and uniform-width G2 curvature-
// continuous squircle shoulders (p ~= 2.6) for cards, buttons, and panels.
inline SdfSample roundedSuperellipseSd(float px, float py, float hx, float hy, float r, float p)
{
    const float sx = px < 0.0f ? -1.0f : 1.0f;
    const float sy = py < 0.0f ? -1.0f : 1.0f;
    const float ax = std::fabs(px);
    const float ay = std::fabs(py);
    const float bx = std::max(0.0f, hx - r);
    const float by = std::max(0.0f, hy - r);
    const float qx = ax - bx;
    const float qy = ay - by;

    if (qx > 0.0f && qy > 0.0f && r > 0.0f) {
        if (p <= 2.01f) {
            const float len = std::hypot(qx, qy);
            const float inv = 1.0f / std::max(len, 1e-5f);
            return {len - r, qx * inv * sx, qy * inv * sy};
        }
        const float m = std::max(qx, qy);
        const float u = qx / m;
        const float v = qy / m;
        const float up = std::pow(u, p);
        const float vp = std::pow(v, p);
        const float sum = up + vp;
        const float norm = m * std::pow(sum, 1.0f / p);
        const float gx = std::pow(qx / std::max(norm, 1e-5f), p - 1.0f);
        const float gy = std::pow(qy / std::max(norm, 1e-5f), p - 1.0f);
        const float glen = std::max(std::hypot(gx, gy), 1e-5f);
        return {(norm - r) / glen, (gx / glen) * sx, (gy / glen) * sy};
    }

    if (qx > qy) {
        return {qx - r, sx, 0.0f};
    }
    return {qy - r, 0.0f, sy};
}

// 4x4 rotated-grid-inspired stratified subpixel offsets in [-0.5, 0.5].
constexpr std::array<std::pair<float, float>, 16> kRgssOffsets = {{
    {-0.4375f, -0.3125f}, {-0.1875f, -0.4375f}, {0.0625f, -0.3125f}, {0.3125f, -0.4375f},
    {-0.3125f, -0.0625f}, {-0.0625f, -0.1875f}, {0.1875f, -0.0625f}, {0.4375f, -0.1875f},
    {-0.4375f,  0.1875f}, {-0.1875f,  0.0625f}, {0.0625f,  0.1875f}, {0.3125f,  0.0625f},
    {-0.3125f,  0.4375f}, {-0.0625f,  0.3125f}, {0.1875f,  0.4375f}, {0.4375f,  0.3125f},
}};

QCache<QByteArray, QImage> &surfaceCache()
{
    static QCache<QByteArray, QImage> cache(24 * 1024 * 1024);
    return cache;
}

QImage renderSurfaceSdf(int bw, int bh, float radiusPx, qreal dpr, int pad, const SurfaceSpec &spec)
{
    const int totalW = bw + pad * 2;
    const int totalH = bh + pad * 2;
    QImage img(totalW, totalH, QImage::Format_ARGB32_Premultiplied);
    if (img.isNull())
        return {};
    img.setDevicePixelRatio(dpr);

    const float hx = static_cast<float>(bw) * 0.5f;
    const float hy = static_cast<float>(bh) * 0.5f;
    const float maxR = std::min(hx, hy);
    const float r = std::clamp(radiusPx, 0.0f, maxR);
    // Use true semicircular SDF for pills/circles; smooth G2 squircle for cards/buttons.
    const float p = (r >= maxR * 0.84f || r < 1.5f) ? 2.0f : 2.6f;

    const LinearColor topLin = toLinear(spec.top);
    const LinearColor botLin = toLinear(spec.bottom);
    const bool hasFocus = spec.focusRing && spec.focusColor.alpha() > 0;
    const bool hasBorder = hasFocus || spec.outerBorder.alpha() > 0;
    const float borderW = hasFocus ? std::max(1.0f, static_cast<float>(spec.focusWidthPx))
                                   : (hasBorder ? 1.0f : 0.0f);
    const LinearColor borderLin = toLinear(hasFocus ? spec.focusColor : spec.outerBorder);
    const LinearColor hiLin = toLinear(QColor(255, 251, 244, std::clamp(spec.topHighlightAlpha, 0, 255)));
    const LinearColor loLin = toLinear(QColor(0, 0, 0, std::clamp(spec.bottomShadeAlpha, 0, 255)));
    const float shScale = (!spec.recessed && spec.shadowAlpha > 0)
        ? static_cast<float>(spec.shadowAlpha) / 255.0f
        : 0.0f;
    const float dprF = static_cast<float>(dpr);
    const float shOff1 = 0.7f * dprF;
    const float shSig1 = 1.15f * dprF;
    const float shOff2 = 1.65f * dprF;
    const float shSig2 = 2.65f * dprF;
    const float invBh = bh > 0 ? 1.0f / static_cast<float>(bh) : 0.0f;
    const float bandLimit = std::max(2.6f, borderW + 1.8f);

    auto evalSample = [&](float sx, float sy) -> LinearColor {
        const float px = sx - hx;
        const float py = sy - hy;
        const SdfSample s = roundedSuperellipseSd(px, py, hx, hy, r, p);

        LinearColor dst{};
        if (shScale > 0.0f && s.sd > -1.0f) {
            const float d1 = std::max(0.0f, roundedSuperellipseSd(px, py - shOff1, hx, hy, r, p).sd);
            const float d2 = std::max(0.0f, roundedSuperellipseSd(px, py - shOff2, hx, hy, r, p).sd);
            const float g1 = std::exp(-(d1 * d1) / (2.0f * shSig1 * shSig1));
            const float g2 = std::exp(-(d2 * d2) / (2.0f * shSig2 * shSig2));
            const float sa = std::clamp(shScale * (0.52f * g1 + 0.34f * g2), 0.0f, 1.0f);
            dst = {0.0f, 0.0f, 0.0f, sa};
        }

        if (s.sd <= 0.0f) {
            const float t = std::clamp(sy * invBh, 0.0f, 1.0f);
            const LinearColor fill = lerpLinear(topLin, botLin, t);
            LinearColor body = premul(fill);

            if (hasBorder && s.sd > -borderW) {
                // Single-pass rim directly blended over fill inside [-borderW, 0]
                // with zero double-blended exterior halo.
                body = srcOverPremul(body, premul(borderLin));
            } else {
                const float dIn = -(s.sd + borderW);
                if (dIn >= 0.0f && dIn < 1.15f) {
                    const float strip = std::clamp(1.0f - dIn / 1.15f, 0.0f, 1.0f);
                    const float up = std::pow(std::clamp(-s.ny, 0.0f, 1.0f), 1.15f);
                    const float dn = std::pow(std::clamp(s.ny, 0.0f, 1.0f), 1.15f);
                    const float wTop = spec.recessed ? dn : up;
                    const float wBot = spec.recessed ? up : dn;
                    if (hiLin.a > 0.0f && wTop > 0.001f) {
                        LinearColor h = hiLin;
                        h.a *= strip * wTop;
                        body = srcOverPremul(body, premul(h));
                    }
                    if (loLin.a > 0.0f && wBot > 0.001f) {
                        LinearColor l = loLin;
                        l.a *= strip * wBot;
                        body = srcOverPremul(body, premul(l));
                    }
                }
            }
            dst = srcOverPremul(dst, body);
        }
        return dst;
    };

    for (int y = 0; y < totalH; ++y) {
        auto *scan = reinterpret_cast<QRgb *>(img.scanLine(y));
        const float cy = static_cast<float>(y - pad) + 0.5f;
        for (int x = 0; x < totalW; ++x) {
            const float cx = static_cast<float>(x - pad) + 0.5f;
            const SdfSample center = roundedSuperellipseSd(cx - hx, cy - hy, hx, hy, r, p);
            if (center.sd < -bandLimit) {
                const float t = std::clamp(cy * invBh, 0.0f, 1.0f);
                scan[x] = packPremulSrgb(premul(lerpLinear(topLin, botLin, t)), x, y);
                continue;
            }
            if (shScale <= 0.0f && center.sd > 1.5f) {
                scan[x] = qRgba(0, 0, 0, 0);
                continue;
            }
            if (std::fabs(center.sd) > bandLimit) {
                scan[x] = packPremulSrgb(evalSample(cx, cy), x, y);
                continue;
            }
            LinearColor acc{};
            for (const auto &off : kRgssOffsets) {
                const LinearColor sample = evalSample(cx + off.first, cy + off.second);
                acc.r += sample.r;
                acc.g += sample.g;
                acc.b += sample.b;
                acc.a += sample.a;
            }
            constexpr float inv16 = 1.0f / 16.0f;
            acc.r *= inv16;
            acc.g *= inv16;
            acc.b *= inv16;
            acc.a *= inv16;
            scan[x] = packPremulSrgb(acc, x, y);
        }
    }
    return img;
}

struct SurfaceCacheKey
{
    int bw;
    int bh;
    int radiusMilli;
    int dprMilli;
    int pad;
    QRgb top;
    QRgb bottom;
    QRgb outerBorder;
    QRgb focusColor;
    int topHi;
    int botLo;
    int shadow;
    int focusWMilli;
    quint32 flags;
};

QColor neutralFocus(int alpha = 108)
{
    return QColor(232, 228, 219, alpha);
}

QRectF clippedStepRect(const QRectF &bounds, bool left)
{
    return left ? bounds.adjusted(0.0, 0.0, 12.0, 0.0)
                : bounds.adjusted(-12.0, 0.0, 0.0, 0.0);
}

void fillInnerEdgeStrip(QPainter &painter, const QPainterPath &outerPath, qreal dy, const QColor &color)
{
    if (color.alpha() <= 0)
        return;
    const QPainterPath strip = outerPath.subtracted(outerPath.translated(0.0, dy));
    painter.fillPath(strip, color);
}
} // namespace

qreal deviceScale(const QPaintDevice *device)
{
    return device ? qMax<qreal>(1.0, device->devicePixelRatioF()) : 1.0;
}

qreal snapPx(qreal value, qreal dpr)
{
    return std::round(value * dpr) / dpr;
}

QRectF snapRect(const QRectF &rect, qreal dpr)
{
    const qreal left = std::round(rect.left() * dpr) / dpr;
    const qreal top = std::round(rect.top() * dpr) / dpr;
    const qreal right = std::round(rect.right() * dpr) / dpr;
    const qreal bottom = std::round(rect.bottom() * dpr) / dpr;
    return QRectF(left, top, qMax<qreal>(0.0, right - left), qMax<qreal>(0.0, bottom - top));
}

QPainterPath continuousRoundedRect(const QRectF &rect, qreal radius)
{
    QPainterPath path;
    if (rect.isEmpty())
        return path;

    const qreal w = rect.width();
    const qreal h = rect.height();
    const qreal maxR = qMin(w, h) * 0.5;
    const qreal r = qBound<qreal>(0.0, radius, maxR);
    if (r <= 0.0) {
        path.addRect(rect);
        return path;
    }
    // Use true semicircular arcs for pills and circles.
    if (r >= maxR * 0.84) {
        path.addRoundedRect(rect, r, r);
        return path;
    }

    // Subtle Apple-style symmetric continuous corner (exact 0/90 deg tangents,
    // n ~= 2.8 superellipse shoulder — zero pinch or curvature kink).
    const qreal s = qMin(r * 1.18, maxR);
    const qreal c = s * 0.36;
    const qreal l = rect.left();
    const qreal t = rect.top();
    const qreal ri = rect.right();
    const qreal b = rect.bottom();

    path.moveTo(l + s, t);
    // Top-right corner
    path.lineTo(ri - s, t);
    path.cubicTo(ri - c, t, ri, t + c, ri, t + s);
    // Bottom-right corner
    path.lineTo(ri, b - s);
    path.cubicTo(ri, b - c, ri - c, b, ri - s, b);
    // Bottom-left corner
    path.lineTo(l + s, b);
    path.cubicTo(l + c, b, l, b - c, l, b - s);
    // Top-left corner
    path.lineTo(l, t + s);
    path.cubicTo(l, t + c, l + c, t, l + s, t);
    path.closeSubpath();
    return path;
}

void paintSurface(QPainter &painter, const QRectF &rawBounds, qreal radius, const SurfaceSpec &spec)
{
    if (rawBounds.isEmpty())
        return;

    const qreal dpr = deviceScale(painter.device());
    const int leftPx = qRound(rawBounds.left() * dpr);
    const int topPx = qRound(rawBounds.top() * dpr);
    const int rightPx = qRound(rawBounds.right() * dpr);
    const int bottomPx = qRound(rawBounds.bottom() * dpr);
    const int bw = rightPx - leftPx;
    const int bh = bottomPx - topPx;
    if (bw <= 0 || bh <= 0)
        return;

    // For oversized surfaces (> 2048px), fall back to vector path to bound cache RAM.
    if (bw > 2048 || bh > 2048) {
        const qreal px = 1.0 / dpr;
        const QRectF bounds(leftPx * px, topPx * px, bw * px, bh * px);
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QPainterPath fillPath = continuousRoundedRect(bounds, radius);
        QLinearGradient fill(bounds.topLeft(), bounds.bottomLeft());
        fill.setColorAt(0.0, spec.top);
        fill.setColorAt(1.0, spec.bottom);
        painter.fillPath(fillPath, fill);
        painter.restore();
        return;
    }

    const int pad = (!spec.recessed && spec.shadowAlpha > 0)
        ? qMax(2, static_cast<int>(std::ceil(4.5 * dpr)))
        : 0;
    const float radiusPx = static_cast<float>(qMax<qreal>(0.0, radius * dpr));

    SurfaceCacheKey keyData{};
    keyData.bw = bw;
    keyData.bh = bh;
    keyData.radiusMilli = qRound(radiusPx * 1000.0f);
    keyData.dprMilli = qRound(dpr * 1000.0);
    keyData.pad = pad;
    keyData.top = spec.top.rgba();
    keyData.bottom = spec.bottom.rgba();
    keyData.outerBorder = spec.outerBorder.rgba();
    keyData.focusColor = spec.focusColor.rgba();
    keyData.topHi = spec.topHighlightAlpha;
    keyData.botLo = spec.bottomShadeAlpha;
    keyData.shadow = spec.shadowAlpha;
    keyData.focusWMilli = qRound(spec.focusWidthPx * 1000.0);
    keyData.flags = (spec.recessed ? 1 : 0) | (spec.focusRing ? 2 : 0);
    const QByteArray key(reinterpret_cast<const char *>(&keyData), sizeof(keyData));

    QImage rendered;
    const QImage *cached = surfaceCache().object(key);
    if (!cached) {
        rendered = renderSurfaceSdf(bw, bh, radiusPx, dpr, pad, spec);
        // A rejected insert deletes its object. Draw from the local, implicitly
        // shared image even when a large surface cannot fit in the cache.
        const auto cost = rendered.sizeInBytes();
        if (cost > 0 && cost <= surfaceCache().maxCost())
            surfaceCache().insert(key, new QImage(rendered), cost);
        cached = &rendered;
    }

    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(QPointF(static_cast<qreal>(leftPx - pad) / dpr,
                              static_cast<qreal>(topPx - pad) / dpr),
                      *cached);
    painter.restore();
}

void paintCircleSdf(QPainter &painter, const QRectF &bounds, const QColor &top,
                    const QColor &bottom, const QColor &border,
                    int topHighlightAlpha, int shadowAlpha)
{
    SurfaceSpec spec;
    spec.top = top;
    spec.bottom = bottom;
    spec.outerBorder = border;
    spec.topHighlightAlpha = topHighlightAlpha;
    spec.bottomShadeAlpha = 0;
    spec.shadowAlpha = shadowAlpha;
    paintSurface(painter, bounds, qMin(bounds.width(), bounds.height()) * 0.5, spec);
}

void paintWindowShell(QPainter &painter, const QRectF &rawRect, qreal radius,
                      qreal sidebarWidth, bool active)
{
    const qreal dpr = deviceScale(painter.device());
    const qreal px = 1.0 / dpr;
    const QRectF rect = snapRect(rawRect, dpr);
    const QPainterPath shellPath = continuousRoundedRect(rect, radius);

    painter.save();
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect, Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::Antialiasing, true);

    painter.save();
    painter.setClipPath(shellPath, Qt::IntersectClip);

    if (sidebarWidth > 0.0) {
        const qreal splitX = snapPx(rect.left() + sidebarWidth, dpr);
        QLinearGradient sb(rect.topLeft(), rect.bottomLeft());
        sb.setColorAt(0.0, QColor(0x1d1c1a));
        sb.setColorAt(1.0, QColor(0x181715));
        painter.fillRect(QRectF(rect.left(), rect.top(), splitX - rect.left(), rect.height()), sb);

        QLinearGradient body(QPointF(splitX, rect.top()), QPointF(splitX, rect.bottom()));
        body.setColorAt(0.0, QColor(0x161514));
        body.setColorAt(1.0, QColor(0x141312));
        painter.fillRect(QRectF(splitX, rect.top(), rect.right() - splitX, rect.height()), body);

        // Crisp 1-device-pixel architectural divider between sidebar and content.
        painter.fillRect(QRectF(splitX - px, rect.top(), px, rect.height()),
                         QColor(255, 250, 240, 15));
        painter.fillRect(QRectF(splitX, rect.top(), px, rect.height()),
                         QColor(0, 0, 0, 72));
    } else {
        QLinearGradient body(rect.topLeft(), rect.bottomLeft());
        body.setColorAt(0.0, QColor(0x1e1d1b));
        body.setColorAt(1.0, QColor(0x191816));
        painter.fillRect(rect, body);
    }

    // Subtle 1-device-pixel top inner catchlight along the entire window rim.
    if (radius > 0.0) {
        fillInnerEdgeStrip(painter, shellPath, px,
                           QColor(255, 251, 244, active ? 26 : 14));
        fillInnerEdgeStrip(painter, shellPath, -px,
                           QColor(0, 0, 0, active ? 68 : 44));
    }
    painter.restore();

    // Subtle 1-device-pixel perimeter hairline so dark charcoal stays cleanly
    // separated from dark wallpapers or terminal windows behind it.
    if (radius > 0.0) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(255, 250, 240, active ? 28 : 16), px));
        const QRectF rimRect = rect.adjusted(px * 0.5, px * 0.5, -px * 0.5, -px * 0.5);
        painter.drawPath(continuousRoundedRect(rimRect, qMax<qreal>(0.0, radius - px * 0.5)));
    }

    painter.restore();
}

void paintButton(QPainter &painter, const QRectF &rect, qreal dpr, ButtonRole role,
                 const QString &labelText, const QIcon &btnIcon, const QSize &iconSz,
                 const QFont &font, bool enabled, bool hovered, bool down, bool focused)
{
    const qreal px = 1.0 / dpr;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (role == ButtonRole::StepLeft || role == ButtonRole::StepRight) {
        const bool left = role == ButtonRole::StepLeft;
        const QRectF r = snapRect(rect.adjusted(0.0, px, 0.0, -px * 3.0), dpr);
        // Stay strictly inside StepperFrame's 1-device-pixel outer rim and vertical dividers.
        const QRectF inner = left ? r.adjusted(px, px, -px, -px)
                                  : r.adjusted(px, px, -px, -px);
        const QRectF cap = clippedStepRect(inner, left);
        painter.save();
        painter.setClipRect(inner, Qt::IntersectClip);
        const qreal capR = qMax<qreal>(0.0, 7.5 - px);
        const QPainterPath capPath = continuousRoundedRect(cap, capR);
        if (enabled) {
            QLinearGradient fill(cap.topLeft(), cap.bottomLeft());
            if (down) {
                fill.setColorAt(0.0, QColor(0x181715));
                fill.setColorAt(1.0, QColor(0x1d1c19));
            } else if (hovered) {
                fill.setColorAt(0.0, QColor(0x32302c));
                fill.setColorAt(1.0, QColor(0x282623));
            } else {
                fill.setColorAt(0.0, QColor(0x292724));
                fill.setColorAt(1.0, QColor(0x22211e));
            }
            painter.fillPath(capPath, fill);
            if (!down)
                fillInnerEdgeStrip(painter, capPath, px, QColor(255, 251, 244, hovered ? 26 : 16));
            else
                fillInnerEdgeStrip(painter, capPath, px, QColor(0, 0, 0, 46));
        }
        if (focused) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(neutralFocus(108), px));
            const QRectF focusR = cap.adjusted(px * 0.5, px * 0.5, -px * 0.5, -px * 0.5);
            painter.drawPath(continuousRoundedRect(focusR, qMax<qreal>(0.0, capR - px * 0.5)));
        }
        painter.restore();

        painter.setFont(font);
        painter.setPen(enabled ? QColor(down ? secondaryText : SettingsStyle::text) : QColor(0x5d5953));
        painter.drawText(inner.translated(0.0, down ? px : 0.0), Qt::AlignCenter, labelText);
        painter.restore();
        return;
    }

    const QRectF bounds = snapRect(rect.adjusted(px * 2.0, px, -px * 2.0, -px * 3.0), dpr);
    QColor ink;

    if (role == ButtonRole::Primary) {
        SurfaceSpec spec;
        if (!enabled) {
            spec.top = QColor(0x33352c);
            spec.bottom = QColor(0x2d2f27);
            spec.outerBorder = QColor(12, 12, 10, 96);
            spec.topHighlightAlpha = 10;
            spec.bottomShadeAlpha = 22;
            ink = QColor(0x838578);
        } else if (down) {
            spec.top = QColor(0x7c9355);
            spec.bottom = QColor(0x748b4e);
            spec.outerBorder = QColor(12, 16, 8, 152);
            spec.topHighlightAlpha = 10;
            spec.bottomShadeAlpha = 50;
            spec.recessed = true;
            spec.focusRing = focused;
            spec.focusColor = QColor(242, 240, 232, 160);
            spec.focusWidthPx = 1.5;
            ink = QColor(accentInk);
        } else {
            spec.top = hovered ? QColor(0x9eb673) : QColor(0x93ac67);
            spec.bottom = hovered ? QColor(0x8ca561) : QColor(0x839c59);
            spec.outerBorder = QColor(12, 16, 8, 142);
            spec.topHighlightAlpha = hovered ? 56 : 44;
            spec.bottomShadeAlpha = 48;
            spec.shadowAlpha = hovered ? 58 : 48;
            spec.focusRing = focused;
            spec.focusColor = QColor(242, 240, 232, 160);
            spec.focusWidthPx = 1.5;
            ink = QColor(accentInk);
        }
        paintSurface(painter, bounds, 7.5, spec);
    } else if (role == ButtonRole::Secondary) {
        SurfaceSpec spec;
        if (!enabled) {
            spec.top = QColor(0x21201d);
            spec.bottom = QColor(0x1f1e1b);
            spec.outerBorder = QColor(0, 0, 0, 72);
            spec.topHighlightAlpha = 8;
            spec.bottomShadeAlpha = 18;
            ink = QColor(0x6e6a63);
        } else if (down) {
            spec.top = QColor(0x1d1c19);
            spec.bottom = QColor(0x201f1c);
            spec.outerBorder = QColor(8, 8, 7, 150);
            spec.topHighlightAlpha = 8;
            spec.bottomShadeAlpha = 48;
            spec.recessed = true;
            spec.focusRing = focused;
            spec.focusColor = neutralFocus(118);
            ink = QColor(secondaryText);
        } else {
            spec.top = hovered ? QColor(0x32302c) : QColor(0x2b2926);
            spec.bottom = hovered ? QColor(0x292724) : QColor(0x23221f);
            spec.outerBorder = QColor(8, 8, 7, 142);
            spec.topHighlightAlpha = hovered ? 32 : 24;
            spec.bottomShadeAlpha = 46;
            spec.shadowAlpha = hovered ? 44 : 34;
            spec.focusRing = focused;
            spec.focusColor = neutralFocus(118);
            ink = QColor(SettingsStyle::text);
        }
        paintSurface(painter, bounds, 7.5, spec);
    } else {
        if (!enabled) {
            ink = QColor(0x746560);
        } else {
            if (hovered || down || focused) {
                SurfaceSpec spec;
                spec.top = down ? QColor(0x261a18) : QColor(hovered ? 0x352420 : 0x261d1b);
                spec.bottom = down ? QColor(0x2a1c19) : QColor(hovered ? 0x2d1e1b : 0x221a18);
                spec.outerBorder = QColor(0, 0, 0, down ? 132 : 96);
                spec.topHighlightAlpha = down ? 8 : (hovered ? 20 : 12);
                spec.bottomShadeAlpha = down ? 44 : 28;
                spec.recessed = down;
                spec.focusRing = focused;
                spec.focusColor = QColor(225, 145, 130, 118);
                paintSurface(painter, bounds, 7.5, spec);
            }
            ink = QColor(hovered ? 0xeb9f90 : danger);
        }
    }

    const qreal gap = 7.0;
    const bool hasIcon = !btnIcon.isNull();
    const QSize sz = hasIcon ? iconSz : QSize(0, 0);
    painter.setFont(font);
    const qreal labelW = painter.fontMetrics().horizontalAdvance(labelText);
    const qreal totalW = labelW + (hasIcon ? sz.width() + gap : 0.0);
    const qreal yOffset = down ? px : 0.0;
    qreal x = snapPx(bounds.center().x() - totalW / 2.0, dpr);

    if (hasIcon) {
        const qreal iy = snapPx(bounds.center().y() - sz.height() / 2.0 + yOffset, dpr);
        const QRectF iconRect(x, iy, sz.width(), sz.height());
        QPixmap pix = btnIcon.pixmap(sz, dpr, QIcon::Normal);
        if (!enabled) {
            QPainter tint(&pix);
            tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
            tint.fillRect(pix.rect(), ink);
            tint.end();
        }
        painter.drawPixmap(iconRect.topLeft(), pix);
        x += sz.width() + gap;
    }

    painter.setPen(ink);
    painter.drawText(QRectF(x, bounds.top() + yOffset, labelW + 2.0, bounds.height()),
                     Qt::AlignLeft | Qt::AlignVCenter, labelText);
    painter.restore();
}

void applyCleanFont(QFont &font)
{
    // Grayscale antialiasing avoids harsh RGB subpixel fringing on warm dark
    // charcoal surfaces and stays sharp across 100/125/150/200% Wayland scales.
    font.setStyleStrategy(static_cast<QFont::StyleStrategy>(
        QFont::PreferAntialias | QFont::NoSubpixelAntialias));
    font.setHintingPreference(QFont::PreferNoHinting);
}

QPalette darkPalette()
{
    QPalette colors{QColor(panel)};
    colors.setColor(QPalette::Window, background);
    colors.setColor(QPalette::WindowText, text);
    colors.setColor(QPalette::Base, background);
    colors.setColor(QPalette::AlternateBase, panel);
    colors.setColor(QPalette::Text, text);
    colors.setColor(QPalette::Button, elevated);
    colors.setColor(QPalette::ButtonText, text);
    colors.setColor(QPalette::ToolTipBase, 0x262522);
    colors.setColor(QPalette::ToolTipText, text);
    colors.setColor(QPalette::Highlight, 0x3b3833);
    colors.setColor(QPalette::HighlightedText, text);
    colors.setColor(QPalette::Link, 0xc9c4ba);
    colors.setColor(QPalette::LinkVisited, 0xbab5ab);
    colors.setColor(QPalette::PlaceholderText, muted);
    for (auto role : {QPalette::ButtonText, QPalette::Text, QPalette::WindowText})
        colors.setColor(QPalette::Disabled, role, QColor(0x7c7870));
    return colors;
}

QString styleSheet()
{
    return QStringLiteral(R"(
        #divider { background: rgba(255, 250, 240, 14); }
        QLabel[secondary="true"] { color: %1; }
        #settingsError { color: %2; }
        QTreeWidget, QScrollArea { border: none; background: transparent; }
        QTreeWidget::item { border: none; padding: 0; }
        QTreeWidget::item:selected, QTreeWidget::item:hover { background: transparent; }
        QScrollBar:vertical { background: transparent; width: 6px; margin: 2px 0; }
        QScrollBar::handle:vertical { background: rgba(255, 250, 240, 42); border-radius: 3px; min-height: 28px; }
        QScrollBar::handle:vertical:hover { background: rgba(255, 250, 240, 68); }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }

        QSpinBox#pollIntervalSpin {
            background: transparent;
            border: none;
            color: %3;
            font-weight: 600;
            padding: 0 8px;
            selection-background-color: #3f3c37;
            selection-color: %3;
        }
        QSpinBox#pollIntervalSpin:focus {
            background: rgba(255, 250, 240, 10);
        }

        QToolTip {
            color: %3;
            background: #282623;
            border: 1px solid #3c3a35;
            border-radius: 6px;
            padding: 5px 8px;
        }

        QMenu {
            background: #22211e;
            border: 1px solid #393732;
            border-radius: 8px;
            padding: 4px;
            color: %3;
        }
        QMenu::item {
            padding: 6px 22px 6px 12px;
            border-radius: 5px;
        }
        QMenu::item:selected {
            background: #33312d;
            color: %3;
        }
        QMenu::separator {
            height: 1px;
            background: rgba(255, 250, 240, 16);
            margin: 4px 8px;
        }

        QMessageBox { background: transparent; }
        QMessageBox QLabel { color: %3; min-width: 280px; }
        QMessageBox QLabel#qt_msgbox_informativelabel { color: %1; }
        QLineEdit {
            background: #171614;
            color: %3;
            border: 1px solid #35332e;
            border-radius: 7px;
            padding: 7px 10px;
            selection-background-color: #3f3c37;
            selection-color: %3;
        }
        QLineEdit:focus {
            border-color: #94ad6b;
        }
    )").arg(QColor(muted).name(), QColor(danger).name(), QColor(text).name());
}

void SidebarFrame::paintEvent(QPaintEvent *)
{
    // Background is drawn seamlessly as part of SettingsWindow's unified window shell.
}

void CardFrame::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const qreal dpr = deviceScale(this);
    const qreal px = 1.0 / dpr;
    SurfaceSpec spec;
    spec.top = QColor(0x23221f);
    spec.bottom = QColor(0x1f1e1b);
    spec.outerBorder = QColor(8, 8, 7, 138);
    spec.topHighlightAlpha = 20;
    spec.bottomShadeAlpha = 46;
    spec.shadowAlpha = 50;
    // Leave subtle perimeter breathing room so the soft shadow never clips.
    paintSurface(painter, QRectF(rect()).adjusted(px * 2.0, px, -px * 2.0, -px * 4.0), 11.5, spec);
}

StepperFrame::StepperFrame(QWidget *parent) : QFrame(parent)
{
    setFixedHeight(32);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void StepperFrame::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const qreal dpr = deviceScale(this);
    const qreal px = 1.0 / dpr;
    const QRectF outer = snapRect(QRectF(rect()).adjusted(0.0, px, 0.0, -px * 3.0), dpr);

    // Subtle grounded contact shadow beneath the whole segmented control.
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 28));
    painter.drawPath(continuousRoundedRect(outer.adjusted(-px, px * 0.8, px, px * 1.8), 8.2));
    painter.restore();

    SurfaceSpec spec;
    spec.top = QColor(0x171614);
    spec.bottom = QColor(0x1b1a17);
    spec.outerBorder = QColor(8, 8, 7, 148);
    spec.topHighlightAlpha = 14;
    spec.bottomShadeAlpha = 54;
    spec.recessed = true;
    paintSurface(painter, outer, 7.5, spec);

    // Crisp 1-device-pixel vertical hairlines matching the 32px left/right caps.
    if (width() > 68) {
        const qreal xLeft = snapPx(32.0, dpr);
        const qreal xRight = snapPx(width() - 32.0, dpr);
        const qreal y1 = outer.top() + px;
        const qreal y2 = outer.bottom() - px;
        painter.fillRect(QRectF(xLeft - px, y1, px, y2 - y1), QColor(0, 0, 0, 118));
        painter.fillRect(QRectF(xLeft, y1, px, y2 - y1), QColor(255, 251, 244, 14));
        painter.fillRect(QRectF(xRight, y1, px, y2 - y1), QColor(0, 0, 0, 118));
        painter.fillRect(QRectF(xRight - px, y1, px, y2 - y1), QColor(255, 251, 244, 14));
    }
}

StatusDot::StatusDot(QWidget *parent) : QWidget(parent)
{
    setFixedSize(10, 10);
    setAttribute(Qt::WA_TransparentForMouseEvents);
}

void StatusDot::setColor(QRgb color)
{
    const QColor next(color);
    if (m_color != next) {
        m_color = next;
        update();
    }
}

QSize StatusDot::sizeHint() const
{
    return {10, 10};
}

void StatusDot::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const QRectF dot(1.5, 1.5, 7.0, 7.0);
    paintCircleSdf(painter, dot, m_color.lighter(110), m_color.darker(108),
                   QColor(0, 0, 0, 0), 48, 72);
}

ActionButton::ActionButton(Role role, const QString &text, QWidget *parent)
    : QPushButton(text, parent), m_role(role)
{
    setCursor(Qt::PointingHandCursor);
    QFont f = font();
    f.setWeight(QFont::DemiBold);
    if (role != Role::StepLeft && role != Role::StepRight && f.pointSizeF() > 0)
        f.setPointSizeF(qMax(9.4, f.pointSizeF() * 0.93));
    applyCleanFont(f);
    setFont(f);
    setIconSize({14, 14});
}

ActionButton::ActionButton(Role role, const QIcon &icon, const QString &text, QWidget *parent)
    : ActionButton(role, text, parent)
{
    setIcon(icon);
}

QSize ActionButton::sizeHint() const
{
    if (m_role == Role::StepLeft || m_role == Role::StepRight)
        return {32, 32};
    const int iconWidth = icon().isNull() ? 0 : iconSize().width() + 7;
    const int textWidth = fontMetrics().horizontalAdvance(text());
    const int hPad = m_role == Role::Primary ? 28 : m_role == Role::Destructive ? 22 : 26;
    return {textWidth + iconWidth + hPad, m_role == Role::Primary ? 34 : 32};
}

QSize ActionButton::minimumSizeHint() const
{
    return sizeHint();
}

void ActionButton::enterEvent(QEnterEvent *event)
{
    m_hovered = true;
    update();
    QPushButton::enterEvent(event);
}

void ActionButton::leaveEvent(QEvent *event)
{
    m_hovered = false;
    update();
    QPushButton::leaveEvent(event);
}

void ActionButton::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const bool enabled = isEnabled();
    paintButton(painter, rect(), deviceScale(this), m_role, text(), icon(), iconSize(),
                font(), enabled, m_hovered && enabled, isDown() && enabled, hasFocus() && enabled);
}

NavButton::NavButton(Symbol symbol, const QString &text, QWidget *parent)
    : QPushButton(text, parent)
    , m_inactiveIcon(SettingsStyle::icon(symbol, 0x99948c))
    , m_activeIcon(SettingsStyle::icon(symbol, accent))
{
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setIconSize({16, 16});
    setProperty("nav", true);
    QFont f = font();
    if (f.pointSizeF() > 0)
        f.setPointSizeF(qMax(9.4, f.pointSizeF() * 0.95));
    applyCleanFont(f);
    setFont(f);
}

QSize NavButton::sizeHint() const
{
    return {158, 35};
}

void NavButton::enterEvent(QEnterEvent *event)
{
    m_hovered = true;
    update();
    QPushButton::enterEvent(event);
}

void NavButton::leaveEvent(QEvent *event)
{
    m_hovered = false;
    update();
    QPushButton::leaveEvent(event);
}

void NavButton::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const qreal dpr = deviceScale(this);
    const qreal px = 1.0 / dpr;
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const bool checked = isChecked();
    const bool down = isDown();
    const bool focused = hasFocus();
    const QRectF bounds = snapRect(QRectF(rect()).adjusted(px, px, -px, -px * 3.0), dpr);

    if (checked) {
        SurfaceSpec spec;
        spec.top = down ? QColor(0x23221f) : (m_hovered ? QColor(0x302e2a) : QColor(0x2b2926));
        spec.bottom = down ? QColor(0x252420) : (m_hovered ? QColor(0x282623) : QColor(0x242220));
        spec.outerBorder = QColor(8, 8, 7, 138);
        spec.topHighlightAlpha = down ? 8 : (m_hovered ? 28 : 22);
        spec.bottomShadeAlpha = 44;
        spec.shadowAlpha = down ? 0 : 38;
        spec.recessed = down;
        spec.focusRing = focused;
        spec.focusColor = neutralFocus(74);
        paintSurface(painter, bounds, 7.5, spec);
    } else if (down || m_hovered || focused) {
        SurfaceSpec spec;
        if (down) {
            spec.top = QColor(0x181715);
            spec.bottom = QColor(0x1b1a18);
            spec.outerBorder = QColor(0, 0, 0, 92);
            spec.topHighlightAlpha = 8;
            spec.bottomShadeAlpha = 32;
            spec.recessed = true;
        } else {
            spec.top = QColor(255, 250, 240, m_hovered ? 12 : 0);
            spec.bottom = QColor(255, 250, 240, m_hovered ? 7 : 0);
            spec.outerBorder = QColor(0, 0, 0, 0);
            spec.topHighlightAlpha = m_hovered ? 10 : 0;
            spec.bottomShadeAlpha = 0;
        }
        spec.focusRing = focused;
        spec.focusColor = neutralFocus(86);
        paintSurface(painter, bounds, 7.5, spec);
    }

    const qreal yShift = down ? px : 0.0;
    const QSize sz = iconSize();
    const qreal ix = snapPx(bounds.left() + 11.0, dpr);
    const qreal iy = snapPx(bounds.center().y() - sz.height() / 2.0 + yShift, dpr);
    const QRectF iconRect(ix, iy, sz.width(), sz.height());
    const QIcon &currentIcon = checked ? m_activeIcon : m_inactiveIcon;
    painter.drawPixmap(iconRect.topLeft(), currentIcon.pixmap(sz, dpr));

    QFont f = font();
    f.setWeight(checked ? QFont::DemiBold : QFont::Medium);
    painter.setFont(f);
    painter.setPen(QColor(checked ? SettingsStyle::text : (m_hovered ? 0xe0dcd3 : 0xb4afa6)));
    const QRectF labelRect(iconRect.right() + 10.0, bounds.top() + yShift,
                           bounds.right() - iconRect.right() - 18.0, bounds.height());
    painter.drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter, text());
}

// Draw the same delicate line icons on desktops with or without an SVG plugin.
static void drawSymbol(QPainter &p, Symbol symbol)
{
    switch (symbol) {
    case Symbol::Account:
        p.drawEllipse(QPointF(12, 7.5), 3.6, 3.6);
        p.drawArc(QRectF(4.8, 14.2, 14.4, 11.8), 0, 180 * 16);
        break;
    case Symbol::Bell: {
        QPainterPath bell;
        bell.moveTo(4, 17);
        bell.cubicTo(8.5, 13.5, 4, 3.8, 12, 3.8);
        bell.cubicTo(20, 3.8, 15.5, 13.5, 20, 17);
        bell.closeSubpath();
        p.drawPath(bell);
        p.drawArc(QRectF(9.6, 16.2, 4.8, 4.6), 205 * 16, 130 * 16);
        break;
    }
    case Symbol::Activity:
        p.drawPolyline(QPolygonF{{2.8, 12}, {7.2, 12}, {9.8, 4.2}, {14.2, 19.8}, {16.8, 12}, {21.2, 12}});
        break;
    case Symbol::Add:
        p.drawLine(QPointF(5.5, 12), QPointF(18.5, 12));
        p.drawLine(QPointF(12, 5.5), QPointF(12, 18.5));
        break;
    case Symbol::Refresh:
        p.drawArc(QRectF(3.6, 3.6, 16.8, 16.8), 24 * 16, 138 * 16);
        p.drawArc(QRectF(3.6, 3.6, 16.8, 16.8), 204 * 16, 138 * 16);
        p.drawPolyline(QPolygonF{{20.4, 4.2}, {20.4, 9.2}, {15.4, 9.2}});
        p.drawPolyline(QPolygonF{{3.6, 19.8}, {3.6, 14.8}, {8.6, 14.8}});
        break;
    case Symbol::Trash:
        p.drawLine(QPointF(4, 6.5), QPointF(20, 6.5));
        p.drawPolyline(QPolygonF{{9.2, 6.5}, {9.2, 3.8}, {14.8, 3.8}, {14.8, 6.5}});
        p.drawPolyline(QPolygonF{{6, 6.5}, {6.8, 20}, {17.2, 20}, {18, 6.5}});
        p.drawLine(QPointF(10.2, 10.2), QPointF(10.2, 16.2));
        p.drawLine(QPointF(13.8, 10.2), QPointF(13.8, 16.2));
        break;
    case Symbol::Lock:
        p.drawRoundedRect(QRectF(5.5, 10.2, 13, 10.2), 2.2, 2.2);
        p.drawArc(QRectF(8.2, 3.8, 7.6, 11.2), 0, 180 * 16);
        p.drawLine(QPointF(12, 14.4), QPointF(12, 16.6));
        break;
    case Symbol::Mail:
        p.drawRoundedRect(QRectF(2.8, 5.4, 18.4, 13.2), 2.2, 2.2);
        p.drawPolyline(QPolygonF{{3.8, 7.2}, {12, 13.2}, {20.2, 7.2}});
        break;
    case Symbol::Clock:
        p.drawEllipse(QPointF(12, 12), 8.6, 8.6);
        p.drawPolyline(QPolygonF{{12, 7.2}, {12, 12}, {15.6, 14.2}});
        break;
    case Symbol::Check:
        p.drawEllipse(QPointF(12, 12), 8.6, 8.6);
        p.drawPolyline(QPolygonF{{8.3, 12.1}, {10.9, 14.8}, {15.8, 9.4}});
        break;
    case Symbol::Alert:
        p.drawEllipse(QPointF(12, 12), 8.6, 8.6);
        p.drawLine(QPointF(12, 7.6), QPointF(12, 12.4));
        p.drawPoint(QPointF(12, 16.0));
        break;
    case Symbol::Sliders:
        p.drawLine(QPointF(4, 7), QPointF(13, 7));
        p.drawLine(QPointF(17, 7), QPointF(20, 7));
        p.drawEllipse(QPointF(15, 7), 2.0, 2.0);
        p.drawLine(QPointF(4, 17), QPointF(7, 17));
        p.drawLine(QPointF(11, 17), QPointF(20, 17));
        p.drawEllipse(QPointF(9, 17), 2.0, 2.0);
        break;
    case Symbol::Edit:
        p.drawPolyline(QPolygonF{{5.0, 19.0}, {6.2, 14.2}, {15.8, 4.6}, {19.4, 8.2}, {9.8, 17.8}, {5.0, 19.0}});
        p.drawLine(QPointF(13.8, 6.6), QPointF(17.4, 10.2));
        break;
    case Symbol::Pause:
        p.drawLine(QPointF(9, 6), QPointF(9, 18));
        p.drawLine(QPointF(15, 6), QPointF(15, 18));
        break;
    case Symbol::Play:
        p.drawPolyline(QPolygonF{{8, 5.5}, {18, 12}, {8, 18.5}, {8, 5.5}});
        break;
    case Symbol::Power:
        p.drawArc(QRectF(4.8, 5.6, 14.4, 14.4), 128 * 16, 284 * 16);
        p.drawLine(QPointF(12, 3.8), QPointF(12, 11.4));
        break;
    }
}

QIcon icon(Symbol symbol, QRgb color)
{
    QIcon result;
    for (auto state : {QIcon::Off, QIcon::On}) {
        QPixmap image(96, 96);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.scale(4.0, 4.0);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(QPen(QColor(state == QIcon::On ? accent : color), 1.65,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        drawSymbol(painter, symbol);
        painter.end();
        result.addPixmap(image, QIcon::Normal, state);
    }
    return result;
}

Switch::Switch(const QString &label, QWidget *parent) : QCheckBox(parent)
{
    setAccessibleName(label);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize Switch::sizeHint() const
{
    return {46, 28};
}

bool Switch::hitButton(const QPoint &point) const
{
    return rect().contains(point);
}

void Switch::enterEvent(QEnterEvent *event)
{
    m_hovered = true;
    update();
    QCheckBox::enterEvent(event);
}

void Switch::leaveEvent(QEvent *event)
{
    m_hovered = false;
    update();
    QCheckBox::leaveEvent(event);
}

void Switch::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal dpr = deviceScale(this);
    const qreal px = 1.0 / dpr;

    const bool checked = isChecked();
    const bool down = isDown();
    const bool enabled = isEnabled();
    const QRectF track = snapRect(QRectF(4.0, 4.0, 38.0, 20.0), dpr);
    const qreal trackR = track.height() * 0.5;

    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(neutralFocus(104), px * 1.25));
        const QRectF ring = track.adjusted(-px * 2.5, -px * 2.5, px * 2.5, px * 2.5);
        painter.drawRoundedRect(ring, trackR + px * 2.5, trackR + px * 2.5);
    }

    SurfaceSpec trackSpec;
    if (!enabled) {
        trackSpec.top = QColor(0x282724);
        trackSpec.bottom = QColor(0x2c2b27);
        trackSpec.outerBorder = QColor(0, 0, 0, 82);
        trackSpec.topHighlightAlpha = 8;
        trackSpec.bottomShadeAlpha = 26;
    } else if (checked) {
        const QColor baseTop = m_hovered ? QColor(0x7c9453) : QColor(0x708848);
        const QColor baseBot = m_hovered ? QColor(0x6b8245) : QColor(0x60763d);
        trackSpec.top = down ? baseBot.darker(108) : baseTop;
        trackSpec.bottom = baseBot;
        trackSpec.topHighlightAlpha = 12;
        trackSpec.bottomShadeAlpha = 24;
    } else {
        trackSpec.top = m_hovered ? QColor(0x363430) : QColor(0x302e2a);
        trackSpec.bottom = m_hovered ? QColor(0x2f2d29) : QColor(0x292724);
        trackSpec.outerBorder = QColor(8, 8, 7, 146);
        trackSpec.topHighlightAlpha = 12;
        trackSpec.bottomShadeAlpha = 64;
    }
    trackSpec.recessed = true;
    paintSurface(painter, track, trackR, trackSpec);

    // Smooth porcelain-like circular thumb rendered via linear-light analytic SDF.
    // Round the inset once so both ends have equal device-pixel padding.
    const qreal pad = snapPx(2.0, dpr);
    const qreal thumbH = track.height() - pad * 2.0;
    const qreal thumbW = down ? thumbH + 3.0 : thumbH;
    const qreal thumbX = checked ? (track.right() - pad - thumbW) : (track.left() + pad);
    const QRectF thumb(thumbX, track.top() + pad, thumbW, thumbH);
    const qreal thumbR = thumbH * 0.5;

    SurfaceSpec thumbSpec;
    thumbSpec.bottomShadeAlpha = 12;
    if (!enabled) {
        thumbSpec.top = QColor(0x7c7870);
        thumbSpec.bottom = QColor(0x6e6a63);
        thumbSpec.topHighlightAlpha = 32;
        thumbSpec.shadowAlpha = 18;
    } else if (checked) {
        thumbSpec.top = QColor(0xffffff);
        thumbSpec.bottom = QColor(0xf4f3ef);
        thumbSpec.topHighlightAlpha = 56;
        thumbSpec.shadowAlpha = 26;
    } else {
        thumbSpec.top = QColor(m_hovered ? 0xc2bdb4 : 0xada89f);
        thumbSpec.bottom = QColor(m_hovered ? 0xaba69d : 0x99948c);
        thumbSpec.topHighlightAlpha = 64;
        thumbSpec.shadowAlpha = 24;
    }
    paintSurface(painter, thumb, thumbR, thumbSpec);
}

WindowControlButton::WindowControlButton(Kind kind, QWidget *parent)
    : QPushButton(parent), m_kind(kind)
{
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::ArrowCursor);
    setFixedSize(26, 26);
    if (kind == Kind::Minimize) {
        setAccessibleName(QStringLiteral("Minimize"));
        setToolTip(QStringLiteral("Minimize"));
    } else if (kind == Kind::Maximize) {
        setAccessibleName(QStringLiteral("Maximize"));
        setToolTip(QStringLiteral("Maximize"));
    } else {
        setAccessibleName(QStringLiteral("Close"));
        setToolTip(QStringLiteral("Close Settings and keep checking mail"));
    }
}

void WindowControlButton::setMaximized(bool maximized)
{
    if (m_maximized != maximized) {
        m_maximized = maximized;
        setAccessibleName(maximized ? QStringLiteral("Restore") : QStringLiteral("Maximize"));
        setToolTip(maximized ? QStringLiteral("Restore") : QStringLiteral("Maximize"));
        update();
    }
}

void WindowControlButton::setWindowActive(bool active)
{
    if (m_windowActive != active) {
        m_windowActive = active;
        update();
    }
}

QSize WindowControlButton::sizeHint() const
{
    return {26, 26};
}

void WindowControlButton::enterEvent(QEnterEvent *event)
{
    m_hovered = true;
    update();
    QPushButton::enterEvent(event);
}

void WindowControlButton::leaveEvent(QEvent *event)
{
    m_hovered = false;
    update();
    QPushButton::leaveEvent(event);
}

void WindowControlButton::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal dpr = deviceScale(this);
    const qreal px = 1.0 / dpr;
    const bool down = isDown();
    const QRectF well = snapRect(QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0), dpr);

    if (m_hovered || down) {
        const QColor fill = m_kind == Kind::Close
            ? QColor(210, 96, 84, down ? 115 : 74)
            : QColor(255, 250, 240, down ? 14 : 22);
        painter.setPen(Qt::NoPen);
        painter.setBrush(fill);
        painter.drawEllipse(well);
    }

    QColor glyph = m_kind == Kind::Close && (m_hovered || down)
        ? QColor(0xf6f0ee)
        : QColor(m_hovered ? SettingsStyle::text : secondaryText);
    if (!m_windowActive && !m_hovered && !down)
        glyph.setAlphaF(0.45);
    else if (!m_hovered && !down)
        glyph.setAlphaF(0.78);

    const qreal cx = snapPx(rect().center().x() + 0.5, dpr);
    const qreal cy = snapPx(rect().center().y() + 0.5, dpr);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(glyph, qMax<qreal>(1.05, px * 1.35), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));

    if (m_kind == Kind::Minimize) {
        const qreal y = snapPx(cy + 0.5, dpr);
        painter.drawLine(QPointF(cx - 4.0, y), QPointF(cx + 4.0, y));
    } else if (m_kind == Kind::Maximize) {
        if (m_maximized) {
            const QRectF front(cx - 4.0, cy - 2.0, 6.2, 6.2);
            painter.drawRoundedRect(front, 1.2, 1.2);
            painter.drawLine(QPointF(cx - 1.5, cy - 4.0), QPointF(cx + 4.0, cy - 4.0));
            painter.drawLine(QPointF(cx + 4.0, cy - 4.0), QPointF(cx + 4.0, cy + 1.5));
        } else {
            painter.drawRoundedRect(QRectF(cx - 3.8, cy - 3.8, 7.6, 7.6), 1.4, 1.4);
        }
    } else {
        painter.drawLine(QPointF(cx - 3.6, cy - 3.6), QPointF(cx + 3.6, cy + 3.6));
        painter.drawLine(QPointF(cx + 3.6, cy - 3.6), QPointF(cx - 3.6, cy + 3.6));
    }
}
} // namespace SettingsStyle
