#version 300 es

struct ColourStage
{
    vec4 stage;
    vec4 nits;
    vec4 eetf;
    vec4 eetf709;
    vec4 gamut0;
    vec4 gamut1;
    vec4 gamut2;
    vec4 sdr0;
    vec4 sdr1;
    vec4 sdr2;
    vec4 modes;
    vec4 lut;
    vec4 lutMin3;
    vec4 lutMax3;
    vec4 lutMin1;
    vec4 lutMax1;
};

layout(std140) uniform DrawUniforms
{
    vec4 target;
    vec4 box;
    vec4 rot;
    vec4 src;
    vec4 mask;
    vec4 borderColor;
    vec4 border;
    ColourStage colour;
} u;

void main()
{
    vec2 corner = (vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) * 2.0) - vec2(1.0);
    vec2 local = corner * (u.box.zw + vec2(u.rot.w));
    vec2 m = vec2(local.x * u.rot.z, local.y);
    vec2 p = u.box.xy + vec2((m.x * u.rot.x) - (m.y * u.rot.y), (m.x * u.rot.y) + (m.y * u.rot.x));
    gl_Position = vec4(((p.x / u.target.x) * 2.0) - 1.0, (1.0 - ((p.y / u.target.y) * 2.0)) * u.target.z, 0.0, 1.0);
}

