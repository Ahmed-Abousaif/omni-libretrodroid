#version 310 es
// HD mode, low quality. See ShaderManager::cutUpscaleFragment.
precision mediump float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D source;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

layout(constant_id = 0) const bool USE_DYNAMIC_BLEND = true;
layout(constant_id = 1) const float BLEND_MIN_CONTRAST_EDGE = 0.0;
layout(constant_id = 2) const float BLEND_MAX_CONTRAST_EDGE = 0.5;
layout(constant_id = 3) const float BLEND_MIN_SHARPNESS = 0.0;
layout(constant_id = 4) const float BLEND_MAX_SHARPNESS = 0.75;
layout(constant_id = 5) const float STATIC_BLEND_SHARPNESS = 0.0;
layout(constant_id = 6) const bool EDGE_USE_FAST_LUMA = false;
layout(constant_id = 7) const float EDGE_MIN_VALUE = 0.03;
layout(constant_id = 8) const float EDGE_MIN_CONTRAST = 2.0;

#define EPSILON 0.02

mediump float luma(mediump vec3 v) {
  mediump float result;
  if (EDGE_USE_FAST_LUMA) {
    result = v.g;
  } else {
    result = dot(v, vec3(0.299, 0.587, 0.114));
  }
  return result;
}

struct Pixels {
  mediump vec3 p0;
  mediump vec3 p1;
  mediump vec3 p2;
  mediump vec3 p3;
};

struct Pattern {
  Pixels pixels;
  bool triangle;
  mediump vec2 coords;
};

mediump vec3 triangle(mediump vec2 pxCoords) {
  mediump vec3 ws = vec3(0.0);
  ws.x = pxCoords.y - pxCoords.x;
  ws.y = 1.0 - ws.x;
  ws.z = (pxCoords.y - ws.x) / (ws.y + EPSILON);
  return ws;
}

mediump vec3 quad(mediump vec2 pxCoords) {
  return vec3(pxCoords.x, pxCoords.x, pxCoords.y);
}

mediump float linearStep(mediump float edge0, mediump float edge1, mediump float t) {
  return clamp((t - edge0) / (edge1 - edge0 + EPSILON), 0.0, 1.0);
}

mediump float sharpSmooth(mediump float t, mediump float sharpness) {
  return linearStep(sharpness, 1.0 - sharpness, t);
}

mediump float sharpness(mediump float l1, mediump float l2) {
  mediump float result;
  if (USE_DYNAMIC_BLEND) {
    mediump float lumaDiff = abs(l1 - l2);
    mediump float contrast = linearStep(BLEND_MIN_CONTRAST_EDGE, BLEND_MAX_CONTRAST_EDGE, lumaDiff);
    result = mix(BLEND_MIN_SHARPNESS * 0.5, BLEND_MAX_SHARPNESS * 0.5, contrast);
  } else {
    result = STATIC_BLEND_SHARPNESS * 0.5;
  }
  return result;
}

bool hasDiagonal(mediump float a, mediump float b, mediump float c, mediump float d) {
  return max(distance(a, d) * EDGE_MIN_CONTRAST, EDGE_MIN_VALUE) < distance(b, c);
}

mediump vec3 blend(mediump vec3 a, mediump vec3 b, mediump float t) {
  return mix(a, b, sharpSmooth(t, sharpness(luma(a), luma(b))));
}

Pattern pattern0(Pixels pixels, mediump vec2 pxCoords) {
  return Pattern(pixels, false, pxCoords);
}

Pattern pattern1(Pixels pixels, mediump vec2 pxCoords) {
  Pattern result;
  if (pxCoords.y > pxCoords.x) {
    result.pixels = Pixels(pixels.p0, pixels.p2, pixels.p2, pixels.p3);
    result.triangle = true;
    result.coords = vec2(pxCoords.x, pxCoords.y);
  } else {
    result.pixels = Pixels(pixels.p0, pixels.p1, pixels.p1, pixels.p3);
    result.triangle = true;
    result.coords = vec2(pxCoords.y, pxCoords.x);
  }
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
  mediump vec3 t05 = texture(source, c05).rgb;
  mediump vec3 t06 = texture(source, c06).rgb;
  mediump vec3 t09 = texture(source, c09).rgb;
  mediump vec3 t10 = texture(source, c10).rgb;

  mediump float l05 = luma(t05);
  mediump float l06 = luma(t06);
  mediump float l09 = luma(t09);
  mediump float l10 = luma(t10);

  Pixels pixels = Pixels(t05, t06, t09, t10);

  bool d05_10 = hasDiagonal(l05, l06, l09, l10);
  bool d06_09 = hasDiagonal(l06, l05, l10, l09);

  mediump vec2 pxCoords = fract(screenCoords);

  if (d06_09) {
    pixels = Pixels(pixels.p1, pixels.p0, pixels.p3, pixels.p2);
    pxCoords.x = 1.0 - pxCoords.x;
  }

  Pattern pattern;

  if (d05_10 || d06_09) {
    pattern = pattern1(pixels, pxCoords);
  } else {
    pattern = pattern0(pixels, pxCoords);
  }

  mediump vec3 weights = pattern.triangle ? triangle(pattern.coords) : quad(pattern.coords);

  mediump vec3 final = blend(
    blend(pattern.pixels.p0, pattern.pixels.p1, weights.x),
    blend(pattern.pixels.p2, pattern.pixels.p3, weights.y),
    weights.z
  );

  outColor = vec4(final, 1.0);
}
