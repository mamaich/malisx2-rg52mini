#version 450
// dvtest's fragment shader: signed integer division, one pipeline per case (CASE):
//  0: numerators from the pixel coordinate, int(gl_FragCoord.x) and the like, one division
//     each (malisx2's pixel-coordinate shortcut since 20.12.2026);
//  1: numerators the compiler can prove small (a mask under 2^19, shifts by 13 or more);
//  2: numerators it cannot bound (the regular division).
// Pixel (x, y) of the 64x64 target reads v[y * 64 + x]; denominator k of a pixel is
// d[(i + 5 * k) & 15].
layout(constant_id = 0) const int CASE = 0;
layout(set = 0, binding = 0) readonly buffer B { int v[]; } buf;
layout(push_constant) uniform PC { int d[16]; } pc;
layout(location = 0) out ivec4 o;

void main()
{
   int x = int(gl_FragCoord.x), y = int(gl_FragCoord.y);
   int i = y * 64 + x;
   int d0 = pc.d[i & 15], d1 = pc.d[(i + 5) & 15], d2 = pc.d[(i + 10) & 15], d3 = pc.d[(i + 15) & 15];
   int n = buf.v[i];
   if (CASE == 0)
      o = ivec4(x / d0, y / d1, (x << 3) / d2, (y << 6) / d3);
   else if (CASE == 1)
      o = ivec4((n & 0x7FFFF) / d0, (n >> 13) / d1, (n >> 16) / d2, ((n << 8) >> 24) / d3);
   else
      o = ivec4(n / d0, (n ^ 0x5a5a5a5a) / d1, (n * 3) / d2, (n + 12345) / d3);
}
