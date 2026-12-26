#version 450
// for vksets.c: the shapes of a game's shaders, nothing to look at
layout(location = 0) in vec3 p; layout(location = 1) in vec2 t; layout(location = 2) in vec4 c;
layout(set = 0, binding = 0) uniform U { mat4 m; vec4 k[4]; } u;
layout(push_constant) uniform P { vec4 v[4]; } pc;
layout(location = 0) out vec2 ot; layout(location = 1) out vec4 oc;
void main() { gl_Position = u.m * vec4(p + pc.v[0].xyz, 1); ot = t * u.k[0].xy; oc = c * pc.v[1]; }
