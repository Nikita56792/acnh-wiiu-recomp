// Native Wii U Latte GX2 textures, render targets, samplers, Tegra->tiled upload queue,
// and zero-copy MEM2 vertex/index/uniform buffer cache maintenance.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gx2/gx2_backend.h"

extern size_t wiiu_mem1_max_alloc_bytes(size_t align);

// ================================================================== NVN -> GX2 surface format mapping
GX2SurfaceFormat gx2_format_from_nvn(uint32_t f, bool is_rt, bool *out_alpha_one) {
    if (out_alpha_one) *out_alpha_one = false;
    switch (f) {
    // R8 / R16 / R32
    case 0x01: return GX2_SURFACE_FORMAT_UNORM_R8;
    case 0x02: return GX2_SURFACE_FORMAT_SNORM_R8;
    case 0x03: return GX2_SURFACE_FORMAT_UINT_R8;
    case 0x04: return GX2_SURFACE_FORMAT_SINT_R8;
    case 0x05: return GX2_SURFACE_FORMAT_FLOAT_R16;
    case 0x06: return GX2_SURFACE_FORMAT_UNORM_R16;
    case 0x07: return GX2_SURFACE_FORMAT_SNORM_R16;
    case 0x08: return GX2_SURFACE_FORMAT_UINT_R16;
    case 0x09: return GX2_SURFACE_FORMAT_SINT_R16;
    case 0x0A: return is_rt ? GX2_SURFACE_FORMAT_FLOAT_R16 : GX2_SURFACE_FORMAT_FLOAT_R32;
    case 0x0B: return GX2_SURFACE_FORMAT_UINT_R32;
    case 0x0C: return GX2_SURFACE_FORMAT_SINT_R32;

    // RG8 / RG16 / RG32 (Latte cannot filter 32F RTs: auto-downgrade RGFloat RT -> RGHalf!)
    case 0x0D: return GX2_SURFACE_FORMAT_UNORM_R8_G8;
    case 0x0E: return GX2_SURFACE_FORMAT_SNORM_R8_G8;
    case 0x0F: return GX2_SURFACE_FORMAT_UINT_R8_G8;
    case 0x10: return GX2_SURFACE_FORMAT_SINT_R8_G8;
    case 0x11: return GX2_SURFACE_FORMAT_FLOAT_R16_G16;
    case 0x12: return GX2_SURFACE_FORMAT_UNORM_R16_G16;
    case 0x13: return GX2_SURFACE_FORMAT_SNORM_R16_G16;
    case 0x14: return GX2_SURFACE_FORMAT_UINT_R16_G16;
    case 0x15: return GX2_SURFACE_FORMAT_SINT_R16_G16;
    case 0x16: return is_rt ? GX2_SURFACE_FORMAT_FLOAT_R16_G16 : GX2_SURFACE_FORMAT_FLOAT_R32_G32;
    case 0x17: return GX2_SURFACE_FORMAT_UINT_R32_G32;
    case 0x18: return GX2_SURFACE_FORMAT_SINT_R32_G32;

    // RGB8 / RGBA8 / RGBA16 / RGBA32 (auto-downgrade ARGBFloat RT -> ARGBHalf!)
    case 0x19: if (out_alpha_one) *out_alpha_one = true; return GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    case 0x25: return GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    case 0x26: return GX2_SURFACE_FORMAT_SNORM_R8_G8_B8_A8;
    case 0x27: return GX2_SURFACE_FORMAT_UINT_R8_G8_B8_A8;
    case 0x28: return GX2_SURFACE_FORMAT_SINT_R8_G8_B8_A8;
    case 0x29: return GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16;
    case 0x2A: return GX2_SURFACE_FORMAT_UNORM_R16_G16_B16_A16;
    case 0x2B: return GX2_SURFACE_FORMAT_SNORM_R16_G16_B16_A16;
    case 0x2C: return GX2_SURFACE_FORMAT_UINT_R16_G16_B16_A16;
    case 0x2D: return GX2_SURFACE_FORMAT_SINT_R16_G16_B16_A16;
    case 0x2E: return is_rt ? GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16 : GX2_SURFACE_FORMAT_FLOAT_R32_G32_B32_A32;
    case 0x2F: return GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32;
    case 0x30: return GX2_SURFACE_FORMAT_SINT_R32_G32_B32_A32;

    // Depth / Stencil
    case 0x31: return GX2_SURFACE_FORMAT_UINT_R8;
    case 0x32: return GX2_SURFACE_FORMAT_UNORM_R16;
    case 0x33: return GX2_SURFACE_FORMAT_UNORM_R24_X8;
    case 0x34: return GX2_SURFACE_FORMAT_FLOAT_R32;
    case 0x35: return GX2_SURFACE_FORMAT_UNORM_R24_X8;   // D24S8 hardware format
    case 0x36: return GX2_SURFACE_FORMAT_FLOAT_D24_S8;   // D32FS8 -> Latte float D24S8

    // sRGB & packed color
    case 0x37: if (out_alpha_one) *out_alpha_one = true; return GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
    case 0x38: return GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
    case 0x39: return GX2_SURFACE_FORMAT_UNORM_R4_G4_B4_A4;
    case 0x3A: return GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
    case 0x3B: return GX2_SURFACE_FORMAT_UNORM_R5_G5_B5_A1;
    case 0x3C: return GX2_SURFACE_FORMAT_UNORM_R5_G6_B5;
    case 0x3D: return GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2;
    case 0x3E: return GX2_SURFACE_FORMAT_UINT_R10_G10_B10_A2;
    case 0x3F: return GX2_SURFACE_FORMAT_FLOAT_R11_G11_B10;
    case 0x40: return GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16;

    // Hardware BC1..BC5 block-compressed formats
    case 0x41: case 0x42: return GX2_SURFACE_FORMAT_UNORM_BC1;
    case 0x43: return GX2_SURFACE_FORMAT_UNORM_BC2;
    case 0x44: return GX2_SURFACE_FORMAT_UNORM_BC3;
    case 0x45: case 0x46: return GX2_SURFACE_FORMAT_SRGB_BC1;
    case 0x47: return GX2_SURFACE_FORMAT_SRGB_BC2;
    case 0x48: return GX2_SURFACE_FORMAT_SRGB_BC3;
    case 0x49: return GX2_SURFACE_FORMAT_UNORM_BC4;
    case 0x4A: return GX2_SURFACE_FORMAT_SNORM_BC4;
    case 0x4B: return GX2_SURFACE_FORMAT_UNORM_BC5;
    case 0x4C: return GX2_SURFACE_FORMAT_SNORM_BC5;

    // RGBX variants
    case 0x6D: if (out_alpha_one) *out_alpha_one = true; return GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    case 0x71: if (out_alpha_one) *out_alpha_one = true; return GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16;
    case 0x76: if (out_alpha_one) *out_alpha_one = true;
               return is_rt ? GX2_SURFACE_FORMAT_FLOAT_R16_G16_B16_A16 : GX2_SURFACE_FORMAT_FLOAT_R32_G32_B32_A32;

    // BGR/BGRA variants (swizzled via compMap)
    case 0x95: case 0x96: case 0x97: return GX2_SURFACE_FORMAT_UNORM_A1_B5_G5_R5;
    case 0x98: if (out_alpha_one) *out_alpha_one = true; return GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    case 0x99: return GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    case 0x9A: if (out_alpha_one) *out_alpha_one = true; return GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
    case 0x9B: return GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;

    default:
        // ASTC / BC6H / BC7 offline-transcoded to BC3/RGBA8 on Wii U
        return nvn_format_is_srgb(f) ? GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8
                                     : GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    }
}

// ================================================================== NVN -> GX2 vertex attribute format + HW endian swap
// Maps every NVN vertex attribute format so both Cemu 2.6 and real Wii U Latte hardware decode
// bit-identically. Formats with swap == GX2_ENDIAN_SWAP_NONE read guest LE VBOs zero-copy;
// formats with 8_IN_16 / 8_IN_32 are paired with caller-side byte-swapped staging in gx2_replay.c.
GX2AttribFormat gx2_attrib_format_from_nvn(uint32_t f, GX2EndianSwapMode *out_swap, uint32_t *out_mask) {
    GX2EndianSwapMode swap = GX2_ENDIAN_SWAP_NONE;
    uint32_t mask = GX2_SEL_MASK(GX2_SQ_SEL_X, GX2_SQ_SEL_Y, GX2_SQ_SEL_Z, GX2_SQ_SEL_W);
    GX2AttribFormat af = GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32;

    switch (f) {
    case 0x01: af = GX2_ATTRIB_FORMAT_UNORM_8; mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x02: af = GX2_ATTRIB_FORMAT_SNORM_8_8; mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x03: af = GX2_ATTRIB_FORMAT_UINT_8;  mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x04: af = GX2_ATTRIB_FORMAT_SINT_8_8_8_8; mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x05: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_FLOAT); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x06: af = (GX2AttribFormat)(GX2_ATTRIB_TYPE_16); mask = GX2_SEL_MASK(0, 4, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x07: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x08: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16); mask = GX2_SEL_MASK(0, 4, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x09: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 4, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x0A: af = GX2_ATTRIB_FORMAT_FLOAT_32; mask = GX2_SEL_MASK(0, 4, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_32; break;
    case 0x0B: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x0C: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32); mask = GX2_SEL_MASK(0, 4, 4, 5); break;

    case 0x0D: af = GX2_ATTRIB_FORMAT_UNORM_8_8; mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x0E: af = GX2_ATTRIB_FORMAT_SNORM_8_8; mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x0F: af = GX2_ATTRIB_FORMAT_UINT_8_8;  mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x10: af = GX2_ATTRIB_FORMAT_SINT_8_8_8_8; mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x11: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_FLOAT); mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x12: af = (GX2AttribFormat)(GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x13: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x14: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x15: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x16: af = GX2_ATTRIB_FORMAT_FLOAT_32_32; mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x17: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32_32); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_32; break;
    case 0x18: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32_32); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_32; break;

    case 0x19: af = GX2_ATTRIB_FORMAT_UNORM_8_8_8_8; mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x1A: af = GX2_ATTRIB_FORMAT_SNORM_8_8_8_8; mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x1B: af = GX2_ATTRIB_FORMAT_UINT_8_8_8_8;  mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x1C: af = GX2_ATTRIB_FORMAT_SINT_8_8_8_8;  mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x1D: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_16_16_FLOAT); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x1E: af = (GX2AttribFormat)(GX2_ATTRIB_TYPE_16_16_16_16); mask = GX2_SEL_MASK(0, 1, 2, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x1F: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_TYPE_16_16_16_16); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x20: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16_16_16); mask = GX2_SEL_MASK(0, 1, 2, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x21: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16_16_16); mask = GX2_SEL_MASK(0, 1, 2, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;

    case 0x22: af = GX2_ATTRIB_FORMAT_FLOAT_32_32_32; mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x23: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32_32_32); mask = GX2_SEL_MASK(0, 1, 2, 5); swap = GX2_ENDIAN_SWAP_8_IN_32; break;
    case 0x24: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32_32_32); mask = GX2_SEL_MASK(0, 1, 2, 5); swap = GX2_ENDIAN_SWAP_8_IN_32; break;

    case 0x25: af = GX2_ATTRIB_FORMAT_UNORM_8_8_8_8; break;
    case 0x26: af = GX2_ATTRIB_FORMAT_SNORM_8_8_8_8; break;
    case 0x27: af = GX2_ATTRIB_FORMAT_UINT_8_8_8_8;  break;
    case 0x28: af = GX2_ATTRIB_FORMAT_SINT_8_8_8_8;  break;
    case 0x29: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_16_16_FLOAT); break;
    case 0x2A: af = (GX2AttribFormat)(GX2_ATTRIB_TYPE_16_16_16_16); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x2B: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_TYPE_16_16_16_16); break;
    case 0x2C: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16_16_16); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x2D: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_16_16_16_16); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x2E: af = GX2_ATTRIB_FORMAT_FLOAT_32_32_32_32; break;
    case 0x2F: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32_32_32_32); swap = GX2_ENDIAN_SWAP_8_IN_32; break;
    case 0x30: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_32_32_32_32); swap = GX2_ENDIAN_SWAP_8_IN_32; break;

    case 0x3D: af = (GX2AttribFormat)(GX2_ATTRIB_TYPE_10_10_10_2); break;
    case 0x3E: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_10_10_10_2); break;
    case 0x3F: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_10_11_11_FLOAT); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x69: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_TYPE_10_10_10_2); swap = GX2_ENDIAN_SWAP_8_IN_32; break;
    case 0x6A: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_INTEGER | GX2_ATTRIB_TYPE_10_10_10_2); break;
    case 0x6B: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_10_10_10_2); break;
    case 0x6C: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_10_10_10_2); break;

    // Integer-to-float scaled vertex formats
    case 0x51: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x52: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x53: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 4, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x54: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 4, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x55: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x56: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32); mask = GX2_SEL_MASK(0, 4, 4, 5); break;
    case 0x57: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8); mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x58: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8); mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x59: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x5A: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16); mask = GX2_SEL_MASK(0, 1, 4, 5); swap = GX2_ENDIAN_SWAP_8_IN_16; break;
    case 0x5B: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32_32); mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x5C: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32_32); mask = GX2_SEL_MASK(0, 1, 4, 5); break;
    case 0x5D: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8_8_8); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x5E: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8_8_8); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x5F: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_16_16); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x60: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_16_16); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x61: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32_32_32); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x62: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32_32_32); mask = GX2_SEL_MASK(0, 1, 2, 5); break;
    case 0x63: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8_8_8); break;
    case 0x64: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_8_8_8_8); break;
    case 0x65: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_16_16); break;
    case 0x66: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_16_16_16_16); break;
    case 0x67: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32_32_32_32); break;
    case 0x68: af = (GX2AttribFormat)(GX2_ATTRIB_FLAG_SIGNED | GX2_ATTRIB_FLAG_SCALED | GX2_ATTRIB_TYPE_32_32_32_32); break;
    default: break;
    }

    // Real Wii U Latte R700 hardware honors SQ_VTX_WORD2.ENDIAN_SWAP = 0 (GX2_ENDIAN_SWAP_NONE)
    // across all vertex attribute formats, reading Switch Little-Endian vertex streams zero-copy
    // directly into the Little-Endian R700 format unpacker (0 CPU byte-swap, 0 VBO cache MEM2).
    // Cemu 2.6 ignores ENDIAN_SWAP_NONE on the 8_IN_16/8_IN_32 formats above, so preserve the
    // swapped staging path whenever !g_gx2_is_real_wiiu.
    if (g_gx2_is_real_wiiu) {
        swap = GX2_ENDIAN_SWAP_NONE;
    }

    if (out_swap) *out_swap = swap;
    if (out_mask) *out_mask = mask;
    return af;
}

uint32_t gx2_attrib_byte_size(uint32_t f) {
    switch (f) {
    case 0x00:
        return 0u;
    case 0x01: case 0x02: case 0x03: case 0x04: // R8*
    case 0x51: case 0x52:                       // R8_USCALED/SSCALED
        return 1u;
    case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: // R16*
    case 0x0D: case 0x0E: case 0x0F: case 0x10:            // RG8*
    case 0x53: case 0x54:                                  // R16_USCALED/SSCALED
    case 0x57: case 0x58:                                  // RG8_USCALED/SSCALED
        return 2u;
    case 0x19: case 0x1A: case 0x1B: case 0x1C: // RGB8*
    case 0x5D: case 0x5E:                       // RGB8_USCALED/SSCALED
        return 3u;
    case 0x0A: case 0x0B: case 0x0C:                       // R32*
    case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: // RG16*
    case 0x25: case 0x26: case 0x27: case 0x28:            // RGBA8*
    case 0x3D: case 0x3E: case 0x3F: case 0x40:            // RGB10A2/R11G11B10F/RGB9E5
    case 0x55: case 0x56:                                  // R32_USCALED/SSCALED
    case 0x59: case 0x5A:                                  // RG16_USCALED/SSCALED
    case 0x63: case 0x64:                                  // RGBA8_USCALED/SSCALED
    case 0x69: case 0x6A: case 0x6B: case 0x6C:            // RGB10A2_SNORM/SINT/SCALED
    case 0x6D: case 0x6E: case 0x6F: case 0x70:            // RGBX8*
    case 0x98: case 0x99: case 0x9A: case 0x9B:            // BGRX8/BGRA8*
        return 4u;
    case 0x1D: case 0x1E: case 0x1F: case 0x20: case 0x21: // RGB16*
    case 0x5F: case 0x60:                                  // RGB16_USCALED/SSCALED
        return 6u;
    case 0x16: case 0x17: case 0x18:                       // RG32*
    case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D: // RGBA16*
    case 0x5B: case 0x5C:                                  // RG32_USCALED/SSCALED
    case 0x65: case 0x66:                                  // RGBA16_USCALED/SSCALED
    case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: // RGBX16*
        return 8u;
    case 0x22: case 0x23: case 0x24: // RGB32*
    case 0x61: case 0x62:            // RGB32_USCALED/SSCALED
        return 12u;
    case 0x2E: case 0x2F: case 0x30: // RGBA32*
    case 0x67: case 0x68:            // RGBA32_USCALED/SSCALED
    case 0x76: case 0x77: case 0x78: // RGBX32*
        return 16u;
    default:
        return nvn_format_info(f)->bpb;
    }
}

// ================================================================== Deferred upload queue (outside active render pass!)
typedef struct PendingCopy {
    GX2Surface  src_surf;
    void       *staging_ptr;  // non-NULL if owned temporary linear staging buffer
    uint32_t    staging_size;
    GX2Surface *dst_surf;
    uint32_t    src_mip;
    uint32_t    src_slice;
    uint32_t    dst_mip;
    uint32_t    dst_slice;
    bool        has_rect;
    GX2Rect     src_rect;
    GX2Point    dst_point;
    Gx2TexBackend *mark_ready;
} PendingCopy;

#define MAX_PENDING_COPIES 512u
static PendingCopy s_pending[MAX_PENDING_COPIES];
volatile uint32_t  g_gx2_pending_uploads = 0u;
#define s_pending_count g_gx2_pending_uploads

static GX2Sampler  s_default_samplers[2];
static bool        s_default_samplers_init = false;
static GX2Texture  s_default_tex;
static void       *s_default_tex_img  = NULL;
static bool        s_default_tex_init = false;

// Active texture tracking for backend_pool_written() dirty invalidation (mutex-protected + range fast-skip)
#define MAX_TRACKED_TEX 8192u
static NvnTexture *s_tracked_tex[MAX_TRACKED_TEX];
static uint32_t    s_tracked_tex_count = 0u;
static WiiuMutex  *s_tracked_lock      = NULL;
static uint64_t    s_tracked_min_ga    = ~0ull;
static uint64_t    s_tracked_max_ga    = 0ull;

// Zero-stall deferred-free ring (staging buffers + retired non-RT surfaces + evicted RT pool entries)
typedef struct DeferredFreeEntry {
    void  *ptr;
    bool   in_mem1;
    OSTime retire_ts;
} DeferredFreeEntry;

#define DEFERRED_FREE_CAP 4096u
static uint32_t           s_deferred_free_count = 0u;
static DeferredFreeEntry *s_deferred_free = NULL;

// 64-slot RT surface recycle pool (eliminates per-frame MEM1/MEM2 alloc + memset + DCFlushRange)
typedef struct RetiredRtSurface {
    bool             used;
    GX2SurfaceDim    dim;
    uint32_t         width;
    uint32_t         height;
    uint32_t         depth;
    uint32_t         mipLevels;
    GX2SurfaceFormat gx2_fmt;
    GX2SurfaceUse    use;
    uint32_t         imageSize;
    uint32_t         mipmapSize;
    uint32_t         hiZSize;
    void            *image;
    void            *mipmaps;
    void            *hiZPtr;
    bool             image_mem1;
    bool             mip_mem1;
    bool             hiz_mem1;
    OSTime           retire_ts;
    uint64_t         retire_frame;
} RetiredRtSurface;

#define RT_RECYCLE_CAP 64u
static RetiredRtSurface *s_rt_recycle = NULL;

// Persistent MEM1 768x768 UNORM_R16 + HiZ shadow depth surface (eliminates 1.15 MiB/frame
// recycle memset churn & DynamicTextureAllocator aliasing so shadow throttling works cleanly!)
static Gx2TexBackend *s_shadow_persist = NULL;

static inline bool is_pinned_shadow_candidate(const NvnTexture *t) {
    return t && t->format == 0x32u && t->width == 768u && t->height == 768u &&
           t->target == 1u && t->levels <= 1u && t->layout.layers <= 1u;
}

static void reap_deferred_ring_now(OSTime retired) {
    if (!s_deferred_free) return;
    uint32_t dst = 0u;
    for (uint32_t i = 0; i < s_deferred_free_count; i++) {
        if (retired >= s_deferred_free[i].retire_ts) {
            gx2_rt_free(s_deferred_free[i].ptr, s_deferred_free[i].in_mem1);
        } else {
            if (dst != i) s_deferred_free[dst] = s_deferred_free[i];
            dst++;
        }
    }
    s_deferred_free_count = dst;
}

typedef enum Mem1RtTier {
    MEM1_RT_NONE  = 0, // MEM2 always (NVN_TEX_HOST_WINDOW swapchain & non-RT)
    MEM1_RT_TIER1 = 1, // MEM1 mandatory, drain-reclaimable (1024x576 3D + pinned 768x768 D16 shadow)
    MEM1_RT_TIER2 = 2, // High-priority 3D/Post-FX/Composite (MEM1 iff headroom >= 3.0 MiB)
    MEM1_RT_TIER3 = 3, // Opportunistic spillover for all other non-window RTs (size <= 6 MiB & headroom >= 4.5 MiB)
} Mem1RtTier;

