#version 310 es
// HD mode, high quality: final image.
precision mediump float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D source;
layout(binding = 1) uniform mediump sampler2D previousPass;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

layout(constant_id = 0) const bool USE_DYNAMIC_BLEND = true;
layout(constant_id = 1) const float BLEND_MIN_CONTRAST_EDGE = 0.0;
layout(constant_id = 2) const float BLEND_MAX_CONTRAST_EDGE = 0.5;
layout(constant_id = 3) const float BLEND_MIN_SHARPNESS = 0.0;
layout(constant_id = 4) const float BLEND_MAX_SHARPNESS = 0.75;
layout(constant_id = 5) const float STATIC_BLEND_SHARPNESS = 0.0;

#define EPSILON 0.02

// Set in main(): blending never spans less than one screen pixel.
mediump float cutMaxSharpness;

mediump float luma(mediump vec3 v) {
  return v.g;
}

struct Pixels {
  mediump vec3 p0;
  mediump vec3 p1;
  mediump vec3 p2;
  mediump vec3 p3;
};

struct ShapeWeights {
  mediump vec3 weights;
  mediump vec3 midPoints;
};

struct Pattern {
  Pixels pixels;
  mediump vec3 weights;
  mediump vec3 midPoints;
  mediump vec3 baseSharpness;
};

struct Flags {
  bool flip;
  bool triangle;
  mediump vec4 edgeWeight;
};

mediump vec2 quickUnpackFloats2(mediump float value) {
  mediump vec2 result = vec2(0.0);
  mediump float current = value;

  current *= 16.0;
  result.x = floor(current);
  current -= result.x;

  current *= 16.0;
  result.y = floor(current);
  current -= result.y;

  return result / 12.0;
}

bvec2 quickUnpackBools2(mediump float value) {
  mediump vec2 result = vec2(0.0);
  mediump float current = value;

  current *= 2.0;
  result.x = floor(current);
  current -= result.x;

  current *= 2.0;
  result.y = floor(current);
  current -= result.y;

  return greaterThan(result, vec2(0.5));
}

Flags parseFlags(mediump vec3 flagsPixel) {
  Flags flags;
  flags.edgeWeight = clamp(
    vec4(quickUnpackFloats2(flagsPixel.y + 0.001953125), quickUnpackFloats2(flagsPixel.z + 0.001953125)),
    EPSILON,
    1.0 - EPSILON
  );
  bvec2 boolFlags = quickUnpackBools2(flagsPixel.x + 0.125);
  flags.triangle = boolFlags.x;
  flags.flip = boolFlags.y;
  return flags;
}

mediump float linearStep(mediump float edge0, mediump float edge1, mediump float t) {
  return clamp((t - edge0) / (edge1 - edge0), 0.0, 1.0);
}

mediump float sharpness(mediump float l1, mediump float l2) {
  mediump float result;
  if (USE_DYNAMIC_BLEND) {
    mediump float blendDiffInv = 1.0 / (BLEND_MAX_CONTRAST_EDGE - BLEND_MIN_CONTRAST_EDGE);
    mediump float lumaDiff = abs(l1 - l2);
    mediump float contrast = clamp((lumaDiff - BLEND_MIN_CONTRAST_EDGE) * blendDiffInv, 0.0, 1.0);
    result = mix(BLEND_MIN_SHARPNESS * 0.5, BLEND_MAX_SHARPNESS * 0.5, contrast);
  } else {
    result = STATIC_BLEND_SHARPNESS * 0.5;
  }
  return result;
}

mediump float adjustMidpoint(mediump float x, mediump float midPoint) {
  mediump float result = 0.0;
  result += clamp(x / midPoint, 0.0, 1.0);
  result += clamp((x - midPoint) / (1.0 - midPoint), 0.0, 1.0);
  return 0.5 * result;
}

mediump vec3 blend(mediump vec3 a, mediump vec3 b, mediump float t, mediump float midPoint, mediump float baseSharpness) {
  mediump float sharpness = baseSharpness * sharpness(luma(a), luma(b));
  sharpness = clamp(sharpness, 0.0, 0.5 * cutMaxSharpness);
  mediump float nt = adjustMidpoint(t, midPoint);
  nt = clamp((nt - sharpness) / (1.0 - 2.0 * sharpness), 0.0, 1.0);
  return mix(a, b, nt);
}

