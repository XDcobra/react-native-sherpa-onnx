#version 300 es

layout(std140) uniform PassUniforms
{
    vec4 target;
} rt;

out vec2 vUv;

void main()
{
    vec2 uv = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    vUv = uv;
    gl_Position = vec4((uv.x * 2.0) - 1.0, (1.0 - (uv.y * 2.0)) * rt.target.z, 0.0, 1.0);
}