static Mem1RtTier classify_mem1_rt_tier(const NvnTexture *t, const Gx2TexBackend *b) {
    if (!t || !b || !b->is_rt) return MEM1_RT_NONE;
    if ((t->flags & NVN_TEX_HOST_WINDOW) != 0u) return MEM1_RT_NONE;

    uint32_t w = b->width, h = b->height, fmt = t->format;
    bool single_slice_mip = (b->layers <= 1u && b->depth <= 1u && b->levels <= 1u);

    // Tier 1 (mandatory, drain-reclaimable): exact pinned shadow + single-mip/layer 1024x576 3D RTs
    if (single_slice_mip) {
        if (is_pinned_shadow_candidate(t)) return MEM1_RT_TIER1;
        if (w == 1024u && h == 576u) {
            if (fmt == 0x3Fu || fmt == 0x29u || fmt == 0x11u ||
                fmt == 0x0Au || fmt == 0x05u || fmt == 0x40u ||
                fmt == 0x34u || fmt == 0x35u || fmt == 0x36u) {
                return MEM1_RT_TIER1;
            }
        }
    }

    // Tier 2 (high-priority 3D/Post-FX/Composite — non-stalling retired-only reclaim, headroom >= 3.0 MiB):
    if (w == 1024u && h == 576u && (fmt == 0x3Du || fmt == 0x25u || fmt == 0x38u)) {
        return MEM1_RT_TIER2;
    }
    if (w == 512u && h == 288u) {
        return MEM1_RT_TIER2;
    }
    if (w == h && (w == 386u || w == 384u || w == 320u || w == 256u ||
                   w == 512u || w == 640u || w == 768u)) {
        return MEM1_RT_TIER2;
    }
    if ((w == 512u && h == 256u) || (w == 256u && h == 144u) ||
        (w == 256u && h == 128u) || (w == 128u && h == 72u)) {
        return MEM1_RT_TIER2;
    }

    // Tier 3 (opportunistic spillover for all other non-window RTs, including 1280x720 fmt=0x3D,
    // CapturePaneWork, multi-mip/multi-layer base image — size <= 6 MiB & headroom >= 4.5 MiB)
    return MEM1_RT_TIER3;
}

static inline bool mem1_has_room(size_t need_contig, size_t need_total, size_t align) {
    return wiiu_mem1_max_alloc_bytes(align) >= need_contig &&
           wiiu_mem1_free_bytes() >= need_total;
}

static bool gx2_tex_reclaim_mem1_for_alloc(size_t need_contig, size_t need_total, size_t align, bool is_primary) {
    if (align < 256u) align = 256u;
    if (need_total < need_contig) need_total = need_contig;
    if (mem1_has_room(need_contig, need_total, align)) return true;

    OSTime retired = g_gx2.initialized ? GX2GetRetiredTimeStamp() : 0;
    reap_deferred_ring_now(retired);
    if (mem1_has_room(need_contig, need_total, align)) return true;

    // Evict retired MEM1 entries from s_rt_recycle (oldest retire_frame first)
    // whenever either contiguous block OR total free headroom is insufficient.
    while (s_rt_recycle && !mem1_has_room(need_contig, need_total, align)) {
        int best = -1;
        for (uint32_t i = 0; i < RT_RECYCLE_CAP; i++) {
            const RetiredRtSurface *r = &s_rt_recycle[i];
            if (!r->used) continue;
            if (!r->image_mem1 && !r->mip_mem1 && !r->hiz_mem1) continue;
            if (r->retire_ts > retired) continue;
            if (best < 0 || r->retire_frame < s_rt_recycle[best].retire_frame) {
                best = (int)i;
            }
        }
        if (best < 0) break;
        RetiredRtSurface *ev = &s_rt_recycle[best];
        gx2_rt_free(ev->image,   ev->image_mem1);
        gx2_rt_free(ev->mipmaps, ev->mip_mem1);
        gx2_rt_free(ev->hiZPtr,  ev->hiz_mem1);
        ev->used = false;
    }
    if (mem1_has_room(need_contig, need_total, align)) return true;

    // For primary Tier 1 RTs only: if in-flight MEM1 entries exist, drain once and flush all MEM1 entries
    if (is_primary && g_gx2.initialized) {
        bool has_inflight_mem1 = false;
        if (s_deferred_free) {
            for (uint32_t i = 0; i < s_deferred_free_count; i++) {
                if (s_deferred_free[i].in_mem1) { has_inflight_mem1 = true; break; }
            }
        }
        if (!has_inflight_mem1 && s_rt_recycle) {
            for (uint32_t i = 0; i < RT_RECYCLE_CAP; i++) {
                if (s_rt_recycle[i].used &&
                    (s_rt_recycle[i].image_mem1 || s_rt_recycle[i].mip_mem1 || s_rt_recycle[i].hiz_mem1)) {
                    has_inflight_mem1 = true;
                    break;
                }
            }
        }
        if (has_inflight_mem1) {
            gx2_drain_completed();
            retired = GX2GetRetiredTimeStamp();
            reap_deferred_ring_now(retired);
            if (s_rt_recycle) {
                for (uint32_t i = 0; i < RT_RECYCLE_CAP; i++) {
                    RetiredRtSurface *ev = &s_rt_recycle[i];
                    if (!ev->used) continue;
                    if (!ev->image_mem1 && !ev->mip_mem1 && !ev->hiz_mem1) continue;
                    if (retired >= ev->retire_ts) {
                        gx2_rt_free(ev->image,   ev->image_mem1);
                        gx2_rt_free(ev->mipmaps, ev->mip_mem1);
                        gx2_rt_free(ev->hiZPtr,  ev->hiz_mem1);
                        ev->used = false;
                    }
                }
            }
        }
    }
    return mem1_has_room(need_contig, need_total, align);
}

static bool rt_tier_allow_mem1(Mem1RtTier tier, uint32_t image_size, uint32_t align) {
    if (tier == MEM1_RT_TIER1) {
        gx2_tex_reclaim_mem1_for_alloc(image_size, image_size, align, true);
        return true;
    }
    if (tier == MEM1_RT_TIER2) {
        size_t need_t2 = (size_t)image_size + (3072u << 10); // size + 3.0 MiB total headroom
        return gx2_tex_reclaim_mem1_for_alloc(image_size, need_t2, align, false);
    }
    if (tier == MEM1_RT_TIER3) {
        if (image_size > (6u * 1024u * 1024u)) return false;
        size_t need_t3 = (size_t)image_size + (4608u << 10); // size + 4.5 MiB total headroom
        return gx2_tex_reclaim_mem1_for_alloc(image_size, need_t3, align, false);
    }
    return false;
}

static inline bool ptr_in_guest_arena(const void *p) {
    if (!p || !g_guest_arena || !g_guest_arena_size) return false;
    uintptr_t u  = (uintptr_t)p;
    uintptr_t lo = (uintptr_t)g_guest_arena;
    uintptr_t hi = lo + (uintptr_t)g_guest_arena_size;
    return u >= lo && u < hi;
}

static uint32_t gx2_fmt_8bit_noswap_bpb(GX2SurfaceFormat fmt) {
    switch (fmt) {
    case GX2_SURFACE_FORMAT_UNORM_R8:
    case GX2_SURFACE_FORMAT_SNORM_R8:
    case GX2_SURFACE_FORMAT_UINT_R8:
    case GX2_SURFACE_FORMAT_SINT_R8:
        return 1u;
    case GX2_SURFACE_FORMAT_UNORM_R8_G8:
    case GX2_SURFACE_FORMAT_SNORM_R8_G8:
    case GX2_SURFACE_FORMAT_UINT_R8_G8:
    case GX2_SURFACE_FORMAT_SINT_R8_G8:
        return 2u;
    case GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8:
    case GX2_SURFACE_FORMAT_SNORM_R8_G8_B8_A8:
    case GX2_SURFACE_FORMAT_UINT_R8_G8_B8_A8:
    case GX2_SURFACE_FORMAT_SINT_R8_G8_B8_A8:
    case GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8:
        return 4u;
    default:
        return 0u;
    }
}

// Full-content hash table for CPU-writable linear textures (font atlases)
typedef struct LinearHashEntry {
    Gx2TexBackend *key;
    NvnTexture    *tex;
    uint64_t       hash;
    uint64_t       font_inval_frame;
    uint8_t        font_inval_tail;
} LinearHashEntry;

#define LINEAR_HASH_CAP  256u
#define LINEAR_HASH_MASK (LINEAR_HASH_CAP - 1u)
static LinearHashEntry s_linear_hashes[LINEAR_HASH_CAP];

#define FONT_ATLAS_TRACK_MAX 4u
static uintptr_t s_font_atlas_ptr[FONT_ATLAS_TRACK_MAX];
static uint32_t  s_font_atlas_sz[FONT_ATLAS_TRACK_MAX];

static bool font_atlas_track_register(void *ptr, uint32_t sz) {
    if (!ptr || !sz) return false;
    uintptr_t p = (uintptr_t)ptr;
    int empty = -1;
    for (uint32_t k = 0u; k < FONT_ATLAS_TRACK_MAX; k++) {
        uintptr_t cur_p = __atomic_load_n(&s_font_atlas_ptr[k], __ATOMIC_RELAXED);
        uint32_t  cur_s = __atomic_load_n(&s_font_atlas_sz[k],  __ATOMIC_RELAXED);
        if (cur_p == p) {
            if (cur_s != sz) {
                __atomic_store_n(&s_font_atlas_sz[k], sz, __ATOMIC_RELEASE);
                return true;
            }
            return false;
        }
        if (cur_s == 0u && empty < 0) empty = (int)k;
    }
    uint32_t slot = (empty >= 0) ? (uint32_t)empty : 0u;
    __atomic_store_n(&s_font_atlas_sz[slot],  0u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_font_atlas_ptr[slot], p,  __ATOMIC_RELEASE);
    __atomic_store_n(&s_font_atlas_sz[slot],  sz, __ATOMIC_RELEASE);
    return true;
}

static void font_atlas_track_unregister(const void *ptr) {
    if (!ptr) return;
    uintptr_t p = (uintptr_t)ptr;
    for (uint32_t k = 0u; k < FONT_ATLAS_TRACK_MAX; k++) {
        if (__atomic_load_n(&s_font_atlas_ptr[k], __ATOMIC_RELAXED) == p) {
            __atomic_store_n(&s_font_atlas_sz[k],  0u, __ATOMIC_RELEASE);
            __atomic_store_n(&s_font_atlas_ptr[k], 0u, __ATOMIC_RELEASE);
        }
    }
}

static uint64_t hash_guest_linear_tex(const NvnTexture *t, const Gx2TexBackend *b) {
    const FormatInfo *fi = t->layout.fmt ? t->layout.fmt : nvn_format_info(t->format);
    uint32_t bpb       = (fi && fi->bpb) ? fi->bpb : 4u;
    uint32_t stride    = (!t->packaged_layout && t->stride) ? (uint32_t)t->stride : (b->width * bpb);
    uint32_t row_bytes = b->width * bpb;
    if (row_bytes > stride) row_bytes = stride;
    uint32_t height = b->height ? b->height : 1u;
    uint64_t total  = (uint64_t)stride * (uint64_t)height;
    if (t->addr < GUEST_LO || t->addr >= GUEST_HI) return 1ull;
    uint64_t avail = (uint64_t)g_guest_arena_size - (t->addr - GUEST_LO);
    if (total > avail) {
        total  = avail;
        height = stride ? (uint32_t)(total / stride) : 0u;
    }
    if (total == 0ull || height == 0u || row_bytes == 0u) return 1ull;

    const uint8_t *base = (const uint8_t *)g_cptr(t->addr);
    // Inspect every visible byte. Sparse glyph/texture writes can lie entirely
    // between sampled rows or words, so sampling cannot validate a cache hit.
    uint32_t acc0 = 0x811c9dc5u, acc1 = 0x9e3779b9u;
    uint32_t acc2 = 0x85ebca6bu, acc3 = 0xc2b2ae35u;
    for (uint32_t y = 0u; y < height; y++) {
        const uint8_t *row = base + (size_t)y * stride;
        uint32_t i = 0u;
        for (; i + 16u <= row_bytes; i += 16u) {
            uint32_t v0, v1, v2, v3;
            memcpy(&v0, row + i, 4u);
            memcpy(&v1, row + i + 4u, 4u);
            memcpy(&v2, row + i + 8u, 4u);
            memcpy(&v3, row + i + 12u, 4u);
            acc0 = acc0 * 33u + v0;
            acc1 = (acc1 + v1) ^ (acc1 >> 11);
            acc2 = acc2 * 33u + v2;
            acc3 = (acc3 + v3) ^ (acc3 >> 13);
        }
        for (; i + 4u <= row_bytes; i += 4u) {
            uint32_t v;
            memcpy(&v, row + i, 4u);
            acc0 = acc0 * 33u + v;
        }
        for (; i < row_bytes; i++) acc1 = (acc1 * 16777619u) ^ row[i];
    }
    uint64_t h = ((uint64_t)(acc0 ^ acc2) << 32) | (uint64_t)(acc1 ^ acc3);
    h ^= (h >> 33);
    h *= 0xff51afd7ed558ccdull;
    h ^= (h >> 33);
    return h ? h : 1ull;
}

static bool linear_hash_check_and_update(NvnTexture *t, Gx2TexBackend *b, uint64_t new_hash, bool insert_only) {
    uint32_t slot = (uint32_t)(((uintptr_t)b >> 4) ^ ((uintptr_t)b >> 12)) & LINEAR_HASH_MASK;
    int empty = -1;
    for (uint32_t p = 0; p < LINEAR_HASH_CAP; p++) {
        uint32_t idx = (slot + p) & LINEAR_HASH_MASK;
        if (s_linear_hashes[idx].key == b) {
            bool changed = (s_linear_hashes[idx].hash != new_hash);
            s_linear_hashes[idx].tex  = t;
            s_linear_hashes[idx].hash = new_hash;
            return insert_only ? false : changed;
        }
        if (s_linear_hashes[idx].key == NULL && empty < 0) empty = (int)idx;
    }
    uint32_t ins = (empty >= 0) ? (uint32_t)empty : slot;
    s_linear_hashes[ins].key              = b;
    s_linear_hashes[ins].tex              = t;
    s_linear_hashes[ins].hash             = new_hash;
    s_linear_hashes[ins].font_inval_frame = ~0ull;
    s_linear_hashes[ins].font_inval_tail  = 0u;
    return false;
}

static void linear_hash_arm_font_tail(const Gx2TexBackend *b, uint8_t tail, uint64_t frame) {
    if (!b) return;
    uint32_t slot = (uint32_t)(((uintptr_t)b >> 4) ^ ((uintptr_t)b >> 12)) & LINEAR_HASH_MASK;
    for (uint32_t p = 0; p < LINEAR_HASH_CAP; p++) {
        uint32_t idx = (slot + p) & LINEAR_HASH_MASK;
        if (s_linear_hashes[idx].key == b) {
            if (tail > s_linear_hashes[idx].font_inval_tail) {
                s_linear_hashes[idx].font_inval_tail = tail;
            }
            s_linear_hashes[idx].font_inval_frame = frame;
            return;
        }
    }
}

static void linear_hash_forget(const Gx2TexBackend *b) {
    if (!b) return;
    if (b->tex.surface.image) {
        font_atlas_track_unregister(b->tex.surface.image);
    }
    uint32_t slot = (uint32_t)(((uintptr_t)b >> 4) ^ ((uintptr_t)b >> 12)) & LINEAR_HASH_MASK;
    for (uint32_t p = 0; p < LINEAR_HASH_CAP; p++) {
        uint32_t idx = (slot + p) & LINEAR_HASH_MASK;
        if (s_linear_hashes[idx].key == b) {
            s_linear_hashes[idx].key              = NULL;
            s_linear_hashes[idx].tex              = NULL;
            s_linear_hashes[idx].hash             = 0ull;
            s_linear_hashes[idx].font_inval_frame = ~0ull;
            s_linear_hashes[idx].font_inval_tail  = 0u;
            return;
        }
    }
}

static void defer_free_ptr(void *ptr, bool in_mem1, OSTime retire_ts) {
    if (!ptr || ptr_in_guest_arena(ptr)) return;
    if (!g_gx2.initialized || !s_deferred_free) {
        gx2_rt_free(ptr, in_mem1);
        return;
    }
    OSTime retired = GX2GetRetiredTimeStamp();
    if (retired >= retire_ts) {
        gx2_rt_free(ptr, in_mem1);
        return;
    }
    if (s_deferred_free_count >= DEFERRED_FREE_CAP) {
        reap_deferred_ring_now(retired);
        if (s_deferred_free_count >= DEFERRED_FREE_CAP) {
            OSTime oldest = s_deferred_free[0].retire_ts;
            for (uint32_t i = 1u; i < s_deferred_free_count; i++) {
                if (s_deferred_free[i].retire_ts < oldest) oldest = s_deferred_free[i].retire_ts;
            }
            if (oldest > GX2GetLastSubmittedTimeStamp()) GX2Flush();
            GX2WaitTimeStamp(oldest);
            reap_deferred_ring_now(GX2GetRetiredTimeStamp());
        }
    }
    if (s_deferred_free_count < DEFERRED_FREE_CAP) {
        DeferredFreeEntry *e = &s_deferred_free[s_deferred_free_count++];
        e->ptr       = ptr;
        e->in_mem1   = in_mem1;
        e->retire_ts = retire_ts;
    } else {
        if (retire_ts > GX2GetLastSubmittedTimeStamp()) GX2Flush();
        GX2WaitTimeStamp(retire_ts);
        gx2_rt_free(ptr, in_mem1);
    }
}

void gx2_defer_free_mem2(void *ptr, OSTime retire_ts) {
    defer_free_ptr(ptr, false, retire_ts);
}

static void rt_recycle_park(const Gx2TexBackend *b, OSTime retire_ts, uint64_t retire_frame) {
    if (!s_rt_recycle) {
        defer_free_ptr(b->tex.surface.image,   b->image_mem1, retire_ts);
        defer_free_ptr(b->tex.surface.mipmaps, b->mip_mem1,   retire_ts);
        defer_free_ptr(b->db.hiZPtr,           b->hiz_mem1,   retire_ts);
        return;
    }
    int slot = -1;
    for (int i = 0; i < (int)RT_RECYCLE_CAP; i++) {
        if (!s_rt_recycle[i].used) { slot = i; break; }
    }
    if (slot < 0) {
        // Evict oldest entry (preferring one already retired by GPU)
        OSTime retired = GX2GetRetiredTimeStamp();
        int best = 0;
        for (int i = 1; i < (int)RT_RECYCLE_CAP; i++) {
            bool best_ret = (retired >= s_rt_recycle[best].retire_ts);
            bool cur_ret  = (retired >= s_rt_recycle[i].retire_ts);
            if ((cur_ret && !best_ret) ||
                (cur_ret == best_ret && s_rt_recycle[i].retire_frame < s_rt_recycle[best].retire_frame)) {
                best = i;
            }
        }
        RetiredRtSurface *ev = &s_rt_recycle[best];
        defer_free_ptr(ev->image,   ev->image_mem1, ev->retire_ts);
        defer_free_ptr(ev->mipmaps, ev->mip_mem1,   ev->retire_ts);
        defer_free_ptr(ev->hiZPtr,  ev->hiz_mem1,   ev->retire_ts);
        ev->used = false;
        slot = best;
    }
    RetiredRtSurface *r = &s_rt_recycle[slot];
    r->used         = true;
    r->dim          = b->tex.surface.dim;
    r->width        = b->tex.surface.width;
    r->height       = b->tex.surface.height;
    r->depth        = b->tex.surface.depth;
    r->mipLevels    = b->tex.surface.mipLevels;
    r->gx2_fmt      = b->tex.surface.format;
    r->use          = b->tex.surface.use;
    r->imageSize    = b->tex.surface.imageSize;
    r->mipmapSize   = b->tex.surface.mipmapSize;
    r->hiZSize      = b->db.hiZSize;
    r->image        = b->tex.surface.image;
    r->mipmaps      = b->tex.surface.mipmaps;
    r->hiZPtr       = b->db.hiZPtr;
    r->image_mem1   = b->image_mem1;
    r->mip_mem1     = b->mip_mem1;
    r->hiz_mem1     = b->hiz_mem1;
    r->retire_ts    = retire_ts;
    r->retire_frame = retire_frame;
}

