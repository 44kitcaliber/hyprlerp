#ifndef ALLOW_INCLUDES
#define ALLOW_INCLUDES
#extension GL_ARB_shading_language_include : enable
#endif
#ifndef SHADOW_GLSL
#define SHADOW_GLSL

#include "defines.h"
#include "rounding.glsl"
#include "cm_helpers.glsl"
#include "gradient.glsl"

float pixAlphaRoundedDistance(float distanceToCorner, float radius, float range, float shadowPower) {
    if (distanceToCorner > radius) {
        return 0.0;
    }

    if (distanceToCorner > radius - range) {
        return pow((range - (distanceToCorner - radius + range)) / range, shadowPower); // i think?
    }

    return 1.0;
}

float modifiedLength(vec2 a, float roundingPower) {
    return pow(pow(abs(a.x), roundingPower) + pow(abs(a.y), roundingPower), 1.0 / roundingPower);
}

bool pointInRoundedRect(vec2 pixCoord, vec2 tl, vec2 br, float radius, float roundingPower) {
    if (pixCoord.x < tl.x || pixCoord.x > br.x || pixCoord.y < tl.y || pixCoord.y > br.y)
        return false;

    if (radius <= 0.0)
        return true;

    radius = min(radius, min((br.x - tl.x) * 0.5, (br.y - tl.y) * 0.5));

    vec2 innerTL = tl + vec2(radius, radius);
    vec2 innerBR = br - vec2(radius, radius);

    if (pixCoord.x >= innerTL.x && pixCoord.x <= innerBR.x)
        return true;

    if (pixCoord.y >= innerTL.y && pixCoord.y <= innerBR.y)
        return true;

    vec2 delta = vec2(0.0, 0.0);
    delta.x    = pixCoord.x < innerTL.x ? innerTL.x - pixCoord.x : pixCoord.x - innerBR.x;
    delta.y    = pixCoord.y < innerTL.y ? innerTL.y - pixCoord.y : pixCoord.y - innerBR.y;

    return distanceWithRounding(delta, roundingPower) <= radius;
}

#define SHADOW_SAMPLES 8

// Abramowitz & Stegun 7.1.27, |error| < 5e-4.
float shadowErf(float x) {
    float a = abs(x);
    float t = 1.0 + a * (0.278393 + a * (0.230389 + a * (0.000972 + a * 0.078108)));
    t *= t;
    return sign(x) * (1.0 - 1.0 / (t * t));
}

// Half width, at height y from the centre, of a box with superellipse corners.
float shadowRowHalfWidth(float y, vec2 halfSize, float radius, float roundingPower) {
    float dy = abs(y) - (halfSize.y - radius);
    if (dy <= 0.0)
        return halfSize.x;
    if (dy >= radius)
        return 0.0;
    return halfSize.x - radius + radius * pow(1.0 - pow(dy / radius, roundingPower), 1.0 / roundingPower);
}

// Coverage of the rounded box [lo, hi] blurred by a Gaussian: the horizontal blur is integrated
// exactly per row, rows are summed over exact Gaussian slices, so only the corners are sampled.
float gaussianBoxShadow(vec2 pixCoord, vec2 lo, vec2 hi, float radius, float roundingPower, float sigma) {
    vec2  halfSize = (hi - lo) * 0.5;
    vec2  p        = pixCoord - (lo + hi) * 0.5;
    float k        = 0.70710678 / sigma;
    radius         = clamp(radius, 0.0, min(halfSize.x, halfSize.y));

    // t is the vertical offset from this pixel to a row of the box.
    float from  = clamp(-3.0 * sigma, p.y - halfSize.y, p.y + halfSize.y);
    float to    = clamp(3.0 * sigma, p.y - halfSize.y, p.y + halfSize.y);
    float slice = (to - from) / float(SHADOW_SAMPLES);
    float below = shadowErf(from * k);
    float value = 0.0;
    for (int i = 1; i <= SHADOW_SAMPLES; i++) {
        float t       = from + slice * float(i);
        float above   = shadowErf(t * k);
        float rowHalf = radius > 0.0 ? shadowRowHalfWidth(p.y - (t - slice * 0.5), halfSize, radius, roundingPower) : halfSize.x;
        value += 0.25 * (above - below) * (shadowErf((p.x + rowHalf) * k) - shadowErf((p.x - rowHalf) * k));
        below = above;
    }
    return value;
}

