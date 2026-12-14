#version 310 es
// Dynamic background: one direction of a five-tap Gaussian blur.
precision mediump float;

layout(binding = 0) uniform mediump sampler2D source;
layout(push_constant) uniform Params {
  layout(offset = 32) highp vec2 direction;
  layout(offset = 48) vec4 weights;
} params;
layout(location = 0) in highp vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
  mediump vec3 result = texture(source, uv).rgb * params.weights.x;
  result += texture(source, uv + params.direction).rgb * params.weights.y;
  result += texture(source, uv - params.direction).rgb * params.weights.y;
  result += texture(source, uv + 2.0 * params.direction).rgb * params.weights.z;
  result += texture(source, uv - 2.0 * params.direction).rgb * params.weights.z;
  outColor = vec4(result, 1.0);
}