static bool rt_recycle_take(const GX2Surface *s, Gx2TexBackend *b, Mem1RtTier tier) {
    if (!s_rt_recycle) return false;
    OSTime retired = GX2GetRetiredTimeStamp();
    int best = -1;
    int best_score = -1;
    for (int i = 0; i < (int)RT_RECYCLE_CAP; i++) {
        const RetiredRtSurface *r = &s_rt_recycle[i];
        if (!r->used) continue;
        // Strictly never recycle a surface still in flight on the GPU!
        if (r->retire_ts > retired) continue;
        // MEM2-always (MEM1_RT_NONE) takes MEM2-only; Tier 1 takes MEM1-only;
        // Tier 2 & Tier 3 take either MEM1 (preferred via score=2) or MEM2 (score=1).
        if (tier == MEM1_RT_NONE  && r->image_mem1)  continue;
        if (tier == MEM1_RT_TIER1 && !r->image_mem1) continue;
        if (r->dim != s->dim || r->width != s->width || r->height != s->height ||
            r->depth != s->depth || r->mipLevels != s->mipLevels ||
            r->gx2_fmt != s->format || r->use != s->use ||
            r->imageSize != s->imageSize || r->mipmapSize != s->mipmapSize) {
            continue;
        }
        int score = r->image_mem1 ? 2 : 1;
        if (score > best_score) {
            best_score = score;
            best = i;
            if (score == 2) break; // ideal hit: retired + MEM1
        }
    }
    if (best < 0) return false;
    RetiredRtSurface *r = &s_rt_recycle[best];
    b->tex.surface.image   = r->image;
    b->tex.surface.mipmaps = r->mipmaps;
    b->image_mem1          = r->image_mem1;
    b->mip_mem1            = r->mip_mem1;
    if (r->hiZPtr) {
        b->db.hiZPtr  = r->hiZPtr;
        b->db.hiZSize = r->hiZSize;
        b->hiz_mem1   = r->hiz_mem1;
    }
    r->used = false;
    b->drs_x = 1.0f;
    b->drs_y = 1.0f;
    b->cb_inval_dirty     = false;
    b->cb_inval_mip_dirty = false;
    b->db_inval_dirty     = false;
    b->db_needs_expand    = false;
    // Fast GPU clear for large (>256 KiB) single-mip/single-slice recycled RTs (eliminates multi-MiB CPU memset + D-cache thrash!).
    // Small <=256 KiB UI CapturePaneWork / mask RTs use CPU memset + GX2Invalidate to avoid mid-pass state issues.
    bool gpu_cleared = false;
    if (g_gx2.initialized && !g_gx2.in_render_pass && b->tex.surface.image &&
        s->mipLevels <= 1u && s->depth <= 1u && s->imageSize > 262144u) {
        if (!b->is_depth && (s->use & GX2_SURFACE_USE_COLOR_BUFFER)) {
            GX2ColorBuffer tmp_cb;
            memset(&tmp_cb, 0, sizeof tmp_cb);
            tmp_cb.surface        = *s;
            tmp_cb.surface.image  = b->tex.surface.image;
            tmp_cb.viewMip        = 0u;
            tmp_cb.viewFirstSlice = 0u;
            tmp_cb.viewNumSlices  = 1u;
            GX2InitColorBufferRegs(&tmp_cb);
            GX2ClearColor(&tmp_cb, 0.0f, 0.0f, 0.0f, 0.0f);
            g_gx2.ctx_dirty = true;
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          tmp_cb.surface.image, tmp_cb.surface.imageSize);
            gx2_replay_invalidate_state_cache();
            gx2_replay_mark_targets_dirty();
            gpu_cleared = true;
        } else if (b->is_depth && (s->use & GX2_SURFACE_USE_DEPTH_BUFFER)) {
            GX2DepthBuffer tmp_db;
            memset(&tmp_db, 0, sizeof tmp_db);
            tmp_db.surface        = *s;
            tmp_db.surface.image  = b->tex.surface.image;
            tmp_db.viewMip        = 0u;
            tmp_db.viewFirstSlice = 0u;
            tmp_db.viewNumSlices  = 1u;
            tmp_db.depthClear     = 1.0f;
            tmp_db.stencilClear   = 0u;
            tmp_db.hiZPtr         = b->db.hiZPtr;
            tmp_db.hiZSize        = b->db.hiZSize;
            GX2InitDepthBufferRegs(&tmp_db);
            GX2InitDepthBufferHiZEnable(&tmp_db, tmp_db.hiZPtr ? GX2_ENABLE : GX2_DISABLE);
            GX2ClearFlags cflags = nvn_format_has_stencil(b->nvn_fmt)
                                 ? GX2_CLEAR_FLAGS_BOTH : GX2_CLEAR_FLAGS_DEPTH;
            GX2ClearDepthStencilEx(&tmp_db, 1.0f, 0u, cflags);
            b->db     = tmp_db;
            b->has_db = true;
            if (b->db.hiZPtr) b->db_needs_expand = true;
            g_gx2.ctx_dirty = true;
            GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          tmp_db.surface.image, tmp_db.surface.imageSize);
            gx2_replay_invalidate_state_cache();
            gx2_replay_mark_targets_dirty();
            gpu_cleared = true;
        }
    }
    if (!gpu_cleared) {
        if (b->tex.surface.image && b->tex.surface.imageSize > 0) {
            memset(b->tex.surface.image, 0, b->tex.surface.imageSize);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_COLOR_BUFFER |
                          GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
        }
        if (b->db.hiZPtr && b->db.hiZSize > 0) {
            memset(b->db.hiZPtr, 0, b->db.hiZSize);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_DEPTH_BUFFER,
                          b->db.hiZPtr, b->db.hiZSize);
        }
    }
    if (b->tex.surface.mipmaps && b->tex.surface.mipmapSize > 0) {
        memset(b->tex.surface.mipmaps, 0, b->tex.surface.mipmapSize);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_COLOR_BUFFER |
                      GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                      b->tex.surface.mipmaps, b->tex.surface.mipmapSize);
    }
    return true;
}

// 64 KiB guest dirty-page bitmap (824 MiB -> 13,184 pages = 412 uint32_t words = 1.65 KiB)
// + cached pool-coherency bitmaps + per-page dirty generation + 4 KiB sub-page per-mode flush tracking
// + fast tracked-texture 64 KiB occupancy bitmap for lock-free buffer-only backend_pool_written().
#define GUEST_PAGE_SHIFT     16u
#define GUEST_PAGE_SIZE      (1u << GUEST_PAGE_SHIFT)
#define GUEST_SUBPAGE_SHIFT  12u
#define GUEST_SUBPAGE_SIZE   (1u << GUEST_SUBPAGE_SHIFT)
#define GUEST_MAX_PAGES      GX2_DIRTY_PAGES
#define GUEST_PAGE_WORDS     ((GUEST_MAX_PAGES + 31u) >> 5)

static uint32_t          g_guest_dirty_pages[GUEST_PAGE_WORDS];
static uint32_t          g_guest_coherent_known[GUEST_PAGE_WORDS];
static uint32_t          g_guest_coherent_pages[GUEST_PAGE_WORDS];
uint32_t                 g_gx2_page_dirty_gen[GUEST_MAX_PAGES];
static volatile uint32_t s_global_dirty_gen = 1u;
static uint32_t          s_sub_page_flushed_gen[GUEST_MAX_PAGES];
static uint16_t          s_sub_page_flushed_mask[GUEST_MAX_PAGES][3];
uint32_t                 g_gx2_noncoh_attr_clean_gen[GUEST_MAX_PAGES];
#define s_page_dirty_gen        g_gx2_page_dirty_gen
#define s_noncoh_attr_clean_gen g_gx2_noncoh_attr_clean_gen
static volatile uint32_t s_sub_flush_gen = 1u;
volatile uint32_t        g_gx2_pool_change_gen = 1u;
static uint32_t          s_primary_rt_mem1_count = 0u;
static uint32_t          s_tracked_tex_pages[GUEST_PAGE_WORDS];
static uint16_t          s_tracked_tex_page_cnt[GUEST_MAX_PAGES];
static volatile uint32_t s_linear_tex_explicit_dirty = 0u;
static volatile uint32_t s_font_atlas_write_gen      = 0u;
static uint64_t          s_last_linear_sync_frame    = ~0ull;

// Exact (guest_addr, size) non-coherent BFRES VBO/IBO flush cache (512 sets x 4 ways = 2048 entries):
// - Brand-new sub-allocated buffers (e.g. Airport/Island BFRES streamed on Core 2 without
//   nvnMemoryPoolFlushMappedRange) ALWAYS miss and flush exact 64B-aligned [ga, ga+sz) immediately!
// - Reused sead::ExpHeap addresses are validated once per submit with a full-content hash.
// - Unchanged static BFRES buffers flush 0 bytes/frame (saves 10-16 MiB/frame DDR3 bandwidth)!
typedef struct NoncohFlushEntry {
    uint64_t addr;
    uint32_t size;
    uint32_t dirty_gen;
    uint64_t content_hash;
    uint64_t checked_submit;
    uint8_t  flushed_modes; // cache domains invalidated for this content version
} NoncohFlushEntry;

#define NONCOH_FLUSH_SETS 512u
#define NONCOH_FLUSH_WAYS 4u
#define NONCOH_FLUSH_CAP  (NONCOH_FLUSH_SETS * NONCOH_FLUSH_WAYS)
static NoncohFlushEntry s_noncoh_flush_cache[NONCOH_FLUSH_CAP];
static uint8_t          s_noncoh_flush_rr[NONCOH_FLUSH_SETS];

// Full-content 4x-unrolled exact hash (16 bytes/iter + 4B/1B exact tails, zero mullw in loop
// for dual-ALU Espresso PPC750 throughput while hashing 100% of every byte).
static inline uint64_t noncoh_buf_content_hash(const uint8_t *src, uint32_t sz) {
    uint32_t acc0 = 0x811c9dc5u ^ sz;
    uint32_t acc1 = 0x9e3779b9u + sz;
    uint32_t acc2 = 0x85ebca6bu ^ (sz * 33u);
    uint32_t acc3 = 0xc2b2ae35u + (sz << 3);
    uint32_t i = 0u;
    for (; i + 16u <= sz; i += 16u) {
        uint32_t v0, v1, v2, v3;
        memcpy(&v0, src + i,       4u);
        memcpy(&v1, src + i + 4u,  4u);
        memcpy(&v2, src + i + 8u,  4u);
        memcpy(&v3, src + i + 12u, 4u);
        acc0 = (acc0 * 33u) ^ v0;
        acc1 = ((acc1 << 5) | (acc1 >> 27)) + v1;
        acc2 = (acc2 * 65u) ^ v2;
        acc3 = ((acc3 << 13) | (acc3 >> 19)) + v3;
    }
    for (; i + 4u <= sz; i += 4u) {
        uint32_t v;
        memcpy(&v, src + i, 4u);
        acc0 = (acc0 * 33u) ^ v;
        acc1 = ((acc1 << 5) | (acc1 >> 27)) + v;
    }
    for (; i < sz; i++) {
        uint32_t b = src[i];
        acc2 = (acc2 * 33u) ^ b;
        acc3 = ((acc3 << 7) | (acc3 >> 25)) + b;
    }
    uint32_t hi = (acc0 ^ ((acc2 << 11) | (acc2 >> 21))) + acc3;
    uint32_t lo = (acc1 ^ ((acc3 << 17) | (acc3 >> 15))) + acc2;
    hi = (hi ^ (hi >> 16)) * 0x85ebca6bu;
    lo = (lo ^ (lo >> 16)) * 0xc2b2ae35u;
    hi ^= lo >> 13;
    lo ^= hi >> 15;
    uint64_t h = ((uint64_t)hi << 32) | (uint64_t)lo;
    return h ? h : 1ull;
}

static inline bool guest_page_range(uint64_t ga, uint64_t size, uint32_t *out_p0, uint32_t *out_p1) {
    if (!size || ga < GUEST_LO || ga >= GUEST_HI) return false;
    uint64_t end = ga + size;
    if (end > GUEST_HI) end = GUEST_HI;
    if (end <= ga) return false;
    uint32_t p0 = (uint32_t)((ga - GUEST_LO) >> GUEST_PAGE_SHIFT);
    uint32_t p1 = (uint32_t)(((end - 1ull) - GUEST_LO) >> GUEST_PAGE_SHIFT);
    if (p1 >= GUEST_MAX_PAGES) p1 = GUEST_MAX_PAGES - 1u;
    *out_p0 = p0;
    *out_p1 = p1;
    return true;
}

static inline uint16_t guest_page_submask_for_range(uint32_t page, uint64_t ga, uint32_t sz) {
    uint64_t p_lo = GUEST_LO + ((uint64_t)page << GUEST_PAGE_SHIFT);
    uint64_t p_hi = p_lo + GUEST_PAGE_SIZE;
    uint64_t r_lo = (ga > p_lo) ? ga : p_lo;
    uint64_t r_hi = ga + (uint64_t)sz;
    if (r_hi > p_hi) r_hi = p_hi;
    if (r_hi <= r_lo) return 0u;
    uint32_t s0 = (uint32_t)((r_lo - p_lo) >> GUEST_SUBPAGE_SHIFT);
    uint32_t s1 = (uint32_t)(((r_hi - 1ull) - p_lo) >> GUEST_SUBPAGE_SHIFT);
    if (s1 > 15u) s1 = 15u;
    uint32_t count = s1 - s0 + 1u;
    return (uint16_t)(((1u << count) - 1u) << s0);
}

// PowerPC Espresso & Cemu-2.6-safe atomic bitmap helpers:
// Cemu 2.6's PPC JIT clobbers rA when executing indexed lwarx/stwcx. with rA != 0
// (e.g. `lwarx r6, r3, r9`), causing out-of-bounds corruption across .bss.
// Hardcoding rA = 0 guarantees valid PowerPC ISA execution on both real Wii U and Cemu 2.6.
static inline void ppc_atomic_or_u32(uint32_t *ptr, uint32_t mask) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   or     %0, %0, %3\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        : "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(mask)
        : "cc", "memory");
#else
    __atomic_fetch_or(ptr, mask, __ATOMIC_RELEASE);
#endif
}

static inline void ppc_atomic_and_u32(uint32_t *ptr, uint32_t mask) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   and    %0, %0, %3\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        "   isync\n"
        : "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr), "r"(mask)
        : "cc", "memory");
#else
    __atomic_fetch_and(ptr, mask, __ATOMIC_ACQ_REL);
#endif
}

static inline uint32_t ppc_atomic_inc_u32(volatile uint32_t *ptr) {
#ifdef __WIIU__
    uint32_t tmp;
    __asm__ __volatile__(
        "lwsync\n"
        "1: lwarx  %0, 0, %2\n"
        "   addi   %0, %0, 1\n"
        "   stwcx. %0, 0, %2\n"
        "   bne-   1b\n"
        "   isync\n"
        : "=&r"(tmp), "+m"(*ptr)
        : "r"(ptr)
        : "cc", "memory");
    return tmp;
#else
    return __atomic_add_fetch(ptr, 1u, __ATOMIC_ACQ_REL);
#endif
}

static bool guest_page_is_coherent(uint32_t page) {
    uint32_t w = page >> 5;
    uint32_t bit = 1u << (page & 31u);
    if (__atomic_load_n(&g_guest_coherent_known[w], __ATOMIC_ACQUIRE) & bit) {
        return (__atomic_load_n(&g_guest_coherent_pages[w], __ATOMIC_RELAXED) & bit) != 0u;
    }
    // Snapshot g_gx2_pool_change_gen BEFORE querying nvn_pool_range_coherency() so a concurrent
    // nvnMemoryPoolInitialize()/Finalize() cannot leave a stale coherency bit cached (TOCTOU fix).
    uint32_t gen = __atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_ACQUIRE);
    uint64_t ga = GUEST_LO + ((uint64_t)page << GUEST_PAGE_SHIFT);
    int res = nvn_pool_range_coherency(ga, GUEST_PAGE_SIZE);
    bool is_coh = (res != 0);
    if (__atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_ACQUIRE) == gen) {
        if (is_coh) ppc_atomic_or_u32(&g_guest_coherent_pages[w], bit);
        else        ppc_atomic_and_u32(&g_guest_coherent_pages[w], ~bit);
        if (__atomic_load_n(&g_gx2_pool_change_gen, __ATOMIC_ACQUIRE) == gen) {
            ppc_atomic_or_u32(&g_guest_coherent_known[w], bit);
        }
    }
    return is_coh;
}

void gx2_guest_mark_dirty(uint64_t guest_addr, uint64_t size) {
    uint32_t p0, p1;
    if (!guest_page_range(guest_addr, size, &p0, &p1)) return;
    uint32_t g = ppc_atomic_inc_u32(&s_global_dirty_gen);
    if (__builtin_expect(g == 0u, 0)) {
        g = ppc_atomic_inc_u32(&s_global_dirty_gen);
    }
    for (uint32_t p = p0; p <= p1; p++) {
        ppc_atomic_or_u32(&g_guest_dirty_pages[p >> 5], 1u << (p & 31u));
        __atomic_store_n(&s_page_dirty_gen[p], g, __ATOMIC_RELEASE);
        __atomic_store_n(&s_sub_page_flushed_gen[p], 0u, __ATOMIC_RELEASE);
    }
}

void gx2_guest_pool_changed(uint64_t guest_addr, uint64_t size) {
    uint32_t p0, p1;
    if (!guest_page_range(guest_addr, size, &p0, &p1)) return;
    // Increment g_gx2_pool_change_gen BEFORE clearing coherency bitmaps to close the TOCTOU window!
    (void)ppc_atomic_inc_u32(&g_gx2_pool_change_gen);
    uint32_t g = ppc_atomic_inc_u32(&s_global_dirty_gen);
    if (__builtin_expect(g == 0u, 0)) {
        g = ppc_atomic_inc_u32(&s_global_dirty_gen);
    }
    for (uint32_t p = p0; p <= p1; p++) {
        uint32_t w = p >> 5;
        uint32_t bit = 1u << (p & 31u);
        ppc_atomic_and_u32(&g_guest_coherent_known[w], ~bit);
        ppc_atomic_and_u32(&g_guest_coherent_pages[w], ~bit);
        ppc_atomic_or_u32(&g_guest_dirty_pages[w], bit);
        __atomic_store_n(&s_page_dirty_gen[p], g, __ATOMIC_RELEASE);
        __atomic_store_n(&s_sub_page_flushed_gen[p], 0u, __ATOMIC_RELEASE);
    }
}

bool gx2_guest_range_is_coherent(uint64_t guest_addr, uint64_t size) {
    uint32_t p0, p1;
    if (!guest_page_range(guest_addr, size, &p0, &p1)) return true;
    if (__builtin_expect(p0 == p1, 1)) return guest_page_is_coherent(p0);
    for (uint32_t p = p0; p <= p1; p++) {
        if (guest_page_is_coherent(p)) return true;
    }
    return false;
}

uint32_t gx2_guest_dirty_gen_at(uint64_t guest_addr, uint64_t size, bool *out_coherent) {
    if (out_coherent) *out_coherent = false;
    uint32_t p0, p1;
    if (!guest_page_range(guest_addr, size, &p0, &p1)) {
        if (out_coherent) *out_coherent = true;
        return __atomic_load_n(&s_global_dirty_gen, __ATOMIC_ACQUIRE);
    }
    if (__builtin_expect(p0 == p1, 1)) {
        // Single-page fast path: load s_page_dirty_gen relaxed and pair with a single acquire
        // load of g_guest_coherent_known[w] (1 lwsync instead of 2 on Espresso PPC750!).
        uint32_t g = __atomic_load_n(&s_page_dirty_gen[p0], __ATOMIC_RELAXED);
        if (out_coherent) {
            uint32_t w   = p0 >> 5;
            uint32_t bit = 1u << (p0 & 31u);
            if (__builtin_expect((__atomic_load_n(&g_guest_coherent_known[w], __ATOMIC_ACQUIRE) & bit) != 0u, 1)) {
                *out_coherent = (__atomic_load_n(&g_guest_coherent_pages[w], __ATOMIC_RELAXED) & bit) != 0u;
                return g;
            }
            *out_coherent = guest_page_is_coherent(p0);
            return __atomic_load_n(&s_page_dirty_gen[p0], __ATOMIC_ACQUIRE);
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        return g;
    }
    uint32_t max_gen = 0u;
    bool coh = false;
    for (uint32_t p = p0; p <= p1; p++) {
        uint32_t g = __atomic_load_n(&s_page_dirty_gen[p], __ATOMIC_ACQUIRE);
        if (g > max_gen) max_gen = g;
        if (out_coherent && !coh && guest_page_is_coherent(p)) coh = true;
    }
    if (out_coherent) *out_coherent = coh;
    return max_gen;
}

void gx2_guest_flush_begin_submit(void) {
    uint32_t g = ppc_atomic_inc_u32(&s_sub_flush_gen);
    if (__builtin_expect(g == 0u, 0)) {
        memset(s_sub_page_flushed_gen, 0, sizeof s_sub_page_flushed_gen);
        memset(s_sub_page_flushed_mask, 0, sizeof s_sub_page_flushed_mask);
        __atomic_store_n(&s_sub_flush_gen, 1u, __ATOMIC_RELEASE);
    }
}

static uint32_t s_next_surf_gen = 1u;
static inline uint32_t next_surf_gen(void) {
    uint32_t g = ++s_next_surf_gen;
    if (!g) g = ++s_next_surf_gen;
    return g;
}

static void init_default_texture(void) {
    if (s_default_tex_init) return;
    memset(&s_default_tex, 0, sizeof s_default_tex);
    s_default_tex.surface.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    s_default_tex.surface.width     = 1u;
    s_default_tex.surface.height    = 1u;
    s_default_tex.surface.depth     = 1u;
    s_default_tex.surface.mipLevels = 1u;
    s_default_tex.surface.format    = GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8;
    s_default_tex.surface.aa        = GX2_AA_MODE1X;
    s_default_tex.surface.use       = GX2_SURFACE_USE_TEXTURE;
    s_default_tex.surface.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
    GX2CalcSurfaceSizeAndAlignment(&s_default_tex.surface);
    s_default_tex_img = wiiu_mem2_alloc(s_default_tex.surface.imageSize,
                                        s_default_tex.surface.alignment ? s_default_tex.surface.alignment : 256u);
    if (s_default_tex_img) {
        memset(s_default_tex_img, 0, s_default_tex.surface.imageSize);
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, s_default_tex_img, s_default_tex.surface.imageSize);
        s_default_tex.surface.image = s_default_tex_img;
        s_default_tex.viewFirstMip   = 0u;
        s_default_tex.viewNumMips    = 1u;
        s_default_tex.viewFirstSlice = 0u;
        s_default_tex.viewNumSlices  = 1u;
        s_default_tex.compMap        = GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
        GX2InitTextureRegs(&s_default_tex);
        s_default_tex_init = true;
    }
}