#if USE_MIRROR
vec4[2]
#else
vec4
#endif
    getShadow(vec4 pixColor, vec4 colorSRGB, vec2 v_texcoord, float borderRadius, float roundingPower, vec2 topLeft, vec2 fullSize, float range, float shadowPower,
              float sigma, vec2 bottomRight, vec2 windowTopLeft, vec2 windowBottomRight, float windowRadius, int gradientLength, vec4 gradient[10], float angle, int gradient2Length,
              vec4 gradient2[10], float angle2, float gradientLerp, float alpha
#if USE_CM
              ,
              int srcTF
#endif
    ) {
    float radius        = range + borderRadius;
    float originalAlpha = pixColor[3];

    bool  done = false;

    vec2  pixCoord = fullSize * v_texcoord;

    if (gradientLength > 0 || gradient2Length > 0)
        pixColor = getColorForCoord(v_texcoord, gradientLength, gradient, angle, gradient2Length, gradient2, angle2, gradientLerp);

    pixColor.a *= alpha;

    if (sigma > 0.0) {
        // topLeft/bottomRight are the corner centres of the window box (fullSize inset by range).
        pixColor[3] = pixColor[3] * gaussianBoxShadow(pixCoord, topLeft - vec2(borderRadius), bottomRight + vec2(borderRadius), borderRadius, roundingPower, sigma);
    } else {
        // ok, now we check the distance to a border.
        // corners
        if (pixCoord[0] < topLeft[0]) {
            if (pixCoord[1] < topLeft[1]) {
                // top left
                pixColor[3] = pixColor[3] * pixAlphaRoundedDistance(modifiedLength(pixCoord - topLeft, roundingPower), radius, range, shadowPower);
                done        = true;
            } else if (pixCoord[1] > bottomRight[1]) {
                // bottom left
                pixColor[3] = pixColor[3] * pixAlphaRoundedDistance(modifiedLength(pixCoord - vec2(topLeft[0], bottomRight[1]), roundingPower), radius, range, shadowPower);
                done        = true;
            }
        } else if (pixCoord[0] > bottomRight[0]) {
            if (pixCoord[1] < topLeft[1]) {
                // top right
                pixColor[3] = pixColor[3] * pixAlphaRoundedDistance(modifiedLength(pixCoord - vec2(bottomRight[0], topLeft[1]), roundingPower), radius, range, shadowPower);
                done        = true;
            } else if (pixCoord[1] > bottomRight[1]) {
                // bottom right
                pixColor[3] = pixColor[3] * pixAlphaRoundedDistance(modifiedLength(pixCoord - bottomRight, roundingPower), radius, range, shadowPower);
                done        = true;
            }
        }

        // edges
        if (!done) {
            // distance to all straight bb borders
            float distanceT = pixCoord[1];
            float distanceB = fullSize[1] - pixCoord[1];
            float distanceL = pixCoord[0];
            float distanceR = fullSize[0] - pixCoord[0];

            // get the smallest
            float smallest = min(min(distanceT, distanceB), min(distanceL, distanceR));

            if (smallest < range) {
                // between border and max shadow distance
                pixColor[3] = pixColor[3] * pow((smallest / range), shadowPower);
            }
        }
    }

    if (pointInRoundedRect(pixCoord, windowTopLeft, windowBottomRight, windowRadius, roundingPower))
        pixColor[3] = 0.0;

    if (pixColor[3] == 0.0) {
        discard;
#if USE_MIRROR
        vec4[2] pixColors;
        pixColors[0] = pixColor;
        pixColors[1] = pixColor;
        return pixColors;
#else
        return pixColor;
#endif
    }

    // premultiply
#if USE_CM
    pixColor.rgb = toLinearRGB(pixColor.rgb, srcTF);
    pixColor.rgb *= pixColor[3];
    pixColor.rgb = fromLinearRGB(pixColor.rgb, srcTF);
#else
    pixColor.rgb *= pixColor[3];
#endif

#if USE_MIRROR
    vec4[2] pixColors;
    pixColors[0]   = pixColor;
    pixColors[1]   = colorSRGB;
    pixColors[1].a = pixColor.a;
    pixColors[1].rgb *= pixColors[1].a;
    return pixColors;
#else
    return pixColor;
#endif
}
#endif
