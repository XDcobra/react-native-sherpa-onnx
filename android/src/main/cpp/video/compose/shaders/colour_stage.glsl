#ifndef COMPOSE_COLOUR_STAGE_GLSL
#define COMPOSE_COLOUR_STAGE_GLSL
// The colour stage's uniforms (ShaderUniforms.h ColourStageUniforms), shared
// by colour.glsl and the uniform blocks that embed it.
//   stage:  x identity (1), y decode curve, z encode curve, w flags (1 tone map,
//           2 tone map of the SDR render, 4 lift back)
//   nits:   x decode white, y encode white (cd/m2 / 10000), z HLG peak, w LUT strength
//   eetf / eetf709: the EETF of the main path / of the SDR render (eetfForward)
//   gamut0..2: main gamut rows; sdr0..2: source -> BT.709 rows (w: luma)
//   modes:  x LUT mode, y main gamut mode, z SDR gamut mode, w SDR curve
//   lut:    x 3D size, y 1D size; lutMin3 / lutMax3 / lutMin1 / lutMax1: domains
struct ColourStage {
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
#endif