void gx2_textures_init(void) {
    s_pending_count       = 0;
    s_tracked_tex_count   = 0u;
    s_tracked_min_ga      = ~0ull;
    s_tracked_max_ga      = 0ull;
    s_deferred_free_count = 0u;
    if (!s_tracked_lock) s_tracked_lock = wiiu_mutex_create();
    if (!s_deferred_free) s_deferred_free = (DeferredFreeEntry *)calloc(DEFERRED_FREE_CAP, sizeof(DeferredFreeEntry));
    if (!s_rt_recycle)    s_rt_recycle    = (RetiredRtSurface *)calloc(RT_RECYCLE_CAP, sizeof(RetiredRtSurface));
    memset(s_tracked_tex, 0, sizeof s_tracked_tex);
    if (s_rt_recycle) memset(s_rt_recycle, 0, RT_RECYCLE_CAP * sizeof(RetiredRtSurface));
    memset(s_linear_hashes, 0, sizeof s_linear_hashes);
    // Mark all 64 KiB guest pages dirty at boot so first flush always runs
    memset(g_guest_dirty_pages, 0xFF, sizeof g_guest_dirty_pages);
    memset(g_guest_coherent_known, 0, sizeof g_guest_coherent_known);
    memset(g_guest_coherent_pages, 0, sizeof g_guest_coherent_pages);
    for (uint32_t i = 0; i < GUEST_MAX_PAGES; i++) s_page_dirty_gen[i] = 1u;
    s_global_dirty_gen = 1u;
    memset(s_sub_page_flushed_gen, 0, sizeof s_sub_page_flushed_gen);
    memset(s_sub_page_flushed_mask, 0, sizeof s_sub_page_flushed_mask);
    memset(s_noncoh_attr_clean_gen, 0, sizeof s_noncoh_attr_clean_gen);
    s_sub_flush_gen = 1u;
    s_primary_rt_mem1_count = 0u;
    memset(s_tracked_tex_pages, 0, sizeof s_tracked_tex_pages);
    memset(s_tracked_tex_page_cnt, 0, sizeof s_tracked_tex_page_cnt);
    s_linear_tex_explicit_dirty = 0u;
    s_font_atlas_write_gen      = 0u;
    s_last_linear_sync_frame    = ~0ull;
    memset(s_font_atlas_ptr, 0, sizeof s_font_atlas_ptr);
    memset(s_font_atlas_sz,  0, sizeof s_font_atlas_sz);
    memset(s_noncoh_flush_cache, 0, sizeof s_noncoh_flush_cache);
    memset(s_noncoh_flush_rr,    0, sizeof s_noncoh_flush_rr);
    if (!s_default_samplers_init) {
        for (int i = 0; i < 2; i++) {
            GX2TexXYFilterMode f = i ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT;
            GX2InitSampler(&s_default_samplers[i], GX2_TEX_CLAMP_MODE_CLAMP, f);
            GX2InitSamplerLOD(&s_default_samplers[i], 0.0f, 14.0f, 0.0f);
            GX2InitSamplerZMFilter(&s_default_samplers[i],
                                   i ? GX2_TEX_Z_FILTER_MODE_LINEAR : GX2_TEX_Z_FILTER_MODE_POINT,
                                   i ? GX2_TEX_MIP_FILTER_MODE_LINEAR : GX2_TEX_MIP_FILTER_MODE_NONE);
        }
        s_default_samplers_init = true;
    }
    init_default_texture();
}

void gx2_textures_shutdown(void) {
    gx2_tex_flush_pending_uploads();
    if (s_rt_recycle) {
        for (uint32_t i = 0; i < RT_RECYCLE_CAP; i++) {
            if (s_rt_recycle[i].used) {
                gx2_rt_free(s_rt_recycle[i].image,   s_rt_recycle[i].image_mem1);
                gx2_rt_free(s_rt_recycle[i].mipmaps, s_rt_recycle[i].mip_mem1);
                gx2_rt_free(s_rt_recycle[i].hiZPtr,  s_rt_recycle[i].hiz_mem1);
                s_rt_recycle[i].used = false;
            }
        }
    }
    if (s_deferred_free) {
        for (uint32_t i = 0; i < s_deferred_free_count; i++) {
            gx2_rt_free(s_deferred_free[i].ptr, s_deferred_free[i].in_mem1);
        }
    }
    s_deferred_free_count = 0u;
    for (uint32_t i = 0; i < s_tracked_tex_count; i++) {
        if (s_tracked_tex[i]) {
            s_tracked_tex[i]->tracked     = false;
            s_tracked_tex[i]->tracked_idx = -1;
        }
        s_tracked_tex[i] = NULL;
    }
    s_tracked_tex_count = 0u;
    s_tracked_min_ga    = ~0ull;
    s_tracked_max_ga    = 0ull;
    memset(s_tracked_tex_pages, 0, sizeof s_tracked_tex_pages);
    memset(s_tracked_tex_page_cnt, 0, sizeof s_tracked_tex_page_cnt);
    if (s_tracked_lock) {
        wiiu_mutex_destroy(s_tracked_lock);
        s_tracked_lock = NULL;
    }
    if (s_default_tex_img) {
        wiiu_mem2_free(s_default_tex_img);
        s_default_tex_img  = NULL;
        s_default_tex_init = false;
    }
    if (s_shadow_persist) {
        gx2_rt_free(s_shadow_persist->tex.surface.image,   s_shadow_persist->image_mem1);
        gx2_rt_free(s_shadow_persist->tex.surface.mipmaps, s_shadow_persist->mip_mem1);
        gx2_rt_free(s_shadow_persist->db.hiZPtr,           s_shadow_persist->hiz_mem1);
        free(s_shadow_persist);
        s_shadow_persist = NULL;
    }
}

GX2Texture *gx2_default_texture(void) {
    if (!s_default_tex_init) init_default_texture();
    return s_default_tex_init ? &s_default_tex : NULL;
}

bool gx2_tex_has_pending_uploads(void) {
    return s_pending_count > 0u;
}

GX2SurfaceDim gx2_dim_from_nvn(uint32_t target) {
    switch (target) {
    case 0:  return GX2_SURFACE_DIM_TEXTURE_1D;
    case 2:  return GX2_SURFACE_DIM_TEXTURE_3D;
    case 3:  return GX2_SURFACE_DIM_TEXTURE_1D_ARRAY;
    case 4:  return GX2_SURFACE_DIM_TEXTURE_2D_ARRAY;
    case 8:  return GX2_SURFACE_DIM_TEXTURE_CUBE;
    case 9:  return GX2_SURFACE_DIM_TEXTURE_CUBE;
    default: return GX2_SURFACE_DIM_TEXTURE_2D;
    }
}

uint32_t gx2_comp_map_for_view(const NvnTexture *t, const NvnTextureView *view, bool alpha_one) {
    static const uint8_t s_sel[6] = {
        GX2_SQ_SEL_0, GX2_SQ_SEL_1, GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A
    };
    const uint8_t *swz = (view && (view->setmask & 8u)) ? view->swizzle : t->swizzle;
    uint32_t fmt = (view && (view->setmask & 4u)) ? view->format : t->format;
    bool is_bgra = (fmt >= 0x98u && fmt <= 0x9Bu);
    uint8_t c[4];
    for (int i = 0; i < 4; i++) {
        uint8_t sw = swz[i];
        uint8_t sel = (sw < 6u) ? s_sel[sw] : (uint8_t)i;
        if (is_bgra) {
            if (sel == GX2_SQ_SEL_R)      sel = GX2_SQ_SEL_B;
            else if (sel == GX2_SQ_SEL_B) sel = GX2_SQ_SEL_R;
        }
        c[i] = sel;
    }
    if (alpha_one) c[3] = GX2_SQ_SEL_1;
    return GX2_COMP_MAP(c[0], c[1], c[2], c[3]);
}

static uint32_t comp_map_from_nvn(const NvnTexture *t, bool alpha_one) {
    return gx2_comp_map_for_view(t, NULL, alpha_one);
}

// Compute linear staging row stride in bytes.
// For BC1..BC5, GX2CalcSurfaceSizeAndAlignment reports lin->pitch in 4x4 blocks (NOT texels),
// so lin->pitch * bpb is the exact byte stride; fall back safely if bounds would be exceeded.
static inline uint32_t lin_surface_row_bytes(const GX2Surface *lin, uint32_t bw,
                                             uint32_t wb, uint32_t hb, uint32_t bpb) {
    uint32_t src_row_bytes = wb * bpb;
    uint32_t dst_row_bytes = lin->pitch * bpb;
    if (hb > 0u && (uint64_t)dst_row_bytes * (uint64_t)hb > (uint64_t)lin->imageSize) {
        dst_row_bytes = (bw > 1u) ? ((lin->pitch / bw) * bpb) : (lin->imageSize / hb);
    }
    if (dst_row_bytes < src_row_bytes) dst_row_bytes = src_row_bytes;
    if (hb > 0u && (uint64_t)dst_row_bytes * (uint64_t)hb > (uint64_t)lin->imageSize) {
        dst_row_bytes = lin->imageSize / hb;
    }
    return dst_row_bytes;
}

// Swap ONLY the two integer formats that Cemu 2.6 unconditionally byte-swaps (paired with
// SQ_TEX_RESOURCE_WORD4.ENDIAN_SWAP via gx2_init_texture_regs_cpu_be() for real Latte HW).
// Every other 16-bit and 32-bit texture format (FLOAT_R16*, UNORM_R16*, FLOAT_R32*, R5G6B5,
// R4G4B4A4, R11G11B10F, R10G10B10A2, UINT_R16/R32/R32G32) is read as Little-Endian on BOTH
// real Wii U Latte HW (ENDIAN_SWAP=0) AND Cemu 2.6 (swapEndian=false), so keep raw guest LE!
static void swap_tex_staging_le_to_be(uint8_t *buf, uint32_t row_bytes,
                                      uint32_t dst_row_bytes, uint32_t rows,
                                      GX2SurfaceFormat fmt) {
#ifdef __WIIU__
    uint32_t elem_sz = 0u;
    switch (fmt) {
    case GX2_SURFACE_FORMAT_UINT_R16_G16_B16_A16:
    case GX2_SURFACE_FORMAT_SINT_R16_G16_B16_A16:
        elem_sz = 2u;
        break;
    case GX2_SURFACE_FORMAT_UINT_R32_G32_B32_A32:
    case GX2_SURFACE_FORMAT_SINT_R32_G32_B32_A32:
        elem_sz = 4u;
        break;
    default:
        return;
    }
    if (elem_sz == 2u) {
        uint32_t count = row_bytes >> 1;
        for (uint32_t y = 0; y < rows; y++) {
            uint16_t *p = (uint16_t *)(buf + (size_t)y * dst_row_bytes);
            for (uint32_t i = 0; i < count; i++) p[i] = __builtin_bswap16(p[i]);
        }
    } else if (elem_sz == 4u) {
        uint32_t count = row_bytes >> 2;
        for (uint32_t y = 0; y < rows; y++) {
            uint32_t *p = (uint32_t *)(buf + (size_t)y * dst_row_bytes);
            for (uint32_t i = 0; i < count; i++) p[i] = __builtin_bswap32(p[i]);
        }
    }
#else
    (void)buf; (void)row_bytes; (void)dst_row_bytes; (void)rows; (void)fmt;
#endif
}

static void enqueue_copy(const PendingCopy *pc) {
    if (s_pending_count >= MAX_PENDING_COPIES) {
        if (!g_gx2.in_render_pass) {
            gx2_tex_flush_pending_uploads();
        } else {
            // Never clobber active render-pass state mid-draw
            if (pc->staging_ptr) wiiu_mem2_free(pc->staging_ptr);
            return;
        }
    }
    s_pending[s_pending_count++] = *pc;
}

void gx2_tex_flush_pending_uploads(void) {
    if (s_pending_count == 0) return;
    // Strictly outside active render passes!
    if (g_gx2.in_render_pass) return;

    bool any_staging = false;
    for (uint32_t i = 0; i < s_pending_count; i++) {
        PendingCopy *pc = &s_pending[i];
        if (pc->staging_ptr && pc->staging_size) {
            any_staging = true;
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, pc->staging_ptr, pc->staging_size);
        }
        if (pc->dst_surf && pc->dst_surf->image) {
            if (pc->has_rect) {
                GX2CopySurfaceEx(&pc->src_surf, pc->src_mip, pc->src_slice,
                                 pc->dst_surf, pc->dst_mip, pc->dst_slice,
                                 1u, &pc->src_rect, &pc->dst_point);
            } else {
                GX2CopySurface(&pc->src_surf, pc->src_mip, pc->src_slice,
                               pc->dst_surf, pc->dst_mip, pc->dst_slice);
            }
        }
    }

    // Never stall on GX2DrawDone(): GPU->GPU copies have no staging_ptr, and CPU-staged
    // staging_ptr buffers are retired via the zero-stall deferred-free ring.
    OSTime copy_ts = (any_staging && g_gx2.initialized) ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
    for (uint32_t i = 0; i < s_pending_count; i++) {
        PendingCopy *pc = &s_pending[i];
        if (pc->staging_ptr) {
            defer_free_ptr(pc->staging_ptr, false, copy_ts);
        }
        if (pc->mark_ready) {
            pc->mark_ready->ready              = true;
            pc->mark_ready->dirty_upload       = false;
            pc->mark_ready->cb_inval_dirty     = false;
            pc->mark_ready->cb_inval_mip_dirty = false;
            pc->mark_ready->db_inval_dirty     = false;
            GX2InvalidateMode imode = pc->mark_ready->is_depth
                ? (GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE)
                : (GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE);
            if (pc->mark_ready->tex.surface.image && pc->mark_ready->tex.surface.imageSize) {
                GX2Invalidate(imode,
                              pc->mark_ready->tex.surface.image,
                              pc->mark_ready->tex.surface.imageSize);
            }
            if (pc->mark_ready->tex.surface.mipmaps && pc->mark_ready->tex.surface.mipmapSize) {
                GX2Invalidate(imode,
                              pc->mark_ready->tex.surface.mipmaps,
                              pc->mark_ready->tex.surface.mipmapSize);
            }
        }
    }
    s_pending_count = 0;
    // GX2CopySurface / GX2CopySurfaceEx clobbers Latte GX2ContextState & shader mode on real HW!
    g_gx2.ctx_dirty = true;
    gx2_replay_invalidate_state_cache();
}

void gx2_tex_queue_upload(NvnTexture *t, Gx2TexBackend *b) {
    if (!t || !b || !t->addr || !b->tex.surface.image) return;
    if (ptr_in_guest_arena(b->tex.surface.image)) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, b->tex.surface.image, b->tex.surface.imageSize);
        b->ready        = true;
        b->dirty_upload = false;
        return;
    }
    g_gx2.frame_tex_uploads++;
    if (t->addr < GUEST_LO || t->addr >= GUEST_HI) {
        // Virtual GPU-only memory pool (e.g. DynamicTextureAllocator render target):
        // never CPU-backed; lives exclusively in Latte MEM1/MEM2 surfaces.
        b->gpu_owned    = true;
        b->ready        = true;
        b->dirty_upload = false;
        return;
    }
    const uint8_t *guest_src = (const uint8_t *)g_cptr(t->addr);

    // Check for offline pre-transcoded Wii U native tiled surface ('WGTX' header)
    if (le_ld32(guest_src) == WGTX_MAGIC) {
        uint32_t payload_off  = le_ld32(guest_src + 4);
        uint32_t payload_size = le_ld32(guest_src + 8);
        if (payload_size <= b->tex.surface.imageSize) {
            memcpy(b->tex.surface.image, guest_src + payload_off, payload_size);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, b->tex.surface.image, payload_size);
            b->ready        = true;
            b->dirty_upload = false;
            return;
        }
    }

    // Fallback: deswizzle Tegra block-linear (or copy pitch-linear) into LINEAR_ALIGNED staging
    // and enqueue GX2CopySurface -> tiled destination outside render pass!
    const FormatInfo *fi = t->layout.fmt ? t->layout.fmt : nvn_format_info(t->format);
    uint32_t bw  = fi->bw ? fi->bw : 1u;
    uint32_t bpb = fi->bpb ? fi->bpb : 4u;

    uint32_t layers = t->layout.layers ? t->layout.layers : 1u;
    uint32_t levels = b->levels ? b->levels : 1u;
    bool is_lin = NVN_TEX_LINEAR(t->flags);
    bool preconv_linear = is_lin && (t->packaged_layout || levels > 1u || layers > 1u || nvn_format_is_compressed(t->format) || t->stride == 0u);
    uint64_t layer_stride = tegra_layer_size(&t->layout);

    // Precompute linear mip/layer layout for pre-converted BNTX linear surfaces:
    // each mip is 64-byte aligned linearly, and multi-layer arrays are padded to 512 bytes.
    uint64_t lin_mip_off[16];
    uint64_t lin_layer_stride = 0;
    if (preconv_linear) {
        uint64_t cur = 0;
        for (uint32_t mip = 0; mip < levels && mip < 16u; mip++) {
            cur = (cur + 63ull) & ~63ull;
            lin_mip_off[mip] = cur;
            LevelLayout ll = tegra_level(&t->layout, mip);
            cur += (uint64_t)ll.wb * (uint64_t)ll.hb * (uint64_t)(ll.d ? ll.d : 1u) * (uint64_t)bpb;
        }
        lin_layer_stride = (layers > 1u) ? ((cur + 511ull) & ~511ull) : cur;
    }

    bool is_3d = (t->target == 2u);
    for (uint32_t layer = 0; layer < layers; layer++) {
        for (uint32_t mip = 0; mip < levels; mip++) {
            LevelLayout ll = tegra_level(&t->layout, mip);
            uint32_t z_slices = (is_3d && ll.d > 1u) ? ll.d : 1u;

            GX2Surface lin;
            memset(&lin, 0, sizeof lin);
            lin.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
            lin.width     = ll.w;
            lin.height    = ll.h;
            lin.depth     = 1;
            lin.mipLevels = 1;
            lin.format    = b->gx2_fmt;
            lin.aa        = GX2_AA_MODE1X;
            lin.use       = GX2_SURFACE_USE_TEXTURE;
            lin.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
            GX2CalcSurfaceSizeAndAlignment(&lin);

            uint32_t src_row_bytes = ll.wb * bpb;
            uint32_t dst_row_bytes = lin_surface_row_bytes(&lin, bw, ll.wb, ll.hb, bpb);
            uint32_t copy_bytes    = (src_row_bytes <= dst_row_bytes) ? src_row_bytes : dst_row_bytes;
            size_t   slice_bytes   = (size_t)src_row_bytes * (size_t)ll.hb;

            const uint8_t *mip_src = preconv_linear
                ? (guest_src + (uint64_t)layer * lin_layer_stride + (mip < 16u ? lin_mip_off[mip] : 0ull))
                : (guest_src + (uint64_t)layer * layer_stride + ll.offset);

            // For 3D Tegra block-linear textures, deswizzle all ll.d slices together first
            uint8_t *deswiz_3d = NULL;
            if (!is_lin && z_slices > 1u) {
                deswiz_3d = (uint8_t *)malloc(slice_bytes * (size_t)z_slices);
                if (deswiz_3d) {
                    tegra_deswizzle(mip_src, deswiz_3d, ll.wb, ll.hb, z_slices, bpb,
                                    ll.block_height_log2, ll.block_depth_log2);
                }
            }

            for (uint32_t z = 0; z < z_slices; z++) {
                uint8_t *staging = (uint8_t *)wiiu_mem2_alloc(lin.imageSize, lin.alignment ? lin.alignment : 256u);
                if (!staging) continue;
                bool full_row_overwrite = (copy_bytes == dst_row_bytes) && (is_lin || deswiz_3d != NULL || z_slices == 1u);
                size_t written_bytes = (size_t)dst_row_bytes * (size_t)ll.hb;
                if (!full_row_overwrite) {
                    memset(staging, 0, lin.imageSize);
                } else if (written_bytes < (size_t)lin.imageSize) {
                    memset(staging + written_bytes, 0, (size_t)lin.imageSize - written_bytes);
                }
                lin.image = staging;

                if (is_lin) {
                    uint32_t linear_stride = (!preconv_linear && mip == 0 && t->stride)
                                           ? (uint32_t)t->stride : src_row_bytes;
                    const uint8_t *zsrc = mip_src + (size_t)z * (size_t)ll.hb * (size_t)linear_stride;
                    for (uint32_t y = 0; y < ll.hb; y++) {
                        memcpy(staging + (size_t)y * dst_row_bytes,
                               zsrc + (size_t)y * linear_stride, copy_bytes);
                    }
                } else if (deswiz_3d) {
                    const uint8_t *zsrc = deswiz_3d + (size_t)z * slice_bytes;
                    for (uint32_t y = 0; y < ll.hb; y++) {
                        memcpy(staging + (size_t)y * dst_row_bytes,
                               zsrc + (size_t)y * src_row_bytes, copy_bytes);
                    }
                } else if (z_slices == 1u) {
                    uint8_t *tmp = (dst_row_bytes == src_row_bytes)
                        ? staging
                        : (uint8_t *)malloc(slice_bytes);
                    if (tmp) {
                        tegra_deswizzle(mip_src, tmp, ll.wb, ll.hb, 1u, bpb,
                                        ll.block_height_log2, ll.block_depth_log2);
                        if (tmp != staging) {
                            for (uint32_t y = 0; y < ll.hb; y++) {
                                memcpy(staging + (size_t)y * dst_row_bytes,
                                       tmp + (size_t)y * src_row_bytes, copy_bytes);
                            }
                            free(tmp);
                        }
                    }
                }

                swap_tex_staging_le_to_be(staging, copy_bytes, dst_row_bytes, ll.hb, b->gx2_fmt);

                PendingCopy pc;
                memset(&pc, 0, sizeof pc);
                pc.src_surf     = lin;
                pc.staging_ptr  = staging;
                pc.staging_size = lin.imageSize;
                pc.dst_surf     = &b->tex.surface;
                pc.src_mip      = 0;
                pc.src_slice    = 0;
                pc.dst_mip      = mip;
                pc.dst_slice    = is_3d ? z : layer;
                pc.mark_ready   = (layer + 1u == layers && mip + 1u == levels && z + 1u == z_slices) ? b : NULL;
                enqueue_copy(&pc);
            }
            free(deswiz_3d);
        }
    }
    if (!g_gx2.in_render_pass) gx2_tex_flush_pending_uploads();
}

