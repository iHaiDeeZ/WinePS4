#version 450
layout(constant_id = 0) const int VAR = 0;
layout(location = 0) in vec2 t; layout(location = 1) in vec4 c; layout(location = 0) out vec4 o;
layout(set = 0, binding = 1) uniform sampler2D s;
layout(push_constant) uniform P { vec4 v[4]; } pc;
void main() { vec4 x = texture(s, t); for (int i = 0; i < (VAR & 3); i++) x += texture(s, t * float(i + 2)) * pc.v[2]; o = x * c + float(VAR) * pc.v[3]; }
