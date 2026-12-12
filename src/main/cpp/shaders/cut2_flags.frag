#version 310 es
// HD mode, medium quality: edges of every source pixel.
precision mediump float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D source;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

layout(constant_id = 6) const bool EDGE_USE_FAST_LUMA = false;
layout(constant_id = 9) const bool SOFT_EDGES_SHARPENING = true;
layout(constant_id = 10) const float SOFT_EDGES_SHARPENING_AMOUNT = 0.75;
layout(constant_id = 11) const float HARD_EDGES_SEARCH_MAX_ERROR = 0.25;

#define EPSILON 0.02

mediump float maxOf(mediump vec4 values) {
  return max(max(values.x, values.y), max(values.z, values.w));
}

mediump float luma(mediump vec3 v) {
  mediump float result;
  if (EDGE_USE_FAST_LUMA) {
    result = v.g;
  } else {
    result = dot(v, vec3(0.299, 0.587, 0.114));
  }
  return result;
}

mediump float quickPackBools2(bvec2 values) {
  return dot(vec2(values), vec2(0.5, 0.25));
}

mediump float quickPackFloats2(mediump vec2 values) {
  return dot(floor(values * vec2(12.0) + vec2(0.5)), vec2(0.0625, 0.00390625));
}

struct Quad {
  mediump vec4 scores;
  mediump float maxEdgeContrast;
  mediump float maxScore;
};

Quad quad(mediump vec4 values) {
  mediump vec4 edges = values.xyzx - values.ywwz;

  mediump vec4 scores = vec4(
    abs(edges.x + edges.z),
    abs(edges.w + edges.y),
    max(abs(edges.x - edges.y), abs(edges.w - edges.z)),
    max(abs(edges.x + edges.w), abs(edges.y + edges.z))
  );

  Quad result;
  result.scores = scores;
  result.maxScore = maxOf(scores);
  result.maxEdgeContrast = maxOf(abs(edges));
  return result;
}

mediump int computePattern(Quad quad, mediump vec4 neighborsScores) {
  mediump vec4 scores = quad.scores;
  mediump float maxOrthogonal = max(scores.x, scores.y);
  mediump float maxDiagonal = max(scores.z, scores.w);

  bool isDiagonal = maxDiagonal > maxOrthogonal;

  mediump vec4 adjustedScores = scores + 0.25 * neighborsScores;

  mediump int result = 0;
  mediump float threshold = 1.05;

  if (!isDiagonal) {
    if (adjustedScores.x > max(threshold * adjustedScores.y, EPSILON)) {
      result = 1;
    } else if (adjustedScores.y > max(threshold * adjustedScores.x, EPSILON)) {
      result = 2;
    }
  } else {
    if (adjustedScores.z > max(threshold * adjustedScores.w, EPSILON)) {
      result = 3;
    } else if (adjustedScores.w > max(threshold * adjustedScores.z, EPSILON)) {
      result = 4;
    }
  }

  mediump float error = 2.0 * quad.maxEdgeContrast - quad.maxScore;
  if (error > HARD_EDGES_SEARCH_MAX_ERROR * (0.5 + 0.5 * quad.maxEdgeContrast)) {
    result = -result;
  }

  return result;
}

mediump int findPattern(Quad quad) {
  return computePattern(quad, vec4(0.0));
}

mediump int findPattern(Quad quads[5]) {
  mediump vec4 adjustments = vec4(0.0);
  adjustments += quads[1].scores;
  adjustments += quads[2].scores;
  adjustments += quads[3].scores;
  adjustments += quads[4].scores;
  return computePattern(quads[0], adjustments);
}

mediump float softEdgeWeight(mediump float a, mediump float b, mediump float c, mediump float d) {
  mediump float result = 0.0;
  mediump float diff = abs(b - c);
  result += clamp(diff / (abs(a - c) + EPSILON), 0.0, 1.0);
  result -= clamp(diff / (abs(b - d) + EPSILON), 0.0, 1.0);
  return clamp(2.0 * result, -1.0, 1.0);
}

mediump float hardEdgeWeight(mediump int cp, mediump int np, mediump int vertical, mediump int positiveDiagonal, mediump int negativeDiagonal) {
  mediump float result = 0.0;
  if ((cp == vertical && np == positiveDiagonal) || (np == vertical && cp == negativeDiagonal)) {
    result = 0.5;
  } else if ((cp == vertical && np == negativeDiagonal) || (np == vertical && cp == positiveDiagonal)) {
    result = -0.5;
  }
  return result;
}