void gx2_tex_upload_linear_region(NvnTexture *dst_tex, const uint8_t *src_bytes,
                                  uint32_t src_row_pitch, uint32_t x, uint32_t y,
                                  uint32_t w, uint32_t h, uint32_t mip, uint32_t slice) {
    if (!dst_tex || !src_bytes || w == 0 || h == 0) return;
    Gx2TexBackend *b = gx2_tex_get_or_create(dst_tex, false);
    if (!b || !b->tex.surface.image) return;
    const FormatInfo *fi = dst_tex->layout.fmt ? dst_tex->layout.fmt : nvn_format_info(dst_tex->format);
    uint32_t bw  = fi->bw ? fi->bw : 1u;
    uint32_t bh  = fi->bh ? fi->bh : 1u;
    uint32_t bpb = fi->bpb ? fi->bpb : 4u;
    uint32_t wb  = (w + bw - 1u) / bw;
    uint32_t hb  = (h + bh - 1u) / bh;
    if (src_row_pitch == 0) src_row_pitch = wb * bpb;

    uint32_t mip_w = b->width  >> mip; if (!mip_w) mip_w = 1u;
    uint32_t mip_h = b->height >> mip; if (!mip_h) mip_h = 1u;
    uint32_t cw = (x < mip_w) ? ((x + w > mip_w) ? (mip_w - x) : w) : 0u;
    uint32_t ch = (y < mip_h) ? ((y + h > mip_h) ? (mip_h - y) : h) : 0u;
    if (cw == 0u || ch == 0u) return;
    bool is_partial = (x != 0u || y != 0u || w < mip_w || h < mip_h);

    // Zero-copy guest-arena linear texture: write directly into guest backing & flush CPU->TEX!
    if (ptr_in_guest_arena(b->tex.surface.image) && mip == 0u && slice == 0u) {
        uint32_t dst_stride = dst_tex->stride ? (uint32_t)dst_tex->stride : (b->width * bpb);
        uint64_t end_off = (dst_tex->addr - GUEST_LO) + (uint64_t)(y + ch) * (uint64_t)dst_stride;
        if (end_off <= (uint64_t)g_guest_arena_size) {
            uint8_t *dst_base = (uint8_t *)g_ptr(dst_tex->addr);
            uint32_t copy_w   = cw * bpb;
            for (uint32_t row = 0; row < ch; row++) {
                memcpy(dst_base + (size_t)(y + row) * dst_stride + (size_t)x * bpb,
                       src_bytes + (size_t)row * src_row_pitch, copy_w);
            }
            // CMD_COPY_BUFFER_TO_TEXTURE runs strictly outside any render pass: flush full
            // zero-copy linear surface immediately so Cemu Vulkan / Latte sees every new glyph!
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
            linear_hash_check_and_update(dst_tex, b, hash_guest_linear_tex(dst_tex, b), true);
            b->last_hash_frame = g_gx2.frame_count + 1ull;
            b->dirty_upload = false;
            b->ready        = true;
            return;
        }
    }

    // Work around Cemu 2.6's broken partial GX2CopySurfaceEx: for linear CPU-backed mip 0 slice 0,
    // patch the sub-rect directly into guest backing and enqueue a full-mip GX2CopySurface upload!
    if (is_partial && NVN_TEX_LINEAR(dst_tex->flags) &&
        dst_tex->addr >= GUEST_LO && dst_tex->addr < GUEST_HI &&
        mip == 0u && slice == 0u) {
        uint32_t xb  = x / bw;
        uint32_t yb  = y / bh;
        uint32_t cwb = (cw + bw - 1u) / bw;
        uint32_t chb = (ch + bh - 1u) / bh;
        uint32_t full_wb    = (b->width + bw - 1u) / bw;
        uint32_t dst_stride = (!dst_tex->packaged_layout && dst_tex->stride) ? (uint32_t)dst_tex->stride : (full_wb * bpb);
        uint64_t end_off    = (dst_tex->addr - GUEST_LO) + (uint64_t)(yb + chb) * (uint64_t)dst_stride;
        if (end_off <= (uint64_t)g_guest_arena_size) {
            uint8_t *dst_base = (uint8_t *)g_ptr(dst_tex->addr);
            uint32_t copy_w   = cwb * bpb;
            for (uint32_t row = 0; row < chb; row++) {
                memcpy(dst_base + (size_t)(yb + row) * dst_stride + (size_t)xb * bpb,
                       src_bytes + (size_t)row * src_row_pitch, copy_w);
            }
            linear_hash_check_and_update(dst_tex, b, hash_guest_linear_tex(dst_tex, b), true);
            b->last_hash_frame = g_gx2.frame_count + 1ull;
            gx2_tex_queue_upload(dst_tex, b);
            return;
        }
    }

    GX2Surface lin;
    memset(&lin, 0, sizeof lin);
    lin.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    lin.width     = w;
    lin.height    = h;
    lin.depth     = 1;
    lin.mipLevels = 1;
    lin.format    = b->gx2_fmt;
    lin.aa        = GX2_AA_MODE1X;
    lin.use       = GX2_SURFACE_USE_TEXTURE;
    lin.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
    GX2CalcSurfaceSizeAndAlignment(&lin);

    uint8_t *staging = (uint8_t *)wiiu_mem2_alloc(lin.imageSize, lin.alignment ? lin.alignment : 256u);
    if (!staging) return;
    lin.image = staging;
    uint32_t dst_row = lin_surface_row_bytes(&lin, bw, wb, hb, bpb);
    uint32_t copy_w  = wb * bpb;
    if (copy_w > dst_row) copy_w = dst_row;
    size_t written_bytes = (size_t)dst_row * (size_t)hb;
    if (copy_w < dst_row) {
        memset(staging, 0, lin.imageSize);
    } else if (written_bytes < (size_t)lin.imageSize) {
        memset(staging + written_bytes, 0, (size_t)lin.imageSize - written_bytes);
    }
    for (uint32_t row = 0; row < hb; row++) {
        memcpy(staging + (size_t)row * dst_row, src_bytes + (size_t)row * src_row_pitch, copy_w);
    }
    swap_tex_staging_le_to_be(staging, copy_w, dst_row, hb, b->gx2_fmt);

    PendingCopy pc;
    memset(&pc, 0, sizeof pc);
    pc.src_surf     = lin;
    pc.staging_ptr  = staging;
    pc.staging_size = lin.imageSize;
    pc.dst_surf     = &b->tex.surface;
    pc.dst_mip      = mip;
    pc.dst_slice    = slice;
    if (is_partial) {
        pc.has_rect        = true;
        pc.src_rect.left   = 0;
        pc.src_rect.top    = 0;
        pc.src_rect.right  = (int32_t)cw;
        pc.src_rect.bottom = (int32_t)ch;
        pc.dst_point.x     = (int32_t)x;
        pc.dst_point.y     = (int32_t)y;
    }
    pc.mark_ready   = b;
    if (!(NVN_TEX_LINEAR(dst_tex->flags) && dst_tex->addr >= GUEST_LO && dst_tex->addr < GUEST_HI)) {
        b->gpu_owned = true;
    }
    enqueue_copy(&pc);
    if (!g_gx2.in_render_pass) gx2_tex_flush_pending_uploads();
}

static inline void tex_flush_lazy_rt_inval(Gx2TexBackend *b) {
    if (!b) return;
    if (b->cb_inval_dirty) {
        if (b->tex.surface.image && b->tex.surface.imageSize) {
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
        }
        if (b->cb_inval_mip_dirty && b->tex.surface.mipmaps && b->tex.surface.mipmapSize) {
            GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.mipmaps, b->tex.surface.mipmapSize);
        }
        b->cb_inval_dirty     = false;
        b->cb_inval_mip_dirty = false;
    }
    if (b->db_inval_dirty) {
        if (b->tex.surface.image && b->tex.surface.imageSize) {
            GX2Invalidate(GX2_INVALIDATE_MODE_DEPTH_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
        }
        b->db_inval_dirty = false;
    }
}

void gx2_tex_copy_surface_queued(NvnTexture *src_tex, uint32_t src_mip, uint32_t src_slice,
                                 NvnTexture *dst_tex, uint32_t dst_mip, uint32_t dst_slice) {
    if (!src_tex || !dst_tex) return;
    Gx2TexBackend *sb = gx2_tex_get_or_create(src_tex, false);
    Gx2TexBackend *db = gx2_tex_get_or_create(dst_tex, false);
    if (!sb || !db || !sb->tex.surface.image || !db->tex.surface.image) return;
    tex_flush_lazy_rt_inval(sb);

    PendingCopy pc;
    memset(&pc, 0, sizeof pc);
    pc.src_surf   = sb->tex.surface;
    pc.dst_surf   = &db->tex.surface;
    pc.src_mip    = src_mip;
    pc.src_slice  = src_slice;
    pc.dst_mip    = dst_mip;
    pc.dst_slice  = dst_slice;
    pc.mark_ready = db;
    db->gpu_owned = true;
    db->drs_x     = sb->drs_x;
    db->drs_y     = sb->drs_y;
    enqueue_copy(&pc);
    if (!g_gx2.in_render_pass) gx2_tex_flush_pending_uploads();
}

void gx2_tex_copy_surface_region_queued(NvnTexture *src_tex, uint32_t src_mip, uint32_t src_slice,
                                        int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                                        NvnTexture *dst_tex, uint32_t dst_mip, uint32_t dst_slice,
                                        int32_t dx, int32_t dy) {
    if (!src_tex || !dst_tex || sw <= 0 || sh <= 0) return;
    Gx2TexBackend *sb = gx2_tex_get_or_create(src_tex, false);
    Gx2TexBackend *db = gx2_tex_get_or_create(dst_tex, false);
    if (!sb || !db || !sb->tex.surface.image || !db->tex.surface.image) return;
    tex_flush_lazy_rt_inval(sb);
    tex_flush_lazy_rt_inval(db);

    uint32_t smip_w = sb->width  >> src_mip; if (!smip_w) smip_w = 1u;
    uint32_t smip_h = sb->height >> src_mip; if (!smip_h) smip_h = 1u;
    uint32_t dmip_w = db->width  >> dst_mip; if (!dmip_w) dmip_w = 1u;
    uint32_t dmip_h = db->height >> dst_mip; if (!dmip_h) dmip_h = 1u;

    if (sx < 0) { sw += sx; dx -= sx; sx = 0; }
    if (sy < 0) { sh += sy; dy -= sy; sy = 0; }
    if (dx < 0) { sw += dx; sx -= dx; dx = 0; }
    if (dy < 0) { sh += dy; sy -= dy; dy = 0; }
    if (sx + sw > (int32_t)smip_w) sw = (int32_t)smip_w - sx;
    if (sy + sh > (int32_t)smip_h) sh = (int32_t)smip_h - sy;
    if (dx + sw > (int32_t)dmip_w) sw = (int32_t)dmip_w - dx;
    if (dy + sh > (int32_t)dmip_h) sh = (int32_t)dmip_h - dy;
    if (sw <= 0 || sh <= 0) return;

    PendingCopy pc;
    memset(&pc, 0, sizeof pc);
    pc.src_surf   = sb->tex.surface;
    pc.dst_surf   = &db->tex.surface;
    pc.src_mip    = src_mip;
    pc.src_slice  = src_slice;
    pc.dst_mip    = dst_mip;
    pc.dst_slice  = dst_slice;
    if (sx != 0 || sy != 0 || dx != 0 || dy != 0 ||
        (uint32_t)sw < smip_w || (uint32_t)sh < smip_h ||
        (uint32_t)sw < dmip_w || (uint32_t)sh < dmip_h) {
        pc.has_rect        = true;
        pc.src_rect.left   = sx;
        pc.src_rect.top    = sy;
        pc.src_rect.right  = sx + sw;
        pc.src_rect.bottom = sy + sh;
        pc.dst_point.x     = dx;
        pc.dst_point.y     = dy;
    }
    if (sx == 0 && sy == 0 && dx == 0 && dy == 0 &&
        (uint32_t)sw == smip_w && (uint32_t)sh == smip_h &&
        smip_w == dmip_w && smip_h == dmip_h) {
        db->drs_x = sb->drs_x;
        db->drs_y = sb->drs_y;
    }
    pc.mark_ready = db;
    db->gpu_owned = true;
    enqueue_copy(&pc);
    if (!g_gx2.in_render_pass) gx2_tex_flush_pending_uploads();
}

// ================================================================== Texture & RT creation
uint32_t gx2_guest_flush_cur_sub(void) {
    return __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
}

Gx2TexBackend *gx2_tex_get_or_create(NvnTexture *t, bool for_rt) {
    if (!t) return NULL;
    Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
    if (b) {
        bool new_frame     = (b->last_used_frame != g_gx2.frame_count);
        if (new_frame) {
            b->last_used_frame = g_gx2.frame_count;
            b->last_used_ts    = g_gx2.submit_ts_cache;
        }
        if (__builtin_expect(b->is_rt && b->ready && !b->dirty_upload, 1)) {
            return b;
        }
        uint32_t cur_sub = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
        uint64_t cur_hf  = g_gx2.frame_count + 1ull;
        if (ptr_in_guest_arena(b->tex.surface.image)) {
            uint32_t fgen = __atomic_load_n(&s_font_atlas_write_gen, __ATOMIC_ACQUIRE);
            bool is_hooked_font = (fgen != 0u &&
                                   (b->gx2_fmt == GX2_SURFACE_FORMAT_UNORM_R8 ||
                                    b->gx2_fmt == GX2_SURFACE_FORMAT_UNORM_R8_G8) &&
                                   b->tex.surface.imageSize >= (512u * 1024u));
            bool need_flush = b->dirty_upload;
            if (!need_flush && g_gx2.frame_count <= 2ull &&
                (new_frame || b->last_zc_flush_sub != cur_sub)) {
                need_flush = true;
            } else if (is_hooked_font) {
                if (b->last_font_gen != fgen) {
                    need_flush = true;
                }
            } else if (!need_flush && b->last_hash_frame != cur_hf &&
                       t->addr >= GUEST_LO && t->addr < GUEST_HI) {
                uint64_t h = hash_guest_linear_tex(t, b);
                b->last_hash_frame = cur_hf;
                if (linear_hash_check_and_update(t, b, h, false)) {
                    need_flush = true;
                }
            }
            if (need_flush) {
                bool font_gen_advanced = (is_hooked_font && b->last_font_gen != fgen);
                if (g_gx2.in_render_pass) {
                    gx2_replay_end_active_pass();
                }
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, b->tex.surface.image, b->tex.surface.imageSize);
                if (!is_hooked_font && b->dirty_upload && b->last_hash_frame != cur_hf &&
                    t->addr >= GUEST_LO && t->addr < GUEST_HI) {
                    linear_hash_check_and_update(t, b, hash_guest_linear_tex(t, b), true);
                    b->last_hash_frame = cur_hf;
                }
                if (font_gen_advanced) {
                    // Frame F invalidated here -> arm 1 remaining tail invalidation for frame F+1!
                    linear_hash_arm_font_tail(b, 1u, g_gx2.frame_count);
                }
                b->last_font_gen = fgen;
                b->dirty_upload  = false;
            }
            b->last_zc_flush_sub = cur_sub;
            return b;
        }
        if ((new_frame || b->last_zc_flush_sub != cur_sub) &&
            !for_rt && !b->is_rt && !b->gpu_owned && NVN_TEX_LINEAR(t->flags) &&
            t->addr >= GUEST_LO && t->addr < GUEST_HI) {
            b->last_zc_flush_sub = cur_sub;
            if (b->is_zc_linear && b->last_hash_frame != cur_hf) {
                uint64_t h = hash_guest_linear_tex(t, b);
                b->last_hash_frame = cur_hf;
                if (linear_hash_check_and_update(t, b, h, false)) {
                    b->dirty_upload = true;
                }
            }
        }
        if (b->dirty_upload && !b->gpu_owned && !for_rt) {
            gx2_tex_queue_upload(t, b);
        }
        return b;
    }

    // Reuse persistent MEM1 768x768 UNORM_R16 + HiZ shadow surface across transient NvnTextures
    // so shadow throttling works without DynamicTextureAllocator aliasing or 1.15 MiB/frame memset churn!
    if (is_pinned_shadow_candidate(t)) {
        if (s_shadow_persist) {
            s_shadow_persist->last_used_frame = g_gx2.frame_count;
            s_shadow_persist->last_used_ts    = g_gx2.submit_ts_cache;
            uint32_t want_cm = comp_map_from_nvn(t, false);
            if (s_shadow_persist->tex.compMap != want_cm) {
                s_shadow_persist->tex.compMap = want_cm;
                GX2InitTextureRegs(&s_shadow_persist->tex);
                s_shadow_persist->surf_gen = next_surf_gen();
            }
            if (s_tracked_lock) wiiu_mutex_lock(s_tracked_lock);
            t->backend = s_shadow_persist;
            if (s_tracked_lock) wiiu_mutex_unlock(s_tracked_lock);
            return s_shadow_persist;
        }
    }

    b = (Gx2TexBackend *)calloc(1, sizeof *b);
    if (!b) return NULL;
    bool alpha_one = false;
    b->drs_x         = 1.0f;
    b->drs_y         = 1.0f;
    b->is_depth      = nvn_format_is_depth(t->format);
    b->is_compressed = nvn_format_is_compressed(t->format);
    b->is_rt         = for_rt || ((t->flags & (0x01u | 0x08u | 0x40u | 0x200u | NVN_TEX_HOST_WINDOW)) != 0u) || b->is_depth;
    b->nvn_fmt       = t->format;
    b->gx2_fmt       = gx2_format_from_nvn(t->format, b->is_rt && !b->is_depth, &alpha_one);
    b->width         = t->width  ? t->width  : 1u;
    b->height        = t->height ? t->height : 1u;
    b->depth         = t->layout.depth  ? t->layout.depth  : 1u;
    b->layers        = t->layout.layers ? t->layout.layers : 1u;
    b->levels        = t->levels ? t->levels : 1u;
    if (b->levels > 13u) b->levels = 13u;
    b->guest_size    = tegra_total_size(&t->layout);
    if (NVN_TEX_LINEAR(t->flags) && !t->packaged_layout && t->stride) {
        uint64_t lsz = t->stride * (uint64_t)b->height;
        if (lsz > b->guest_size) b->guest_size = lsz;
    }

    // Zero-copy GX2_TILE_MODE_LINEAR_ALIGNED backing for dynamic CPU-writable linear textures
    // (e.g. ACNH's 1024x2048 R8 font glyph atlas in CPU_UNCACHED 0x02 or CPU_CACHED 0x04 pool):
    // enabled when no LE->BE swap is needed, 256B-aligned, linear pitch matches, and fits in guest arena.
    bool zero_copy_linear      = false;
    bool font_atlas_registered = false;
    bool is_cpu_writable_lin   = false;
    int  lin_pf              = -1;
    if (!b->is_rt && !b->is_depth && !b->is_compressed && NVN_TEX_LINEAR(t->flags) &&
        t->addr >= GUEST_LO && t->addr < GUEST_HI) {
        lin_pf = nvn_pool_flags_at(t->addr);
        is_cpu_writable_lin = (lin_pf >= 0 && ((uint32_t)lin_pf & 0x06u) != 0u);
    }

    GX2Surface *s = &b->tex.surface;
    uint32_t dbg_src_stride = 0u, dbg_lin_pitch = 0u;
    if (is_cpu_writable_lin && b->levels == 1u && b->layers == 1u && t->target == 1u) {
        const FormatInfo *fi = t->layout.fmt ? t->layout.fmt : nvn_format_info(t->format);
        uint32_t gx2_bpb = gx2_fmt_8bit_noswap_bpb(b->gx2_fmt);
        if (gx2_bpb != 0u && fi && gx2_bpb == fi->bpb) {
            GX2Surface lin;
            memset(&lin, 0, sizeof lin);
            lin.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
            lin.width     = b->width;
            lin.height    = b->height;
            lin.depth     = 1u;
            lin.mipLevels = 1u;
            lin.format    = b->gx2_fmt;
            lin.aa        = GX2_AA_MODE1X;
            lin.use       = GX2_SURFACE_USE_TEXTURE;
            lin.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
            GX2CalcSurfaceSizeAndAlignment(&lin);
            uint32_t lin_align = (lin.alignment >= 256u) ? lin.alignment : 256u;
            uint32_t src_linear_stride = (!t->packaged_layout && t->stride) ? (uint32_t)t->stride : (b->width * fi->bpb);
            uint32_t lin_pitch_bytes   = lin.pitch * gx2_bpb;
            dbg_src_stride = src_linear_stride;
            dbg_lin_pitch  = lin_pitch_bytes;
            if (((uintptr_t)g_cptr(t->addr) & (lin_align - 1u)) == 0u &&
                lin_pitch_bytes == src_linear_stride &&
                lin.mipmapSize == 0u &&
                (t->addr - GUEST_LO) + (uint64_t)lin.imageSize <= (uint64_t)g_guest_arena_size) {
                *s            = lin;
                s->image      = (void *)g_ptr(t->addr);
                s->mipmaps    = NULL;
                b->image_mem1 = false;
                b->mip_mem1   = false;
                b->ready             = true;
                b->dirty_upload      = false;
                b->last_zc_flush_sub = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
                zero_copy_linear     = true;
                if ((b->gx2_fmt == GX2_SURFACE_FORMAT_UNORM_R8 ||
                     b->gx2_fmt == GX2_SURFACE_FORMAT_UNORM_R8_G8) &&
                    s->imageSize >= (512u * 1024u)) {
                    font_atlas_registered = font_atlas_track_register(s->image, s->imageSize);
                }
                if (font_atlas_registered) {
                    // Flush CPU D-cache + end any active pass before GX2Invalidate so glyphs
                    // rasterized at boot before s_font_atlas_ptr was first registered are
                    // immediately visible to the GPU on the very first draw!
#ifdef __WIIU__
                    DCFlushRange(s->image, s->imageSize);
#endif
                    if (g_gx2.in_render_pass) {
                        gx2_replay_end_active_pass();
                    }
                    __atomic_store_n(&s_linear_tex_explicit_dirty, 1u, __ATOMIC_RELEASE);
                }
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE, s->image, s->imageSize);
            }
        }
    }
    if (NVN_TEX_LINEAR(t->flags) && (is_cpu_writable_lin || (b->width >= 256u && b->height >= 256u))) {
        static uint32_t s_lin_log_cnt = 0u;
        if (s_lin_log_cnt < 16u) {
            s_lin_log_cnt++;
            uint32_t align_off = (t->addr >= GUEST_LO && t->addr < GUEST_HI)
                               ? (uint32_t)((uintptr_t)g_cptr(t->addr) & 255u) : 0xFFFFu;
            LOG("[gx2/tex] linear_tex %ux%u fmt=0x%x(gx2=0x%x) flags=0x%x pf=0x%x stride=%u(pitch=%u) aoff=%u zc=%d\n",
                b->width, b->height, t->format, (unsigned)b->gx2_fmt, t->flags,
                (unsigned)(lin_pf >= 0 ? lin_pf : 0), dbg_src_stride, dbg_lin_pitch,
                align_off, zero_copy_linear ? 1 : 0);
        }
    }

    if (!zero_copy_linear) {
        s->dim       = gx2_dim_from_nvn(t->target);
        s->width     = b->width;
        s->height    = b->height;
        s->depth     = (s->dim == GX2_SURFACE_DIM_TEXTURE_3D) ? b->depth : b->layers;
        s->mipLevels = b->levels;
        s->format    = b->gx2_fmt;
        s->aa        = GX2_AA_MODE1X;
        s->tileMode  = GX2_TILE_MODE_DEFAULT;
        s->use       = GX2_SURFACE_USE_TEXTURE;
        if (b->is_rt) {
            s->use |= b->is_depth ? GX2_SURFACE_USE_DEPTH_BUFFER : GX2_SURFACE_USE_COLOR_BUFFER;
        }
        GX2CalcSurfaceSizeAndAlignment(s);

        // 4-tier MEM1 eDRAM RT placement (guarantees fb=0 & mem1_free >= 3.0-4.5 MiB across Airport & Island):
        // - Tier 1 (mandatory, drain-reclaimable): 1024x576 3D scene color/depth + pinned 768x768 D16 shadow.
        // - Tier 2 (high-priority 3D/Post-FX/Composite): retired-only reclaim, MEM1 iff headroom >= 3.0 MiB.
        // - Tier 3 (opportunistic spillover for all other non-window RTs): retired-only reclaim,
        //   MEM1 iff size <= 6 MiB & headroom >= 4.5 MiB.
        // - MEM1_RT_NONE (MEM2 always): NVN_TEX_HOST_WINDOW swapchain & all non-RT textures.
        uint32_t al = s->alignment ? s->alignment : 256u;
        if (b->is_rt) {
            Mem1RtTier tier = classify_mem1_rt_tier(t, b);
            if (!rt_recycle_take(s, b, tier)) {
                bool allow_mem1 = rt_tier_allow_mem1(tier, s->imageSize, al);
                if (allow_mem1) {
                    s->image = gx2_rt_alloc(s->imageSize, al, &b->image_mem1);
                    if (tier == MEM1_RT_TIER1 && b->image_mem1) s_primary_rt_mem1_count++;
                } else {
                    s->image = wiiu_mem2_alloc(s->imageSize, al);
                    b->image_mem1 = false;
                    g_gx2.mem2_rt_gated++;
                }
                if (s->mipmapSize > 0) {
                    s->mipmaps = wiiu_mem2_alloc(s->mipmapSize, al);
                    b->mip_mem1 = false;
                }
                if (s->image) {
                    memset(s->image, 0, s->imageSize);
                    GX2Invalidate(GX2_INVALIDATE_MODE_CPU |
                                  (b->is_depth ? GX2_INVALIDATE_MODE_DEPTH_BUFFER : GX2_INVALIDATE_MODE_COLOR_BUFFER) |
                                  GX2_INVALIDATE_MODE_TEXTURE,
                                  s->image, s->imageSize);
                }
                if (s->mipmaps && s->mipmapSize > 0) {
                    memset(s->mipmaps, 0, s->mipmapSize);
                    GX2Invalidate(GX2_INVALIDATE_MODE_CPU |
                                  (b->is_depth ? GX2_INVALIDATE_MODE_DEPTH_BUFFER : GX2_INVALIDATE_MODE_COLOR_BUFFER) |
                                  GX2_INVALIDATE_MODE_TEXTURE,
                                  s->mipmaps, s->mipmapSize);
                }
            }
        } else {
            s->image = wiiu_mem2_alloc(s->imageSize, al);
            b->image_mem1 = false;
            if (s->mipmapSize > 0) {
                s->mipmaps = wiiu_mem2_alloc(s->mipmapSize, al);
                b->mip_mem1 = false;
            }
        }
    }
    if (!s->image) {
        if (s->mipmaps) gx2_rt_free(s->mipmaps, b->mip_mem1);
        free(b);
        return NULL;
    }
    b->last_used_frame = g_gx2.frame_count;
    b->last_used_ts    = g_gx2.submit_ts_cache;
    b->surf_gen        = next_surf_gen();

    b->tex.viewFirstMip   = 0;
    b->tex.viewNumMips    = b->levels;
    b->tex.viewFirstSlice = 0;
    b->tex.viewNumSlices  = s->depth;
    b->tex.compMap        = comp_map_from_nvn(t, alpha_one);
    if (!b->is_rt) gx2_init_texture_regs_cpu_be(&b->tex);
    else           GX2InitTextureRegs(&b->tex);

    if (is_pinned_shadow_candidate(t) && !s_shadow_persist) {
        b->is_pinned_shadow = true;
        b->gpu_owned        = true;
        b->ready            = true;
        s_shadow_persist    = b;
        if (s_tracked_lock) wiiu_mutex_lock(s_tracked_lock);
        t->backend = b;
        if (s_tracked_lock) wiiu_mutex_unlock(s_tracked_lock);
        LOG("[gx2/tex] pinned persistent 768x768 D16 shadow surface (MEM1=%d, size=%u KiB)\n",
            b->image_mem1 ? 1 : 0, (unsigned)(s->imageSize >> 10));
        return b;
    }

    if (s_tracked_lock) wiiu_mutex_lock(s_tracked_lock);
    t->backend = b;
    if (s_tracked_tex_count < MAX_TRACKED_TEX) {
        uint32_t idx = s_tracked_tex_count++;
        s_tracked_tex[idx] = t;
        t->tracked_idx = (int32_t)idx;
        t->tracked = true;
        if (t->addr >= GUEST_LO && t->addr < GUEST_HI && b->guest_size > 0ull) {
            if (t->addr < s_tracked_min_ga) s_tracked_min_ga = t->addr;
            if (t->addr + b->guest_size > s_tracked_max_ga) s_tracked_max_ga = t->addr + b->guest_size;
            uint32_t tp0, tp1;
            if (guest_page_range(t->addr, b->guest_size, &tp0, &tp1)) {
                for (uint32_t tp = tp0; tp <= tp1; tp++) {
                    if (s_tracked_tex_page_cnt[tp]++ == 0u) {
                        ppc_atomic_or_u32(&s_tracked_tex_pages[tp >> 5], 1u << (tp & 31u));
                    }
                }
            }
        }
    }
    if (s_tracked_lock) wiiu_mutex_unlock(s_tracked_lock);

    if (zero_copy_linear) {
        b->is_zc_linear = true;
        b->ready        = true;
        b->dirty_upload = false;
        b->last_zc_flush_sub = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
        b->last_hash_frame   = g_gx2.frame_count + 1ull;
        linear_hash_check_and_update(t, b, hash_guest_linear_tex(t, b), true);
        if (font_atlas_registered) {
            // Arm a 2-frame out-of-pass invalidation tail for newly registered font atlases
            // (covers boot batches rasterized before first texture bind).
            linear_hash_arm_font_tail(b, 2u, ~0ull);
        }
        // Initial GX2Invalidate already performed when setting up zero_copy_linear above
    } else if (!for_rt && t->addr && !b->is_depth) {
        if (is_cpu_writable_lin) {
            // Mark is_zc_linear=true so pretouch_handle/bind_texture_handle re-check once per frame
            // (ptr_in_guest_arena distinguishes true zero-copy from tiled-copy hash fallback!).
            b->is_zc_linear      = true;
            b->last_zc_flush_sub = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
            b->last_hash_frame   = g_gx2.frame_count + 1ull;
            linear_hash_check_and_update(t, b, hash_guest_linear_tex(t, b), true);
        }
        b->dirty_upload = true;
        gx2_tex_queue_upload(t, b);
    } else {
        b->ready     = true;
        b->gpu_owned = for_rt;
    }
    return b;
}