Pattern pattern(Pixels pixels, mediump vec4 edgeWeights, bool triangle, mediump vec2 pxCoords) {
  Pattern result;

  bool firstTriangle = triangle && pxCoords.x + pxCoords.y <= 1.0;
  bool secondTriangle = triangle && !firstTriangle;

  mediump vec2 midPoints = vec2(0.0);

  if (secondTriangle) {
    pxCoords = vec2(1.0 - pxCoords.y, 1.0 - pxCoords.x);
    pixels = Pixels(pixels.p3, pixels.p1, pixels.p2, pixels.p0);
    edgeWeights = vec4(1.0) - edgeWeights.yxwz;
  }

  if (triangle) {
    mediump float coordsSum = pxCoords.x + pxCoords.y;
    midPoints = vec2(
      edgeWeights.x * edgeWeights.w * coordsSum / (edgeWeights.w * pxCoords.x + edgeWeights.x * pxCoords.y),
      0.5 + 0.5 * clamp(-edgeWeights.x + edgeWeights.y - edgeWeights.z + edgeWeights.w, -1.0, 1.0)
    );
    pxCoords = vec2(coordsSum, pxCoords.y / coordsSum);
  } else {
    midPoints = vec2(
      mix(edgeWeights.x, edgeWeights.z, pxCoords.y),
      mix(edgeWeights.w, edgeWeights.y, pxCoords.x)
    );
  }

  result.weights = pxCoords.xxy;
  result.midPoints = midPoints.xxy;
  result.baseSharpness = vec3(1.0, 1.0, float(!triangle));
  result.pixels = Pixels(
    pixels.p0,
    pixels.p1,
    triangle ? pixels.p0 : pixels.p2,
    triangle ? pixels.p2 : pixels.p3
  );

  return result;
}

void main() {
  highp vec2 sourceSize = vec2(textureSize(source, 0));
  highp vec2 screenCoords = uv * 1.0001 * sourceSize - vec2(0.5);
  // Centers of the source pixels, because on the edge between two a texture unit may pick either.
  highp vec2 center = floor(screenCoords) + vec2(0.5);
  highp vec2 c05 = center / sourceSize;
  highp vec2 c06 = (center + vec2(1.0, 0.0)) / sourceSize;
  highp vec2 c09 = (center + vec2(0.0, 1.0)) / sourceSize;
  highp vec2 c10 = (center + vec2(1.0, 1.0)) / sourceSize;
  highp vec2 passCoords = c05;
  // Screen pixels per source pixel, whichever way the surface is rotated.
  highp vec2 stepX = dFdx(screenCoords);
  highp vec2 stepY = dFdy(screenCoords);
  highp float screenDensity = 1.0 / max(length(vec2(stepX.x, stepY.x)), length(vec2(stepX.y, stepY.y)));
  cutMaxSharpness = clamp(1.0 - 1.0 / screenDensity, 0.0, 1.0);
  mediump vec3 t05 = texture(source, c05).rgb;
  mediump vec3 t06 = texture(source, c06).rgb;
  mediump vec3 t09 = texture(source, c09).rgb;
  mediump vec3 t10 = texture(source, c10).rgb;

  mediump vec3 flagsPixel = texture(previousPass, passCoords).xyz;
  Flags flags = parseFlags(flagsPixel);
  Pixels pixels = Pixels(t05, t06, t09, t10);

  mediump vec2 pxCoords = fract(screenCoords);
  mediump vec4 edges = flags.edgeWeight;

  if (flags.flip) {
    pixels = Pixels(pixels.p1, pixels.p0, pixels.p3, pixels.p2);
    pxCoords.x = 1.0 - pxCoords.x;
  }

  Pattern pattern = pattern(pixels, edges, flags.triangle, pxCoords);

  mediump vec3 final = blend(
    blend(pattern.pixels.p0, pattern.pixels.p1, pattern.weights.x, pattern.midPoints.x, pattern.baseSharpness.x),
    blend(pattern.pixels.p2, pattern.pixels.p3, pattern.weights.y, pattern.midPoints.y, pattern.baseSharpness.y),
    pattern.weights.z,
    pattern.midPoints.z,
    pattern.baseSharpness.z
  );

  outColor = vec4(final.rgb, 1.0);
}
