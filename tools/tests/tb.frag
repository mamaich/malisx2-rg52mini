#version 450
// tbtest's fragment shader: pixel (x, y) of the 64x17 target fetches texel y * 64 + x (1024 and
// up are past the end of every buffer) from the texel buffer of case CASE and writes its bits.
layout(constant_id = 0) const int CASE = 0;
layout(set = 0, binding = 0) uniform samplerBuffer tf4;   // R32G32B32A32_SFLOAT
layout(set = 0, binding = 1) uniform samplerBuffer tf2;   // R32G32_SFLOAT
layout(set = 0, binding = 2) uniform samplerBuffer tu8;   // R8G8B8A8_UNORM
layout(set = 0, binding = 3) uniform samplerBuffer th2;   // R16G16_SFLOAT
layout(set = 0, binding = 4) uniform usamplerBuffer tu32; // R32_UINT
layout(set = 0, binding = 5) uniform isamplerBuffer ts8;  // R8G8B8A8_SINT
layout(set = 0, binding = 6) uniform samplerBuffer tbgra; // B8G8R8A8_UNORM
layout(set = 0, binding = 7, rgba32f) uniform readonly imageBuffer img4;
layout(set = 0, binding = 8) uniform samplerBuffer arr[20]; // R32G32B32A32_SFLOAT, each its own data
layout(set = 0, binding = 9) uniform usamplerBuffer tr8;    // R8_UINT
layout(set = 0, binding = 10) uniform usamplerBuffer tr16;  // R16_UINT
layout(set = 0, binding = 11) uniform usamplerBuffer tu8i;  // R8G8B8A8_UINT
layout(set = 0, binding = 12) uniform usamplerBuffer trg32; // R32G32_UINT
layout(push_constant) uniform PC { int sel; } pc;
layout(location = 0) out uvec4 o;

void main()
{
   ivec2 p = ivec2(gl_FragCoord.xy);
   int i = p.y * 64 + p.x;
   if (CASE == 0)
      o = floatBitsToUint(texelFetch(tf4, i));
   else if (CASE == 1)
      o = floatBitsToUint(texelFetch(tf2, i));
   else if (CASE == 2)
      o = floatBitsToUint(texelFetch(tu8, i));
   else if (CASE == 3)
      o = floatBitsToUint(texelFetch(th2, i));
   else if (CASE == 4)
      o = texelFetch(tu32, i);
   else if (CASE == 5)
      o = uvec4(texelFetch(ts8, i));
   else if (CASE == 6)
      o = floatBitsToUint(texelFetch(tbgra, i));
   else if (CASE == 7)
      o = floatBitsToUint(imageLoad(img4, i));
   else if (CASE == 8)
      o = floatBitsToUint(texelFetch(arr[pc.sel], i)); // a handle in a register
   else if (CASE == 9)
      o = floatBitsToUint(texelFetch(arr[17], i)); // an attribute index past 15
   else if (CASE == 10) {
      // two components read of four, and two fetches in one shader
      vec4 a = texelFetch(tf4, i), b = texelFetch(tf2, 1023 - (i & 1023));
      o = uvec4(floatBitsToUint(a.y), floatBitsToUint(b.x), 0u, floatBitsToUint(a.x));
   } else if (CASE == 11)
      o = texelFetch(tr8, i);
   else if (CASE == 12)
      o = texelFetch(tr16, i);
   else if (CASE == 13)
      o = texelFetch(tu8i, i);
   else if (CASE == 14)
      o = texelFetch(trg32, i);
   else {
      // a palette lookup as an emulator does it: an index from one buffer, a colour from another
      uint idx = texelFetch(tr8, i).r;
      o = uvec4(texelFetch(tr16, int(idx)).r, texelFetch(tu8i, int(idx) * 3 + 1).gb, idx);
   }
}