void gx2_tex_notify_font_atlas_updated(void) {
#ifdef __WIIU__
    // Flush Core 2's CPU D-cache on every tracked zero-copy linear font atlas BEFORE bumping
    // s_font_atlas_write_gen so Core 1's GX2Invalidate(CPU_TEXTURE) sees every newly plotted glyph!
    for (uint32_t k = 0u; k < FONT_ATLAS_TRACK_MAX; k++) {
        uint32_t  sz = __atomic_load_n(&s_font_atlas_sz[k], __ATOMIC_ACQUIRE);
        if (!sz) continue;
        uintptr_t p  = __atomic_load_n(&s_font_atlas_ptr[k], __ATOMIC_ACQUIRE);
        if (p && g_guest_arena && g_guest_arena_size > 0u) {
            uintptr_t base = (uintptr_t)g_guest_arena;
            uintptr_t end  = base + (uintptr_t)g_guest_arena_size;
            if (p >= base && p < end && (uintptr_t)sz <= (end - p)) {
                DCFlushRange((void *)p, sz);
            }
        }
    }
#endif
    ppc_atomic_inc_u32(&s_font_atlas_write_gen);
    __atomic_store_n(&s_linear_tex_explicit_dirty, 1u, __ATOMIC_RELEASE);
}

// Pre-pass font-atlas sync: gated to run at most ONCE per frame (unless a tracked linear texture
// was explicitly dirtied by backend_pool_written / gx2_tex_mark_dirty / mid-pass flush),
// eliminating 6-8x/frame redundant 2 MiB font atlas hashes on real Wii U!
void gx2_tex_sync_dirty_linear_outside_pass(void) {
    uint32_t exp_dirty = __atomic_load_n(&s_linear_tex_explicit_dirty, __ATOMIC_ACQUIRE);
    if (s_last_linear_sync_frame == g_gx2.frame_count && !exp_dirty) {
        return;
    }
    s_last_linear_sync_frame = g_gx2.frame_count;
    if (exp_dirty) {
        __atomic_store_n(&s_linear_tex_explicit_dirty, 0u, __ATOMIC_RELEASE);
    }
    uint32_t cur_sub = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
    uint32_t fgen    = __atomic_load_n(&s_font_atlas_write_gen, __ATOMIC_ACQUIRE);
    uint64_t cur_hf  = g_gx2.frame_count + 1ull;
    bool any_queued  = false;
    for (uint32_t i = 0; i < LINEAR_HASH_CAP; i++) {
        Gx2TexBackend *b = s_linear_hashes[i].key;
        NvnTexture    *t = s_linear_hashes[i].tex;
        if (!b || !t || t->backend != b) continue;
        if (b->is_rt || b->gpu_owned || !b->is_zc_linear) continue;
        if (b->gx2_fmt != GX2_SURFACE_FORMAT_UNORM_R8 &&
            b->gx2_fmt != GX2_SURFACE_FORMAT_UNORM_R8_G8) continue;
        if (t->addr < GUEST_LO || t->addr >= GUEST_HI) continue;
        b->last_zc_flush_sub = cur_sub;
        bool was_dirty = b->dirty_upload;
        // Event-driven 0.00ms fast path once TextureCache::{Update,Complete}TextureCache hook fires:
        // zero per-frame 2-8 MiB hashing on static frames, and a 2-frame invalidation tail (F & F+1)
        // after any single-glyph plot so late Core 2 commits can NEVER leave a glyph blank!
        if (fgen != 0u && ptr_in_guest_arena(b->tex.surface.image) &&
            b->tex.surface.imageSize >= (512u * 1024u)) {
            bool new_gen = (b->last_font_gen != fgen);
            if (new_gen) {
                b->last_font_gen = fgen;
                s_linear_hashes[i].font_inval_tail = 2u;
            } else if (was_dirty && s_linear_hashes[i].font_inval_tail == 0u) {
                s_linear_hashes[i].font_inval_tail = 1u;
            }
            if (s_linear_hashes[i].font_inval_tail == 0u) continue;
            if (!new_gen && !was_dirty &&
                s_linear_hashes[i].font_inval_frame == g_gx2.frame_count) continue;
            s_linear_hashes[i].font_inval_tail--;
            s_linear_hashes[i].font_inval_frame = g_gx2.frame_count;
            if (g_gx2.in_render_pass) {
                gx2_replay_end_active_pass();
            }
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
                          b->tex.surface.image, b->tex.surface.imageSize);
            b->dirty_upload = false;
            continue;
        }
        // Fallback hash path for non-zero-copy linear textures or pre-hook frames
        if (!was_dirty && b->last_used_frame + 2ull < g_gx2.frame_count) continue;
        if (!was_dirty && b->last_hash_frame == cur_hf) continue;
        uint64_t h = hash_guest_linear_tex(t, b);
        b->last_hash_frame = cur_hf;
        bool changed = (s_linear_hashes[i].hash != h);
        if (changed) {
            s_linear_hashes[i].hash = h;
            b->dirty_upload = true;
        } else if (was_dirty && ptr_in_guest_arena(b->tex.surface.image) && g_gx2.frame_count > 3ull) {
            b->dirty_upload = false;
        }
        if (b->dirty_upload) {
            if (g_gx2.in_render_pass) {
                gx2_replay_end_active_pass();
            }
            if (ptr_in_guest_arena(b->tex.surface.image)) {
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_TEXTURE,
                              b->tex.surface.image, b->tex.surface.imageSize);
                b->last_font_gen = fgen;
                b->dirty_upload  = false;
            } else {
                gx2_tex_queue_upload(t, b);
                any_queued = true;
            }
        }
    }
    if (any_queued) {
        gx2_tex_flush_pending_uploads();
    }
}

GX2ColorBuffer *gx2_tex_ensure_color_target(NvnTexture *t, const NvnTextureView *view) {
    if (__builtin_expect(t != NULL && t->backend != NULL && view == NULL, 1)) {
        Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
        if (__builtin_expect(b->has_cb && !b->is_depth && b->is_rt && b->ready && !b->dirty_upload &&
                             (b->tex.surface.use & GX2_SURFACE_USE_COLOR_BUFFER) != 0u &&
                             b->cb.viewMip == 0u && b->cb.viewFirstSlice == 0u &&
                             b->cb.viewNumSlices == 1u &&
                             b->cb.surface.format == b->tex.surface.format, 1)) {
            if (b->last_used_frame != g_gx2.frame_count) {
                b->last_used_frame = g_gx2.frame_count;
                b->last_used_ts    = g_gx2.submit_ts_cache;
            }
            b->gpu_owned = true;
            return &b->cb;
        }
    }
    Gx2TexBackend *b = gx2_tex_get_or_create(t, true);
    if (!b || b->is_depth) return NULL;
    // If texture was first created as texture-only (without COLOR_BUFFER flag), upgrade its surface
    // so tileMode, pitch, alignment, and use match identically between b->tex and b->cb!
    if (!(b->tex.surface.use & GX2_SURFACE_USE_COLOR_BUFFER) && !b->is_compressed) {
        gx2_tex_flush_pending_uploads();
        GX2Surface ns = b->tex.surface;
        ns.image      = NULL;
        ns.mipmaps    = NULL;
        ns.tileMode   = GX2_TILE_MODE_DEFAULT;
        ns.swizzle    = 0;
        ns.use        = GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER;
        bool alpha_one = false;
        b->gx2_fmt    = gx2_format_from_nvn(t->format, true, &alpha_one);
        ns.format     = b->gx2_fmt;
        GX2CalcSurfaceSizeAndAlignment(&ns);
        uint32_t al = ns.alignment ? ns.alignment : 256u;
        bool was_rt = b->is_rt;
        b->is_rt = true;
        Mem1RtTier tier = classify_mem1_rt_tier(t, b);
        b->is_rt = was_rt;
        bool new_img_mem1  = false;
        bool allow_mem1    = rt_tier_allow_mem1(tier, ns.imageSize, al);
        void *new_img = NULL;
        if (allow_mem1) {
            new_img = gx2_rt_alloc(ns.imageSize, al, &new_img_mem1);
            if (tier == MEM1_RT_TIER1 && new_img_mem1) s_primary_rt_mem1_count++;
        } else {
            new_img = wiiu_mem2_alloc(ns.imageSize, al);
            g_gx2.mem2_rt_gated++;
        }
        void *new_mip = (ns.mipmapSize > 0) ? wiiu_mem2_alloc(ns.mipmapSize, al) : NULL;
        if (new_img) {
            memset(new_img, 0, ns.imageSize);
            GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                          new_img, ns.imageSize);
            if (new_mip && ns.mipmapSize > 0) {
                memset(new_mip, 0, ns.mipmapSize);
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_COLOR_BUFFER | GX2_INVALIDATE_MODE_TEXTURE,
                              new_mip, ns.mipmapSize);
            }
            OSTime retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
            defer_free_ptr(b->tex.surface.image,   b->image_mem1, retire_ts);
            defer_free_ptr(b->tex.surface.mipmaps, b->mip_mem1,   retire_ts);
            ns.image          = new_img;
            ns.mipmaps        = new_mip;
            b->tex.surface    = ns;
            b->image_mem1     = new_img_mem1;
            b->mip_mem1       = false;
            b->is_rt          = true;
            b->has_cb         = false;
            b->ready          = true;
            b->surf_gen       = next_surf_gen();
            b->tex.compMap    = comp_map_from_nvn(t, alpha_one);
            GX2InitTextureRegs(&b->tex);
        } else if (new_mip) {
            wiiu_mem2_free(new_mip);
        }
    }
    b->gpu_owned = true;
    uint32_t mip   = (view && (view->setmask & 1u)) ? view->base_level : 0u;
    uint32_t slice = (view && (view->setmask & 2u)) ? view->min_layer  : 0u;
    uint32_t nsl   = (view && (view->setmask & 2u) && view->num_layers) ? view->num_layers : 1u;
    GX2SurfaceFormat cb_fmt = b->tex.surface.format;
    if (view && (view->setmask & 4u)) {
        cb_fmt = gx2_format_from_nvn(view->format, true, NULL);
    }

    if (!b->has_cb || b->cb.viewMip != mip || b->cb.viewFirstSlice != slice ||
        b->cb.viewNumSlices != nsl || b->cb.surface.format != cb_fmt) {
        memset(&b->cb, 0, sizeof b->cb);
        b->cb.surface        = b->tex.surface;
        b->cb.surface.format = cb_fmt;
        b->cb.surface.use   |= GX2_SURFACE_USE_COLOR_BUFFER;
        b->cb.viewMip        = mip;
        b->cb.viewFirstSlice = slice;
        b->cb.viewNumSlices  = nsl;
        GX2InitColorBufferRegs(&b->cb);
        b->has_cb = true;
    }
    return &b->cb;
}

GX2DepthBuffer *gx2_tex_ensure_depth_target(NvnTexture *t, const NvnTextureView *view) {
    if (__builtin_expect(t != NULL && t->backend != NULL && view == NULL, 1)) {
        Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
        if (__builtin_expect(b->has_db && b->is_rt && b->ready && !b->dirty_upload &&
                             b->db.viewMip == 0u && b->db.viewFirstSlice == 0u &&
                             b->db.viewNumSlices == 1u, 1)) {
            if (b->last_used_frame != g_gx2.frame_count) {
                b->last_used_frame = g_gx2.frame_count;
                b->last_used_ts    = g_gx2.submit_ts_cache;
            }
            b->gpu_owned = true;
            return &b->db;
        }
    }
    Gx2TexBackend *b = gx2_tex_get_or_create(t, true);
    if (!b) return NULL;
    b->gpu_owned = true;
    uint32_t mip   = (view && (view->setmask & 1u)) ? view->base_level : 0u;
    uint32_t slice = (view && (view->setmask & 2u)) ? view->min_layer  : 0u;
    uint32_t nsl   = (view && (view->setmask & 2u) && view->num_layers) ? view->num_layers : 1u;

    if (!b->has_db || b->db.viewMip != mip || b->db.viewFirstSlice != slice || b->db.viewNumSlices != nsl) {
        void    *hiz_ptr  = b->db.hiZPtr;
        uint32_t hiz_sz   = b->db.hiZSize;
        bool     hiz_mem1 = b->hiz_mem1;

        memset(&b->db, 0, sizeof b->db);
        b->db.surface        = b->tex.surface;
        b->db.surface.use   |= GX2_SURFACE_USE_DEPTH_BUFFER;
        b->db.viewMip        = mip;
        b->db.viewFirstSlice = slice;
        b->db.viewNumSlices  = nsl;
        b->db.depthClear     = 1.0f;
        b->db.stencilClear   = 0;

        // Re-enable hardware HTILE/HiZ on Latte (paired with lazy GX2ExpandDepthBuffer before texture sampling!):
        // Critical order: surface.use |= DEPTH_BUFFER -> GX2CalcDepthBufferHiZInfo -> alloc/zero/invalidate ->
        // assign hiZPtr/hiZSize -> GX2InitDepthBufferRegs -> GX2InitDepthBufferHiZEnable.
        uint32_t calc_hiz_sz = 0u, calc_hiz_align = 0u;
        GX2CalcDepthBufferHiZInfo(&b->db, &calc_hiz_sz, &calc_hiz_align);
        if (calc_hiz_sz > 0u) {
            if (hiz_ptr && hiz_sz != calc_hiz_sz) {
                OSTime retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
                defer_free_ptr(hiz_ptr, hiz_mem1, retire_ts);
                hiz_ptr  = NULL;
                hiz_sz   = 0u;
                hiz_mem1 = false;
            }
            if (!hiz_ptr) {
                uint32_t hal = (calc_hiz_align >= 256u) ? calc_hiz_align : 256u;
                size_t need_hiz = (size_t)calc_hiz_sz + (512u << 10);
                if (b->image_mem1 &&
                    gx2_tex_reclaim_mem1_for_alloc(calc_hiz_sz, need_hiz, hal, false)) {
                    hiz_ptr = gx2_rt_alloc(calc_hiz_sz, hal, &hiz_mem1);
                } else {
                    hiz_ptr  = wiiu_mem2_alloc(calc_hiz_sz, hal);
                    hiz_mem1 = false;
                }
                if (hiz_ptr) {
                    hiz_sz = calc_hiz_sz;
                    memset(hiz_ptr, 0, hiz_sz);
                    GX2Invalidate(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_DEPTH_BUFFER,
                                  hiz_ptr, hiz_sz);
                } else {
                    hiz_sz   = 0u;
                    hiz_mem1 = false;
                }
            }
        } else if (hiz_ptr) {
            OSTime retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
            defer_free_ptr(hiz_ptr, hiz_mem1, retire_ts);
            hiz_ptr  = NULL;
            hiz_sz   = 0u;
            hiz_mem1 = false;
        }
        b->db.hiZPtr   = hiz_ptr;
        b->db.hiZSize  = hiz_sz;
        b->hiz_mem1    = hiz_mem1;
        GX2InitDepthBufferRegs(&b->db);
        GX2InitDepthBufferHiZEnable(&b->db, hiz_ptr ? GX2_ENABLE : GX2_DISABLE);
        b->has_db = true;
    }
    return &b->db;
}