void main() {
  highp vec2 sourceSize = vec2(textureSize(source, 0));
  highp vec2 screenCoords = uv * 1.0001 * sourceSize - vec2(0.5);
  // Centers of the source pixels, because on the edge between two a texture unit may pick either.
  highp vec2 center = floor(screenCoords) + vec2(0.5);
  highp vec2 c01 = (center + vec2(0.0, -1.0)) / sourceSize;
  highp vec2 c02 = (center + vec2(1.0, -1.0)) / sourceSize;
  highp vec2 c04 = (center + vec2(-1.0, 0.0)) / sourceSize;
  highp vec2 c05 = center / sourceSize;
  highp vec2 c06 = (center + vec2(1.0, 0.0)) / sourceSize;
  highp vec2 c07 = (center + vec2(2.0, 0.0)) / sourceSize;
  highp vec2 c08 = (center + vec2(-1.0, 1.0)) / sourceSize;
  highp vec2 c09 = (center + vec2(0.0, 1.0)) / sourceSize;
  highp vec2 c10 = (center + vec2(1.0, 1.0)) / sourceSize;
  highp vec2 c11 = (center + vec2(2.0, 1.0)) / sourceSize;
  highp vec2 c13 = (center + vec2(0.0, 2.0)) / sourceSize;
  highp vec2 c14 = (center + vec2(1.0, 2.0)) / sourceSize;
  mediump vec3 t01 = texture(source, c01).rgb;
  mediump vec3 t02 = texture(source, c02).rgb;
  mediump vec3 t04 = texture(source, c04).rgb;
  mediump vec3 t05 = texture(source, c05).rgb;
  mediump vec3 t06 = texture(source, c06).rgb;
  mediump vec3 t07 = texture(source, c07).rgb;
  mediump vec3 t08 = texture(source, c08).rgb;
  mediump vec3 t09 = texture(source, c09).rgb;
  mediump vec3 t10 = texture(source, c10).rgb;
  mediump vec3 t11 = texture(source, c11).rgb;
  mediump vec3 t13 = texture(source, c13).rgb;
  mediump vec3 t14 = texture(source, c14).rgb;

  mediump float l01 = luma(t01);
  mediump float l02 = luma(t02);
  mediump float l04 = luma(t04);
  mediump float l05 = luma(t05);
  mediump float l06 = luma(t06);
  mediump float l07 = luma(t07);
  mediump float l08 = luma(t08);
  mediump float l09 = luma(t09);
  mediump float l10 = luma(t10);
  mediump float l11 = luma(t11);
  mediump float l13 = luma(t13);
  mediump float l14 = luma(t14);

  Quad quads[5];
  quads[0] = quad(vec4(l05, l06, l09, l10));
  quads[1] = quad(vec4(l01, l02, l05, l06));
  quads[2] = quad(vec4(l06, l07, l10, l11));
  quads[3] = quad(vec4(l09, l10, l13, l14));
  quads[4] = quad(vec4(l04, l05, l08, l09));

  mediump int pattern = findPattern(quads[0]);

  mediump ivec4 neighbors = ivec4(findPattern(quads[1]), findPattern(quads[2]), findPattern(quads[3]), findPattern(quads[4]));

  mediump vec4 edges = vec4(
    hardEdgeWeight(pattern, neighbors.x, 1, 4, 3),
    hardEdgeWeight(pattern, neighbors.y, 2, 3, 4),
    hardEdgeWeight(pattern, neighbors.z, 1, 3, 4),
    hardEdgeWeight(pattern, neighbors.w, 2, 4, 3)
  );

  if (SOFT_EDGES_SHARPENING) {
    mediump vec4 softEdges = SOFT_EDGES_SHARPENING_AMOUNT * vec4(
      softEdgeWeight(l04, l05, l06, l07),
      softEdgeWeight(l02, l06, l10, l14),
      softEdgeWeight(l08, l09, l10, l11),
      softEdgeWeight(l01, l05, l09, l13)
    );

    edges = mix(softEdges, edges, step(vec4(EPSILON), abs(edges)));
  }

  pattern = findPattern(quads);
  pattern = pattern > 0 ? pattern : -pattern;

  if (pattern == 3) {
    edges = vec4(-edges.x, edges.w, -edges.z, edges.y);
  }

  mediump vec4 result = vec4(
    quickPackBools2(bvec2(pattern >= 3, pattern == 3)),
    quickPackFloats2(edges.xy * 0.5 + vec2(0.5)),
    quickPackFloats2(edges.zw * 0.5 + vec2(0.5)),
    1.0
  );

  outColor = result;
}
