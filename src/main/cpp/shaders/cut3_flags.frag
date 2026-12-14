#version 310 es
// HD mode, high quality: edges followed across neighboring pixels.
precision mediump float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D source;
layout(binding = 1) uniform mediump sampler2D previousPass;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

layout(constant_id = 9) const bool SOFT_EDGES_SHARPENING = true;
layout(constant_id = 10) const float SOFT_EDGES_SHARPENING_AMOUNT = 0.75;
layout(constant_id = 12) const int HARD_EDGES_SEARCH_MAX_DISTANCE = 4;

#define EPSILON 0.02

#define STEP (0.5 / float(HARD_EDGES_SEARCH_MAX_DISTANCE))
#define HSTEP (STEP * 0.5)

mediump float quickPackBools2(bvec2 values) {
  return dot(vec2(values), vec2(0.5, 0.25));
}

mediump float quickPackFloats2(mediump vec2 values) {
  return dot(floor(values * vec2(12.0) + vec2(0.5)), vec2(0.0625, 0.00390625));
}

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

mediump int fetchPattern(mediump float value) {
  return int(value * 8.0 + 0.5) - 4;
}

mediump vec2 walk(
  mediump sampler2D previousPass,
  highp vec2 baseCoords,
  highp vec2 direction,
  mediump vec2 results,
  mediump int continuePattern
) {
  mediump vec2 result = vec2(0.0, 0.0);
  for (mediump int i = 1; i <= HARD_EDGES_SEARCH_MAX_DISTANCE; i++) {
    highp vec2 coords = baseCoords + direction * float(i);
    mediump int currentPattern = fetchPattern(texture(previousPass, coords).x);

    if (currentPattern == 3) {
      result.y = results.x;
    } else if (currentPattern == 4) {
      result.y = results.y;
    }

    if (currentPattern == 3 || currentPattern == 4) {
      result.x += HSTEP;
    } else if (currentPattern == continuePattern) {
      result.x += STEP;
    }

    if (currentPattern != continuePattern) { break; }
  }
  return result;
}

mediump float blendWeights(mediump vec2 d1, mediump vec2 d2) {
  mediump float MAX_DOUBLE_DISTANCE = float(HARD_EDGES_SEARCH_MAX_DISTANCE) * STEP;
  mediump float MAX_DISTANCE = STEP * float(HARD_EDGES_SEARCH_MAX_DISTANCE / 2) + HSTEP;

  mediump float result = 0.0;

  mediump float totalDistance = d1.x + d2.x;
  mediump float d1Ratio = d1.x / totalDistance;

  if (totalDistance <= EPSILON) {
    result = 0.0;
  } else if (totalDistance <= MAX_DOUBLE_DISTANCE) {
    result = (d1.x < d2.x) ? mix(d1.y, 0.0, 2.0 * d1Ratio) : mix(0.0, d2.y, (d1Ratio - 0.5) * 2.0);
  } else if (d1.x <= MAX_DISTANCE) {
    result = mix(d1.y, 0.0, d1.x / MAX_DISTANCE);
  } else if (d2.x <= MAX_DISTANCE) {
    result = mix(d2.y, 0.0, d2.x / MAX_DISTANCE);
  }

  return result;
}

void main() {
  highp vec2 sourceSize = vec2(textureSize(source, 0));
  highp vec2 screenCoords = uv * 1.0001 * sourceSize - vec2(0.5);
  // Centers of the source pixels, because on the edge between two a texture unit may pick either.
  highp vec2 center = floor(screenCoords) + vec2(0.5);
  highp vec2 passCoords = center / sourceSize;
  highp vec2 dc = vec2(1.0) / sourceSize;
  mediump vec3 previousPassPixel = texture(previousPass, passCoords).xyz;
  mediump int pattern = fetchPattern(previousPassPixel.x);

  mediump vec2 resultN = vec2(0.0, 0.0);
  mediump vec2 resultS = vec2(0.0, 0.0);
  mediump vec2 resultW = vec2(0.0, 0.0);
  mediump vec2 resultE = vec2(0.0, 0.0);

  if (pattern == 1 || pattern == 3 || pattern == 4) {
    resultN = walk(previousPass, passCoords, vec2(0.0, -dc.y), vec2(-1.0, +1.0), 1);
    resultS = walk(previousPass, passCoords, vec2(0.0, +dc.y), vec2(+1.0, -1.0), 1);
  }
  if (pattern == 2 || pattern == 3 || pattern == 4) {
    resultW = walk(previousPass, passCoords, vec2(-dc.x, 0.0), vec2(-1.0, +1.0), 2);
    resultE = walk(previousPass, passCoords, vec2(+dc.x, 0.0), vec2(+1.0, -1.0), 2);
  }
  mediump vec4 edgesWeights[4] = vec4[4](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));

  if (pattern == 1) {
    edgesWeights[0] = vec4(resultN, resultS + vec2(STEP, 0.0));
    edgesWeights[2] = vec4(resultN + vec2(STEP, 0.0), resultS);
  } else if (pattern == 2) {
    edgesWeights[3] = vec4(resultW, resultE + vec2(STEP, 0.0));
    edgesWeights[1] = vec4(resultW + vec2(STEP, 0.0), resultE);
  } else if (pattern == 3) {
    edgesWeights[0] = vec4(resultN, vec2(HSTEP, 1.0));
    edgesWeights[2] = vec4(vec2(HSTEP, -1.0), resultS);
    edgesWeights[3] = vec4(resultW, vec2(HSTEP, 1.0));
    edgesWeights[1] = vec4(vec2(HSTEP, -1.0), resultE);
  } else if (pattern == 4) {
    edgesWeights[0] = vec4(resultN, vec2(HSTEP, -1.0));
    edgesWeights[2] = vec4(vec2(HSTEP, 1.0), resultS);
    edgesWeights[3] = vec4(resultW, vec2(HSTEP, -1.0));
    edgesWeights[1] = vec4(vec2(HSTEP, 1.0), resultE);
  }
  mediump vec4 edges = vec4(
    blendWeights(edgesWeights[0].xy, edgesWeights[0].zw),
    blendWeights(edgesWeights[1].xy, edgesWeights[1].zw),
    blendWeights(edgesWeights[2].xy, edgesWeights[2].zw),
    blendWeights(edgesWeights[3].xy, edgesWeights[3].zw)
  );

  if (SOFT_EDGES_SHARPENING) {
    mediump vec4 softEdges = 2.0 * SOFT_EDGES_SHARPENING_AMOUNT * vec4(
      quickUnpackFloats2(previousPassPixel.y + 0.001953125) - vec2(0.5),
      quickUnpackFloats2(previousPassPixel.z + 0.001953125) - vec2(0.5)
    );

    edges = mix(softEdges, edges, step(vec4(EPSILON), abs(edges)));
  }

  mediump int originalPattern = pattern >= 0 ? pattern : -pattern;
  if (originalPattern == 3) {
    edges = vec4(-edges.x, edges.w, -edges.z, edges.y);
  }

  outColor = vec4(
    quickPackBools2(bvec2(originalPattern >= 3, originalPattern == 3)),
    quickPackFloats2(edges.xy * 0.5 + vec2(0.5)),
    quickPackFloats2(edges.zw * 0.5 + vec2(0.5)),
    1.0
  );
}