void gx2_tex_mark_dirty(NvnTexture *t) {
    if (!t || !t->backend) return;
    Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
    b->dirty_upload = true;
    b->gpu_owned    = false;
    if (b->is_zc_linear) {
        __atomic_store_n(&s_linear_tex_explicit_dirty, 1u, __ATOMIC_RELEASE);
    }
}

static void scrub_pending_for_backend(const Gx2TexBackend *b, OSTime retire_ts) {
    if (!b || s_pending_count == 0u) return;
    uint32_t dst = 0u;
    for (uint32_t i = 0; i < s_pending_count; i++) {
        PendingCopy *pc = &s_pending[i];
        bool match = (pc->dst_surf == &b->tex.surface) ||
                     (pc->mark_ready == b) ||
                     (b->tex.surface.image && pc->src_surf.image == b->tex.surface.image);
        if (match) {
            if (pc->staging_ptr) {
                defer_free_ptr(pc->staging_ptr, false, retire_ts);
            }
        } else {
            if (dst != i) s_pending[dst] = *pc;
            dst++;
        }
    }
    s_pending_count = dst;
}

void gx2_destroy_tex_backend_on_owner(Gx2TexBackend *b) {
    if (!b) return;
    if (b->is_pinned_shadow) {
        // Persistent MEM1 shadow RT: keep surface + HiZ alive across transient NvnTexture churn!
        OSTime retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
        scrub_pending_for_backend(b, retire_ts);
        return;
    }
    OSTime retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
    // Scrub any queued s_pending[] copies referencing &b->tex.surface or b BEFORE freeing b!
    scrub_pending_for_backend(b, retire_ts);
    gx2_replay_forget_tex(&b->tex);
    linear_hash_forget(b);
    // NEVER call gx2_drain_completed() here: park RTs in recycle pool and defer-free non-RTs!
    bool guest_backed = ptr_in_guest_arena(b->tex.surface.image);
    if (g_gx2.initialized && b->is_rt && b->tex.surface.image && !guest_backed) {
        rt_recycle_park(b, retire_ts, g_gx2.frame_count);
    } else {
        if (!guest_backed) defer_free_ptr(b->tex.surface.image, b->image_mem1, retire_ts);
        defer_free_ptr(b->tex.surface.mipmaps, b->mip_mem1,   retire_ts);
        defer_free_ptr(b->db.hiZPtr,           b->hiz_mem1,   retire_ts);
    }
    free(b);
}

void backend_texture_destroyed(NvnTexture *t) {
    if (!t) return;
    // Fast path: untouched/untracked texture requires ZERO lock and ZERO Core 0 RPC!
    if (!t->backend && !t->tracked) return;

    Gx2TexBackend *b = NULL;
    if (s_tracked_lock) wiiu_mutex_lock(s_tracked_lock);
    b = (Gx2TexBackend *)t->backend;
    if (t->tracked) {
        uint64_t tsz = (b && b->guest_size) ? b->guest_size : tegra_total_size(&t->layout);
        if (t->addr >= GUEST_LO && t->addr < GUEST_HI && tsz > 0ull) {
            uint32_t tp0, tp1;
            if (guest_page_range(t->addr, tsz, &tp0, &tp1)) {
                for (uint32_t tp = tp0; tp <= tp1; tp++) {
                    if (s_tracked_tex_page_cnt[tp] > 0u && --s_tracked_tex_page_cnt[tp] == 0u) {
                        ppc_atomic_and_u32(&s_tracked_tex_pages[tp >> 5], ~(1u << (tp & 31u)));
                    }
                }
            }
        }
        int32_t ti = t->tracked_idx;
        if (ti >= 0 && (uint32_t)ti < s_tracked_tex_count && s_tracked_tex[ti] == t) {
            uint32_t last = s_tracked_tex_count - 1u;
            NvnTexture *moved = s_tracked_tex[last];
            s_tracked_tex[ti] = moved;
            if ((uint32_t)ti != last && moved) {
                moved->tracked_idx = ti;
            }
            s_tracked_tex[last] = NULL;
            s_tracked_tex_count = last;
            if (last == 0u) {
                s_tracked_min_ga = ~0ull;
                s_tracked_max_ga = 0ull;
            }
        } else {
            for (uint32_t i = 0; i < s_tracked_tex_count; i++) {
                if (s_tracked_tex[i] == t) {
                    uint32_t last = s_tracked_tex_count - 1u;
                    NvnTexture *moved = s_tracked_tex[last];
                    s_tracked_tex[i] = moved;
                    if (i != last && moved) {
                        moved->tracked_idx = (int32_t)i;
                    }
                    s_tracked_tex[last] = NULL;
                    s_tracked_tex_count = last;
                    if (last == 0u) {
                        s_tracked_min_ga = ~0ull;
                        s_tracked_max_ga = 0ull;
                    }
                    break;
                }
            }
        }
        t->tracked_idx = -1;
        t->tracked     = false;
    }
    t->backend = NULL;
    if (s_tracked_lock) wiiu_mutex_unlock(s_tracked_lock);

    if (b && !b->is_pinned_shadow) {
        gx2_enqueue_destroy_tex(b);
    }
}

void gx2_tex_reap_deferred(void) {
    if (!g_gx2.initialized) return;
    OSTime retired = GX2GetRetiredTimeStamp();
    reap_deferred_ring_now(retired);

    if (!s_rt_recycle) return;
    uint64_t cur_frame = g_gx2.frame_count;
    for (uint32_t i = 0; i < RT_RECYCLE_CAP; i++) {
        RetiredRtSurface *r = &s_rt_recycle[i];
        if (!r->used) continue;
        // Shorter 2-frame TTL for MEM1 entries so transient scene RTs return to MEM1 fast
        uint32_t ttl = (r->image_mem1 || r->mip_mem1 || r->hiz_mem1) ? 2u : 4u;
        if (cur_frame > r->retire_frame + ttl && retired >= r->retire_ts) {
            gx2_rt_free(r->image,   r->image_mem1);
            gx2_rt_free(r->mipmaps, r->mip_mem1);
            gx2_rt_free(r->hiZPtr,  r->hiz_mem1);
            r->used = false;
        }
    }
}

// Cap non-RT MEM2 texture surfaces at 12 MiB (10 MiB on retail <= 900 MiB MEM2)
// by evicting cold re-materializable textures (canonical texels stay in the guest
// arena t->addr, so re-binding transparently re-uploads).
// Must only be called out-of-pass (e.g. after GX2WaitForVsync in gx2_present).
static inline size_t gx2_tex_mem2_budget_bytes(void) {
    return (wiiu_platform_mem2_total_mb() <= 900u)
        ? (10u * 1024u * 1024u)
        : (12u * 1024u * 1024u);
}

void gx2_tex_trim_mem2_budget(void) {
    if (!g_gx2.initialized || g_gx2.in_render_pass) return;
    if (s_tracked_lock) wiiu_mutex_lock(s_tracked_lock);
    const size_t budget = gx2_tex_mem2_budget_bytes();
    size_t mem2_bytes = 0;
    for (uint32_t i = 0; i < s_tracked_tex_count; i++) {
        NvnTexture *t = s_tracked_tex[i];
        if (!t || !t->backend) continue;
        Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
        if (b->is_rt || b->gpu_owned) continue;
        if (!b->image_mem1 && b->tex.surface.image && !ptr_in_guest_arena(b->tex.surface.image)) {
            mem2_bytes += b->tex.surface.imageSize;
        }
        if (!b->mip_mem1 && b->tex.surface.mipmaps) mem2_bytes += b->tex.surface.mipmapSize;
    }
    if (mem2_bytes <= budget) {
        if (s_tracked_lock) wiiu_mutex_unlock(s_tracked_lock);
        return;
    }

    OSTime retired     = GX2GetRetiredTimeStamp();
    uint64_t cur_frame = g_gx2.frame_count;
    size_t target      = (budget * 3u) / 4u; // hysteresis (9 MiB retail / 12 MiB Cemu)
    uint32_t evicted   = 0;
    while (mem2_bytes > target) {
        int victim = -1;
        uint64_t oldest = ~0ull;
        for (uint32_t i = 0; i < s_tracked_tex_count; i++) {
            NvnTexture *t = s_tracked_tex[i];
            if (!t || !t->backend || t->addr < GUEST_LO) continue;
            Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
            if (b->is_rt || b->gpu_owned || ptr_in_guest_arena(b->tex.surface.image)) continue;
            size_t bsz = (!b->image_mem1 && b->tex.surface.image ? b->tex.surface.imageSize : 0u) +
                         (!b->mip_mem1 && b->tex.surface.mipmaps ? b->tex.surface.mipmapSize : 0u);
            if (bsz == 0) continue;
            if (cur_frame > b->last_used_frame + 4u && retired >= b->last_used_ts && b->last_used_frame < oldest) {
                oldest = b->last_used_frame;
                victim = (int)i;
            }
        }
        if (victim < 0) break;
        NvnTexture *vt = s_tracked_tex[victim];
        Gx2TexBackend *vb = (Gx2TexBackend *)vt->backend;
        size_t vsz = (!vb->image_mem1 && vb->tex.surface.image && !ptr_in_guest_arena(vb->tex.surface.image)
                      ? vb->tex.surface.imageSize : 0u) +
                     (!vb->mip_mem1 && vb->tex.surface.mipmaps ? vb->tex.surface.mipmapSize : 0u);
        OSTime ev_retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
        scrub_pending_for_backend(vb, ev_retire_ts);
        gx2_replay_forget_tex(&vb->tex);
        linear_hash_forget(vb);
        if (!ptr_in_guest_arena(vb->tex.surface.image)) {
            gx2_rt_free(vb->tex.surface.image, vb->image_mem1);
        }
        gx2_rt_free(vb->tex.surface.mipmaps, vb->mip_mem1);
        gx2_rt_free(vb->db.hiZPtr,           vb->hiz_mem1);
        if (vt->addr >= GUEST_LO && vt->addr < GUEST_HI && vb->guest_size > 0ull) {
            uint32_t tp0, tp1;
            if (guest_page_range(vt->addr, vb->guest_size, &tp0, &tp1)) {
                for (uint32_t tp = tp0; tp <= tp1; tp++) {
                    if (s_tracked_tex_page_cnt[tp] > 0u && --s_tracked_tex_page_cnt[tp] == 0u) {
                        ppc_atomic_and_u32(&s_tracked_tex_pages[tp >> 5], ~(1u << (tp & 31u)));
                    }
                }
            }
        }
        free(vb);
        vt->backend     = NULL;
        vt->tracked     = false;
        vt->tracked_idx = -1;
        uint32_t last = s_tracked_tex_count - 1u;
        NvnTexture *moved = s_tracked_tex[last];
        s_tracked_tex[victim] = moved;
        if ((uint32_t)victim != last && moved) {
            moved->tracked_idx = victim;
        }
        s_tracked_tex[last] = NULL;
        s_tracked_tex_count = last;
        if (last == 0u) {
            s_tracked_min_ga = ~0ull;
            s_tracked_max_ga = 0ull;
        }
        mem2_bytes = (mem2_bytes > vsz) ? (mem2_bytes - vsz) : 0u;
        evicted++;
    }
    if (s_tracked_lock) wiiu_mutex_unlock(s_tracked_lock);
    if (evicted > 0) {
        LOG("[gx2] LRU evicted %u cold textures (non-RT MEM2 now %zu KiB, MEM2 free=%zu MiB)\n",
            evicted, mem2_bytes >> 10, wiiu_mem2_free_bytes() >> 20);
    }
}

void backend_texture_view_format(NvnTexture *tex, uint32_t format) {
    if (tex) tex->format_views = (format != tex->format);
}

void backend_pool_written(uint64_t addr, uint64_t size) {
    if (!addr || !size || addr < GUEST_LO || addr >= GUEST_HI) return;
    void *hp = g_ptr(addr);
    // Mark covered 64 KiB guest pages dirty so Core 0 GPU replay invalidates caches on bind
    gx2_guest_mark_dirty(addr, size);
    // GX2Invalidate(CPU | ...) already flushes CPU D-cache internally; only call DCFlushRange
    // directly when called off the GX2 owner thread.
    if (g_gx2.initialized && OSGetCurrentThread() == g_gx2.owner_thread) {
        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER |
                      GX2_INVALIDATE_MODE_UNIFORM_BLOCK |
                      GX2_INVALIDATE_MODE_TEXTURE,
                      hp, (uint32_t)size);
    } else {
        DCFlushRange(hp, (uint32_t)size);
    }
    // Fast lock-free 64 KiB page bitmap check: skip s_tracked_lock + O(N) scan in ~3 cycles
    // whenever the flushed buffer range has ZERO overlapping tracked textures!
    bool maybe_tex = false;
    uint32_t tp0, tp1;
    if (guest_page_range(addr, size, &tp0, &tp1)) {
        if (__builtin_expect(tp0 == tp1, 1)) {
            maybe_tex = (__atomic_load_n(&s_tracked_tex_pages[tp0 >> 5], __ATOMIC_ACQUIRE) &
                         (1u << (tp0 & 31u))) != 0u;
        } else {
            for (uint32_t tp = tp0; tp <= tp1; tp++) {
                if (__atomic_load_n(&s_tracked_tex_pages[tp >> 5], __ATOMIC_ACQUIRE) &
                    (1u << (tp & 31u))) {
                    maybe_tex = true;
                    break;
                }
            }
        }
    }
    if (maybe_tex && s_tracked_lock) {
        wiiu_mutex_lock(s_tracked_lock);
        uint64_t end = addr + size;
        if (s_tracked_tex_count > 0u && addr < s_tracked_max_ga && end > s_tracked_min_ga) {
            for (uint32_t i = 0; i < s_tracked_tex_count; i++) {
                NvnTexture *t = s_tracked_tex[i];
                if (!t || !t->backend || !t->addr) continue;
                Gx2TexBackend *b = (Gx2TexBackend *)t->backend;
                uint64_t tsz = b->guest_size ? b->guest_size : tegra_total_size(&t->layout);
                if (t->addr < end && t->addr + tsz > addr) {
                    if (!b->gpu_owned) {
                        b->dirty_upload = true;
                        if (b->is_zc_linear) {
                            __atomic_store_n(&s_linear_tex_explicit_dirty, 1u, __ATOMIC_RELEASE);
                        }
                    }
                }
            }
        }
        wiiu_mutex_unlock(s_tracked_lock);
    }
}

void gx2_flush_guest_buffer_noncoh(uint64_t guest_addr, uint64_t size) {
    // Specialized content-hash validated UNIFORM_BLOCK flush for caller-verified non-coherent ranges:
    // skips redundant gx2_guest_dirty_gen_at() / coherency / ATTRIBUTE_BUFFER checks and avoids
    // extra lwsync barriers (caller bind_raw_ubo_block() already executed an acquire load).
    if (!guest_addr || !size) return;
    uint32_t sz = (size > 0x10000000ull) ? 0x10000000u : (uint32_t)size;
    uint32_t p0, p1;
    if (__builtin_expect(!guest_page_range(guest_addr, sz, &p0, &p1) ||
                         (guest_addr + (uint64_t)sz) > GUEST_HI, 0)) {
        gx2_flush_guest_buffer(guest_addr, size, GX2_INVALIDATE_MODE_UNIFORM_BLOCK);
        return;
    }
    uint32_t dgen;
    if (__builtin_expect(p0 == p1, 1)) {
        dgen = __atomic_load_n(&s_page_dirty_gen[p0], __ATOMIC_RELAXED);
    } else {
        dgen = 0u;
        for (uint32_t p = p0; p <= p1; p++) {
            uint32_t g = __atomic_load_n(&s_page_dirty_gen[p], __ATOMIC_RELAXED);
            if (g > dgen) dgen = g;
        }
    }
    uint64_t cur_submit = (g_gx2.frame_count << 32) |
        (uint64_t)__atomic_load_n(&s_sub_flush_gen, __ATOMIC_RELAXED);
    uint32_t set = (uint32_t)(((guest_addr >> 6) ^ (guest_addr >> 15) ^ (uint64_t)(sz >> 4)) & (NONCOH_FLUSH_SETS - 1u));
    uint32_t base = set * NONCOH_FLUSH_WAYS;
    NoncohFlushEntry *hit = NULL;
    for (uint32_t w = 0u; w < NONCOH_FLUSH_WAYS; w++) {
        NoncohFlushEntry *e = &s_noncoh_flush_cache[base + w];
        if (e->addr == guest_addr && e->size == sz) {
            hit = e;
            break;
        }
    }
    const uint8_t *src = (const uint8_t *)g_cptr(guest_addr);
    const uint8_t req_modes = 2u; // GX2_INVALIDATE_MODE_UNIFORM_BLOCK
    NoncohFlushEntry *entry = hit;
    if (hit && hit->dirty_gen == dgen) {
        if (hit->checked_submit != cur_submit) {
            uint64_t h = noncoh_buf_content_hash(src, sz);
            if (h != hit->content_hash) {
                hit->content_hash  = h;
                hit->flushed_modes = 0u;
                // Content mutated in a non-coherent buffer without FlushMappedRange:
                // bump s_page_dirty_gen[] so dynamic non-coherent UBOs route to ubo_ring!
                for (uint32_t p = p0; p <= p1; p++) {
                    ppc_atomic_inc_u32(&s_page_dirty_gen[p]);
                }
            }
            hit->checked_submit = cur_submit;
        }
        if ((hit->flushed_modes & req_modes) == req_modes) return;
    } else {
        uint32_t pick = base + (s_noncoh_flush_rr[set]++ & (NONCOH_FLUSH_WAYS - 1u));
        for (uint32_t w = 0u; w < NONCOH_FLUSH_WAYS; w++) {
            if (s_noncoh_flush_cache[base + w].addr == 0ull) { pick = base + w; break; }
        }
        entry = hit ? hit : &s_noncoh_flush_cache[pick];
        entry->addr           = guest_addr;
        entry->size           = sz;
        entry->dirty_gen      = dgen;
        entry->content_hash   = noncoh_buf_content_hash(src, sz);
        entry->checked_submit = cur_submit;
        entry->flushed_modes  = 0u;
    }
    uint64_t a0 = guest_addr & ~63ull;
    if (a0 < GUEST_LO) a0 = GUEST_LO;
    uint64_t a1 = (guest_addr + (uint64_t)sz + 63ull) & ~63ull;
    if (a1 > GUEST_HI) a1 = GUEST_HI;
    uint32_t fsz = (uint32_t)(a1 - a0);
    void *hp = g_ptr(a0);
    if (g_gx2.initialized) {
        GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | GX2_INVALIDATE_MODE_UNIFORM_BLOCK), hp, fsz);
    } else {
        DCFlushRange(hp, fsz);
    }
    entry->flushed_modes |= req_modes;
}

static inline uint8_t flush_mode_bit(GX2InvalidateMode mode) {
    uint8_t bits = 0u;
    if (mode & GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER) bits |= 1u;
    if (mode & GX2_INVALIDATE_MODE_UNIFORM_BLOCK)    bits |= 2u;
    if (mode & GX2_INVALIDATE_MODE_TEXTURE)          bits |= 4u;
    return bits ? bits : 1u;
}

