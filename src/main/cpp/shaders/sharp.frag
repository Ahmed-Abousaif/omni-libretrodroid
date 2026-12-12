#version 310 es
// Sharp pixels with one blended screen pixel at each edge.
precision mediump float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D source;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
  highp vec2 sourceSize = vec2(textureSize(source, 0));
  highp vec2 screenCoords = uv * sourceSize;
  // Screen pixels per source pixel, whichever way the surface is rotated.
  highp vec2 stepX = dFdx(screenCoords);
  highp vec2 stepY = dFdy(screenCoords);
  highp float screenDensity = 1.0 / max(length(vec2(stepX.x, stepY.x)), length(vec2(stepX.y, stepY.y)));
  mediump vec2 threshold = vec2(1.0 / screenDensity);
  mediump vec2 x = fract(screenCoords);
  x = 0.5 * (smoothstep(vec2(0.0), threshold, x) + smoothstep(vec2(1.0) - threshold, vec2(1.0), x));
  highp vec2 sharpCoords = (floor(screenCoords) + x) / sourceSize;

  vec4 tex = texture(source, sharpCoords);
  outColor = vec4(tex.rgb, 1.0);
}
