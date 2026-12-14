#version 310 es
// Dynamic background: shrinks the frame and mixes it into the previous one, so colors change slowly.
precision mediump float;

layout(binding = 0) uniform mediump sampler2D source;
layout(binding = 1) uniform mediump sampler2D previousPass;
layout(push_constant) uniform Params {
  layout(offset = 32) float blendFactor;
} params;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

const float MARGIN = -0.125;

void main() {
  highp vec2 coords = uv * (1.0 - 2.0 * MARGIN) + MARGIN;
  outColor = vec4(mix(texture(previousPass, uv).rgb, texture(source, coords).rgb, params.blendFactor), 1.0);
}