void gx2_flush_guest_buffer(uint64_t guest_addr, uint64_t size, GX2InvalidateMode mode) {
    if (!guest_addr || !size) return;
    uint32_t sz = (size > 0x10000000ull) ? 0x10000000u : (uint32_t)size;
    uint32_t p0, p1;
    if (!guest_page_range(guest_addr, sz, &p0, &p1)) {
        void *hp = g_ptr(guest_addr);
        if (g_gx2.initialized) {
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | mode), hp, sz);
        } else {
            DCFlushRange(hp, sz);
        }
        return;
    }

    // Inline relaxed static non-coherent VBO/IBO fast path BEFORE gx2_guest_dirty_gen_at() (skips lwsync!):
    // s_noncoh_attr_clean_gen[p] is ONLY populated for verified non-coherent pages, and both
    // gx2_guest_mark_dirty() and gx2_guest_pool_changed() advance s_page_dirty_gen[p].
    if (__builtin_expect(mode == GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER, 1)) {
        if (__builtin_expect(p0 == p1, 1)) {
            uint32_t pg_gen = __atomic_load_n(&s_page_dirty_gen[p0], __ATOMIC_RELAXED);
            if (__builtin_expect(pg_gen != 0u && s_noncoh_attr_clean_gen[p0] == pg_gen, 1)) {
                return;
            }
        } else {
            bool all_clean = true;
            for (uint32_t p = p0; p <= p1; p++) {
                uint32_t pg_gen = __atomic_load_n(&s_page_dirty_gen[p], __ATOMIC_RELAXED);
                if (pg_gen == 0u || s_noncoh_attr_clean_gen[p] != pg_gen) {
                    all_clean = false;
                    break;
                }
            }
            if (__builtin_expect(all_clean, 1)) {
                return;
            }
        }
    }

    // Check if the range lies completely in non-coherent memory (static BFRES VBOs/IBOs/UBOs)
    bool is_coh = false;
    uint32_t dgen = gx2_guest_dirty_gen_at(guest_addr, sz, &is_coh);
    if (!is_coh && (guest_addr + (uint64_t)sz) <= GUEST_HI) {
        // Page-level clean fast-path for static non-coherent BFRES VBOs/IBOs (ATTRIBUTE_BUFFER):
        // eliminates 2048-slot s_noncoh_flush_cache thrashing on dense Island!
        // Snapshot s_page_dirty_gen[p] BEFORE GX2Invalidate so any concurrent Core 1/2 write
        // bumping s_page_dirty_gen[p] during the flush will cleanly re-flush on the next draw.
        if (mode == GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER) {
            if (__builtin_expect(p0 == p1, 1)) {
                uint32_t pg_gen = __atomic_load_n(&s_page_dirty_gen[p0], __ATOMIC_ACQUIRE);
                if (__builtin_expect(pg_gen != 0u && s_noncoh_attr_clean_gen[p0] == pg_gen, 1)) {
                    return;
                }
                uint64_t p_lo = GUEST_LO + ((uint64_t)p0 << GUEST_PAGE_SHIFT);
                uint64_t p_hi = p_lo + GUEST_PAGE_SIZE;
                if (p_hi > GUEST_HI) p_hi = GUEST_HI;
                void *php = g_ptr(p_lo);
                uint32_t psz = (uint32_t)(p_hi - p_lo);
                if (g_gx2.initialized) {
                    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, php, psz);
                } else {
                    DCFlushRange(php, psz);
                }
                s_noncoh_attr_clean_gen[p0] = pg_gen;
                return;
            }
            bool any_dirty = false;
            for (uint32_t p = p0; p <= p1; p++) {
                uint32_t pg_gen = __atomic_load_n(&s_page_dirty_gen[p], __ATOMIC_ACQUIRE);
                if (pg_gen == 0u || s_noncoh_attr_clean_gen[p] != pg_gen) {
                    any_dirty = true;
                    break;
                }
            }
            if (__builtin_expect(!any_dirty, 1)) {
                return;
            }
            uint64_t run_lo = 0ull, run_hi = 0ull;
            uint32_t run_p0 = 0u, run_cnt = 0u;
            uint32_t run_gens[64];
            for (uint32_t p = p0; p <= p1; p++) {
                uint32_t pg_gen = __atomic_load_n(&s_page_dirty_gen[p], __ATOMIC_ACQUIRE);
                if (pg_gen != 0u && s_noncoh_attr_clean_gen[p] == pg_gen) continue;
                uint64_t p_lo = GUEST_LO + ((uint64_t)p << GUEST_PAGE_SHIFT);
                uint64_t p_hi = p_lo + GUEST_PAGE_SIZE;
                if (p_hi > GUEST_HI) p_hi = GUEST_HI;
                if (run_hi == 0ull) {
                    run_lo = p_lo; run_hi = p_hi;
                    run_p0 = p;    run_gens[0] = pg_gen; run_cnt = 1u;
                } else if (p_lo == run_hi && run_cnt < 64u) {
                    run_hi = p_hi;
                    run_gens[run_cnt++] = pg_gen;
                } else {
                    void *php = g_ptr(run_lo);
                    uint32_t rsz = (uint32_t)(run_hi - run_lo);
                    if (g_gx2.initialized) {
                        GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, php, rsz);
                    } else {
                        DCFlushRange(php, rsz);
                    }
                    for (uint32_t k = 0u; k < run_cnt; k++) {
                        s_noncoh_attr_clean_gen[run_p0 + k] = run_gens[k];
                    }
                    run_lo = p_lo; run_hi = p_hi;
                    run_p0 = p;    run_gens[0] = pg_gen; run_cnt = 1u;
                }
            }
            if (run_hi > run_lo) {
                void *php = g_ptr(run_lo);
                uint32_t rsz = (uint32_t)(run_hi - run_lo);
                if (g_gx2.initialized) {
                    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, php, rsz);
                } else {
                    DCFlushRange(php, rsz);
                }
                for (uint32_t k = 0u; k < run_cnt; k++) {
                    s_noncoh_attr_clean_gen[run_p0 + k] = run_gens[k];
                }
            }
            return;
        }

        uint64_t cur_submit = (g_gx2.frame_count << 32) |
            (uint64_t)__atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
        uint32_t set = (uint32_t)(((guest_addr >> 6) ^ (guest_addr >> 15) ^ (uint64_t)(sz >> 4)) & (NONCOH_FLUSH_SETS - 1u));
        uint32_t base = set * NONCOH_FLUSH_WAYS;
        NoncohFlushEntry *hit = NULL;
        for (uint32_t w = 0; w < NONCOH_FLUSH_WAYS; w++) {
            NoncohFlushEntry *e = &s_noncoh_flush_cache[base + w];
            if (e->addr == guest_addr && e->size == sz) {
                hit = e;
                break;
            }
        }
        const uint8_t *src = (const uint8_t *)g_cptr(guest_addr);
        uint8_t req_modes = flush_mode_bit(mode);
        NoncohFlushEntry *entry = hit;
        if (hit && hit->dirty_gen == dgen) {
            if (hit->checked_submit != cur_submit) {
                uint64_t h = noncoh_buf_content_hash(src, sz);
                if (h != hit->content_hash) {
                    hit->content_hash = h;
                    hit->flushed_modes = 0u;
                }
                hit->checked_submit = cur_submit;
            }
            // A CPU writeback for one GPU cache domain does not invalidate the
            // others. Keep validating content once per submit, but flush every
            // newly requested domain even when that content is unchanged.
            if ((hit->flushed_modes & req_modes) == req_modes) return;
        } else {
            uint32_t pick = base + (s_noncoh_flush_rr[set]++ & (NONCOH_FLUSH_WAYS - 1u));
            for (uint32_t w = 0; w < NONCOH_FLUSH_WAYS; w++) {
                if (s_noncoh_flush_cache[base + w].addr == 0ull) { pick = base + w; break; }
            }
            entry = hit ? hit : &s_noncoh_flush_cache[pick];
            entry->addr           = guest_addr;
            entry->size           = sz;
            entry->dirty_gen      = dgen;
            entry->content_hash   = noncoh_buf_content_hash(src, sz);
            entry->checked_submit = cur_submit;
            entry->flushed_modes  = 0u;
        }
        // Flush exact 64B-aligned [guest_addr, guest_addr+sz) ONLY for the requested cache mode
        // (stops VBO/IBO flushes from nuking Latte's Texture Cache + Uniform Block cache!).
        uint64_t a0 = guest_addr & ~63ull;
        if (a0 < GUEST_LO) a0 = GUEST_LO;
        uint64_t a1 = (guest_addr + (uint64_t)sz + 63ull) & ~63ull;
        if (a1 > GUEST_HI) a1 = GUEST_HI;
        uint32_t fsz = (uint32_t)(a1 - a0);
        void *hp = g_ptr(a0);
        if (g_gx2.initialized) {
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | mode), hp, fsz);
        } else {
            DCFlushRange(hp, fsz);
        }
        entry->flushed_modes |= req_modes;
        return;
    }

    // Coherent ATTRIBUTE_BUFFER pages: flush full 64 KiB pages (coalesced into contiguous runs)
    // AT MOST ONCE per submit! Eliminates per-draw 4 KiB sub-page GX2Invalidate churn on VBO/IBO rings.
    if (mode == GX2_INVALIDATE_MODE_ATTRIBUTE_BUFFER) {
        uint32_t cur_gen  = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
        uint64_t arena_hi = g_guest_arena_size ? (GUEST_LO + (uint64_t)g_guest_arena_size) : GUEST_HI;
        if (arena_hi > GUEST_HI) arena_hi = GUEST_HI;
        uint64_t run_lo   = 0ull;
        uint64_t run_hi   = 0ull;
        for (uint32_t p = p0; p <= p1; p++) {
            uint32_t pg_gen = __atomic_load_n(&s_sub_page_flushed_gen[p], __ATOMIC_ACQUIRE);
            if (pg_gen == cur_gen && s_sub_page_flushed_mask[p][0] == 0xFFFFu) continue;
            uint16_t m1 = (pg_gen == cur_gen) ? s_sub_page_flushed_mask[p][1] : 0u;
            uint16_t m2 = (pg_gen == cur_gen) ? s_sub_page_flushed_mask[p][2] : 0u;
            s_sub_page_flushed_mask[p][0] = 0xFFFFu;
            s_sub_page_flushed_mask[p][1] = m1;
            s_sub_page_flushed_mask[p][2] = m2;
            __atomic_store_n(&s_sub_page_flushed_gen[p], cur_gen, __ATOMIC_RELEASE);
            ppc_atomic_and_u32(&g_guest_dirty_pages[p >> 5], ~(1u << (p & 31u)));

            uint64_t r0 = GUEST_LO + ((uint64_t)p << GUEST_PAGE_SHIFT);
            uint64_t r1 = r0 + GUEST_PAGE_SIZE;
            if (r1 > arena_hi) r1 = arena_hi;
            if (r1 <= r0) continue;

            if (run_hi == 0ull) {
                run_lo = r0;
                run_hi = r1;
            } else if (r0 == run_hi) {
                run_hi = r1;
            } else {
                void *php    = g_ptr(run_lo);
                uint32_t rsz = (uint32_t)(run_hi - run_lo);
                if (g_gx2.initialized) {
                    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, php, rsz);
                } else {
                    DCFlushRange(php, rsz);
                }
                run_lo = r0;
                run_hi = r1;
            }
        }
        if (run_hi > run_lo) {
            void *php    = g_ptr(run_lo);
            uint32_t rsz = (uint32_t)(run_hi - run_lo);
            if (g_gx2.initialized) {
                GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, php, rsz);
            } else {
                DCFlushRange(php, rsz);
            }
        }
        return;
    }

    // Coherent non-attribute pages: flush ONLY touched 4 KiB sub-pages (coalesced into contiguous 4 KiB runs)
    // AT MOST ONCE per submit per requested mode!
    uint32_t cur_gen  = __atomic_load_n(&s_sub_flush_gen, __ATOMIC_ACQUIRE);
    uint8_t  req_bits = flush_mode_bit(mode);
    uint64_t run_lo   = 0ull;
    uint64_t run_hi   = 0ull;
    for (uint32_t p = p0; p <= p1; p++) {
        uint16_t want = guest_page_submask_for_range(p, guest_addr, sz);
        if (!want) continue;
        uint32_t pg_gen = __atomic_load_n(&s_sub_page_flushed_gen[p], __ATOMIC_ACQUIRE);
        uint16_t m0 = (pg_gen == cur_gen) ? s_sub_page_flushed_mask[p][0] : 0u;
        uint16_t m1 = (pg_gen == cur_gen) ? s_sub_page_flushed_mask[p][1] : 0u;
        uint16_t m2 = (pg_gen == cur_gen) ? s_sub_page_flushed_mask[p][2] : 0u;
        uint16_t done = 0xFFFFu;
        if (req_bits & 1u) done &= m0;
        if (req_bits & 2u) done &= m1;
        if (req_bits & 4u) done &= m2;
        uint16_t need = (uint16_t)(want & ~done);
        if (!need) continue;

        if (req_bits & 1u) m0 = (uint16_t)(m0 | need);
        if (req_bits & 2u) m1 = (uint16_t)(m1 | need);
        if (req_bits & 4u) m2 = (uint16_t)(m2 | need);
        s_sub_page_flushed_mask[p][0] = m0;
        s_sub_page_flushed_mask[p][1] = m1;
        s_sub_page_flushed_mask[p][2] = m2;
        __atomic_store_n(&s_sub_page_flushed_gen[p], cur_gen, __ATOMIC_RELEASE);
        ppc_atomic_and_u32(&g_guest_dirty_pages[p >> 5], ~(1u << (p & 31u)));

        uint64_t p_ga = GUEST_LO + ((uint64_t)p << GUEST_PAGE_SHIFT);
        uint32_t rem  = (uint32_t)need;
        while (rem) {
            uint32_t s0      = (uint32_t)__builtin_ctz(rem);
            uint32_t shifted = rem >> s0;
            uint32_t run_len = (uint32_t)__builtin_ctz(~shifted);
            uint32_t s1      = s0 + run_len;
            rem &= ~(((1u << run_len) - 1u) << s0);

            uint64_t r0 = p_ga + ((uint64_t)s0 << GUEST_SUBPAGE_SHIFT);
            uint64_t r1 = p_ga + ((uint64_t)s1 << GUEST_SUBPAGE_SHIFT);
            if (r1 > GUEST_HI) r1 = GUEST_HI;
            if (r1 <= r0) continue;

            if (run_hi == 0ull) {
                run_lo = r0;
                run_hi = r1;
            } else if (r0 == run_hi) {
                run_hi = r1;
            } else {
                void *php    = g_ptr(run_lo);
                uint32_t rsz = (uint32_t)(run_hi - run_lo);
                if (g_gx2.initialized) {
                    GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | mode), php, rsz);
                } else {
                    DCFlushRange(php, rsz);
                }
                run_lo = r0;
                run_hi = r1;
            }
        }
    }
    if (run_hi > run_lo) {
        void *php    = g_ptr(run_lo);
        uint32_t rsz = (uint32_t)(run_hi - run_lo);
        if (g_gx2.initialized) {
            GX2Invalidate((GX2InvalidateMode)(GX2_INVALIDATE_MODE_CPU | mode), php, rsz);
        } else {
            DCFlushRange(php, rsz);
        }
    }
}

// ================================================================== Samplers
static GX2TexClampMode gx2_clamp_from_nvn(uint32_t wrap) {
    switch (wrap) {
    case 0: case 7: return GX2_TEX_CLAMP_MODE_CLAMP;
    case 1:         return GX2_TEX_CLAMP_MODE_WRAP;
    case 2: case 3: return GX2_TEX_CLAMP_MODE_MIRROR_ONCE;
    case 4:         return GX2_TEX_CLAMP_MODE_MIRROR_ONCE_BORDER;
    case 5:         return GX2_TEX_CLAMP_MODE_CLAMP_BORDER;
    case 6:         return GX2_TEX_CLAMP_MODE_MIRROR;
    default:        return GX2_TEX_CLAMP_MODE_WRAP;
    }
}

static GX2CompareFunction gx2_compare_from_nvn(uint32_t f) {
    switch (f) {
    case 1:  return GX2_COMPARE_FUNC_NEVER;
    case 2:  return GX2_COMPARE_FUNC_LESS;
    case 3:  return GX2_COMPARE_FUNC_EQUAL;
    case 4:  return GX2_COMPARE_FUNC_LEQUAL;
    case 5:  return GX2_COMPARE_FUNC_GREATER;
    case 6:  return GX2_COMPARE_FUNC_NOT_EQUAL;
    case 7:  return GX2_COMPARE_FUNC_GEQUAL;
    default: return GX2_COMPARE_FUNC_ALWAYS;
    }
}

typedef struct Gx2SamplerBackend {
    GX2Sampler normal;
    GX2Sampler low_aniso; // 2x aniso variant used when snap_draws >= 250 or DRS <= step 4 (<= 87.5%)
    GX2Sampler point;
    bool       has_point;
    bool       has_low_aniso;
} Gx2SamplerBackend;

static void init_gx2_sampler_from_nvn(GX2Sampler *s, const NvnSamplerDesc *d, bool force_point, bool cap_aniso_2x) {
    GX2TexXYFilterMode mag = force_point ? GX2_TEX_XY_FILTER_MODE_POINT
                           : ((d->mag_filter == 1u) ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT);
    GX2TexXYFilterMode min = force_point ? GX2_TEX_XY_FILTER_MODE_POINT
                           : ((d->min_filter == 1u || d->min_filter == 3u || d->min_filter == 5u)
                              ? GX2_TEX_XY_FILTER_MODE_LINEAR : GX2_TEX_XY_FILTER_MODE_POINT);
    GX2TexMipFilterMode mip;
    if (force_point) {
        mip = GX2_TEX_MIP_FILTER_MODE_POINT;
    } else {
        mip = (d->min_filter == 4u || d->min_filter == 5u) ? GX2_TEX_MIP_FILTER_MODE_LINEAR
            : (d->min_filter == 2u || d->min_filter == 3u) ? GX2_TEX_MIP_FILTER_MODE_POINT
            : GX2_TEX_MIP_FILTER_MODE_NONE;
    }
    // Cap anisotropic filtering at 4x on Latte (drops to 2x automatically when DRS <= step 2)
    GX2TexAnisoRatio aniso = GX2_TEX_ANISO_RATIO_NONE;
    if (!force_point) {
        if      (d->max_aniso >= 4.0f) aniso = cap_aniso_2x ? GX2_TEX_ANISO_RATIO_2_TO_1 : GX2_TEX_ANISO_RATIO_4_TO_1;
        else if (d->max_aniso >= 2.0f) aniso = GX2_TEX_ANISO_RATIO_2_TO_1;
    }

    GX2InitSampler(s, gx2_clamp_from_nvn(d->wrap[0]), mag);
    GX2InitSamplerClamping(s, gx2_clamp_from_nvn(d->wrap[0]),
                           gx2_clamp_from_nvn(d->wrap[1]),
                           gx2_clamp_from_nvn(d->wrap[2]));
    GX2InitSamplerXYFilter(s, mag, min, aniso);
    GX2InitSamplerZMFilter(s, (min == GX2_TEX_XY_FILTER_MODE_LINEAR) ? GX2_TEX_Z_FILTER_MODE_LINEAR
                                                                     : GX2_TEX_Z_FILTER_MODE_POINT,
                           mip);
    float lod_min = d->lod_min;
    float lod_max = (d->min_filter <= 1u) ? lod_min : (d->lod_max > 14.0f ? 14.0f : d->lod_max);
    if (lod_max < lod_min) lod_max = lod_min;
    GX2InitSamplerLOD(s, lod_min, lod_max, d->lod_bias);

    if (d->compare_mode) {
        GX2InitSamplerDepthCompare(s, gx2_compare_from_nvn(d->compare_func));
    }

    if (d->border[0] == 1.0f && d->border[1] == 1.0f && d->border[2] == 1.0f && d->border[3] == 1.0f) {
        GX2InitSamplerBorderType(s, GX2_TEX_BORDER_TYPE_WHITE);
    } else if (d->border[3] == 1.0f && d->border[0] == 0.0f && d->border[1] == 0.0f && d->border[2] == 0.0f) {
        GX2InitSamplerBorderType(s, GX2_TEX_BORDER_TYPE_BLACK);
    } else {
        GX2InitSamplerBorderType(s, GX2_TEX_BORDER_TYPE_TRANSPARENT_BLACK);
    }
}

static Gx2SamplerBackend *sampler_backend_get_or_create(NvnSamplerDesc *d) {
    if (!d) return NULL;
    Gx2SamplerBackend *cur = (Gx2SamplerBackend *)__atomic_load_n(&d->backend, __ATOMIC_ACQUIRE);
    if (cur) return cur;

    // Slow path (once per sampler slot): snapshot descriptor under even/odd seqlock
    // and publish under nvn_pool_lock() so concurrent nvnSamplerPoolRegisterSampler* can never race.
    NvnSamplerDesc snap;
    uint32_t g0 = 0u;
    bool snap_ok = false;
    for (int tries = 0; tries < 64; tries++) {
        g0 = __atomic_load_n(&d->gen, __ATOMIC_ACQUIRE);
        if (g0 & 1u) continue;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        memcpy(&snap, d, offsetof(NvnSamplerDesc, backend));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&d->gen, __ATOMIC_ACQUIRE) == g0) {
            snap_ok = true;
            break;
        }
    }
    if (!snap_ok) return NULL;

    Gx2SamplerBackend *sb = (Gx2SamplerBackend *)wiiu_mem2_alloc(sizeof *sb, 16u);
    if (!sb) return NULL;
    memset(sb, 0, sizeof *sb);
    init_gx2_sampler_from_nvn(&sb->normal, &snap, false, false);
    if (snap.max_aniso >= 4.0f) {
        init_gx2_sampler_from_nvn(&sb->low_aniso, &snap, false, true);
        sb->has_low_aniso = true;
    }
    init_gx2_sampler_from_nvn(&sb->point,  &snap, true, false);
    sb->has_point = true;

    nvn_pool_lock();
    if (d->backend != NULL || d->gen != g0) {
        Gx2SamplerBackend *existing = (Gx2SamplerBackend *)d->backend;
        nvn_pool_unlock();
        wiiu_mem2_free(sb);
        return existing;
    }
    __atomic_store_n(&d->backend, sb, __ATOMIC_RELEASE);
    nvn_pool_unlock();
    return sb;
}

void gx2_destroy_sampler_backend_on_owner(void *arg) {
    Gx2SamplerBackend *sb = (Gx2SamplerBackend *)arg;
    if (!sb) return;
    gx2_replay_forget_sampler(&sb->normal);
    if (sb->has_low_aniso) gx2_replay_forget_sampler(&sb->low_aniso);
    gx2_replay_forget_sampler(&sb->point);
    OSTime retire_ts = g_gx2.initialized ? (GX2GetLastSubmittedTimeStamp() + 1) : 0;
    gx2_defer_free_mem2(sb, retire_ts);
}

void backend_sampler_destroyed(void *sampler_backend) {
    if (!sampler_backend) return;
    gx2_enqueue_destroy_sampler(sampler_backend);
}

GX2Sampler *gx2_sampler_get_or_create(NvnSamplerDesc *d) {
    Gx2SamplerBackend *sb = sampler_backend_get_or_create(d);
    if (!sb) return gx2_default_sampler(true);
    if (sb->has_low_aniso && (g_gx2.last_frame_draws >= 250u || g_gx2.drs_step_idx <= 4u)) {
        return &sb->low_aniso;
    }
    return &sb->normal;
}

GX2Sampler *gx2_sampler_get_point(NvnSamplerDesc *d) {
    Gx2SamplerBackend *sb = sampler_backend_get_or_create(d);
    return sb ? &sb->point : gx2_default_sampler(false);
}

GX2Sampler *gx2_default_sampler(bool linear) {
    if (!s_default_samplers_init) gx2_textures_init();
    return &s_default_samplers[linear ? 1 : 0];
}
