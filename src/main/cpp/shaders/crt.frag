#version 310 es
// CRT scanlines. Same look as ShaderManager::crtShaderFragment.
precision mediump float;
precision highp int;

layout(binding = 0) uniform mediump sampler2D source;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

#define INTENSITY 0.30
#define BRIGHTBOOST 0.30

void main() {
  highp vec2 sourceSize = vec2(textureSize(source, 0));
  highp vec2 screenCoords = uv * sourceSize;
  // Screen pixels per source pixel, whichever way the surface is rotated.
  highp vec2 stepX = dFdx(screenCoords);
  highp vec2 stepY = dFdy(screenCoords);
  highp float screenDensity = 1.0 / max(length(vec2(stepX.x, stepY.x)), length(vec2(stepX.y, stepY.y)));
  mediump float screenMaskStrength = smoothstep(2.0, 6.0, screenDensity);
  mediump vec3 texel = texture(source, uv).rgb;
  mediump vec3 pixelHigh = ((1.0 + BRIGHTBOOST) - (0.2 * texel)) * texel;
  mediump vec3 pixelLow  = ((1.0 - INTENSITY) + (0.1 * texel)) * texel;

  highp vec2 cell = fract(screenCoords) * 2.0 - vec2(1.0);

  mediump float mask = 1.0 - abs(cell.y);

  outColor = vec4(mix(texel, mix(pixelLow, pixelHigh, mask), screenMaskStrength), 1.0);
}
