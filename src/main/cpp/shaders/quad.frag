#version 310 es
// The picture as it is. The sampler decides between smooth and blocky scaling.
precision mediump float;

layout(binding = 0) uniform mediump sampler2D source;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
  outColor = vec4(texture(source, uv).rgb, 1.0);
}
