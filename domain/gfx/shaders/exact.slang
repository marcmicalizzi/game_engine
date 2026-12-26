// Float arithmetic no compiler may rearrange (docs/subsystems/gfx.md, "Exact arithmetic"; roadmap
// R237). No bindings and no entry points.
//
// Each function is one operation that carries SPIR-V's NoContraction: neither spirv-opt nor a
// driver may fuse it with another into a multiply-add, and neither may reassociate it. A
// computation two shaders, or a shader and the CPU, must agree on to the bit is written with these,
// one call an operation, in the order its mirror uses.
//
// **What the decoration leaves to the device:** which way a rounding goes, and whether a denormal
// is flushed, since no entry point here declares RoundingModeRTE or DenormPreserve. So these hold
// the operations and their order; that the bits are the CPU's is held on each card by the test that
// compares them.
//
// **Why not `precise`.** The pinned Slang writes no decoration for the keyword when it emits SPIR-V
// directly, which engine_shaders() asks for: it marks nothing. And why not `-fp-mode precise`: it
// is a whole module's, and these computations sit inside the rasterizers and the resolve, whose
// other arithmetic a driver should stay free to fuse. A module that must be exact throughout
// (systems/water_live) takes the flag.
//
// There is no division, square root or dot here: Vulkan does not round the first two correctly, so
// the decoration would not make them agree, and a dot is written out as products and sums.
//
// No page of Slang's shows an OpDecorate on a block's own `%name`. The pinned release takes it and
// writes the decoration among the module's others (read 2026-12-23), and the probe's case holds it
// (tests/exact_arithmetic_tests.cpp, which reads the compiled modules).

#ifndef ENGINE_EXACT_SLANG
#define ENGINE_EXACT_SLANG

float exact_add(float a, float b) {
  return spirv_asm {
    %sum:$$float = OpFAdd $a $b;
    OpDecorate %sum NoContraction;
    result:$$float = OpCopyObject %sum;
  };
}

float exact_sub(float a, float b) {
  return spirv_asm {
    %difference:$$float = OpFSub $a $b;
    OpDecorate %difference NoContraction;
    result:$$float = OpCopyObject %difference;
  };
}

float exact_mul(float a, float b) {
  return spirv_asm {
    %product:$$float = OpFMul $a $b;
    OpDecorate %product NoContraction;
    result:$$float = OpCopyObject %product;
  };
}

#endif  // ENGINE_EXACT_SLANG
