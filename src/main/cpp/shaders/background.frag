#version 310 es
// Dynamic background: the blurred picture, mirrored outward from the edges of the game.
precision mediump float;

layout(binding = 0) uniform mediump sampler2D source;
layout(push_constant) uniform Params {
  layout(offset = 32) highp vec4 foreground; // left, top, right, bottom
} params;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
  highp vec2 size = abs(params.foreground.zw - params.foreground.xy);
  highp vec2 position = (uv - params.foreground.xy) / size;
  highp vec2 coords = -size * position;
  coords += (1.0 + size) * step(vec2(0.0), position) * position;
  coords -= (1.0 - size) * step(vec2(1.0), position) * (position - 1.0);
  outColor = vec4(texture(source, coords).rgb, 1.0);
}
