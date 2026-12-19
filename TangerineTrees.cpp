// TangerineTrees: OpenGL terrain inspection and remaster plugin for Tribes 1.40 (AfterHope 1.41 exe).
//
// Features (v0.6.5 — In-game Terrain Menu + Horizon Haze Bank + Structure Fog + Two-Layer Sky-Blended Fog + All 6 Palettes + Presets + C1 Seam Feathering):
//  - Hooks SimTerrain::RenderImage::render via its vtable slot (0x00667940 -> 0x00534ef0),
//    chaining cleanly with prior hooks and returning immediately to untouched stock rendering
//    whenever disabled (Mode 0).
//  - Reuses 100% of Tribes 1.40's live TerrainRenderState (*0x00753d1c) geomorphed vertices,
//    edge subdivision tree, LOD tiers, visibility haze (+0x4058), baked RGB444 lightmap
//    (TerrainBlock +0x0c), and exact terrain TMat3F transform (this +0xc4) — zero geometry change.
//  - Reads live MaterialMap (256x256 [flags, matIdx]) and TS::MaterialList (fType, elasticity,
//    friction, filename, live GFXBitmap*) directly from Tribes memory.
//  - Loads optional hi-res override PNGs from plugins\TangerineTrees\textures\<stem>.png and
//    matched normal/roughness/AO maps (<stem>_nrm.png) plus world-space micro-detail textures
//    (plugins\TangerineTrees\detail\detail_{grass,sand,path,concrete}.png) via WIC.
//  - Modes:
//      Mode 0: Stock (untouched original renderer)
//      Mode 1: Physical Material (gameplay fType: SoftEarth, Sand, PackedEarth, Concrete, etc.)
//      Mode 2: Grenade Elasticity Heatmap (live TS::Material::getElasticity)
//      Mode 3: LOD / Render Tier (Near Level 0 vs. Mid-range CPU composite vs. Far overview)
//      Mode 4: Orientation & Transition Tiles (uniform base vs. corner transitions vs. paths)
//      Mode 5: Remaster (Texture2DArray + world detail + normals/roughness/AO + stock lightmap)
//
// Console commands:
//  TangerineTrees::Enable() / Disable() / Toggle()
//  TangerineTrees::Mode(0..5) / NextMode()
//  TangerineTrees::SetAlpha(0..1)
//  TangerineTrees::SetGrid(0|1)
//  TangerineTrees::SetAniso(1..16)
//  TangerineTrees::SetDetail(0..2)
//  TangerineTrees::SetNormals(0..2)
//  TangerineTrees::SetLighting(0..2)
//  TangerineTrees::SetSunDir(x, y, z)
//  TangerineTrees::SetSkyBlend(0..1)
//  TangerineTrees::SetSkyClamp(0|1)
//  TangerineTrees::SetAtmoFog(0..2)
//  TangerineTrees::SetOcclusion(0..2)
//  TangerineTrees::SetSkyAmbient(0..1)
//  TangerineTrees::SetWorldHaze(0|1)
//  TangerineTrees::SetMist(0|1)
//  TangerineTrees::SetFacets(0..2)
//  TangerineTrees::SetEdges(0..2)
//  TangerineTrees::SetPolyGrid(0..2)
//  TangerineTrees::SetPicmip(0..9)
//  TangerineTrees::SetSaturation(0..2)
//  TangerineTrees::SetShadowLift(0..1)
//  TangerineTrees::Preset(nameOrIndex) / NextPreset() / ListPresets()
//  TangerineTrees::Save() / SavePrefs() / Load() / LoadPrefs() / ResetPrefs()
//  TangerineTrees::Bench([frames], [label])
//  TangerineTrees::Reload()
//  TangerineTrees::Info()
//  TangerineTrees::DumpMaterials()
//
// Preferences:
//  - Starts enabled automatically (Mode 5, preset "balanced").
//  - Auto-loads plugins\TangerineTrees.ini on startup; run TangerineTrees::Save() to save.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <gl/GL.h>
#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

static const char* VERSION = "0.6.5";

// ---------------------------------------------------------------------------------------
// Tribes 1.40 addresses (AfterHope 1.41 exe, image base 0x400000).

static void** const CONSOLE = (void**)0x006e284c;
static void** const ENDFRAME_SLOT = (void**)0x00660c64;           // SimGame::endFrame vtable slot
static void** const TERRAIN_RENDER_SLOT = (void**)0x00667940;     // SimTerrain::RenderImage::render vtable slot
static void* const TERRAIN_RENDER_ORIG = (void*)0x00534ef0;       // SimTerrain::RenderImage::render
static void* const SET_DEPTH_MODE = (void*)0x00423390;            // OpenGL GFXSurface vtable +0x144
#ifndef TANGERINE_TEST
static void** const INTERIOR_RENDER_SLOT = (void**)0x0065aa34;    // InteriorShape::RenderImage::render vtable slot
static void* const INTERIOR_RENDER_ORIG = (void*)0x0049d610;      // InteriorShape::RenderImage::render
static const char* const GFX_HAS_VERTEX_ARRAYS = (const char*)0x00701318; // engine detected GL >= 1.1
static const char* const GFX_USE_VERTEX_ARRAYS = (const char*)0x006c712c; // engine vertex-array switch
static const int* const GFX_MIN_ARRAY_INDICES = (const int*)0x006c7130; // smaller batches use one blended glBegin pass per layer
// Moveables (elevators) are DTS shapes: ShapeBase draws its main image (ShapeBase+0x2ac) through this slot, and every
// shape batch reaches the engine's draw flush, OpenGL::Surface::drawSurfaceToBitmap, through the Surface vtable.
static void** const SHAPE_RENDER_SLOT = (void**)0x00649ae0;       // ShapeBase::RenderImage::render vtable slot
static void* const SHAPE_RENDER_ORIG = (void*)0x004d4a20;         // ShapeBase::RenderImage::render
static void** const SURFACE_FLUSH_SLOT = (void**)0x006477a8;      // OpenGL::Surface vtable +0x34
static void* const SURFACE_FLUSH_ORIG = (void*)0x00424790;        // OpenGL::Surface::drawSurfaceToBitmap
static const void* const MOVEABLE_VTABLE = (const void*)0x0065c5bc;
#endif
static void* const SET_HAZE_COLOR = (void*)0x004207c0;            // GFXSurface::setHazeColor(const float rgb[3])
static void** const TERRAIN_RENDER_STATE_PTR = (void**)0x00753d1c; // TerrainRenderState*
static const float* const DEFAULT_MAT_PROPS = (const float*)0x00756b08; // [fType*2]=friction, [fType*2+1]=elasticity

typedef void(__cdecl* PrintFn)(void* console, int level, const char* format, ...);
typedef void(__stdcall* SetVariableFn)(const char* name, const char* value);
typedef const char*(__cdecl* CommandFn)(void* console, int id, int argc, const char** argv);
typedef void(__thiscall* AddCommandFn)(void* console, int id, const char* name, CommandFn fn, int priv);
typedef void(__thiscall* TerrainRenderFn)(void* self, void* rc);
typedef void(__thiscall* SetHazeColorFn)(void* surface, const float* rgb);

static const PrintFn consolePrintf = (PrintFn)0x00403a10;
static const SetVariableFn setVariable = (SetVariableFn)0x00403310;
static const AddCommandFn addCommand = (AddCommandFn)0x00403600;
static const SetHazeColorFn setSurfaceHazeColor = (SetHazeColorFn)SET_HAZE_COLOR;

static HMODULE gDllModule = NULL;

static bool isReadableMemoryRange(const void* addr, size_t len) {
	if (!addr || len == 0) return false;
	const uintptr_t start = (uintptr_t)addr;
	if (start + len < start) return false;
	uintptr_t cur = start;
	const uintptr_t end = start + len;
	while (cur < end) {
		MEMORY_BASIC_INFORMATION mbi;
		if (VirtualQuery((LPCVOID)cur, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
		if (mbi.State != MEM_COMMIT) return false;
		const DWORD prot = mbi.Protect & 0xFFu;
		if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
		const bool readable = (prot == PAGE_READONLY || prot == PAGE_READWRITE ||
			prot == PAGE_WRITECOPY || prot == PAGE_EXECUTE_READ ||
			prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY);
		if (!readable) return false;
		const uintptr_t regEnd = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
		if (regEnd <= cur) return false;
		cur = regEnd;
	}
	return true;
}

static bool isAddressInImage(const BYTE* base, DWORD imageSize, const void* addr, size_t len) {
	const uintptr_t b = (uintptr_t)base;
	const uintptr_t a = (uintptr_t)addr;
	if (a < b || a + len < a) return false;
	return (a - b) + len <= (uintptr_t)imageSize;
}

static bool isSupportedTribesExe() {
	static const BYTE expectedTerrain[12] = {
		0x81, 0xec, 0x84, 0x00, 0x00, 0x00, 0x55, 0x8b, 0xe9, 0x8b, 0x85, 0xc0
	};
	static const BYTE expectedDepth[4] = { 0x8b, 0x44, 0x24, 0x04 };
	HMODULE exeMod = GetModuleHandleA(NULL);
	if ((DWORD)(uintptr_t)exeMod != 0x400000u) return false;

	// Validate PE image bounds and committed readability before inspecting fixed addresses (M02).
	const BYTE* base = (const BYTE*)exeMod;
	if (!isReadableMemoryRange(base, sizeof(IMAGE_DOS_HEADER))) return false;
	const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
	if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 0x1000) return false;
	if (!isReadableMemoryRange(base + dos->e_lfanew, sizeof(IMAGE_NT_HEADERS))) return false;
	const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
	const DWORD imgSize = nt->OptionalHeader.SizeOfImage;

	if (!isAddressInImage(base, imgSize, TERRAIN_RENDER_ORIG, sizeof(expectedTerrain))) return false;
	if (!isAddressInImage(base, imgSize, SET_DEPTH_MODE, sizeof(expectedDepth))) return false;
	if (!isAddressInImage(base, imgSize, ENDFRAME_SLOT, sizeof(void*))) return false;
	if (!isAddressInImage(base, imgSize, TERRAIN_RENDER_SLOT, sizeof(void*))) return false;
	if (!isReadableMemoryRange(TERRAIN_RENDER_ORIG, sizeof(expectedTerrain))) return false;
	if (!isReadableMemoryRange(SET_DEPTH_MODE, sizeof(expectedDepth))) return false;
	if (!isReadableMemoryRange(ENDFRAME_SLOT, sizeof(void*))) return false;
	if (!isReadableMemoryRange(TERRAIN_RENDER_SLOT, sizeof(void*))) return false;

	if (memcmp(TERRAIN_RENDER_ORIG, expectedTerrain, sizeof(expectedTerrain)) != 0) return false;
	if (memcmp(SET_DEPTH_MODE, expectedDepth, sizeof(expectedDepth)) != 0) return false;
	return true;
}

#ifndef TANGERINE_TEST
// Structure-fog hook targets, checked separately so a mismatch disables only this feature, not the plugin.
// The slot's current value is deliberately not compared: another plugin may already be chained there.
static bool isInteriorHookSupported() {
	static const BYTE expected[12] = {
		0x81, 0xec, 0x90, 0x00, 0x00, 0x00, 0x53, 0x55, 0x56, 0x8b, 0xe9, 0x57
	};
	return isReadableMemoryRange(INTERIOR_RENDER_ORIG, sizeof(expected)) &&
		isReadableMemoryRange(INTERIOR_RENDER_SLOT, sizeof(void*)) &&
		isReadableMemoryRange(GFX_HAS_VERTEX_ARRAYS, 1) &&
		isReadableMemoryRange(GFX_USE_VERTEX_ARRAYS, 1) &&
		isReadableMemoryRange(GFX_MIN_ARRAY_INDICES, sizeof(int)) &&
		memcmp(INTERIOR_RENDER_ORIG, expected, sizeof(expected)) == 0;
}
#endif

static void print(const char* fmt, const char* a = "", const char* b = "") {
#ifdef TANGERINE_TEST
	fprintf(stderr, fmt, a, b);
	fputc('\n', stderr);
#else
	if (*CONSOLE)
		consolePrintf(*CONSOLE, 1, fmt, a, b);
#endif
}

// ---------------------------------------------------------------------------------------
// Minimal OpenGL 3.3 compatibility + Texture2DArray + Anisotropy extension loader.

#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER                  0x8B30
#define GL_VERTEX_SHADER                    0x8B31
#define GL_COMPILE_STATUS                   0x8B81
#define GL_LINK_STATUS                      0x8B82
#define GL_INFO_LOG_LENGTH                  0x8B84
#define GL_CURRENT_PROGRAM                  0x8B8D
#define GL_TEXTURE0                         0x84C0
#define GL_TEXTURE1                         0x84C1
#define GL_TEXTURE2                         0x84C2
#define GL_TEXTURE3                         0x84C3
#define GL_TEXTURE4                         0x84C4
#define GL_TEXTURE5                         0x84C5
#define GL_TEXTURE6                         0x84C6
#define GL_TEXTURE7                         0x84C7
#define GL_TEXTURE8                         0x84C8
#define GL_RGBA32F                          0x8814
#define GL_ACTIVE_TEXTURE                   0x84E0
#define GL_CLAMP_TO_EDGE                    0x812F
#define GL_ARRAY_BUFFER                     0x8892
#define GL_ELEMENT_ARRAY_BUFFER             0x8893
#define GL_ARRAY_BUFFER_BINDING             0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING     0x8895
#define GL_PIXEL_PACK_BUFFER                0x88EB
#define GL_PIXEL_UNPACK_BUFFER              0x88EC
#define GL_PIXEL_PACK_BUFFER_BINDING        0x88ED
#define GL_PIXEL_UNPACK_BUFFER_BINDING      0x88EF
#define GL_STREAM_DRAW                      0x88E0
#define GL_STREAM_READ                      0x88E1
#define GL_READ_ONLY                        0x88B8
#define GL_TEXTURE_BASE_LEVEL               0x813C
#define GL_TEXTURE_MAX_LEVEL                0x813D
#define GL_VERTEX_ARRAY_BINDING             0x85B5
#define GL_SAMPLER_BINDING                  0x8919
#define GL_BLEND_DST_RGB                    0x80C8
#define GL_BLEND_SRC_RGB                    0x80C9
#define GL_BLEND_DST_ALPHA                  0x80CA
#define GL_BLEND_SRC_ALPHA                  0x80CB
#define GL_FUNC_ADD                         0x8006
#define GL_BLEND_EQUATION_RGB               0x8009
#define GL_BLEND_EQUATION_ALPHA             0x883D
#define GL_RG                               0x8227
#define GL_RG8                              0x822B
#define GL_TEXTURE_2D_ARRAY                 0x8C1A
#define GL_TEXTURE_BINDING_2D_ARRAY         0x8C1D
#define GL_TEXTURE_MAX_ANISOTROPY_EXT       0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT   0x84FF
#define GL_FRAMEBUFFER                      0x8D40
#define GL_READ_FRAMEBUFFER                 0x8CA8
#define GL_DRAW_FRAMEBUFFER                 0x8CA9
#define GL_DRAW_FRAMEBUFFER_BINDING         0x8CA6
#define GL_READ_FRAMEBUFFER_BINDING         0x8CAA
#define GL_COLOR_ATTACHMENT0                0x8CE0
#define GL_FRAMEBUFFER_COMPLETE             0x8CD5
#endif

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

typedef GLuint(APIENTRY* PFNGLCREATESHADERPROC)(GLenum);
typedef void(APIENTRY* PFNGLSHADERSOURCEPROC)(GLuint, GLsizei, const GLchar**, const GLint*);
typedef void(APIENTRY* PFNGLCOMPILESHADERPROC)(GLuint);
typedef void(APIENTRY* PFNGLGETSHADERIVPROC)(GLuint, GLenum, GLint*);
typedef void(APIENTRY* PFNGLGETSHADERINFOLOGPROC)(GLuint, GLsizei, GLsizei*, GLchar*);
typedef void(APIENTRY* PFNGLDELETESHADERPROC)(GLuint);
typedef GLuint(APIENTRY* PFNGLCREATEPROGRAMPROC)(void);
typedef void(APIENTRY* PFNGLATTACHSHADERPROC)(GLuint, GLuint);
typedef void(APIENTRY* PFNGLLINKPROGRAMPROC)(GLuint);
typedef void(APIENTRY* PFNGLGETPROGRAMIVPROC)(GLuint, GLenum, GLint*);
typedef void(APIENTRY* PFNGLGETPROGRAMINFOLOGPROC)(GLuint, GLsizei, GLsizei*, GLchar*);
typedef void(APIENTRY* PFNGLUSEPROGRAMPROC)(GLuint);
typedef void(APIENTRY* PFNGLDELETEPROGRAMPROC)(GLuint);
typedef GLboolean(APIENTRY* PFNGLISPROGRAMPROC)(GLuint);
typedef GLint(APIENTRY* PFNGLGETUNIFORMLOCATIONPROC)(GLuint, const GLchar*);
typedef void(APIENTRY* PFNGLUNIFORM1FPROC)(GLint, GLfloat);
typedef void(APIENTRY* PFNGLUNIFORM1IPROC)(GLint, GLint);
typedef void(APIENTRY* PFNGLUNIFORM2FPROC)(GLint, GLfloat, GLfloat);
typedef void(APIENTRY* PFNGLUNIFORM3FPROC)(GLint, GLfloat, GLfloat, GLfloat);
typedef void(APIENTRY* PFNGLUNIFORM4FVPROC)(GLint, GLsizei, const GLfloat*);
typedef void(APIENTRY* PFNGLACTIVETEXTUREPROC)(GLenum);
typedef void(APIENTRY* PFNGLBINDSAMPLERPROC)(GLuint, GLuint);
typedef void(APIENTRY* PFNGLBLENDFUNCSEPARATEPROC)(GLenum, GLenum, GLenum, GLenum);
typedef void(APIENTRY* PFNGLBLENDEQUATIONSEPARATEPROC)(GLenum, GLenum);
typedef void(APIENTRY* PFNGLGENBUFFERSPROC)(GLsizei, GLuint*);
typedef void(APIENTRY* PFNGLBINDBUFFERPROC)(GLenum, GLuint);
typedef void(APIENTRY* PFNGLBUFFERDATAPROC)(GLenum, GLsizeiptr, const void*, GLenum);
typedef void(APIENTRY* PFNGLBUFFERSUBDATAPROC)(GLenum, GLintptr, GLsizeiptr, const void*);
typedef void*(APIENTRY* PFNGLMAPBUFFERPROC)(GLenum, GLenum);
typedef GLboolean(APIENTRY* PFNGLUNMAPBUFFERPROC)(GLenum);
typedef void(APIENTRY* PFNGLDELETEBUFFERSPROC)(GLsizei, const GLuint*);
typedef void(APIENTRY* PFNGLGENVERTEXARRAYSPROC)(GLsizei, GLuint*);
typedef void(APIENTRY* PFNGLBINDVERTEXARRAYPROC)(GLuint);
typedef void(APIENTRY* PFNGLDELETEVERTEXARRAYSPROC)(GLsizei, const GLuint*);
typedef GLboolean(APIENTRY* PFNGLISVERTEXARRAYPROC)(GLuint);
typedef void(APIENTRY* PFNGLENABLEVERTEXATTRIBARRAYPROC)(GLuint);
typedef void(APIENTRY* PFNGLVERTEXATTRIBPOINTERPROC)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
typedef void(APIENTRY* PFNGLTEXIMAGE3DPROC)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void(APIENTRY* PFNGLTEXSUBIMAGE3DPROC)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void(APIENTRY* PFNGLGENERATEMIPMAPPROC)(GLenum);
typedef void(APIENTRY* PFNGLGENFRAMEBUFFERSPROC)(GLsizei, GLuint*);
typedef void(APIENTRY* PFNGLBINDFRAMEBUFFERPROC)(GLenum, GLuint);
typedef void(APIENTRY* PFNGLDELETEFRAMEBUFFERSPROC)(GLsizei, const GLuint*);
typedef void(APIENTRY* PFNGLFRAMEBUFFERTEXTURE2DPROC)(GLenum, GLenum, GLenum, GLuint, GLint);
typedef GLenum(APIENTRY* PFNGLCHECKFRAMEBUFFERSTATUSPROC)(GLenum);
typedef void(APIENTRY* PFNGLBLITFRAMEBUFFERPROC)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);

struct GLFuncs {
	PFNGLCREATESHADERPROC glCreateShader;
	PFNGLSHADERSOURCEPROC glShaderSource;
	PFNGLCOMPILESHADERPROC glCompileShader;
	PFNGLGETSHADERIVPROC glGetShaderiv;
	PFNGLGETSHADERINFOLOGPROC glGetShaderInfoLog;
	PFNGLDELETESHADERPROC glDeleteShader;
	PFNGLCREATEPROGRAMPROC glCreateProgram;
	PFNGLATTACHSHADERPROC glAttachShader;
	PFNGLLINKPROGRAMPROC glLinkProgram;
	PFNGLGETPROGRAMIVPROC glGetProgramiv;
	PFNGLGETPROGRAMINFOLOGPROC glGetProgramInfoLog;
	PFNGLUSEPROGRAMPROC glUseProgram;
	PFNGLDELETEPROGRAMPROC glDeleteProgram;
	PFNGLISPROGRAMPROC glIsProgram;
	PFNGLGETUNIFORMLOCATIONPROC glGetUniformLocation;
	PFNGLUNIFORM1FPROC glUniform1f;
	PFNGLUNIFORM1IPROC glUniform1i;
	PFNGLUNIFORM2FPROC glUniform2f;
	PFNGLUNIFORM3FPROC glUniform3f;
	PFNGLUNIFORM4FVPROC glUniform4fv; // optional: building anti-tiling
	PFNGLACTIVETEXTUREPROC glActiveTexture;
	PFNGLBINDSAMPLERPROC glBindSampler;
	PFNGLBLENDFUNCSEPARATEPROC glBlendFuncSeparate;
	PFNGLBLENDEQUATIONSEPARATEPROC glBlendEquationSeparate;
	PFNGLGENBUFFERSPROC glGenBuffers;
	PFNGLBINDBUFFERPROC glBindBuffer;
	PFNGLBUFFERDATAPROC glBufferData;
	PFNGLBUFFERSUBDATAPROC glBufferSubData;
	PFNGLMAPBUFFERPROC glMapBuffer;
	PFNGLUNMAPBUFFERPROC glUnmapBuffer;
	PFNGLDELETEBUFFERSPROC glDeleteBuffers;
	PFNGLGENVERTEXARRAYSPROC glGenVertexArrays;
	PFNGLBINDVERTEXARRAYPROC glBindVertexArray;
	PFNGLDELETEVERTEXARRAYSPROC glDeleteVertexArrays;
	PFNGLISVERTEXARRAYPROC glIsVertexArray;
	PFNGLENABLEVERTEXATTRIBARRAYPROC glEnableVertexAttribArray;
	PFNGLVERTEXATTRIBPOINTERPROC glVertexAttribPointer;
	PFNGLTEXIMAGE3DPROC glTexImage3D;
	PFNGLTEXSUBIMAGE3DPROC glTexSubImage3D;
	PFNGLGENERATEMIPMAPPROC glGenerateMipmap;
	PFNGLGENFRAMEBUFFERSPROC glGenFramebuffers;
	PFNGLBINDFRAMEBUFFERPROC glBindFramebuffer;
	PFNGLDELETEFRAMEBUFFERSPROC glDeleteFramebuffers;
	PFNGLFRAMEBUFFERTEXTURE2DPROC glFramebufferTexture2D;
	PFNGLCHECKFRAMEBUFFERSTATUSPROC glCheckFramebufferStatus;
	PFNGLBLITFRAMEBUFFERPROC glBlitFramebuffer;
	float maxAniso;
	bool hasFboBlit;
	bool hasPbo;
	bool hasSamplers;
	bool hasSeparateBlend;
	bool hasSeparateBlendEq;
	bool ready;
};

static GLFuncs glfn;

static PROC validGLProc(PROC proc) {
	const ULONG_PTR v = (ULONG_PTR)proc;
	return (v <= 3 || v == (ULONG_PTR)-1) ? NULL : proc;
}

static bool hasGlExtension(const char* exts, const char* target) {
	if (!exts || !target || !target[0]) return false;
	const size_t tlen = strlen(target);
	const char* p = exts;
	while (*p) {
		while (*p == ' ') ++p;
		const char* start = p;
		while (*p && *p != ' ') ++p;
		if ((size_t)(p - start) == tlen && memcmp(start, target, tlen) == 0) return true;
	}
	return false;
}

static bool loadGLFuncs() {
	memset(&glfn, 0, sizeof(glfn));
#define LOAD_GL(name, type) glfn.name = (type)validGLProc(wglGetProcAddress(#name))
	LOAD_GL(glCreateShader, PFNGLCREATESHADERPROC);
	LOAD_GL(glShaderSource, PFNGLSHADERSOURCEPROC);
	LOAD_GL(glCompileShader, PFNGLCOMPILESHADERPROC);
	LOAD_GL(glGetShaderiv, PFNGLGETSHADERIVPROC);
	LOAD_GL(glGetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC);
	LOAD_GL(glDeleteShader, PFNGLDELETESHADERPROC);
	LOAD_GL(glCreateProgram, PFNGLCREATEPROGRAMPROC);
	LOAD_GL(glAttachShader, PFNGLATTACHSHADERPROC);
	LOAD_GL(glLinkProgram, PFNGLLINKPROGRAMPROC);
	LOAD_GL(glGetProgramiv, PFNGLGETPROGRAMIVPROC);
	LOAD_GL(glGetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC);
	LOAD_GL(glUseProgram, PFNGLUSEPROGRAMPROC);
	LOAD_GL(glDeleteProgram, PFNGLDELETEPROGRAMPROC);
	LOAD_GL(glIsProgram, PFNGLISPROGRAMPROC);
	LOAD_GL(glGetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC);
	LOAD_GL(glUniform1f, PFNGLUNIFORM1FPROC);
	LOAD_GL(glUniform1i, PFNGLUNIFORM1IPROC);
	LOAD_GL(glUniform2f, PFNGLUNIFORM2FPROC);
	LOAD_GL(glUniform3f, PFNGLUNIFORM3FPROC);
	LOAD_GL(glUniform4fv, PFNGLUNIFORM4FVPROC);
	LOAD_GL(glActiveTexture, PFNGLACTIVETEXTUREPROC);
	LOAD_GL(glBindSampler, PFNGLBINDSAMPLERPROC);
	LOAD_GL(glBlendFuncSeparate, PFNGLBLENDFUNCSEPARATEPROC);
	LOAD_GL(glBlendEquationSeparate, PFNGLBLENDEQUATIONSEPARATEPROC);
	LOAD_GL(glGenBuffers, PFNGLGENBUFFERSPROC);
	LOAD_GL(glBindBuffer, PFNGLBINDBUFFERPROC);
	LOAD_GL(glBufferData, PFNGLBUFFERDATAPROC);
	LOAD_GL(glBufferSubData, PFNGLBUFFERSUBDATAPROC);
	LOAD_GL(glMapBuffer, PFNGLMAPBUFFERPROC);
	LOAD_GL(glUnmapBuffer, PFNGLUNMAPBUFFERPROC);
	LOAD_GL(glDeleteBuffers, PFNGLDELETEBUFFERSPROC);
	LOAD_GL(glGenVertexArrays, PFNGLGENVERTEXARRAYSPROC);
	LOAD_GL(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC);
	LOAD_GL(glDeleteVertexArrays, PFNGLDELETEVERTEXARRAYSPROC);
	LOAD_GL(glIsVertexArray, PFNGLISVERTEXARRAYPROC);
	LOAD_GL(glEnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC);
	LOAD_GL(glVertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC);
	LOAD_GL(glTexImage3D, PFNGLTEXIMAGE3DPROC);
	LOAD_GL(glTexSubImage3D, PFNGLTEXSUBIMAGE3DPROC);
	LOAD_GL(glGenerateMipmap, PFNGLGENERATEMIPMAPPROC);
	LOAD_GL(glGenFramebuffers, PFNGLGENFRAMEBUFFERSPROC);
	LOAD_GL(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC);
	LOAD_GL(glDeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC);
	LOAD_GL(glFramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC);
	LOAD_GL(glCheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC);
	LOAD_GL(glBlitFramebuffer, PFNGLBLITFRAMEBUFFERPROC);
#undef LOAD_GL

	glfn.maxAniso = 1.0f;
	const char* exts = (const char*)glGetString(GL_EXTENSIONS);
	if (hasGlExtension(exts, "GL_EXT_texture_filter_anisotropic")) {
		GLfloat ma = 1.0f;
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &ma);
		if (ma >= 1.0f && ma <= 64.0f) glfn.maxAniso = ma;
	}

	glfn.hasFboBlit = glfn.glGenFramebuffers && glfn.glBindFramebuffer &&
		glfn.glDeleteFramebuffers && glfn.glFramebufferTexture2D &&
		glfn.glCheckFramebufferStatus && glfn.glBlitFramebuffer;
	glfn.hasPbo = glfn.glGenBuffers && glfn.glBindBuffer && glfn.glBufferData &&
		glfn.glMapBuffer && glfn.glUnmapBuffer && glfn.glDeleteBuffers;
	glfn.hasSamplers = glfn.glBindSampler != NULL;
	glfn.hasSeparateBlend = glfn.glBlendFuncSeparate != NULL;
	glfn.hasSeparateBlendEq = glfn.glBlendEquationSeparate != NULL;

	glfn.ready = glfn.glCreateShader && glfn.glShaderSource && glfn.glCompileShader &&
		glfn.glGetShaderiv && glfn.glGetShaderInfoLog && glfn.glDeleteShader &&
		glfn.glCreateProgram && glfn.glAttachShader && glfn.glLinkProgram &&
		glfn.glGetProgramiv && glfn.glGetProgramInfoLog && glfn.glUseProgram &&
		glfn.glDeleteProgram && glfn.glGetUniformLocation && glfn.glUniform1f &&
		glfn.glUniform1i && glfn.glUniform2f && glfn.glUniform3f && glfn.glActiveTexture &&
		glfn.glGenBuffers && glfn.glBindBuffer && glfn.glBufferData &&
		glfn.glBufferSubData && glfn.glDeleteBuffers &&
		glfn.glGenVertexArrays && glfn.glBindVertexArray && glfn.glDeleteVertexArrays &&
		glfn.glEnableVertexAttribArray && glfn.glVertexAttribPointer &&
		glfn.glTexImage3D && glfn.glTexSubImage3D && glfn.glGenerateMipmap;
	return glfn.ready;
}

// ---------------------------------------------------------------------------------------
// Shared terrain data helpers & image utilities.

struct TerrainEdge {
	uint16_t v0;
	uint16_t v1;
	uint16_t midV;
	uint16_t childEdge;
};

struct DiagVert {
	float x, y, z;
	float haze;
	float tier;    // 0 = Level 0, 1 = Mid-range composite, 2 = Far overview
	float sqLevel; // 0..8
	float nx, ny, nz; // Smooth classic terrain-local vertex normal (unit, nz > 0)
	float occ;        // Macro terrain concavity/ridge occlusion (~0.78..1.08)
};

struct MaterialRecord {
	uint8_t index;
	uint8_t fType;
	float elasticity;
	float friction;
	uint8_t tileClass; // 0 = uniform base, 1 = corner transition, 2 = path/special
	uint8_t hasOverride;
	uint32_t squareCount;
	char mapFile[33];
};

static const char* materialTypeName(int fType) {
	switch (fType) {
	case 0:  return "Default";
	case 1:  return "Concrete";
	case 2:  return "Carpet";
	case 3:  return "Metal";
	case 4:  return "Glass";
	case 5:  return "Plastic";
	case 6:  return "Wood";
	case 7:  return "Marble";
	case 8:  return "Snow";
	case 9:  return "Ice";
	case 10: return "Sand";
	case 11: return "Mud";
	case 12: return "Stone";
	case 13: return "SoftEarth";
	case 14: return "PackedEarth";
	default: return "Unknown";
	}
}

static void fallbackDefaultMatProps(int fType, float& outFriction, float& outElasticity) {
	switch (fType) {
	case 0:  outFriction = 1.0f; outElasticity = 1.0f; break;
	case 1:  outFriction = 1.3f; outElasticity = 0.8f; break;
	case 2:  outFriction = 2.0f; outElasticity = 0.4f; break;
	case 3:  outFriction = 0.6f; outElasticity = 1.4f; break;
	case 4:  outFriction = 0.5f; outElasticity = 1.6f; break;
	case 5:  outFriction = 1.0f; outElasticity = 1.0f; break;
	case 6:  outFriction = 1.3f; outElasticity = 0.75f; break;
	case 7:  outFriction = 1.0f; outElasticity = 1.2f; break;
	case 8:  outFriction = 0.5f; outElasticity = 0.4f; break;
	case 9:  outFriction = 0.2f; outElasticity = 1.2f; break;
	case 10: outFriction = 2.0f; outElasticity = 0.2f; break;
	case 11: outFriction = 1.5f; outElasticity = 0.2f; break;
	case 12: outFriction = 1.0f; outElasticity = 1.3f; break;
	case 13: outFriction = 1.4f; outElasticity = 0.6f; break;
	case 14: outFriction = 1.0f; outElasticity = 0.9f; break;
	default: outFriction = 1.0f; outElasticity = 1.0f; break;
	}
}

static std::string lowerStemOf(const char* filePath) {
	if (!filePath || !filePath[0]) return std::string();
	const char* base = filePath;
	for (const char* p = filePath; *p; ++p) {
		if (*p == '/' || *p == '\\') base = p + 1;
	}
	std::string stem;
	for (const char* p = base; *p && *p != '.'; ++p) {
		stem.push_back((char)tolower((unsigned char)*p));
	}
	return stem;
}

static uint8_t classifyTileName(const char* mapFile) {
	std::string stem = lowerStemOf(mapFile);
	while (!stem.empty() && isdigit((unsigned char)stem.back())) stem.pop_back();
	if (stem.size() != 5) return 2;
	for (char c : stem) {
		if (c < 'a' || c > 'z') return 2;
	}
	if (stem.compare(1, 4, "road") == 0 || stem.compare(1, 4, "path") == 0 || stem.compare(1, 4, "logo") == 0)
		return 2;
	if (stem[2] == stem[1] && stem[3] == stem[1] && stem[4] == stem[1]) return 0;
	return 1;
}

// Bilinear resize RGBA8 (clamped edges — Tribes tiles are non-self-tiling!).
static void resizeRgbaBilinear(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh) {
	if (sw == dw && sh == dh) {
		memcpy(dst, src, (size_t)dw * (size_t)dh * 4);
		return;
	}
	for (int y = 0; y < dh; ++y) {
		float sy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
		int y0 = (int)floorf(sy);
		float fy = sy - (float)y0;
		int y1 = y0 + 1;
		if (y0 < 0) y0 = 0; else if (y0 >= sh) y0 = sh - 1;
		if (y1 < 0) y1 = 0; else if (y1 >= sh) y1 = sh - 1;
		const uint8_t* row0 = src + (size_t)y0 * (size_t)sw * 4;
		const uint8_t* row1 = src + (size_t)y1 * (size_t)sw * 4;
		uint8_t* outRow = dst + (size_t)y * (size_t)dw * 4;
		for (int x = 0; x < dw; ++x) {
			float sx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
			int x0 = (int)floorf(sx);
			float fx = sx - (float)x0;
			int x1 = x0 + 1;
			if (x0 < 0) x0 = 0; else if (x0 >= sw) x0 = sw - 1;
			if (x1 < 0) x1 = 0; else if (x1 >= sw) x1 = sw - 1;
			const uint8_t* p00 = row0 + (size_t)x0 * 4;
			const uint8_t* p10 = row0 + (size_t)x1 * 4;
			const uint8_t* p01 = row1 + (size_t)x0 * 4;
			const uint8_t* p11 = row1 + (size_t)x1 * 4;
			for (int c = 0; c < 4; ++c) {
				float top = p00[c] + (p10[c] - p00[c]) * fx;
				float bot = p01[c] + (p11[c] - p01[c]) * fx;
				float val = top + (bot - top) * fy;
				int iv = (int)(val + 0.5f);
				outRow[x * 4 + c] = (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
			}
		}
	}
}

// Exact sRGB <-> linear lookup tables for 100% energy-preserving CPU mipmap generation.
// Eliminates the gamma-space mip darkening that creates a subtle ~10-15m bright ring around the player.
struct SrgbLut {
	float toLin[256];
	uint8_t toSrgb[4097];
	bool init;
};
static SrgbLut gSrgbLut = {};

static void ensureSrgbLut() {
	if (gSrgbLut.init) return;
	for (int i = 0; i < 256; ++i) {
		float s = (float)i / 255.0f;
		gSrgbLut.toLin[i] = (s <= 0.04045f) ? (s / 12.92f) : powf((s + 0.055f) / 1.055f, 2.4f);
	}
	for (int i = 0; i <= 4096; ++i) {
		float l = (float)i / 4096.0f;
		float s = (l <= 0.0031308f) ? (l * 12.92f) : (1.055f * powf(l, 1.0f / 2.4f) - 0.055f);
		int iv = (int)(s * 255.0f + 0.5f);
		gSrgbLut.toSrgb[i] = (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
	}
	gSrgbLut.init = true;
}

static int calcMipLevels(int res) {
	int levels = 1;
	while (res > 1) { res >>= 1; levels++; }
	return levels;
}

// Build full mip chain (level 0..levels-1) for an RGBA8 sRGB square tile in linear light.
static void buildLinearSrgbMipChain(const uint8_t* baseRgba, int res, std::vector<std::vector<uint8_t>>& outMips) {
	ensureSrgbLut();
	const int levels = calcMipLevels(res);
	outMips.clear();
	outMips.resize((size_t)levels);

	// Level 0: verbatim sRGB RGBA8
	outMips[0].assign(baseRgba, baseRgba + (size_t)res * (size_t)res * 4);

	// Convert level 0 to linear float RGB for energy-preserving box downsampling
	std::vector<float> curLin((size_t)res * (size_t)res * 3);
	const size_t pxCount = (size_t)res * (size_t)res;
	for (size_t p = 0; p < pxCount; ++p) {
		curLin[p * 3 + 0] = gSrgbLut.toLin[baseRgba[p * 4 + 0]];
		curLin[p * 3 + 1] = gSrgbLut.toLin[baseRgba[p * 4 + 1]];
		curLin[p * 3 + 2] = gSrgbLut.toLin[baseRgba[p * 4 + 2]];
	}

	int curW = res;
	std::vector<float> nextLin;
	for (int lvl = 1; lvl < levels; ++lvl) {
		const int nw = (curW > 1) ? (curW >> 1) : 1;
		nextLin.resize((size_t)nw * (size_t)nw * 3);
		outMips[(size_t)lvl].resize((size_t)nw * (size_t)nw * 4);
		uint8_t* dst = outMips[(size_t)lvl].data();

		for (int y = 0; y < nw; ++y) {
			const int sy0 = (std::min)(y * 2, curW - 1);
			const int sy1 = (std::min)(y * 2 + 1, curW - 1);
			for (int x = 0; x < nw; ++x) {
				const int sx0 = (std::min)(x * 2, curW - 1);
				const int sx1 = (std::min)(x * 2 + 1, curW - 1);
				const float* p00 = &curLin[((size_t)sy0 * (size_t)curW + (size_t)sx0) * 3];
				const float* p10 = &curLin[((size_t)sy0 * (size_t)curW + (size_t)sx1) * 3];
				const float* p01 = &curLin[((size_t)sy1 * (size_t)curW + (size_t)sx0) * 3];
				const float* p11 = &curLin[((size_t)sy1 * (size_t)curW + (size_t)sx1) * 3];
				const size_t di = (size_t)y * (size_t)nw + (size_t)x;
				for (int c = 0; c < 3; ++c) {
					float avg = 0.25f * (p00[c] + p10[c] + p01[c] + p11[c]);
					nextLin[di * 3 + (size_t)c] = avg;
					int li = (int)(avg * 4096.0f + 0.5f);
					if (li < 0) li = 0; else if (li > 4096) li = 4096;
					dst[di * 4 + (size_t)c] = gSrgbLut.toSrgb[li];
				}
				dst[di * 4 + 3] = 255;
			}
		}
		curLin.swap(nextLin);
		curW = nw;
	}
}

// Persistent CPU image & mip-chain cache so Alt-Tab GL context recreations upload directly from RAM
// with zero disk I/O, zero PNG decoding, and zero mipmap recomputation (~15ms instead of ~1.5s!).
// Bounded to 256 MB with LRU eviction across map switches so 32-bit Tribes.exe never exhausts VA space.
struct CachedImage {
	uint64_t fileSize;
	uint64_t mtime;
	uint64_t lastEpoch;
	size_t approxBytes;
	int w;
	int h;
	std::vector<uint8_t> rgba;
	int mipRes;
	std::vector<std::vector<uint8_t>> mips;
};
static std::map<std::string, CachedImage> gImageCache;
static size_t gImageCacheBytes = 0;
static uint64_t gCacheEpoch = 1;
static const size_t kMaxImageCacheBytes = 256u * 1024u * 1024u;

static size_t calcCachedImageBytes(const CachedImage& img) {
	size_t bytes = img.rgba.size();
	for (size_t i = 0; i < img.mips.size(); ++i) bytes += img.mips[i].size();
	return bytes;
}

static void clearImageCache() {
	gImageCache.clear();
	gImageCacheBytes = 0;
}

static void putCachedImage(const std::string& path, CachedImage&& img) {
	img.lastEpoch = gCacheEpoch;
	img.approxBytes = calcCachedImageBytes(img);
	auto it = gImageCache.find(path);
	if (it != gImageCache.end()) {
		if (gImageCacheBytes >= it->second.approxBytes)
			gImageCacheBytes -= it->second.approxBytes;
		else
			gImageCacheBytes = 0;
		gImageCacheBytes += img.approxBytes;
		it->second = std::move(img);
	} else {
		gImageCacheBytes += img.approxBytes;
		gImageCache.emplace(path, std::move(img));
	}
}

static void evictImageCacheIfNeeded() {
	while (gImageCacheBytes > kMaxImageCacheBytes) {
		auto oldest = gImageCache.end();
		for (auto it = gImageCache.begin(); it != gImageCache.end(); ++it) {
			// Never evict entries actively used by the current map epoch.
			if (it->second.lastEpoch >= gCacheEpoch) continue;
			if (oldest == gImageCache.end() || it->second.lastEpoch < oldest->second.lastEpoch) {
				oldest = it;
			}
		}
		if (oldest == gImageCache.end()) break;
		if (gImageCacheBytes >= oldest->second.approxBytes)
			gImageCacheBytes -= oldest->second.approxBytes;
		else
			gImageCacheBytes = 0;
		gImageCache.erase(oldest);
	}
}

struct WicSession {
	bool coTried;
	bool didInit;
	bool coFailed;
	IWICImagingFactory* factory;
	WicSession() : coTried(false), didInit(false), coFailed(false), factory(NULL) {}
	~WicSession() {
		if (factory) factory->Release();
		if (didInit) CoUninitialize();
	}
	bool ensure() {
		if (factory) return true;
		if (coFailed) return false;
		if (!coTried) {
			coTried = true;
			HRESULT hrInit = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
			if (hrInit == S_OK || hrInit == S_FALSE) {
				didInit = true;
			} else if (hrInit != RPC_E_CHANGED_MODE) {
				coFailed = true;
				return false;
			}
		}
		HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(&factory));
		if (FAILED(hr)) { factory = NULL; return false; }
		return true;
	}
};

static bool queryFileStamp(const std::string& path, uint64_t& outSize, uint64_t& outMtime) {
	WIN32_FILE_ATTRIBUTE_DATA fad;
	if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &fad)) return false;
	outSize = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
	outMtime = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)fad.ftLastWriteTime.dwLowDateTime;
	return true;
}

// Ultra-fast 24-byte PNG IHDR probe (no decoding) to learn square image resolution on main thread in ~5us.
static bool probePngDimensions(const std::string& path, int& outW, int& outH) {
	FILE* fp = NULL;
	if (fopen_s(&fp, path.c_str(), "rb") != 0 || !fp) return false;
	uint8_t hdr[24] = {};
	size_t n = fread(hdr, 1, sizeof(hdr), fp);
	fclose(fp);
	if (n < 24) return false;
	static const uint8_t kSig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
	if (memcmp(hdr, kSig, 8) != 0) return false;
	if (hdr[12] != 'I' || hdr[13] != 'H' || hdr[14] != 'D' || hdr[15] != 'R') return false;
	int w = ((int)hdr[16] << 24) | ((int)hdr[17] << 16) | ((int)hdr[18] << 8) | (int)hdr[19];
	int h = ((int)hdr[20] << 24) | ((int)hdr[21] << 16) | ((int)hdr[22] << 8) | (int)hdr[23];
	if (w < 4 || h < 4 || w > 2048 || h > 2048) return false;
	outW = w;
	outH = h;
	return true;
}

// Decode a PNG/BMP file into a standalone CachedImage via a caller-owned WicSession (thread-safe).
static bool decodeImageRgbaWic(WicSession& wic, const std::string& path, CachedImage& outImg) {
	uint64_t fSize = 0, fMtime = 0;
	if (!queryFileStamp(path, fSize, fMtime)) return false;
	if (!wic.ensure()) return false;

	int wlen = MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, NULL, 0);
	if (wlen <= 1) return false;
	std::wstring wpath((size_t)wlen, L'\0');
	MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, &wpath[0], wlen);

	IWICBitmapDecoder* decoder = NULL;
	IWICBitmapFrameDecode* frame = NULL;
	IWICFormatConverter* conv = NULL;
	CachedImage img;
	img.fileSize = fSize;
	img.mtime = fMtime;
	img.w = img.h = img.mipRes = 0;
	bool ok = false;

	HRESULT hr = wic.factory->CreateDecoderFromFilename(wpath.c_str(), NULL, GENERIC_READ,
		WICDecodeMetadataCacheOnDemand, &decoder);
	if (SUCCEEDED(hr) && decoder) {
		hr = decoder->GetFrame(0, &frame);
	}
	if (SUCCEEDED(hr) && frame) {
		UINT w = 0, h = 0;
		hr = frame->GetSize(&w, &h);
		if (SUCCEEDED(hr) && w >= 4 && h >= 4 && w <= 2048 && h <= 2048) {
			hr = wic.factory->CreateFormatConverter(&conv);
			if (SUCCEEDED(hr) && conv) {
				hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
					WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
				if (SUCCEEDED(hr)) {
					img.rgba.resize((size_t)w * (size_t)h * 4);
					hr = conv->CopyPixels(NULL, w * 4, (UINT)img.rgba.size(), img.rgba.data());
					if (SUCCEEDED(hr)) {
						img.w = (int)w;
						img.h = (int)h;
						ok = true;
					}
				}
			}
		}
	}

	if (conv) conv->Release();
	if (frame) frame->Release();
	if (decoder) decoder->Release();
	if (!ok) return false;

	outImg = std::move(img);
	return true;
}

// Background decode + linear-mipmap worker job (zero render-thread stalls on map load!).
struct AsyncDecodeJob {
	struct Req {
		std::string path;
		bool needLinearMips;
	};
	int targetRes;
	std::vector<Req> reqs;
	std::vector<CachedImage> results;
	std::vector<uint8_t> okFlags;
	volatile LONG cancel;
	volatile LONG done;
	HANDLE thread;
};

static DWORD WINAPI asyncDecodeWorker(LPVOID param) {
	AsyncDecodeJob* job = (AsyncDecodeJob*)param;
	WicSession wic;
	const int targetRes = job->targetRes;
	std::vector<uint8_t> resizeBuf;
	job->results.resize(job->reqs.size());
	job->okFlags.assign(job->reqs.size(), 0);
	for (size_t i = 0; i < job->reqs.size(); ++i) {
		if (InterlockedCompareExchange(&job->cancel, 0, 0) != 0) break;
		// Tribes has a 2 GB address space: out of memory, the rest stay undecoded (stock) instead of closing the game.
		try {
			CachedImage img;
			if (decodeImageRgbaWic(wic, job->reqs[i].path, img) && img.w == img.h) {
				if (InterlockedCompareExchange(&job->cancel, 0, 0) != 0) break;
				if (job->reqs[i].needLinearMips && targetRes >= 128) {
					if (img.w == targetRes && img.h == targetRes) {
						buildLinearSrgbMipChain(img.rgba.data(), targetRes, img.mips);
					} else {
						resizeBuf.resize((size_t)targetRes * (size_t)targetRes * 4);
						resizeRgbaBilinear(img.rgba.data(), img.w, img.h, resizeBuf.data(), targetRes, targetRes);
						buildLinearSrgbMipChain(resizeBuf.data(), targetRes, img.mips);
					}
					img.mipRes = targetRes;
				}
				job->results[i] = std::move(img);
				job->okFlags[i] = 1;
			}
		} catch (...) {
			job->results[i] = CachedImage();
			std::vector<uint8_t>().swap(resizeBuf);
			break;
		}
	}
	InterlockedExchange(&job->done, 1);
	return 0;
}

static bool isImageCachedAndFresh(const std::string& path, bool needMips, int targetRes) {
	auto it = gImageCache.find(path);
	if (it == gImageCache.end() || it->second.rgba.empty()) return false;
	if (needMips && (it->second.mipRes != targetRes || it->second.mips.empty())) return false;
	it->second.lastEpoch = gCacheEpoch;
	return true;
}

static std::string getPluginSubdir(const char* sub) {
	char path[MAX_PATH] = {};
	if (gDllModule && GetModuleFileNameA(gDllModule, path, MAX_PATH) > 0) {
		char* slash = strrchr(path, '\\');
		if (slash) {
			strcpy_s(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), sub);
			return std::string(path);
		}
	}
	return std::string("plugins\\") + sub;
}

static std::string getTextureOverrideDir() {
	return getPluginSubdir("TangerineTrees\\textures");
}

static std::string getDetailTextureDir() {
	return getPluginSubdir("TangerineTrees\\detail");
}

static void scanOverrideTextures(const std::string& dir, std::map<std::string, std::string>& outByStem) {
	outByStem.clear();
	std::string pattern = dir + "\\*.png";
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		std::string stem = lowerStemOf(fd.cFileName);
		if (!stem.empty()) {
			outByStem[stem] = dir + "\\" + fd.cFileName;
		}
	} while (FindNextFileA(h, &fd));
	FindClose(h);
}

// Decode Tribes 1.40 GFXBitmap (24-bit RGB or 32-bit RGBA, top-down mip 0 at +0x30) into RGBA8.
static bool extractGfxBitmapRgba(const char* gfxBmp, std::vector<uint8_t>& outRgba, int& outW, int& outH) {
	if (!gfxBmp) return false;
	const int w = *(const int*)(gfxBmp + 0x10);
	const int h = *(const int*)(gfxBmp + 0x14);
	const int stride = *(const int*)(gfxBmp + 0x18);
	const int bpp = *(const int*)(gfxBmp + 0x1c);
	const uint8_t* bits = *(const uint8_t* const*)(gfxBmp + 0x30);
	if (!bits || w < 4 || h < 4 || w > 2048 || h > 2048 || stride < w) return false;
	if (bpp != 24 && bpp != 32) return false;

	outW = w;
	outH = h;
	outRgba.resize((size_t)w * (size_t)h * 4);
	const int bytesPerPx = (bpp == 32) ? 4 : 3;
	for (int y = 0; y < h; ++y) {
		const uint8_t* srcRow = bits + (size_t)y * (size_t)stride * (size_t)bytesPerPx;
		uint8_t* dstRow = outRgba.data() + (size_t)y * (size_t)w * 4;
		if (bpp == 32) {
			memcpy(dstRow, srcRow, (size_t)w * 4);
		} else {
			for (int x = 0; x < w; ++x) {
				dstRow[x * 4 + 0] = srcRow[x * 3 + 0];
				dstRow[x * 4 + 1] = srcRow[x * 3 + 1];
				dstRow[x * 4 + 2] = srcRow[x * 3 + 2];
				dstRow[x * 4 + 3] = 255;
			}
		}
	}
	return true;
}

// Exact match to Tribes 1.40 0x00426720: 16-bit RGB444 terrain lightmap with low nibble | 0x0f.
static bool extractLightmapRgb(const char* lmBmp, std::vector<uint8_t>& outRgb, int& outW, int& outH) {
	if (!lmBmp) return false;
	const int w = *(const int*)(lmBmp + 0x10);
	const int h = *(const int*)(lmBmp + 0x14);
	const int bpp = *(const int*)(lmBmp + 0x1c);
	const uint16_t* bits = *(const uint16_t* const*)(lmBmp + 0x30);
	if (!bits || w != 256 || h != 256 || bpp != 16) return false;

	outW = w;
	outH = h;
	outRgb.resize((size_t)w * (size_t)h * 3);
	for (int i = 0; i < w * h; ++i) {
		const uint16_t px = bits[i];
		outRgb[i * 3 + 0] = (uint8_t)(((px >> 4) & 0xf0u) | 0x0fu);
		outRgb[i * 3 + 1] = (uint8_t)((px & 0xf0u) | 0x0fu);
		outRgb[i * 3 + 2] = (uint8_t)(((px << 4) & 0xf0u) | 0x0fu);
	}
	return true;
}

static inline void pushVertUnchecked(std::vector<DiagVert>& out, std::vector<uint16_t>* outIds,
	const float* verts, const float* hazeVals,
	uint16_t vIdx, float tier, float sqLevel) {
	const float* p = verts + (size_t)vIdx * 4;
	DiagVert dv;
	dv.x = p[0];
	dv.y = p[1];
	dv.z = p[2];
	dv.haze = hazeVals ? hazeVals[vIdx] : 1.0f;
	dv.tier = tier;
	dv.sqLevel = sqLevel;
	dv.nx = 0.0f;
	dv.ny = 0.0f;
	dv.nz = 1.0f;
	dv.occ = 1.0f;
	out.push_back(dv);
	if (outIds) outIds->push_back(vIdx);
}

// Atomic triangle push: guarantees out.size() % 3 == 0 so gl_VertexID % 3 & mesh alignment never skew.
static inline void pushTri(std::vector<DiagVert>& out, std::vector<uint16_t>* outIds,
	const float* verts, const float* hazeVals,
	uint16_t i0, uint16_t i1, uint16_t i2, int vertCount, float tier, float sqLevel) {
	if ((int)i0 >= vertCount || (int)i1 >= vertCount || (int)i2 >= vertCount) return;
	pushVertUnchecked(out, outIds, verts, hazeVals, i0, tier, sqLevel);
	pushVertUnchecked(out, outIds, verts, hazeVals, i1, tier, sqLevel);
	pushVertUnchecked(out, outIds, verts, hazeVals, i2, tier, sqLevel);
}

// Exact match to Tribes 1.40 0x00576fd0 (emitLevel0Square).
static void emitLevel0Square(const uint16_t* sq, const TerrainEdge* edges, int edgeCount,
	const float* verts, const float* hazeVals, int vertCount,
	float tier, std::vector<DiagVert>& out, std::vector<uint16_t>* outIds = NULL) {
	if (!sq || sq[0] >= (uint32_t)edgeCount || sq[2] >= (uint32_t)edgeCount) return;
	uint16_t v[4];
	v[0] = edges[sq[0]].v0;
	v[1] = edges[sq[0]].v1;
	v[3] = edges[sq[2]].v0;
	v[2] = edges[sq[2]].v1;
	const uint8_t sqFlags = *((const uint8_t*)sq + 0x0e);
	if (sqFlags & 1) {
		uint16_t tmp = v[0];
		v[0] = v[1];
		v[1] = v[2];
		v[2] = v[3];
		v[3] = tmp;
	}
	pushTri(out, outIds, verts, hazeVals, v[0], v[1], v[2], vertCount, tier, 0.0f);
	pushTri(out, outIds, verts, hazeVals, v[0], v[2], v[3], vertCount, tier, 0.0f);
}

// Exact match to Tribes 1.40 0x00577f40 (emitSubdividedSquare -> triangle fan).
static void emitSubdividedSquare(const uint16_t* sq, const TerrainEdge* edges, int edgeCount,
	const float* verts, const float* hazeVals, int vertCount,
	float tier, std::vector<DiagVert>& out, std::vector<uint16_t>* outIds = NULL) {
	if (!sq) return;
	uint16_t loopVerts[512];
	int loopCount = 0;
	const uint8_t sqLevelByte = *((const uint8_t*)sq + 0x0c);
	const uint8_t sqFlags = *((const uint8_t*)sq + 0x0e);
	const float sqLevel = (float)sqLevelByte;

	for (int c = 0; c < 4; ++c) {
		const int side = (sqFlags & 1) ? ((c + 1) & 3) : c;
		uint32_t stack[64];
		int sp = 0;
		uint32_t eIdx = sq[side];
		int guard = 0;

		while (guard++ < 512) {
			if (eIdx >= (uint32_t)edgeCount) break;
			const TerrainEdge& e = edges[eIdx];
			if (e.midV > 0xfffdu) {
				const uint16_t vIdx = (side < 2) ? e.v0 : e.v1;
				if (loopCount < 512) loopVerts[loopCount++] = vIdx;
				if (sp == 0) break;
				eIdx = stack[--sp];
			} else {
				const uint32_t child = e.childEdge;
				if (sp >= 64) break;
				if (side < 2) {
					stack[sp++] = child + 1;
					eIdx = child;
				} else {
					stack[sp++] = child;
					eIdx = child + 1;
				}
			}
		}
	}

	if (loopCount < 3) return;
	for (int k = 1; k + 1 < loopCount; ++k) {
		pushTri(out, outIds, verts, hazeVals, loopVerts[0], loopVerts[k], loopVerts[k + 1], vertCount, tier, sqLevel);
	}
}

static inline void pushTriIdx(std::vector<uint16_t>& indices,
	uint16_t i0, uint16_t i1, uint16_t i2, int vertCount) {
	if ((int)i0 >= vertCount || (int)i1 >= vertCount || (int)i2 >= vertCount) return;
	indices.push_back(i0);
	indices.push_back(i1);
	indices.push_back(i2);
}

// A level-0 square's two triangles written at out, skipping one whose vertex is out of range. Returns 0, 3 or 6.
static inline int emitLevel0SquareTo(const uint16_t* sq, const TerrainEdge* edges, int edgeCount,
	int vertCount, uint16_t* out) {
	if (!sq || sq[0] >= (uint32_t)edgeCount || sq[2] >= (uint32_t)edgeCount) return 0;
	uint16_t v[4];
	v[0] = edges[sq[0]].v0;
	v[1] = edges[sq[0]].v1;
	v[3] = edges[sq[2]].v0;
	v[2] = edges[sq[2]].v1;
	const uint8_t sqFlags = *((const uint8_t*)sq + 0x0e);
	if (sqFlags & 1) {
		uint16_t tmp = v[0];
		v[0] = v[1]; v[1] = v[2]; v[2] = v[3]; v[3] = tmp;
	}
	int n = 0;
	if ((int)v[0] < vertCount && (int)v[1] < vertCount && (int)v[2] < vertCount) {
		out[0] = v[0]; out[1] = v[1]; out[2] = v[2];
		n = 3;
	}
	if ((int)v[0] < vertCount && (int)v[2] < vertCount && (int)v[3] < vertCount) {
		out[n] = v[0]; out[n + 1] = v[2]; out[n + 2] = v[3];
		n += 3;
	}
	return n;
}

// Appends n level-0 squares, sizing the list once instead of growing it per triangle.
static void emitLevel0ListIdx(const uint16_t* const* list, int n, const TerrainEdge* edges, int edgeCount,
	int vertCount, std::vector<uint16_t>& indices) {
	const size_t base = indices.size();
	indices.resize(base + (size_t)n * 6);
	uint16_t* out = indices.data() + base;
	for (int s = 0; s < n; ++s) out += emitLevel0SquareTo(list[s], edges, edgeCount, vertCount, out);
	indices.resize((size_t)(out - indices.data()));
}

static void emitSubdividedSquareIdx(const uint16_t* sq, const TerrainEdge* edges, int edgeCount,
	int vertCount, std::vector<uint16_t>& indices) {
	if (!sq) return;
	uint16_t loopVerts[512];
	int loopCount = 0;
	const uint8_t sqFlags = *((const uint8_t*)sq + 0x0e);
	for (int c = 0; c < 4; ++c) {
		const int side = (sqFlags & 1) ? ((c + 1) & 3) : c;
		uint32_t stack[64];
		int sp = 0;
		uint32_t eIdx = sq[side];
		int guard = 0;
		while (guard++ < 512) {
			if (eIdx >= (uint32_t)edgeCount) break;
			const TerrainEdge& e = edges[eIdx];
			if (e.midV > 0xfffdu) {
				const uint16_t vIdx = (side < 2) ? e.v0 : e.v1;
				if (loopCount < 512) loopVerts[loopCount++] = vIdx;
				if (sp == 0) break;
				eIdx = stack[--sp];
			} else {
				const uint32_t child = e.childEdge;
				if (sp >= 64) break;
				if (side < 2) { stack[sp++] = child + 1; eIdx = child; }
				else { stack[sp++] = child; eIdx = child + 1; }
			}
		}
	}
	if (loopCount < 3) return;
	for (int k = 1; k + 1 < loopCount; ++k) {
		pushTriIdx(indices, loopVerts[0], loopVerts[k], loopVerts[k + 1], vertCount);
	}
}

static inline float fastHorizLen(float dx, float dy, float minLen) {
	float len;
	if (dx == 0.0f) len = fabsf(dy);
	else if (dy == 0.0f) len = fabsf(dx);
	else len = sqrtf(dx * dx + dy * dy);
	return len > minLen ? len : minLen;
}

// One triangle's share of its corners' sums [face normal xyz, slopes to the other two corners, count].
// a, b and c point at x, y, z.
static inline void addTriangle(const float* a, const float* b, const float* c, float* p0, float* p1, float* p2,
	float minLen) {
	const float e1x = b[0] - a[0], e1y = b[1] - a[1], e1z = b[2] - a[2];
	const float e2x = c[0] - a[0], e2y = c[1] - a[1], e2z = c[2] - a[2];
	const float e3x = c[0] - b[0], e3y = c[1] - b[1], e3z = c[2] - b[2];
	float fnx = e1y * e2z - e1z * e2y;
	float fny = e1z * e2x - e1x * e2z;
	float fnz = e1x * e2y - e1y * e2x;
	if (fnz < 0.0f) { fnx = -fnx; fny = -fny; fnz = -fnz; }

	const float sAB = e1z / fastHorizLen(e1x, e1y, minLen);
	const float sAC = e2z / fastHorizLen(e2x, e2y, minLen);
	const float sBC = e3z / fastHorizLen(e3x, e3y, minLen);

	p0[0] += fnx; p0[1] += fny; p0[2] += fnz; p0[3] += sAB + sAC; p0[4] += 2.0f;
	p1[0] += fnx; p1[1] += fny; p1[2] += fnz; p1[3] += -sAB + sBC; p1[4] += 2.0f;
	p2[0] += fnx; p2[1] += fny; p2[2] += fnz; p2[3] += -sAC - sBC; p2[4] += 2.0f;
}

// Unit normal and concavity occlusion from one vertex's sums.
static inline void finishVertex(const float* p, float* n, float* occOut) {
	const float len2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
	if (len2 > 1e-10f) {
		const float inv = 1.0f / sqrtf(len2);
		n[0] = p[0] * inv; n[1] = p[1] * inv; n[2] = p[2] * inv;
	} else {
		n[0] = 0.0f; n[1] = 0.0f; n[2] = 1.0f;
	}
	float occ = 1.0f;
	if (p[4] > 0.5f) {
		occ = 1.0f - (p[3] / p[4]) * 0.45f;
		if (occ < 0.78f) occ = 0.78f;
		if (occ > 1.07f) occ = 1.07f;
	}
	*occOut = occ;
}

// Indexed smooth normal + concavity computation directly into unique-vertex buffer (zero scatter pass).
static void computeSmoothNormalsIndexed(std::vector<DiagVert>& uVerts, const std::vector<uint16_t>& indices,
	int vertCount, float squareSize, std::vector<float>& accum) {
	if (indices.empty() || vertCount <= 0 || (int)uVerts.size() < vertCount) return;
	accum.assign((size_t)vertCount * 5, 0.0f);
	const float minLen = (std::max)(squareSize, 1.0f);
	const size_t n = indices.size();
	for (size_t i = 0; i + 2 < n; i += 3) {
		const uint16_t i0 = indices[i], i1 = indices[i + 1], i2 = indices[i + 2];
		addTriangle(&uVerts[i0].x, &uVerts[i1].x, &uVerts[i2].x,
			&accum[(size_t)i0 * 5], &accum[(size_t)i1 * 5], &accum[(size_t)i2 * 5], minLen);
	}
	for (int v = 0; v < vertCount; ++v) {
		DiagVert& dst = uVerts[v];
		finishVertex(&accum[(size_t)v * 5], &dst.nx, &dst.occ);
	}
}

// The same normals and concavity for every grid point of the full-detail mesh, once per map, so the terrain pass
// need not rebuild them each frame. Full-detail squares alternate their diagonal in a checkerboard
// (TerrainBlock::buildGridMap). h: the block's 257x257 heights. out: 256x256 RGBA (normal, concavity); the grid
// wraps at 256 like the lightmap.
static void buildMapNormals(const float* h, float squareSize, bool yMajor, bool evenMain, std::vector<float>& out) {
	std::vector<float> acc(256 * 256 * 5, 0.0f);
	const float minLen = (std::max)(squareSize, 1.0f);
	const int cx[4] = { 0, 1, 1, 0 }, cy[4] = { 0, 0, 1, 1 }; // corners anticlockwise
	for (int y = 0; y < 256; ++y)
		for (int x = 0; x < 256; ++x) {
			// Diagonal from corner 0 to 2 when main, else 1 to 3.
			const int s = ((((x + y) & 1) == 0) == evenMain) ? 0 : 1;
			float p[4][3];
			float* sum[4];
			for (int i = 0; i < 4; ++i) {
				const int gx = x + cx[i], gy = y + cy[i];
				p[i][0] = (float)gx * squareSize;
				p[i][1] = (float)gy * squareSize;
				p[i][2] = yMajor ? h[gy * 257 + gx] : h[gx * 257 + gy];
				sum[i] = &acc[(size_t)(((gy & 255) << 8) | (gx & 255)) * 5];
			}
			const int a = s, b = (s + 1) & 3, c = (s + 2) & 3, d = (s + 3) & 3;
			addTriangle(p[a], p[b], p[c], sum[a], sum[b], sum[c], minLen);
			addTriangle(p[a], p[c], p[d], sum[a], sum[c], sum[d], minLen);
		}
	out.resize(256 * 256 * 4);
	for (int i = 0; i < 256 * 256; ++i) finishVertex(&acc[(size_t)i * 5], &out[(size_t)i * 4], &out[(size_t)i * 4 + 3]);
}

// Compute smooth area-weighted classic heightfield vertex normals AND scale-invariant macro
// terrain concavity/ridge occlusion directly from the exact emitted TerrainRenderState mesh.
static void computeSmoothNormals(std::vector<DiagVert>& verts, const std::vector<uint16_t>& ids,
	int vertCount, float squareSize, std::vector<float>& accum) {
	if (verts.empty() || ids.size() != verts.size() || vertCount <= 0) return;
	// Pack 5 floats per vertex: [nx, ny, nz, slopeConcavitySum, neighborCount]
	accum.assign((size_t)vertCount * 5, 0.0f);

	const float minLen = (std::max)(squareSize, 1.0f);
	const size_t n = verts.size();
	for (size_t i = 0; i + 2 < n; i += 3) {
		const DiagVert& a = verts[i];
		const DiagVert& b = verts[i + 1];
		const DiagVert& c = verts[i + 2];
		const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
		const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
		const float e3x = c.x - b.x, e3y = c.y - b.y, e3z = c.z - b.z;
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		if (fnz < 0.0f) { fnx = -fnx; fny = -fny; fnz = -fnz; }

		// Normalize vertical delta by horizontal edge length so concavity is identical across L0, Mid & Far LODs!
		const float sAB = e1z / fastHorizLen(e1x, e1y, minLen);
		const float sAC = e2z / fastHorizLen(e2x, e2y, minLen);
		const float sBC = e3z / fastHorizLen(e3x, e3y, minLen);

		const uint16_t i0 = ids[i], i1 = ids[i + 1], i2 = ids[i + 2];
		if ((int)i0 < vertCount) {
			float* p = &accum[(size_t)i0 * 5];
			p[0] += fnx; p[1] += fny; p[2] += fnz;
			p[3] += sAB + sAC; p[4] += 2.0f;
		}
		if ((int)i1 < vertCount) {
			float* p = &accum[(size_t)i1 * 5];
			p[0] += fnx; p[1] += fny; p[2] += fnz;
			p[3] += -sAB + sBC; p[4] += 2.0f;
		}
		if ((int)i2 < vertCount) {
			float* p = &accum[(size_t)i2 * 5];
			p[0] += fnx; p[1] += fny; p[2] += fnz;
			p[3] += -sAC - sBC; p[4] += 2.0f;
		}
	}

	for (int v = 0; v < vertCount; ++v) {
		float* p = &accum[(size_t)v * 5];
		const float len2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
		if (len2 > 1e-10f) {
			const float inv = 1.0f / sqrtf(len2);
			p[0] *= inv; p[1] *= inv; p[2] *= inv;
		} else {
			p[0] = 0.0f; p[1] = 0.0f; p[2] = 1.0f;
		}
		// Scale-invariant concavity: positive in valley troughs (neighbors higher), negative on ridge crests
		float occ = 1.0f;
		if (p[4] > 0.5f) {
			const float conc = p[3] / p[4];
			occ = 1.0f - conc * 0.45f;
			if (occ < 0.78f) occ = 0.78f;
			if (occ > 1.07f) occ = 1.07f;
		}
		p[3] = occ;
	}

	for (size_t i = 0; i < n; ++i) {
		const uint16_t id = ids[i];
		if ((int)id < vertCount) {
			const float* p = &accum[(size_t)id * 5];
			verts[i].nx = p[0];
			verts[i].ny = p[1];
			verts[i].nz = p[2];
			verts[i].occ = p[3];
		}
	}
}

// ---------------------------------------------------------------------------------------
// GLSL 330 compatibility unified diagnostic + Mode 5 Remaster shader.

static const char* TERRAIN_VERT_SRC =
"#version 330 compatibility\n"
"layout(location = 0) in vec3 aPos;\n"
"layout(location = 1) in float aHaze;\n"
"layout(location = 2) in float aTier;\n"
"layout(location = 3) in float aSqLevel;\n"
"layout(location = 4) in vec3 aNormal;\n"
"layout(location = 5) in float aOcc;\n"
"out vec3 vLocalPos;\n"
"out float vHaze;\n"
"out float vTier;\n"
"out float vSqLevel;\n"
"out vec3 vNormal;\n"
"out float vOcc;\n"
"out vec3 vViewDirLocal;\n"
"out vec3 vViewPos;\n"
"out float vViewDist;\n"
"out vec3 vBary;\n"
"uniform sampler2D uMapNormals;\n"      // unit 8: 256x256 RGBA32F per-map normal (xyz) + concavity (w)
"uniform int uHasMapNormals;\n"
"uniform float uSquareSize;\n"
"void main() {\n"
"    vLocalPos = aPos;\n"
"    vHaze = aHaze;\n"
"    vTier = aTier;\n"
"    vSqLevel = aSqLevel;\n"
"    vNormal = aNormal;\n"
"    vOcc = aOcc;\n"
"    if (uHasMapNormals != 0) {\n"
"        vec4 nm = texelFetch(uMapNormals, ivec2(floor(aPos.xy / max(uSquareSize, 0.001) + 0.5)) & 255, 0);\n"
"        vNormal = nm.xyz;\n"
"        vOcc = nm.w;\n"
"    }\n"
"    vec3 viewPos = (gl_ModelViewMatrix * vec4(aPos, 1.0)).xyz;\n"
"    vViewPos = viewPos;\n"
"    vViewDist = length(viewPos);\n"
"    vec3 vView = -viewPos;\n"
"    mat3 mv3 = mat3(gl_ModelViewMatrix);\n"
"    vViewDirLocal = vec3(dot(mv3[0], vView), dot(mv3[1], vView), dot(mv3[2], vView));\n"
"    int vid = gl_VertexID % 3;\n"
"    vBary = (vid == 0) ? vec3(1.0, 0.0, 0.0) : ((vid == 1) ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0));\n"
"    gl_Position = gl_ModelViewProjectionMatrix * vec4(aPos, 1.0);\n"
"}\n";

static const char* TERRAIN_FRAG_SRC =
"#version 330 compatibility\n"
"uniform sampler2D uMatMap;\n"          // unit 0: 256x256 RGB8 (R=flags, G=matIdx, B=denseSlice)
"uniform sampler2D uPhysLut;\n"         // unit 1: 256x1 RGBA8 (R=fType, G=elast/2, B=frict/2.5, A=tileClass)
"uniform sampler2DArray uTileArray;\n"  // unit 2: NxNxC RGBA8 trilinear+aniso clamped albedo array
"uniform sampler2D uLightMap;\n"        // unit 3: 256x256 RGB8 stock baked terrain lightmap (GL_REPEAT)
"uniform sampler2DArray uNormalArray;\n"// unit 4: NxNxC RGBA8 (R=nx, G=ny, B=roughness, A=microAO)
"uniform sampler2DArray uDetailArray;\n"// unit 5: 512x512x6 RGBA8 world-space micro-detail (grass,sand,path,conc,snow,ice)
"uniform sampler2D uSkyTex;\n"          // unit 6: 256x128 mipmapped live rendered sky snapshot (stock or MarmaladeSkies)
"uniform int uMode;\n"                  // 1=PhysMat, 2=Elasticity, 3=LODTier, 4=Orient/Trans, 5=Remaster
"uniform int uHasTileArray;\n"
"uniform int uHasNormalArray;\n"
"uniform int uHasDetailArray;\n"
"uniform int uHasSkyTex;\n"
"uniform int uTileSliceCount;\n"
"uniform float uSquareSize;\n"
"uniform float uAlpha;\n"
"uniform int uShowGrid;\n"
"uniform vec3 uHazeColor;\n"
"uniform float uDetailStrength;\n"
"uniform float uNormalStrength;\n"
"uniform float uLightingStrength;\n"
"uniform vec3 uSunDir;\n"
"uniform vec2 uViewportOrigin;\n"
"uniform vec2 uViewportSize;\n"
"uniform float uSkyBlend;\n"
"uniform int uSkyClamp;\n"
"uniform float uAtmoFog;\n"
"uniform float uHazeDist;\n"
"uniform float uVisDist;\n"
"uniform float uOcclusionStrength;\n"
"uniform float uSkyAmbient;\n"
"uniform float uFacetStrength;\n"
"uniform float uEdgeStrength;\n"
"uniform float uPolyGridStrength;\n"
"uniform float uPicmip;\n"
"uniform float uSaturation;\n"
"uniform float uShadowLift;\n"
"uniform float uStockSky;\n"           // 1 = the sky below the horizon is the map's flat haze colour (stock skies)
"uniform int uMist;\n"                 // 1 = haze bank behind the terrain (drawMist)
"uniform vec2 uMistFade;\n"            // heights above the camera, at uVisDist, where the bank starts and finishes thinning
"uniform sampler2D uSceneTex;\n"       // what is behind the terrain: sky + haze bank (unit 7), or just the sky (unit 6)
"in vec3 vLocalPos;\n"
"in float vHaze;\n"
"in float vTier;\n"
"in float vSqLevel;\n"
"in vec3 vNormal;\n"
"in float vOcc;\n"
"in vec3 vViewDirLocal;\n"
"in vec3 vViewPos;\n"
"in float vViewDist;\n"
"in vec3 vBary;\n"
"out vec4 fragColor;\n"
"\n"
"// Exact top-down GFXBitmap UV mapping verified against Tribes 1.40 0x00576a40 for all 8 orientations.\n"
"vec2 authoredTileUv(vec2 cellUv, int orient) {\n"
"    float u = cellUv.x;\n"
"    float v = 1.0 - cellUv.y;\n"
"    if ((orient & 1) != 0) { float t = u; u = v; v = 1.0 - t; }\n"
"    if ((orient & 4) != 0) { v = 1.0 - v; }\n"
"    if ((orient & 2) != 0) { u = 1.0 - u; }\n"
"    return vec2(u, v);\n"
"}\n"
"\n"
"// Continuous derivative transform matching authoredTileUv (eliminates cell-border mip spikes).\n"
"vec2 authoredTileGrad(vec2 dGrid, int orient) {\n"
"    float du = dGrid.x;\n"
"    float dv = -dGrid.y;\n"
"    if ((orient & 1) != 0) { float t = du; du = dv; dv = -t; }\n"
"    if ((orient & 4) != 0) { dv = -dv; }\n"
"    if ((orient & 2) != 0) { du = -du; }\n"
"    return vec2(du, dv);\n"
"}\n"
"\n"
"vec3 physTypeColor(int fType) {\n"
"    if (fType == 13) return vec3(0.20, 0.72, 0.28); // SoftEarth (0.60)\n"
"    if (fType == 10) return vec3(0.95, 0.70, 0.14); // Sand (0.20)\n"
"    if (fType == 14) return vec3(0.92, 0.20, 0.62); // PackedEarth (0.90)\n"
"    if (fType == 1)  return vec3(0.18, 0.82, 0.90); // Concrete (0.80)\n"
"    if (fType == 12) return vec3(0.32, 0.48, 0.88); // Stone (1.30)\n"
"    if (fType == 8)  return vec3(0.90, 0.94, 0.98); // Snow (0.40)\n"
"    if (fType == 9)  return vec3(0.55, 0.90, 1.00); // Ice (1.20)\n"
"    if (fType == 11) return vec3(0.55, 0.34, 0.18); // Mud (0.20)\n"
"    return vec3(0.68, 0.35, 0.90);\n"
"}\n"
"\n"
"vec3 elasticityColor(float e) {\n"
"    float t = clamp((e - 0.15) / 0.85, 0.0, 1.0);\n"
"    vec3 c0 = vec3(0.12, 0.32, 0.92);\n"
"    vec3 c1 = vec3(0.18, 0.80, 0.38);\n"
"    vec3 c2 = vec3(0.98, 0.82, 0.14);\n"
"    vec3 c3 = vec3(0.96, 0.20, 0.18);\n"
"    if (t < 0.45) return mix(c0, c1, t / 0.45);\n"
"    if (t < 0.75) return mix(c1, c2, (t - 0.45) / 0.30);\n"
"    return mix(c2, c3, (t - 0.75) / 0.25);\n"
"}\n"
"\n"
"// Smooth per-pixel archetype weights (grass, sand, path, concrete) for world-space micro-detail.\n"
"vec4 classifyDetailWeights(vec3 alb, int fType, int tileClass) {\n"
"    float cmax = max(alb.r, max(alb.g, alb.b));\n"
"    float cmin = min(alb.r, min(alb.g, alb.b));\n"
"    float chroma = cmax - cmin;\n"
"    float wConc = (1.0 - smoothstep(0.055, 0.135, chroma)) * (fType == 1 || fType == 12 || chroma < 0.07 ? 1.0 : 0.0);\n"
"    float rg = alb.r - alb.g;\n"
"    float rb = alb.r - alb.b;\n"
"    float nonGreenWarm = smoothstep(0.025, 0.065, rg) * smoothstep(0.04, 0.10, rb);\n"
"    float warmEarth = smoothstep(0.08, 0.20, rg + (alb.b - 0.28) * 0.35);\n"
"    if (fType == 1 || fType == 10 || fType == 11 || fType == 12 || fType == 13 || fType == 14) {\n"
"        warmEarth = max(warmEarth, nonGreenWarm);\n"
"    }\n"
"    if (fType == 12) {\n"
"        // Stone / desert canyon bedrock & alpine scree: mineral grain, never grass blades.\n"
"        wConc = max(wConc, 0.55 * nonGreenWarm);\n"
"    }\n"
"    float isPathHue = smoothstep(0.16, 0.26, rg) * smoothstep(0.28, 0.38, rb);\n"
"    float pathBias = (tileClass == 2 || fType == 14 || fType == 12) ? 1.0 : 0.0;\n"
"    float wPath = warmEarth * max(isPathHue, pathBias * smoothstep(0.04, 0.14, rg));\n"
"    float wSand = max(warmEarth - wPath, 0.0);\n"
"    float wGrass = max(1.0 - warmEarth, 0.0);\n"
"    vec4 w = vec4(wGrass, wSand, wPath, 0.0) * (1.0 - wConc) + vec4(0.0, 0.0, 0.0, wConc);\n"
"    float s = w.x + w.y + w.z + w.w;\n"
"    return (s > 1e-4) ? (w / s) : vec4(1.0, 0.0, 0.0, 0.0);\n"
"}\n"
"\n"
"// Sample one terrain cell's albedo + world-XY normal/roughness/AO with seamless extrapolation\n"
"// across natural-terrain 8m cell borders (periodic wrap on base tiles, mirror on transition tiles).\n"
"void sampleCellPbr(ivec2 cCell, vec2 cLocalUv, vec2 dGridX, vec2 dGridY, bool wantNrm, bool isNeighbor,\n"
"                   out vec3 outAlb, out vec2 outNrmXY, out float outRough, out float outAO, out bool outNatural) {\n"
"    vec4 mm = texelFetch(uMatMap, cCell & 255, 0);\n"
"    int cOrient = int(floor(mm.r * 255.0 + 0.5)) & 7;\n"
"    int cMatIdx = int(floor(mm.g * 255.0 + 0.5));\n"
"    int cSlice = clamp(int(floor(mm.b * 255.0 + 0.5)), 0, max(uTileSliceCount - 1, 0));\n"
"    vec4 lut = texelFetch(uPhysLut, ivec2(cMatIdx, 0), 0);\n"
"    int cFType = int(floor(lut.r * 255.0 + 0.5));\n"
"    int cClass = int(floor(lut.a * 255.0 + 0.5));\n"
"    outNatural = (cClass <= 1 && cFType != 1);\n"
"    vec2 rawUv = authoredTileUv(cLocalUv, cOrient);\n"
"    vec2 uv = rawUv;\n"
"    vec2 nFlip = vec2(1.0);\n"
"    if (isNeighbor) {\n"
"        if (cClass == 0) {\n"
"            uv = fract(rawUv);\n"
"        } else {\n"
"            uv = vec2(1.0) - abs(vec2(1.0) - mod(rawUv, 2.0));\n"
"            if (rawUv.x < 0.0 || rawUv.x > 1.0) nFlip.x = -1.0;\n"
"            if (rawUv.y < 0.0 || rawUv.y > 1.0) nFlip.y = -1.0;\n"
"        }\n"
"    }\n"
"    vec2 duvX = authoredTileGrad(dGridX, cOrient);\n"
"    vec2 duvY = authoredTileGrad(dGridY, cOrient);\n"
"    vec2 sDuvX = duvX;\n"
"    vec2 sDuvY = duvY;\n"
"    if (uPicmip > 0.001) {\n"
"        float tileTexW = max(float(textureSize(uTileArray, 0).x), 1.0);\n"
"        float minStep = exp2(clamp(uPicmip, 0.0, 9.0)) / tileTexW;\n"
"        float lenX = length(sDuvX);\n"
"        float lenY = length(sDuvY);\n"
"        if (lenX < minStep) sDuvX = (lenX > 1e-6) ? (sDuvX * (minStep / lenX)) : vec2(minStep, 0.0);\n"
"        if (lenY < minStep) sDuvY = (lenY > 1e-6) ? (sDuvY * (minStep / lenY)) : vec2(0.0, minStep);\n"
"    }\n"
"    outAlb = textureGrad(uTileArray, vec3(uv, float(cSlice)), sDuvX, sDuvY).rgb;\n"
"    outNrmXY = vec2(0.0);\n"
"    outRough = 0.86;\n"
"    outAO = 0.94;\n"
"    if (wantNrm && uHasNormalArray != 0) {\n"
"        vec4 ns = textureGrad(uNormalArray, vec3(uv, float(cSlice)), duvX, duvY);\n"
"        vec2 nTex = (ns.rg * 2.0 - 1.0) * nFlip;\n"
"        vec2 jX = authoredTileGrad(vec2(1.0, 0.0), cOrient);\n"
"        vec2 jY = authoredTileGrad(vec2(0.0, 1.0), cOrient);\n"
"        outNrmXY = vec2(dot(nTex, jX), dot(nTex, jY));\n"
"        outRough = ns.b;\n"
"        outAO = ns.a;\n"
"    }\n"
"}\n"
"\n"
"void main() {\n"
"    vec2 grid = vLocalPos.xy / max(uSquareSize, 0.001);\n"
"    vec2 dGridX = dFdx(grid);\n"
"    vec2 dGridY = dFdy(grid);\n"
"    ivec2 cell = ivec2(floor(grid)) & 255;\n"
"    vec2 cellUv = fract(grid);\n"
"\n"
"    vec4 mm = texelFetch(uMatMap, cell, 0);\n"
"    int flags = int(floor(mm.r * 255.0 + 0.5));\n"
"    int matIdx = int(floor(mm.g * 255.0 + 0.5));\n"
"    int denseSlice = int(floor(mm.b * 255.0 + 0.5));\n"
"    int orient = flags & 7;\n"
"\n"
"    vec4 lut = texelFetch(uPhysLut, ivec2(matIdx, 0), 0);\n"
"    int fType = int(floor(lut.r * 255.0 + 0.5));\n"
"    float elasticity = lut.g * 2.0;\n"
"    int tileClass = int(floor(lut.a * 255.0 + 0.5));\n"
"\n"
"    // Mode 5: Remaster Pipeline (Step 2 Albedo + Step 3 World Detail + Step 4 Normals/Roughness/Lighting)\n"
"    if (uMode == 5) {\n"
"        if (uHasTileArray == 0 || uTileSliceCount <= 0) discard;\n"
"        // The haze bank (uMist) is drawn in the fog colour alone: skip the surface it never shows.\n"
"        vec3 col = vec3(0.0);\n"
"        if (uMist == 0) {\n"
"        bool wantNrm = (uNormalStrength > 0.001 || uLightingStrength > 0.001) && (uHasNormalArray != 0);\n"
"        vec3 albedo;\n"
"        vec2 baseNrmXY;\n"
"        float baseRough;\n"
"        float baseAO;\n"
"        bool nat00;\n"
"        sampleCellPbr(cell, cellUv, dGridX, dGridY, wantNrm, false, albedo, baseNrmXY, baseRough, baseAO, nat00);\n"
"\n"
"        // C1 cross-cell natural-terrain seam feathering across 8m square borders & 4-tile corners:\n"
"        // Eliminates close-up 1st-person rotation/variant seams on high-relief rock/clay/grass while\n"
"        // keeping roads, concrete pads, logos, and tile interiors 100% razor-sharp & untouched.\n"
"        // Fast-path skips anisotropic neighbor fetches whenever an identical seamless base tile borders itself.\n"
"        // Picmip flattens each tile towards one colour, so there is no texture seam left to hide and the\n"
"        // blend only smears grass into dirt across every border near the camera. Fade it out with picmip.\n"
"        float featherAmt = 1.0 - smoothstep(2.0, 6.0, uPicmip);\n"
"        if (nat00 && vViewDist < 70.0 && featherAmt > 0.001) {\n"
"            const float B = 0.12;\n"
"            float dx = min(cellUv.x, 1.0 - cellUv.x);\n"
"            float dy = min(cellUv.y, 1.0 - cellUv.y);\n"
"            float bx = (dx < B) ? (0.5 * featherAmt * (1.0 - smoothstep(0.0, B, dx))) : 0.0;\n"
"            float by = (dy < B) ? (0.5 * featherAmt * (1.0 - smoothstep(0.0, B, dy))) : 0.0;\n"
"            if (bx > 0.001 || by > 0.001) {\n"
"                int sx = (cellUv.x < 0.5) ? -1 : 1;\n"
"                int sy = (cellUv.y < 0.5) ? -1 : 1;\n"
"                bool wantNbrNrm = wantNrm && (vViewDist < 55.0);\n"
"                float wSelf = (1.0 - bx) * (1.0 - by);\n"
"                vec3 accAlb = vec3(0.0);\n"
"                vec2 accNrm = vec2(0.0);\n"
"                float accRough = 0.0;\n"
"                float accAO = 0.0;\n"
"                float wNbr = 0.0;\n"
"                if (bx > 0.001) {\n"
"                    ivec2 nc = cell + ivec2(sx, 0);\n"
"                    vec4 nmm = texelFetch(uMatMap, nc & 255, 0);\n"
"                    int nOrient = int(floor(nmm.r * 255.0 + 0.5)) & 7;\n"
"                    int nMatIdx = int(floor(nmm.g * 255.0 + 0.5));\n"
"                    if (tileClass == 0 && nMatIdx == matIdx && nOrient == orient) {\n"
"                        wSelf += bx * (1.0 - by);\n"
"                    } else {\n"
"                        vec3 a10; vec2 n10; float r10, o10; bool nat10;\n"
"                        sampleCellPbr(nc, cellUv - vec2(float(sx), 0.0), dGridX, dGridY, wantNbrNrm, true, a10, n10, r10, o10, nat10);\n"
"                        if (nat10) {\n"
"                            float sim = 1.0 - smoothstep(0.18, 0.40, length(a10 - albedo));\n"
"                            float w10 = bx * (1.0 - by) * sim;\n"
"                            accAlb += a10 * w10; accNrm += n10 * w10; accRough += r10 * w10; accAO += o10 * w10; wNbr += w10;\n"
"                        }\n"
"                    }\n"
"                }\n"
"                if (by > 0.001) {\n"
"                    ivec2 nc = cell + ivec2(0, sy);\n"
"                    vec4 nmm = texelFetch(uMatMap, nc & 255, 0);\n"
"                    int nOrient = int(floor(nmm.r * 255.0 + 0.5)) & 7;\n"
"                    int nMatIdx = int(floor(nmm.g * 255.0 + 0.5));\n"
"                    if (tileClass == 0 && nMatIdx == matIdx && nOrient == orient) {\n"
"                        wSelf += (1.0 - bx) * by;\n"
"                    } else {\n"
"                        vec3 a01; vec2 n01; float r01, o01; bool nat01;\n"
"                        sampleCellPbr(nc, cellUv - vec2(0.0, float(sy)), dGridX, dGridY, wantNbrNrm, true, a01, n01, r01, o01, nat01);\n"
"                        if (nat01) {\n"
"                            float sim = 1.0 - smoothstep(0.18, 0.40, length(a01 - albedo));\n"
"                            float w01 = (1.0 - bx) * by * sim;\n"
"                            accAlb += a01 * w01; accNrm += n01 * w01; accRough += r01 * w01; accAO += o01 * w01; wNbr += w01;\n"
"                        }\n"
"                    }\n"
"                }\n"
"                if (bx > 0.001 && by > 0.001) {\n"
"                    ivec2 nc = cell + ivec2(sx, sy);\n"
"                    vec4 nmm = texelFetch(uMatMap, nc & 255, 0);\n"
"                    int nOrient = int(floor(nmm.r * 255.0 + 0.5)) & 7;\n"
"                    int nMatIdx = int(floor(nmm.g * 255.0 + 0.5));\n"
"                    if (tileClass == 0 && nMatIdx == matIdx && nOrient == orient) {\n"
"                        wSelf += bx * by;\n"
"                    } else {\n"
"                        vec3 a11; vec2 n11; float r11, o11; bool nat11;\n"
"                        sampleCellPbr(nc, cellUv - vec2(float(sx), float(sy)), dGridX, dGridY, wantNbrNrm, true, a11, n11, r11, o11, nat11);\n"
"                        if (nat11) {\n"
"                            float sim = 1.0 - smoothstep(0.18, 0.40, length(a11 - albedo));\n"
"                            float w11 = bx * by * sim;\n"
"                            accAlb += a11 * w11; accNrm += n11 * w11; accRough += r11 * w11; accAO += o11 * w11; wNbr += w11;\n"
"                        }\n"
"                    }\n"
"                }\n"
"                if (wNbr > 1e-5) {\n"
"                    float invW = 1.0 / max(wSelf + wNbr, 1e-4);\n"
"                    albedo = (albedo * wSelf + accAlb) * invW;\n"
"                    baseNrmXY = (baseNrmXY * wSelf + accNrm) * invW;\n"
"                    baseRough = (baseRough * wSelf + accRough) * invW;\n"
"                    baseAO = (baseAO * wSelf + accAO) * invW;\n"
"                }\n"
"            }\n"
"        }\n"
"        // Exact Tribes 1.40 lightmap UV (0x005755b0: (grid + 0.5) / 256.0) + display-space base.\n"
"        vec3 light = texture(uLightMap, (grid + 0.5) / 256.0).rgb;\n"
"        if (abs(uSaturation - 1.0) > 0.001) {\n"
"            float aLum = dot(albedo, vec3(0.299, 0.587, 0.114));\n"
"            albedo = clamp(mix(vec3(aLum), albedo, clamp(uSaturation, 0.0, 2.0)), 0.0, 1.0);\n"
"        }\n"
"        if (uShadowLift > 0.001) {\n"
"            float lift = clamp(uShadowLift, 0.0, 1.0);\n"
"            albedo = mix(albedo, vec3(0.68), lift * 0.18);\n"
"            light = mix(light, mix(vec3(0.42), vec3(0.92), light), lift);\n"
"        }\n"
"\n"
"        // Step 3: Linear-energy-neutral continuous world-space micro-detail (zero close-range brightness ring).\n"
"        vec2 detNrmWorld = vec2(0.0);\n"
"        float detRoughDelta = 0.0;\n"
"        float detailFade = 1.0 - smoothstep(6.0, 55.0, vViewDist);\n"
"        if (uHasDetailArray != 0 && uDetailStrength > 0.001 && detailFade > 0.005) {\n"
"            // 2.22m world repeat (incommensurate with 8.0m tile grid) with smooth trilinear+aniso filtering.\n"
"            vec2 detUv = vLocalPos.xy * 0.45;\n"
"            vec4 acc = vec4(0.0);\n"
"            float lumAlb = dot(albedo, vec3(0.299, 0.587, 0.114));\n"
"            float coolCyan = min(albedo.g, albedo.b) - albedo.r;\n"
"            float isSnowPx = (fType == 8 || fType == 9) ? smoothstep(0.55, 0.76, lumAlb) : (smoothstep(0.76, 0.86, lumAlb) * smoothstep(-0.02, 0.02, albedo.b - albedo.r));\n"
"            float isIcePx = ((fType == 9) ? 1.0 : 0.0) * smoothstep(0.015, 0.06, coolCyan);\n"
"            float wIceDet = (fType == 9) ? max(isIcePx, smoothstep(0.45, 0.75, lumAlb) * 0.75) : 0.0;\n"
"            float wSnowDet = max(isSnowPx - wIceDet, 0.0);\n"
"            float wCold = clamp(wSnowDet + wIceDet, 0.0, 1.0);\n"
"            if (wSnowDet > 0.01) acc += wSnowDet * texture(uDetailArray, vec3(detUv, 4.0));\n"
"            if (wIceDet > 0.01) acc += wIceDet * texture(uDetailArray, vec3(detUv, 5.0));\n"
"            if (wCold < 0.99) {\n"
"                vec4 dw = classifyDetailWeights(albedo, fType, tileClass) * (1.0 - wCold);\n"
"                if (dw.x > 0.01) acc += dw.x * texture(uDetailArray, vec3(detUv, 0.0));\n"
"                if (dw.y > 0.01) acc += dw.y * texture(uDetailArray, vec3(detUv, 1.0));\n"
"                if (dw.z > 0.01) acc += dw.z * texture(uDetailArray, vec3(detUv, 2.0));\n"
"                if (dw.w > 0.01) acc += dw.w * texture(uDetailArray, vec3(detUv, 3.0));\n"
"            }\n"
"            float detAmt = detailFade * uDetailStrength;\n"
"            // Apply detail modulation in linear light so average emitted luminance is 100% invariant with distance!\n"
"            vec3 albLin = pow(max(albedo, vec3(1e-4)), vec3(2.2));\n"
"            albLin *= clamp(1.0 + (acc.r - 0.5) * 0.40 * detAmt, 0.72, 1.28);\n"
"            albedo = pow(max(albLin, vec3(1e-6)), vec3(1.0 / 2.2));\n"
"            detNrmWorld = (acc.gb - 0.5) * 2.0 * detAmt;\n"
"            detRoughDelta = (acc.a - 0.5) * 0.08 * detAmt;\n"
"        }\n"
"\n"
"        // Step 4: Per-material normal map, roughness, micro-AO & exact zero-mean stock-anchored lighting.\n"
"        col = albedo * light;\n"
"        if (uNormalStrength > 0.001 || uLightingStrength > 0.001) {\n"
"            float nLen2 = dot(vNormal, vNormal);\n"
"            vec3 Nmacro = (nLen2 > 1e-8) ? (vNormal * inversesqrt(nLen2)) : vec3(0.0, 0.0, 1.0);\n"
"            vec3 tRaw = vec3(1.0, 0.0, 0.0) - Nmacro * Nmacro.x;\n"
"            vec3 T = (dot(tRaw, tRaw) > 1e-6) ? normalize(tRaw) : vec3(0.0, 1.0, 0.0);\n"
"            vec3 B = normalize(cross(Nmacro, T));\n"
"\n"
"            vec2 nWorldXY = baseNrmXY;\n"
"            float rough = clamp(baseRough + detRoughDelta, 0.25, 0.98);\n"
"            float microAO = baseAO;\n"
"\n"
"            // Gently taper high-freq normal amplitude at extreme distance so hazy ridges stay silky smooth.\n"
"            float nrmDistFade = mix(0.35, 1.0, 1.0 - smoothstep(45.0, 150.0, vViewDist));\n"
"            vec2 nTotal = (nWorldXY + detNrmWorld * 0.20) * (0.85 * uNormalStrength * nrmDistFade);\n"
"            vec3 N = normalize(Nmacro + T * nTotal.x + B * nTotal.y);\n"
"\n"
"            float lLen2 = dot(uSunDir, uSunDir);\n"
"            vec3 L = (lLen2 > 1e-8) ? (uSunDir * inversesqrt(lLen2)) : vec3(0.0, 0.0, 1.0);\n"
"            float vLen2 = dot(vViewDirLocal, vViewDirLocal);\n"
"            vec3 V = (vLen2 > 1e-8) ? (vViewDirLocal * inversesqrt(vLen2)) : vec3(0.0, 0.0, 1.0);\n"
"            vec3 lv = L + V;\n"
"            vec3 H = (dot(lv, lv) > 1e-6) ? normalize(lv) : Nmacro;\n"
"\n"
"            float lmLum = dot(light, vec3(0.299, 0.587, 0.114));\n"
"            float sunVis = smoothstep(0.20, 0.65, lmLum);\n"
"            float ndlMacro = max(dot(Nmacro, L), 0.0);\n"
"\n"
"            // Strictly zero-mean tangent-plane micro-relief in linear light:\n"
"            // preserves exact macro slope brightness & hue at ALL distances and preset strengths!\n"
"            float microDot = (dot(T, L) * nTotal.x + dot(B, L) * nTotal.y) * inversesqrt(1.0 + 0.35 * dot(nTotal, nTotal));\n"
"            float bumpLin = clamp(1.0 + microDot * 1.75 * sunVis, 0.45, 1.65);\n"
"\n"
"            // Subtle micro-AO crevice depth (centered at 0.94 so average brightness stays locked).\n"
"            float aoFactor = mix(1.0, clamp(microAO / 0.94, 0.74, 1.08), clamp(uLightingStrength, 0.0, 1.5) * 0.80);\n"
"\n"
"            // Roughness-gated mineral specular: zero plastic glare/blueish cast on matte grass (rough >= 0.80);\n"
"            // restrained warm sunlit glint only on smoother sand, compacted dirt & concrete.\n"
"            float gloss = clamp(1.0 - rough, 0.0, 1.0);\n"
"            float specMask = smoothstep(0.18, 0.52, gloss);\n"
"            float specPow = mix(18.0, 64.0, gloss * gloss);\n"
"            float ndh = clamp(dot(N, H), 0.0, 1.0);\n"
"            float f1 = clamp(1.0 - clamp(dot(Nmacro, V), 0.0, 1.0), 0.0, 1.0);\n"
"            float f2 = f1 * f1;\n"
"            float fresnel = f2 * f2 * f1;\n"
"            float specTerm = pow(max(ndh, 1e-6), specPow) * specMask * (0.095 * gloss * gloss) * (0.55 + 0.45 * fresnel);\n"
"            specTerm *= sunVis * smoothstep(0.05, 0.25, ndlMacro) * uLightingStrength;\n"
"\n"
"            vec3 baseLin = pow(max(albedo * light * aoFactor, vec3(1e-6)), vec3(2.2));\n"
"            vec3 litCol = pow(max(baseLin * bumpLin, vec3(1e-6)), vec3(1.0 / 2.2));\n"
"            vec3 specBase = (fType == 8 || fType == 9) ? vec3(0.92, 0.98, 1.05) : vec3(1.04, 0.97, 0.84);\n"
"            vec3 specTint = mix(specBase, albedo * 1.35 + vec3(0.15), 0.40);\n"
"            col = litCol + specTint * specTerm;\n"
"        }\n"
"\n"
"        // Step 5a: Subtle macro terrain concavity/ridge occlusion (deepens valleys, lifts crests cleanly).\n"
"        if (uOcclusionStrength > 0.001) {\n"
"            float macroOcc = mix(1.0, clamp(vOcc, 0.78, 1.07), clamp(uOcclusionStrength, 0.0, 2.0) * 0.85);\n"
"            col *= macroOcc;\n"
"        }\n"
"\n"
"        // Step 5a+: Optional competitive readability cues - flat polygon-face contrast,\n"
"        // bold crisp 8m square grid borders (matching competitive grid packs while keeping full\n"
"        // remastered terrain detail), and subtle inner triangle-fold diagonal creases.\n"
"        if (uFacetStrength > 0.001) {\n"
"            float nmLen2 = dot(vNormal, vNormal);\n"
"            vec3 Nmac = (nmLen2 > 1e-8) ? (vNormal * inversesqrt(nmLen2)) : vec3(0.0, 0.0, 1.0);\n"
"            vec3 fCross = cross(dFdx(vLocalPos), dFdy(vLocalPos));\n"
"            float fcLen2 = dot(fCross, fCross);\n"
"            vec3 Nface = (fcLen2 > 1e-12) ? (fCross * inversesqrt(fcLen2)) : Nmac;\n"
"            if (Nface.z < 0.0) Nface = -Nface;\n"
"            float lkLen2 = dot(uSunDir, uSunDir);\n"
"            vec3 Lkey = (lkLen2 > 1e-8) ? (uSunDir * inversesqrt(lkLen2)) : vec3(0.0, 0.0, 1.0);\n"
"            vec3 Lside = normalize(vec3(-Lkey.y, Lkey.x, 0.35));\n"
"            float fDelta = (dot(Nface, Lkey) - dot(Nmac, Lkey)) * 1.35 + (dot(Nface, Lside) - dot(Nmac, Lside)) * 0.90;\n"
"            float fSlope = (dot(Nface, Lkey) - 0.65) * 0.32 + (dot(Nface, Lside) - 0.32) * 0.18;\n"
"            float fMul = clamp(1.0 + (fDelta + fSlope) * 0.72 * clamp(uFacetStrength, 0.0, 2.0), 0.62, 1.42);\n"
"            col *= fMul;\n"
"        }\n"
"        if (uEdgeStrength > 0.001) {\n"
"            vec3 bfw = max(fwidth(vBary), vec3(1e-4));\n"
"            vec3 ed = vBary / bfw;\n"
"            float edgeLine = 1.0 - smoothstep(0.0, 1.35, min(ed.x, min(ed.y, ed.z)));\n"
"            float maxFw = max(bfw.x, max(bfw.y, bfw.z));\n"
"            float edgeFade = (1.0 - smoothstep(0.055, 0.20, maxFw)) * (1.0 - smoothstep(140.0, 260.0, vViewDist));\n"
"            col = mix(col, vec3(0.02, 0.02, 0.025), edgeLine * edgeFade * clamp(uEdgeStrength * 0.36, 0.0, 0.85));\n"
"        }\n"
"        if (uPolyGridStrength > 0.001) {\n"
"            // Analytic world-space pristine 8m square grid (exact box-filter coverage AA):\n"
"            // Bold solid black border (~14cm) up close like competitive bordered tiles; naturally tapers\n"
"            // into delicate proportional lines at mid-range without thickening into dark graph paper!\n"
"            vec2 fwUV = max(fwidth(grid) * 2.0, vec2(1e-4));\n"
"            float lineW = clamp(0.018 * uPolyGridStrength, 0.004, 0.055);\n"
"            vec2 drawW = clamp(vec2(lineW), fwUV, vec2(0.5));\n"
"            vec2 gridUV = abs(fract(grid + 0.5) * 2.0 - 1.0);\n"
"            vec2 grid2 = vec2(1.0) - smoothstep(drawW - fwUV * 0.75, drawW + fwUV * 0.75, gridUV);\n"
"            grid2 *= pow(clamp(vec2(lineW) / drawW, vec2(1e-5), vec2(1.0)), vec2(0.72));\n"
"            grid2 = mix(grid2, vec2(0.0), smoothstep(vec2(0.16), vec2(0.48), fwUV));\n"
"            float sqLine = max(grid2.x, grid2.y);\n"
"            float gridOpacity = clamp(sqLine * 0.92, 0.0, 0.94);\n"
"            col = mix(col, vec3(0.02, 0.02, 0.025), gridOpacity);\n"
"        }\n"
"\n"
"        // Step 5b: Restrained sky-hemisphere ambient fill in shadows (strictly chroma-limited so\n"
"        // grass/sand/dirt stay immediately distinguishable even under strong purple/colored skies).\n"
"        if (uHasSkyTex != 0 && uSkyAmbient > 0.001) {\n"
"            float lmLum2 = dot(light, vec3(0.299, 0.587, 0.114));\n"
"            float shadowWeight = 1.0 - smoothstep(0.22, 0.70, lmLum2);\n"
"            vec3 skyAvg = textureLod(uSkyTex, vec2(0.5, 0.84), 6.0).rgb;\n"
"            float sLum = dot(skyAvg, vec3(0.299, 0.587, 0.114));\n"
"            vec3 skySoft = mix(vec3(max(sLum, 0.08)), skyAvg, 0.30);\n"
"            col += albedo * skySoft * (0.14 * shadowWeight * clamp(uSkyAmbient, 0.0, 1.0));\n"
"        }\n"
"        } // uMist == 0\n"
"\n"
"        // Step 5c: Two-layer per-pixel sky-blended fog:\n"
"        //   Uses exact per-pixel 2D horizontal distance (length(vViewDirLocal.xy)) against Tribes'\n"
"        //   live [hazeDist, visibleDist] with map-scaled Layer 1 valley mist, horizon-anchored\n"
"        //   scatter (never pulling bright overhead nebula clouds down onto mid-range hills), and\n"
"        //   a back-loaded far dissolve curve so tall mountains emerge cohesively instead of bottom-up.\n"
"        {\n"
"            float fragDist = length(vViewPos);\n"
"            float horizDist = length(vViewDirLocal.xy);\n"
"            float relHeight = -vViewDirLocal.z;\n"
"            float uLinear;\n"
"            float atmoStart = 65.0;\n"
"            float atmoEnd = 340.0;\n"
"            if (uVisDist > 1.0 && uVisDist > uHazeDist + 1.0) {\n"
"                float farSpan = uVisDist - uHazeDist;\n"
"                float clipMargin = min(clamp(farSpan * 0.08, 12.0, 32.0), farSpan * 0.20);\n"
"                float farEnd = max(uVisDist - clipMargin, uHazeDist + 8.0);\n"
"                // Use 2D horizontal distance (with 3D guard only near clip edge) so tall peaks\n"
"                // aren't penalized for elevation while far tiles still dissolve before culling.\n"
"                float dFog = max(horizDist, fragDist - 24.0);\n"
"                uLinear = clamp((dFog - uHazeDist) / max(farEnd - uHazeDist, 1.0), 0.0, 1.0);\n"
"                // Scale Layer 1 mist range to the map's actual visibleDistance (e.g. 300m on\n"
"                // DangerousCrossing vs 750m+ on open LT maps) so mountain bases share the same\n"
"                // gentle atmosphere as upper slopes.\n"
"                atmoStart = min(65.0, uVisDist * 0.15);\n"
"                atmoEnd = min(340.0, uVisDist * 0.62);\n"
"            } else {\n"
"                uLinear = 1.0 - clamp(vHaze, 0.0, 1.0);\n"
"            }\n"
"            // Smooth C1 front-biased Hermite curve: zero slope at BOTH uLinear=0 (no sharp fog-line\n"
"            // kink at hazeDist) AND uLinear=1 (ultra-soft emergence at farEnd, hiding Tribes' coarse\n"
"            // visibleDistance clip sphere instead of creating a steep pop-in cliff like u^3).\n"
"            float tH = uLinear * uLinear * (3.0 - 2.0 * uLinear);\n"
"            float farFog = tH * (1.5 - 0.5 * tH);\n"
"            // Layer 1: Ground-hugging atmospheric perspective & valley mist (thicker in valleys,\n"
"            // lighter on elevated crests so ridges rise cleanly out of the mist).\n"
"            float layer1 = 0.0;\n"
"            if (uAtmoFog > 0.001) {\n"
"                float distAtmo = smoothstep(atmoStart, max(atmoEnd, atmoStart + 1.0), horizDist);\n"
"                float rayEl = clamp(relHeight / max(fragDist, 1.0), -1.0, 1.0);\n"
"                float heightMod = mix(1.40, 0.50, smoothstep(-0.15, 0.14, rayEl));\n"
"                layer1 = clamp(distAtmo * heightMod * 0.20 * clamp(uAtmoFog, 0.0, 2.0), 0.0, 0.45);\n"
"            }\n"
"            // Both layers together are never clearer than the engine's own haze for this map\n"
"            // (vHaze: 1 = clear, 0 = fogged): (1 - layer1) * (1 - farFog) <= vHaze.\n"
"            farFog = max(farFog, 1.0 - clamp(vHaze, 0.0, 1.0) / (1.0 - layer1));\n"
"            vec3 atmoFogCol = uHazeColor;\n"
"            vec3 farFogCol = uHazeColor;\n"
"            if (uHasSkyTex != 0 && uSkyBlend > 0.001) {\n"
"                float skyB = clamp(uSkyBlend, 0.0, 1.0);\n"
"                vec2 screenUv = clamp((gl_FragCoord.xy - uViewportOrigin) / max(uViewportSize, vec2(1.0)), 0.0, 1.0);\n"
"                vec3 rayLocal = -vViewDirLocal;\n"
"                // Project horizontal horizon along this pixel's azimuth to anchor Layer 1 mist to\n"
"                // the horizon band, while Layer 2 far dissolve (skyExactUv) samples the exact live\n"
"                // sky at screenUv.y directly behind each ridge even when pitched downward.\n"
"                float horizonUvY = 0.0;\n"
"                if (abs(gl_ProjectionMatrix[3][3]) < 0.5) {\n"
"                    vec4 clipH = gl_ModelViewProjectionMatrix * vec4(rayLocal.x, rayLocal.y, 0.0, 0.0);\n"
"                    if (clipH.w > 1e-4) {\n"
"                        horizonUvY = clamp((clipH.y / clipH.w) * 0.5 + 0.5, 0.0, 0.96);\n"
"                    } else {\n"
"                        horizonUvY = (rayLocal.z < 0.0) ? 0.96 : 0.02;\n"
"                    }\n"
"                }\n"
"                float safeY = clamp(max(screenUv.y, horizonUvY + 0.02), 0.02, 0.98);\n"
"                vec2 skyExactUv = vec2(screenUv.x, (uSkyClamp != 0) ? safeY : screenUv.y);\n"
"                // Anchor Layer 1 atmospheric mist tightly to the horizon band instead of sampling\n"
"                // bright high-overhead nebula/aurora clouds onto mid-distance mountain faces.\n"
"                float horizBandY = clamp(horizonUvY + 0.04, 0.04, 0.90);\n"
"                vec2 skyBroadUv = vec2(screenUv.x, mix(horizBandY, safeY, 0.35));\n"
"\n"
"                // Wide horizontal blur: one tap per column leaves vertical streaks in open haze.\n"
"                vec3 skyBroad = vec3(0.0);\n"
"                for (int i = -2; i <= 2; ++i)\n"
"                    skyBroad += textureLod(uSkyTex, skyBroadUv + vec2(float(i) * 0.06, 0.0), 4.0).rgb * (3.0 - abs(float(i))) / 9.0;\n"
"                float broadLum = dot(skyBroad, vec3(0.299, 0.587, 0.114));\n"
"                // Keep Layer 1 atmospheric mist grounded and softly desaturated so mid-range fog\n"
"                // never glows brighter/more neon than the terrain beneath a vibrant nebula sky.\n"
"                vec3 skyAtmo = mix(vec3(broadLum), skyBroad, 0.62) * mix(0.84, 1.0, smoothstep(0.45, 0.75, broadLum));\n"
"                skyAtmo = max(skyAtmo, vec3(0.015, 0.018, 0.028));\n"
"\n"
"                // Luminance-adapt bright daytime stock haze when rendered under a dark night sky\n"
"                // so daytime map fog never bleaches dark MarmaladeSkies ridges into gray cutouts.\n"
"                float stockLum = max(dot(uHazeColor, vec3(0.299, 0.587, 0.114)), 1e-4);\n"
"                float adaptW = smoothstep(0.0, 0.5, skyB);\n"
"                float targetLum = mix(stockLum, min(stockLum, broadLum * 1.15 + 0.02), adaptW);\n"
"                vec3 stockAdapted = uHazeColor * (targetLum / stockLum);\n"
"                atmoFogCol = mix(stockAdapted, skyAtmo, skyB);\n"
"\n"
"                // Layer 2 per-pixel sky dissolve feathers in across the outer horizon rim\n"
"                // (farFog 0.80..0.99, the same onset as structures) so a hill keeps its outline from\n"
"                // base to peak, never turning see-through under a tower that is still solid, and dissolves\n"
"                // seamlessly into exactly what is behind each ridge at the clip edge: the haze bank, which\n"
"                // is this same colour without the dissolve, or the sky above it.\n"
"                float dissolveT = (uMist != 0) ? 0.0 : smoothstep(0.80, 0.99, farFog);\n"
"                float exactLod = mix(3.2, 1.7, dissolveT);\n"
"                vec3 skyExact = textureLod(uSceneTex, skyExactUv, exactLod).rgb;\n"
"                float farSkyWeight = 1.0 - pow(1.0 - skyB, 1.0 + 3.0 * dissolveT);\n"
"                // Stock skies end in a flat band of the map's haze colour. Use that, not the clouds above it.\n"
"                vec3 farTargetCol = mix(mix(atmoFogCol, uHazeColor, uStockSky), skyExact, dissolveT);\n"
"                farFogCol = mix(mix(stockAdapted, uHazeColor, uStockSky), farTargetCol, farSkyWeight);\n"
"            }\n"
"            col = mix(col, atmoFogCol, layer1);\n"
"            // Layer 2: Far distance sky-dissolve fog (exact Beer-Lambert transmittance with Layer 1).\n"
"            col = (uMist != 0) ? farFogCol : mix(col, farFogCol, farFog);\n"
"        }\n"
"        float mistA = 1.0;\n"
"        if (uMist != 0) {\n"
"            mistA -= smoothstep(uMistFade.x, uMistFade.y, -vViewDirLocal.z * uVisDist / max(length(vViewDirLocal.xy), 1e-3));\n"
"            col += (fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5) / 255.0;\n" // dither: no bands
"        }\n"
"        fragColor = vec4(clamp(col, 0.0, 1.0), mistA);\n"
"        return;\n"
"    }\n"
"\n"
"    // Modes 1..4: Diagnostic Views\n"
"\n"
"    vec3 col = vec3(0.5);\n"
"    if (uMode == 1) {\n"
"        col = physTypeColor(fType);\n"
"        if (tileClass == 1) {\n"
"            float stripe = step(0.5, fract((cellUv.x + cellUv.y) * 4.0));\n"
"            col *= mix(0.84, 1.06, stripe);\n"
"        }\n"
"    } else if (uMode == 2) {\n"
"        col = elasticityColor(elasticity);\n"
"    } else if (uMode == 3) {\n"
"        int tier = int(floor(vTier + 0.5));\n"
"        if (tier == 0) col = vec3(0.18, 0.80, 0.30);\n"
"        else if (tier == 1) col = vec3(0.96, 0.62, 0.14);\n"
"        else col = vec3(0.92, 0.22, 0.22);\n"
"        if (tier == 1) col *= clamp(1.12 - vSqLevel * 0.09, 0.55, 1.05);\n"
"    } else {\n"
"        if (tileClass == 0) col = vec3(0.24, 0.56, 0.34);\n"
"        else if (tileClass == 1) col = vec3(0.94, 0.68, 0.18);\n"
"        else col = vec3(0.88, 0.24, 0.72);\n"
"        vec2 ouv = authoredTileUv(cellUv, orient);\n"
"        float d = length(ouv - vec2(0.22, 0.22));\n"
"        if (d < 0.08) col = vec3(1.0, 1.0, 1.0);\n"
"    }\n"
"\n"
"    vec3 dpx = dFdx(vLocalPos);\n"
"    vec3 dpy = dFdy(vLocalPos);\n"
"    vec3 dCross = cross(dpx, dpy);\n"
"    float dcLen2 = dot(dCross, dCross);\n"
"    vec3 nrm = (dcLen2 > 1e-12) ? (dCross * inversesqrt(dcLen2)) : vec3(0.0, 0.0, 1.0);\n"
"    if (nrm.z < 0.0) nrm = -nrm;\n"
"    float sun = clamp(dot(nrm, normalize(vec3(0.50, 0.35, 0.79))), 0.0, 1.0);\n"
"    float shade = mix(0.68, 1.12, sun);\n"
"    col *= mix(1.0, shade, clamp(uAlpha, 0.0, 1.0));\n"
"\n"
"    if (uShowGrid != 0) {\n"
"        vec2 fw = max(fwidth(grid), vec2(1e-4));\n"
"        vec2 edgeDist = min(cellUv, 1.0 - cellUv) / fw;\n"
"        float line = 1.0 - clamp(min(edgeDist.x, edgeDist.y) / 1.25, 0.0, 1.0);\n"
"        float gridFade = clamp(1.0 - max(fw.x, fw.y) * 2.5, 0.0, 1.0);\n"
"        col = mix(col, vec3(0.06, 0.06, 0.08), line * gridFade * 0.75);\n"
"    }\n"
"\n"
"    col = mix(uHazeColor, col, clamp(vHaze, 0.0, 1.0));\n"
"\n"
"    fragColor = vec4(col, clamp(uAlpha, 0.0, 1.0));\n"
"}\n";

// ---------------------------------------------------------------------------------------
// Runtime state & GL resources.

static int gMode = 5;          // 0=Stock, 1=PhysMat, 2=Elasticity, 3=LODTier, 4=Orient, 5=Remaster (auto-on)
static int gLastActiveMode = 5;
static float gAlpha = 0.55f;
static bool gShowGrid = true;
static float gAniso = 8.0f;
static bool gAnisoDirty = false;
static float gDetailStrength = 0.85f;
static float gNormalStrength = 0.95f;
static float gLightingStrength = 0.85f;
static float gSunDir[3] = { -0.6124f, 0.3536f, 0.7071f }; // DangerousCrossing baked sun (az=60, inc=45)
static float gSkyBlend = 0.85f;
static bool gSkyClamp = false;
static float gAtmoFog = 1.00f;
static float gOcclusionStrength = 0.90f;
static float gSkyAmbient = 0.38f;
static float gFacetStrength = 0.0f;
static float gEdgeStrength = 0.0f;
static float gPolyGridStrength = 0.0f;
static float gPicmip = 0.0f;
static float gSaturation = 1.0f;
static float gShadowLift = 0.0f;
static bool gWorldHazeSync = true;
static bool gMist = true; // haze bank at the map's visibleDistance for terrain to emerge from (shows no terrain shape)
static float gSkyHorizAvg[3] = { 0.5f, 0.5f, 0.5f };
static bool gHasSkyAvg = false;
static float gStockSky = 0.0f; // eases to 1 while the sky below the horizon is the map's flat haze colour
static unsigned int gSkyAvgFrame = 0;
static LARGE_INTEGER gSkySnapFreq = {};
static LARGE_INTEGER gLastSkyBlitTick = {};
static LARGE_INTEGER gLastSkyPboTick = {};
static bool gSkyBlitValid = false;
static bool gSkyPboTimerInit = false;
static GLint gLastSkyVp[2] = { 0, 0 };
static GLuint gSkyPbo[2] = { 0, 0 };
static bool gSkyPboPrimed[2] = { false, false };
static int gSkyPboIdx = 0;
static float gFrameStockHaze[3] = { 0.5f, 0.5f, 0.5f };
static bool gHasFrameStockHaze = false;
static float gMapStockHaze[3] = { 0.5f, 0.5f, 0.5f };
static bool gHasMapStockHaze = false;
static float gLastWrittenWorldHaze[3] = { -1.0f, -1.0f, -1.0f };
static bool gHasLastWrittenWorldHaze = false;
static float gLastTrsHazeDist = 0.0f;
static float gLastTrsVisDist = 0.0f;
static bool gForceReupload = false;
static bool gDumpRequested = false;

// Reserved high GL texture IDs ('TT' = 0x5454) so we never collide with Tribes 1.40's
// manual low texture IDs or MarmaladeSkies (0x4D53xxxx) across Alt-Tab context recreations.
static const GLuint TEX_ID_MATMAP  = 0x54540001u;
static const GLuint TEX_ID_PHYSLUT = 0x54540002u;
static const GLuint TEX_ID_TILES   = 0x54540003u;
static const GLuint TEX_ID_LIGHT   = 0x54540004u;
static const GLuint TEX_ID_NORMALS = 0x54540005u;
static const GLuint TEX_ID_DETAIL  = 0x54540006u;
static const GLuint TEX_ID_SKY     = 0x54540007u;
static const GLuint TEX_ID_SCENE   = 0x54540008u;
static const GLuint TEX_ID_MAPNORMALS = 0x54540009u;
static const GLuint TEX_ID_BLDRELIEF = 0x5454000Au; // building remaster relief, one layer per master
static const GLuint TEX_ID_FXAA = 0x5454000Bu;      // copy of the 3D view for the FXAA pass
static const GLuint TEX_ID_BLOOM_A = 0x5454000Cu;   // bloom, a quarter of the view: glow, then blurred
static const GLuint TEX_ID_BLOOM_B = 0x5454000Du;   // bloom's half-blurred step

// Interior (building/bridge) pass. Reproduces the engine's base * lightmap + haze layers, including its
// per-vertex fog amount (0x0050dee0), and changes only the fog COLOUR: as fog nears 100% it moves from
// the flat world haze colour to the sky directly behind each pixel.
static const char* STRUCT_VERT_SRC =
"#version 330 compatibility\n"
"uniform float uHazeDist;\n"
"uniform float uVisDist;\n"
"out vec2 vBaseUv;\n"
"out vec2 vLightUv;\n"
"out float vVis;\n"
// For anti-tiling: the building's own vertex position (exact, whatever the camera does) and the eye-space one
// (small numbers near the camera, so its screen derivatives are precise).
"out vec3 vLocal;\n"
"out vec3 vEye;\n"
"void main() {\n"
"    gl_Position = ftransform();\n" // depth-identical to fixed-function passes
"    vBaseUv = gl_MultiTexCoord0.xy;\n"
"    vLightUv = gl_MultiTexCoord1.xy;\n"
"    vLocal = gl_Vertex.xyz;\n"
"    vEye = (gl_ModelViewMatrix * vec4(gl_Vertex.xyz, 1.0)).xyz;\n"
"    float d = length(vEye);\n"
"    float u = clamp((uVisDist - d) / (uVisDist - uHazeDist), 0.0, 1.0);\n"
"    vVis = u * u;\n"
"}\n";

static const char* STRUCT_FRAG_SRC =
"#version 330 compatibility\n"
"uniform sampler2D uBase;\n"   // unit 0
"uniform sampler2D uLight;\n"  // unit 1
"uniform sampler2D uSkyTex;\n" // unit 6
"uniform sampler2DArray uRelief;\n" // unit 7: building remaster relief, RG = height slope
"uniform float uReliefStrength;\n" // 0 = off
"uniform float uGlowStrength;\n"   // 0 = off; relief BA = glow halo, core
"uniform float uBldDebug;\n"       // 1: swapped textures tinted green, the engine's own magenta; 2: relief light
"uniform vec3 uSunEye;\n"          // toward the map's sun, eye space
"uniform vec3 uUpEye;\n"           // world up, eye space
"uniform float uSunOn;\n"          // 1: relief lit through the wall's own normal; 0: from the texture's top left
"uniform float uSunReal;\n"        // 1: uSunEye is the map's own sun (highlights allowed)
"uniform float uShine;\n"          // 0 = no shine
"uniform float uBloomOut;\n"       // 1: mark glow cores in alpha for the bloom pass
"uniform vec4 uMat[64];\n"         // per relief layer (4 a vec4): metal * 16 + roughness, 0..15 each; 0 = none
"uniform vec3 uHazeColor;\n"
"uniform float uSkyWeight;\n"
"uniform vec2 uViewportOrigin;\n"
"uniform vec2 uViewportSize;\n"
// Anti-tiling, ported from the DTS Skinner's T1 Maps preview (viewer.js ANTI_TILE_MAP) for the masters in
// antitile.csv. Per entry: uAtKey = (relief layer, turns), uAtInfo = (frame x, y, lock x, y).
"uniform int uAtCount;\n"
"uniform vec4 uAtKey[16];\n"
"uniform vec4 uAtInfo[16];\n"
"uniform float uAtSeed;\n" // 0..1020, one per copy of a building: copies share texture coordinates
"in vec2 vBaseUv;\n"
"in vec2 vLightUv;\n"
"in float vVis;\n"
"in vec3 vLocal;\n"
"in vec3 vEye;\n"
"out vec4 fragColor;\n"
"float atHash(vec2 p) {\n"
"    uvec2 q = uvec2(ivec2(floor(p)) + 65536);\n"
"    uint h = (q.x * 1597334677u) ^ (q.y * 3812015801u);\n"
"    h = (h ^ (h >> 16u)) * 2246822519u;\n"
"    return float(h ^ (h >> 13u)) / 4294967295.0;\n"
"}\n"
"float atHash3(vec3 p) { return atHash(p.xy + 1013.0 * p.z); }\n"
"float atNoise(vec3 p) {\n"
"    vec3 i = floor(p), f = fract(p);\n"
"    f = f * f * (3.0 - 2.0 * f);\n"
"    vec2 e = vec2(1.0, 0.0);\n"
"    return mix(mix(mix(atHash3(i), atHash3(i + e.xyy), f.x), mix(atHash3(i + e.yxy), atHash3(i + e.xxy), f.x), f.y),\n"
"               mix(mix(atHash3(i + e.yyx), atHash3(i + e.xyx), f.x), mix(atHash3(i + e.yxx), atHash3(i + e.xxx), f.x), f.y), f.z);\n"
"}\n"
// One of the 8 turns and mirrors of a square, k = 0..7, numbered in GL's t-down texture space (antitile.csv's turns too).
"mat2 atTurn(float k) {\n"
"    float q = mod(k, 4.0);\n"
"    mat2 m = q == 1.0 ? mat2(0, 1, -1, 0) : q == 2.0 ? mat2(-1, 0, 0, -1) : q == 3.0 ? mat2(0, -1, 1, 0) : mat2(1, 0, 0, 1);\n"
"    return k >= 4.0 ? mat2(-1, 0, 0, 1) * m : m;\n"
"}\n"
"mat2 atAllowedTurn(float h, uint bits) {\n"
"    int count = 0;\n" // GLSL 3.30 has no bitCount
"    for (int i = 0; i < 8; i++) count += int((bits >> uint(i)) & 1u);\n"
"    int pick = int(h * float(count));\n"
"    float k = 0.0;\n"
"    for (int i = 0; i < 8; i++) if (((bits >> uint(i)) & 1u) == 1u && pick-- == 0) k = float(i);\n"
"    return atTurn(k);\n"
"}\n"
// Relief sampled through m: its slope turns with the picture.
"vec4 atRelief(vec2 uv, float layer, mat2 m, vec2 dx, vec2 dy) {\n"
"    vec4 r = textureGrad(uRelief, vec3(uv, layer), m * dx, m * dy);\n"
"    r.rg = transpose(m) * (r.rg * 2.0 - 1.0) * 0.5 + 0.5;\n"
"    return r;\n"
"}\n"
// Plain stone at one noise octave (cells 2^-oc world units): two samples shifted, along the axes that are not locked,
// by a slow noise over the building's own position, blended where the noise steps.
"void atBlend(int e, float oc, float layer, vec2 dx, vec2 dy, out vec3 col, out vec4 rel) {\n"
"    vec2 lock = uAtInfo[e].zw, free = 1.0 - lock;\n"
"    bool turn = lock.x + lock.y < 0.5;\n" // stone that may move any way may also turn
"    vec3 p = vLocal + uAtSeed * vec3(5.0, 11.0, 3.0);\n"
"    float l = atNoise(p * exp2(oc) + 31.0 * oc) * 8.0, ia = floor(l), f = fract(l);\n"
"    vec4 s[2], r[2];\n"
"    for (int i = 0; i < 2; i++) {\n"
"        float n = ia + float(i);\n"
"        mat2 m = turn ? atAllowedTurn(atHash(vec2(n, 91.0)), uint(uAtKey[e].y)) : mat2(1, 0, 0, 1);\n"
"        vec2 uv = m * vBaseUv + sin(vec2(3.0, 7.0) * n) * free;\n"
"        s[i] = textureGrad(uBase, uv, m * dx, m * dy);\n"
"        r[i] = atRelief(uv, layer, m, dx, dy);\n"
"    }\n"
"    vec3 d = s[0].rgb - s[1].rgb;\n"
"    float w = smoothstep(0.35, 0.65, f - 0.1 * (d.r + d.g + d.b));\n"
// A blend of two unrelated samples is flatter than either: rescale its difference from the mean colour.
"    vec3 mean = textureLod(uBase, vBaseUv, 16.0).rgb;\n"
"    float gain = turn ? inversesqrt(w * w + (1.0 - w) * (1.0 - w)) : 1.0;\n"
"    col = clamp(mean + (mix(s[0].rgb, s[1].rgb, w) - mean) * gain, 0.0, 1.0);\n"
"    rel = mix(r[0], r[1], w);\n"
"}\n"
// A panel (frame > 0) keeps the original across its frame band; inside, each repeat shows the texture turned or
// mirrored. A texture locked both ways turns each repeat only where its lines stay (turns). A plain texture blends
// two samples shifted by a slow noise over world position, along the axes that are not locked.
"void antiTile(int e, float layer, inout vec4 base, inout vec4 rel, vec2 dx, vec2 dy, vec3 wx, vec3 wy) {\n"
"    vec2 frame = uAtInfo[e].xy, lock = uAtInfo[e].zw;\n"
"    uint turns = uint(uAtKey[e].y);\n"
"    bool fixedLines = lock.x + lock.y > 1.5;\n"
"    if (frame.x > 0.0 || fixedLines) {\n"
"        vec2 cell = floor(vBaseUv), f = vBaseUv - cell;\n"
"        float h = atHash(cell + 17.0 + 7.0 * uAtSeed), k = floor(h * 8.0);\n"
"        if (abs(frame.x - frame.y) > 0.0001) k = 2.0 * floor(k * 0.5);\n" // not square: no quarter turns
"        mat2 m = atTurn(k);\n"
"        if (fixedLines) m = atAllowedTurn(h, turns);\n"
"        else if (lock.x + lock.y > 0.5) m = mod(k, 2.0) == 0.0 ? mat2(1, 0, 0, 1) : lock.y > 0.5 ? mat2(-1, 0, 0, 1) : mat2(1, 0, 0, -1);\n"
"        vec2 uv = cell + 0.5 + m * (f - 0.5);\n"
"        vec2 edge = min(f, 1.0 - f) / max(frame, 1e-6);\n"
"        float t = frame.x > 0.0 ? smoothstep(1.0, 1.6, min(edge.x, edge.y)) : 1.0;\n"
// Repeats under a few pixels (far off, or seen edge-on) would sparkle as each pixel picks a different one's turn;
// that small, the turns cannot be seen anyway.
"        t *= 1.0 - smoothstep(0.25, 0.5, max(length(dx), length(dy)));\n"
"        base.rgb = mix(base.rgb, textureGrad(uBase, uv, m * dx, m * dy).rgb, t);\n"
"        rel = mix(rel, atRelief(uv, layer, m, dx, dy), t);\n"
"        return;\n"
"    }\n"
"    float tiles = sqrt(abs(dx.x * dy.y - dx.y * dy.x) / max(length(cross(wx, wy)), 1e-12));\n" // tiles per world unit
// Patches about half a tile across, never smaller than 16 pixels along the pixel's longest footprint (far off or
// edge-on they grow instead of shimmering). The scale comes from screen derivatives, which carry rounding errors at
// Tribes' texture coordinates, so it only weights the finished results of the two whole octaves around it: an error
// there moves colours by as little, where scaling the noise by it moved whole patches every frame.
"    float o = min(log2(tiles * 1.4), -log2(16.0 * max(max(length(wx), length(wy)), 1e-6))), oc = floor(o);\n"
"    vec3 c0, c1; vec4 r0, r1;\n"
"    atBlend(e, oc, layer, dx, dy, c0, r0);\n"
"    atBlend(e, oc + 1.0, layer, dx, dy, c1, r1);\n"
"    base.rgb = mix(c0, c1, o - oc);\n"
"    rel = mix(r0, r1, o - oc);\n"
"}\n";

// Building lighting shared by walls (after STRUCT_FRAG_SRC) and elevators (after SHAPE_FRAG_SRC). It reads vEye, the
// eye-space position, and the uniforms uReliefStrength, uSunEye, uUpEye, uSunReal, uShine, uSkyTex and uSkyWeight.
static const char* BLD_LIGHT_SRC =
// Relief lit through the wall's own normal: the relief's height slope g (per texel, along u and v) tilts the face normal
// along the texture's directions on the wall, and the light changes by how much more or less the tilted normal faces the
// sun and the sky than the flat wall did. The engine's lightmap already holds the flat wall's light, so only the change
// is applied. Sun only where the wall faces it and the lightmap is bright (dim = shadow or indoors); sky everywhere.
// N: the flat wall's normal, nb: leaned by the relief; false where the wall is seen exactly edge-on.
"bool reliefNormal(vec2 g, vec3 wx, vec3 wy, vec2 dx, vec2 dy, out vec3 N, out vec3 nb) {\n"
"    vec3 n0 = cross(wx, wy);\n"
"    float nn = dot(n0, n0);\n"
"    N = vec3(0.0, 0.0, 1.0); nb = N;\n"
"    if (nn < 1e-24) return false;\n"
"    N = n0 * inversesqrt(nn);\n"
"    if (dot(N, vEye) > 0.0) N = -N;\n" // the side the camera sees
// Gradients of u and v along the wall, from the screen derivatives; the same whichever way the screen basis turns.
"    vec3 gu = (dx.x * cross(wy, n0) + dy.x * cross(n0, wx)) / nn;\n"
"    vec3 gv = (dx.y * cross(wy, n0) + dy.y * cross(n0, wx)) / nn;\n"
"    vec3 tu = gu * inversesqrt(max(dot(gu, gu), 1e-24));\n"
"    vec3 tv = gv * inversesqrt(max(dot(gv, gv), 1e-24));\n"
"    nb = normalize(N - uReliefStrength * (g.x * tu + g.y * tv));\n"
"    return true;\n"
"}\n"
// How much the sun reaches this texel: the wall faces it and the lightmap is bright (dim = shadow or indoors).
"float sunReach(vec3 N, float lmax) {\n"
"    return smoothstep(-0.05, 0.2, dot(N, uSunEye)) * smoothstep(0.2, 0.6, lmax);\n"
"}\n"
"float sunShade(vec3 N, vec3 nb, float lmax) {\n"
"    return 1.0 + sunReach(N, lmax) * (dot(nb, uSunEye) - dot(N, uSunEye)) + 0.5 * (dot(nb, uUpEye) - dot(N, uUpEye));\n"
"}\n"
// Shine from materials.csv, added to the baked look (the texture already holds the surface's own colour):
// - the map's sun as a highlight (normalised Blinn-Phong, Schlick Fresnel), only where the sun reaches, at the
//   lightmap's colour and brightness, which stand in for the sun's;
// - for metal, the sky's blurred colour reflected, stronger at grazing angles and when smooth, only for reflections
//   pointing up, also at the lightmap's colour.
// Metal tints both by the texture's colour; other surfaces reflect 4% (more at grazing angles), untinted.
"vec3 shine(float code, vec3 base, vec3 light, float lmax, vec3 N, vec3 nb) {\n"
"    float metal = floor(code / 16.0) / 15.0, rough = mod(code, 16.0) / 15.0;\n"
"    vec3 V = normalize(-vEye);\n"
"    vec3 F0 = mix(vec3(0.04), base, metal);\n"
"    float a = rough * rough;\n"
"    float p = max(2.0 / max(a * a, 1e-4) - 2.0, 1.0);\n"
"    vec3 H = normalize(uSunEye + V);\n"
"    float nh = max(dot(nb, H), 0.0);\n"
"    vec3 Fs = F0 + (1.0 - F0) * pow(1.0 - max(dot(V, H), 0.0), 5.0);\n"
"    vec3 s = uSunReal * sunReach(N, lmax) * (p + 2.0) / 8.0 * pow(nh, p) * Fs * light;\n"
"    vec3 R = reflect(-V, nb);\n"
"    vec3 Fv = F0 + (1.0 - F0) * pow(1.0 - max(dot(nb, V), 0.0), 5.0);\n"
"    vec3 sky = textureLod(uSkyTex, vec2(0.5, 0.84), 6.0).rgb;\n"
"    s += step(0.001, uSkyWeight) * metal * (1.0 - rough) * smoothstep(-0.2, 0.4, dot(R, uUpEye)) * Fv * sky * light;\n"
"    return min(uShine * s, vec3(1.0));\n"
"}\n";

static const char* STRUCT_MAIN_SRC =
"void main() {\n"
"    vec4 base = texture(uBase, vBaseUv);\n"
"    vec2 dx = dFdx(vBaseUv), dy = dFdy(vBaseUv);\n"
"    vec3 wx = dFdx(vEye), wy = dFdy(vEye);\n"
"    float shade = 1.0;\n"
"    vec3 glint = vec3(0.0);\n"
"    vec4 light = texture(uLight, vLightUv);\n"
"    float vis = clamp(vVis, 0.0, 1.0);\n"
"    // A swapped building texture carries alpha 254 - layer; the engine's own textures are opaque (255).\n"
"    float layer = floor(254.5 - base.a * 255.0);\n"
"    vec4 r = vec4(0.5, 0.5, 0.0, 0.0);\n"
"    bool swapped = base.a < 254.5 / 255.0;\n"
"    if (swapped && uReliefStrength + uGlowStrength > 0.0) r = texture(uRelief, vec3(vBaseUv, layer));\n"
"    for (int i = 0; i < uAtCount && swapped; i++)\n"
"        if (uAtKey[i].x == layer) { antiTile(i, layer, base, r, dx, dy, wx, wy); break; }\n"
"    vec4 col = base * light;\n"
"    if (uReliefStrength + uGlowStrength > 0.0 && swapped) {\n"
"        vec2 g = r.rg * 2.0 - 1.0;\n"
"        // Glow core: the painted light at full brightness, keeping the lightmap's colour (white diffusers are\n"
"        // tinted red or cyan by it); where the lightmap is nearly black, the light's own colour.\n"
"        float lmax = max(light.r, max(light.g, light.b));\n"
"        vec3 tint = mix(vec3(1.0), light.rgb / max(lmax, 0.02), smoothstep(0.02, 0.1, lmax));\n"
"        vec3 lit = base.rgb * mix(light.rgb, tint, r.a * min(uGlowStrength, 1.0) * vis);\n"
"        // Zero-mean relief, lit by the map's sun and sky, or else from the texture's top left like its painted bevels.\n"
"        vec3 N, nb;\n"
"        bool faced = uSunOn > 0.5 && reliefNormal(g, wx, wy, dx, dy, N, nb);\n"
"        shade = clamp(faced ? sunShade(N, nb, lmax) : uSunOn > 0.5 ? 1.0 : 1.0 + uReliefStrength * 0.7071 * (g.x + g.y),\n"
"            0.5, 1.5);\n"
"        lit *= shade;\n"
"        int li = int(layer);\n"
"        float code = li < 254 ? uMat[li >> 2][li & 3] : 0.0;\n"
"        if (faced && code > 0.5 && uShine > 0.0) { glint = shine(code, base.rgb, light.rgb, lmax, N, nb); lit += glint; }\n"
"        // Halo: the light's colour (its blurred texture, at full brightness) spills onto the texels around it,\n"
"        // not onto the light itself, which is already at full brightness and would clip to white.\n"
"        vec3 hue = textureLod(uBase, vBaseUv, 3.0).rgb * tint;\n"
"        lit += hue / max(max(hue.r, max(hue.g, hue.b)), 0.02) * (r.b * (1.0 - r.a) * 0.5 * uGlowStrength * vis);\n"
"        // Everything stays before the fog mix and fades with vis: no light reads clearer through haze.\n"
"        col = vec4(lit, light.a);\n"
"    }\n"
"    // Starts at 80% fog (200 m of 300) so mid-range silhouettes keep their v0.6.2 contrast.\n"
"    float w = smoothstep(0.80, 0.99, 1.0 - vis) * uSkyWeight;\n"
"    vec2 uv = (gl_FragCoord.xy - uViewportOrigin) / uViewportSize;\n"
"    vec3 sky = textureLod(uSkyTex, uv, 1.7 * (1.0 - w)).rgb;\n"
"    fragColor = vec4(mix(mix(uHazeColor, sky, w), col.rgb, vis), col.a);\n"
     // Bloom mark: a glow core leaves alpha below 0.7 (0 at full glow) for the post pass. Nothing else in the frame
     // writes alpha that low: blending over an opaque frame leaves at least 0.75.
"    if (uBloomOut > 0.5 && r.a * vis > 0.004) fragColor.a = 0.7 * (1.0 - r.a * vis);\n"
"    if (uBldDebug > 2.5)\n"
"        fragColor.rgb = glint;\n"
"    else if (uBldDebug > 1.5)\n"
"        fragColor.rgb = vec3(0.5 * shade);\n"
"    else if (uBldDebug > 0.5)\n"
"        fragColor.rgb = mix(fragColor.rgb, base.a < 254.5 / 255.0 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 1.0), 0.4);\n"
"}\n";

// Shape (elevator) pass: fragment stage only, so the engine's fixed-function lighting still lights the vertices. Unit 0:
// base MODULATE by that colour; unit 1: the engine's haze layer, DECAL. With relief 0 and no sky it is the stock draw.
// Relief and shine as on walls (BLD_LIGHT_SRC), with the vertex colour where walls use the lightmap. With no vertex
// stage there is no eye position to interpolate, so it is rebuilt from the pixel's depth through the projection.
static const char* SHAPE_FRAG_SRC =
"#version 330 compatibility\n"
"uniform sampler2D uBase;\n"
"uniform sampler2D uHaze;\n"
"uniform sampler2D uSkyTex;\n"
"uniform sampler2DArray uRelief;\n"
"uniform float uReliefStrength;\n"
"uniform float uBldDebug;\n"
"uniform float uHasHaze;\n"
"uniform float uSkyWeight;\n"
"uniform vec2 uViewportOrigin;\n"
"uniform vec2 uViewportSize;\n"
"uniform vec3 uSunEye;\n"
"uniform vec3 uUpEye;\n"
"uniform float uSunOn;\n"
"uniform float uSunReal;\n"
"uniform float uShine;\n"
"uniform vec4 uMat[64];\n"
"out vec4 fragColor;\n"
"vec3 vEye;\n";

static const char* SHAPE_MAIN_SRC =
"void main() {\n"
"    vec2 uv = (gl_FragCoord.xy - uViewportOrigin) / uViewportSize;\n"
"    float zn = (2.0 * gl_FragCoord.z - gl_DepthRange.near - gl_DepthRange.far) / gl_DepthRange.diff;\n"
"    vec4 e = gl_ProjectionMatrixInverse * vec4(uv * 2.0 - 1.0, zn, 1.0);\n"
"    vEye = e.xyz / e.w;\n"
"    vec2 tc = gl_TexCoord[0].xy;\n"
"    vec2 dx = dFdx(tc), dy = dFdy(tc);\n"
"    vec3 wx = dFdx(vEye), wy = dFdy(vEye);\n"
"    vec4 base = texture(uBase, tc);\n"
"    vec4 col = base * gl_Color;\n"
"    vec4 haze = uHasHaze > 0.5 ? texture(uHaze, gl_TexCoord[1].xy) : vec4(0.0);\n"
"    float shade = 1.0;\n"
"    vec3 glint = vec3(0.0);\n"
"    if (uReliefStrength > 0.0 && base.a < 254.5 / 255.0) {\n"
"        float layer = floor(254.5 - base.a * 255.0);\n"
"        vec2 g = texture(uRelief, vec3(tc, layer)).rg * 2.0 - 1.0;\n"
"        float lmax = max(gl_Color.r, max(gl_Color.g, gl_Color.b));\n"
"        vec3 N, nb;\n"
"        bool faced = uSunOn > 0.5 && reliefNormal(g, wx, wy, dx, dy, N, nb);\n"
"        shade = clamp(faced ? sunShade(N, nb, lmax) : uSunOn > 0.5 ? 1.0 : 1.0 + uReliefStrength * 0.7071 * (g.x + g.y),\n"
"            0.5, 1.5);\n"
"        col.rgb *= shade;\n"
"        int li = int(layer);\n"
"        float code = li < 254 ? uMat[li >> 2][li & 3] : 0.0;\n"
"        if (faced && code > 0.5 && uShine > 0.0) { glint = shine(code, base.rgb, gl_Color.rgb, lmax, N, nb); col.rgb += glint; }\n"
"    }\n"
"    float w = smoothstep(0.80, 0.99, haze.a) * uSkyWeight;\n"
"    vec3 sky = textureLod(uSkyTex, uv, 1.7 * (1.0 - w)).rgb;\n"
"    fragColor = vec4(mix(col.rgb, mix(haze.rgb, sky, w), haze.a), col.a);\n"
"    if (uBldDebug > 2.5)\n"
"        fragColor.rgb = glint;\n"
"    else if (uBldDebug > 1.5)\n"
"        fragColor.rgb = vec3(0.5 * shade);\n"
"    else if (uBldDebug > 0.5)\n"
"        fragColor.rgb = mix(fragColor.rgb, base.a < 254.5 / 255.0 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 1.0), 0.4);\n"
"}\n";

static GLuint gShapeProg = 0;
static GLint gLocShapeSkyWeight = -1, gLocShapeVpOrigin = -1, gLocShapeVpSize = -1, gLocShapeRelief = -1,
	gLocShapeDebug = -1, gLocShapeHasHaze = -1, gLocShapeSunEye = -1, gLocShapeUpEye = -1, gLocShapeSunOn = -1,
	gLocShapeSunReal = -1, gLocShapeShine = -1, gLocShapeMat = -1;
static unsigned gShapeMatUploaded = 0; // gMatCode is in the shape program when it matches gMatVersion
static GLuint gStructProg = 0;
static GLint gLocStructHazeDist = -1;
static GLint gLocStructVisDist = -1;
static GLint gLocStructHazeColor = -1;
static GLint gLocStructSkyWeight = -1;
static GLint gLocStructVpOrigin = -1;
static GLint gLocStructVpSize = -1;
static GLint gLocStructReliefStrength = -1;
static GLint gLocStructGlowStrength = -1;
static GLint gLocStructBldDebug = -1;
static GLint gLocStructAtSeed = -1, gLocStructAtCount = -1, gLocStructAtKey = -1, gLocStructAtInfo = -1;
static bool gAntiTile = true;      // TangerineTrees::SetAntiTile
static float gAtSeed = 0.0f;       // the building being drawn, 0..1020: copies vary apart
static int gAtCount = 0;           // decoded masters from antitile.csv that hold a relief layer (at most 16)
static float gAtKey[16 * 4], gAtInfo[16 * 4];
static int gBldDebug = 0;          // TangerineTrees::SetBuildingDebug: 1 swaps tinted, 2 the relief's light factor alone
static bool gBldNormals = true;    // TangerineTrees::SetBuildingNormals: relief lit by the map's sun, 0 from the top left
static GLint gLocStructSunEye = -1, gLocStructUpEye = -1, gLocStructSunOn = -1;
static float gBldShine = 0.2f;     // TangerineTrees::SetBuildingShine: highlights and sky reflection from materials.csv
                                   // (0.2: the user's choice in game; 1 was a bit too strong)
static float gMatCode[256];        // per relief layer: metal * 16 + roughness (0 = no material)
static unsigned gMatVersion = 1, gMatUploaded = 0; // gMatCode is in the structure program when they match
static GLint gLocStructMat = -1, gLocStructSunReal = -1, gLocStructShine = -1, gLocStructBloomOut = -1;
// Camera rotation (world to eye, GL column-major 3x3), read where the terrain is drawn: there the modelview is the
// camera's own matrix, while a building's draw adds the building's rotation. Older than 250 ms, it is not used.
static float gViewRot[9];
static LARGE_INTEGER gViewTick = {};
// The map's sun. Planet::load (0x4aa270) writes the shadow-casting planet's light direction, pointing away from the sun,
// to Planet::shadowDirection and sets Planet::shadows; the engine's player shadows read the same two
// (ShapeBase::onSimRenderQueryImage). Pointers so the tests can stand in for the engine.
#ifdef TANGERINE_TEST
static const float kTestNoSunDir[3] = {};
static const char kTestNoShadows = 0;
static const float* gPlanetShadowDir = kTestNoSunDir;
static const char* gPlanetShadows = &kTestNoShadows;
#else
static const float* gPlanetShadowDir = (const float*)0x6d24fc;
static const char* gPlanetShadows = (const char*)0x725038;
#endif
static GLuint gBldReliefTex = 0;   // TEX_ID_BLDRELIEF once uploaded
static float gBldRelief = 1.0f;    // TangerineTrees::SetBuildingRelief
static float gBldGlow = 1.0f;      // TangerineTrees::SetBuildingGlow
static float gBldDetailRange = 6.0f; // TangerineTrees::SetBuildingDetail: each interior detail level kept to k x its range
static bool gBldDetailPatched = false;

static HGLRC gLastContext = NULL;
static bool gGlReady = false;
static bool gGlFailed = false;
static std::string gGlVersionStr;
static std::string gGlRendererStr;

static GLuint gTerrainProg = 0;
static GLint gLocMatMap = -1;
static GLint gLocPhysLut = -1;
static GLint gLocTileArray = -1;
static GLint gLocLightMap = -1;
static GLint gLocNormalArray = -1;
static GLint gLocDetailArray = -1;
static GLint gLocSkyTex = -1;
static GLint gLocMode = -1;
static GLint gLocHasTileArray = -1;
static GLint gLocHasNormalArray = -1;
static GLint gLocHasDetailArray = -1;
static GLint gLocHasSkyTex = -1;
static GLint gLocTileSliceCount = -1;
static GLint gLocSquareSize = -1;
static GLint gLocAlpha = -1;
static GLint gLocShowGrid = -1;
static GLint gLocHazeColor = -1;
static GLint gLocStockSky = -1;
static GLint gLocDetailStrength = -1;
static GLint gLocNormalStrength = -1;
static GLint gLocLightingStrength = -1;
static GLint gLocSunDir = -1;
static GLint gLocViewportOrigin = -1;
static GLint gLocViewportSize = -1;
static const int kSkyTexW = 256;
static const int kSkyTexH = 128;
static const int kSkyPboMip = 3;   // 256x128 -> mip 3 is 32x16 (2048 bytes)
static const int kSkyPboW = 32;
static const int kSkyPboH = 16;

static GLint gLocSkyBlend = -1;
static GLint gLocSkyClamp = -1;
static GLint gLocAtmoFog = -1;
static GLint gLocHazeDist = -1;
static GLint gLocVisDist = -1;
static GLint gLocOcclusionStrength = -1;
static GLint gLocSkyAmbient = -1;
static GLint gLocFacetStrength = -1;
static GLint gLocEdgeStrength = -1;
static GLint gLocPolyGridStrength = -1;
static GLint gLocPicmip = -1;
static GLint gLocSaturation = -1;
static GLint gLocShadowLift = -1;
static GLint gLocMist = -1;
static GLint gLocMapNormals = -1;
static GLint gLocHasMapNormals = -1;
static GLint gLocMistFade = -1;
static GLint gLocSceneTex = -1;

static GLuint gMatMapTex = 0;
static GLuint gPhysLutTex = 0;
static GLuint gTileArrayTex = 0;
static GLuint gLightMapTex = 0;
static GLuint gNormalArrayTex = 0;
static GLuint gDetailArrayTex = 0;
static GLuint gSkyTex = 0;
static GLuint gSkyFbo = 0;
static bool gHasTileArray = false;
static bool gHasNormalArray = false;
static bool gHasDetailArray = false;
static bool gHasSkyTex = false;
static int gTileArrayRes = 0;
static int gTileSliceCount = 0;
static int gOverrideCount = 0;
static int gNormalOverrideCount = 0;

static GLuint gVao = 0;
static GLuint gVbo = 0;
static GLuint gEbo = 0;
static bool gFxaa = true;             // FXAA over the 3D view, before the HUD draws over it
static GLuint gFxaaProg = 0;
static bool gFxaaFailed = false;      // shader failed on this context: stay stock
static GLint gFxaaTexW = 0, gFxaaTexH = 0; // TEX_ID_FXAA's allocated size
static GLint gLocFxaaTex = -1, gLocFxaaRcp = -1, gLocFxaaOrigin = -1;
static float gSharpen = 0.3f;          // contrast-adaptive sharpening after FXAA, 0..1 (0 = off)
static GLuint gSharpProg = 0;
static bool gSharpFailed = false;
static GLint gLocSharpTex = -1, gLocSharpRcp = -1, gLocSharpOrigin = -1, gLocSharpAmount = -1;
static float gBloom = 1.0f;            // bloom from remastered buildings' glow cores, 0..4 (0 = off)
static int gBloomDebug = 0;            // TangerineTrees::SetBloomDebug: 1 the glow marks alone, 2 the bloom alone
static GLuint gBloomProg = 0, gBloomFbo = 0;
static bool gBloomFailed = false;
static GLint gBloomW = 0, gBloomH = 0; // TEX_ID_BLOOM_A/B's allocated size (a quarter of the view)
static GLint gLocBloomTex = -1, gLocBloomMode = -1, gLocBloomDir = -1, gLocBloomSigma = -1, gLocBloomRcp = -1,
	gLocBloomOrigin = -1, gLocBloomAmount = -1;
static GLuint gSceneFbo = 0;          // sky + haze bank: what far terrain and buildings dissolve into
static bool gSceneValid = false;      // TEX_ID_SCENE holds this frame's view
static float gMistDist = 0.0f;        // set by the last terrain pass: visibleDistance, or 0 = draw no haze bank
static float gMistFade[2] = { 0.0f, 0.0f }; // world heights, one pair per map
static uint64_t gMistEpoch = 0;       // gCacheEpoch gMistFade was computed for (0 = none)
static uint64_t gMapNormalsEpoch = 0; // gCacheEpoch the per-map normals texture was built for (0 = none)
static const void* gMapNormalsBlock = NULL;
enum { BackdropPending, BackdropDone, BackdropUsed };
static int gBackdrop = BackdropPending; // Pending at frame start, Done before the first building or terrain, Used after terrain
static size_t gVboCapacityVerts = 0;
static size_t gEboCapacityIndices = 0;

static const void* gLastBlock = NULL;
static const uint8_t* gLastMatMap = NULL;
static const void* gLastMatList = NULL;
static uint32_t gLastMatMapHash = 0;

// Zero-stall async decode + incremental GPU upload state (4 slices/frame -> < 2ms/frame!).
enum StreamStage { StreamIdle = 0, StreamWaitAsync = 1, StreamUploading = 2 };
struct StreamUploadState {
	StreamStage stage;
	int targetRes;
	int mipLevels;
	int denseCount;
	int sliceCount;
	int overrideLoaded;
	int normalLoaded;
	int nextSlice;
	bool glAllocated;
	double maxBatchMs;
	std::vector<int> usedMats;
	std::vector<std::string> tilePaths;
	std::vector<std::string> nrmPaths;
	std::vector<std::vector<uint8_t>> stockTiles;
	std::vector<int> stockW;
	std::vector<int> stockH;
	std::vector<std::string> detPaths;
};
static StreamUploadState gStream = {};
static AsyncDecodeJob* gAsyncJob = NULL;
static bool gClearCacheWhenJobIdle = false;

static std::vector<DiagVert> gVerts;
static std::vector<uint16_t> gVertIds;
static std::vector<uint16_t> gIndices;
static std::vector<float> gSmoothNormals;
static MaterialRecord gMatRecords[256];
static int gMatListCount = 0;

struct FrameStats {
	int squareSize;
	int trsVertCount;
	int level0Squares;
	int level0DynSquares;
	int midSquares;
	int farSquares;
	int emittedTris;
	double lastRenderMs;
};
static FrameStats gStats = {};

static uint32_t quickHashMatMap(const uint8_t* data, size_t len) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < len; i += 64) {
		h ^= data[i];
		h *= 16777619u;
	}
	return h;
}

// src2, src3: further parts appended to src (shared GLSL), in order.
static GLuint compileShader(GLenum type, const char* src, const char* src2 = NULL, const char* src3 = NULL) {
	GLuint sh = glfn.glCreateShader(type);
	if (!sh) return 0;
	const char* parts[3] = { src, src2, src3 };
	glfn.glShaderSource(sh, src3 ? 3 : src2 ? 2 : 1, parts, NULL);
	glfn.glCompileShader(sh);
	GLint ok = 0;
	glfn.glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[1024] = {};
		GLsizei n = 0;
		glfn.glGetShaderInfoLog(sh, sizeof(log) - 1, &n, log);
		print("TangerineTrees: shader compile error: %s", log);
		glfn.glDeleteShader(sh);
		return 0;
	}
	return sh;
}

// vsrc NULL: fragment stage only, the vertices keep fixed-function processing (lighting).
static GLuint buildProgram(const char* vsrc, const char* fsrc, const char* fsrc2 = NULL, const char* fsrc3 = NULL) {
	GLuint vs = vsrc ? compileShader(GL_VERTEX_SHADER, vsrc) : 0;
	if (vsrc && !vs) return 0;
	GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsrc, fsrc2, fsrc3);
	if (!fs) {
		if (vs) glfn.glDeleteShader(vs);
		return 0;
	}
	GLuint prog = glfn.glCreateProgram();
	if (vs) glfn.glAttachShader(prog, vs);
	glfn.glAttachShader(prog, fs);
	glfn.glLinkProgram(prog);
	if (vs) glfn.glDeleteShader(vs);
	glfn.glDeleteShader(fs);
	GLint ok = 0;
	glfn.glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[1024] = {};
		GLsizei n = 0;
		glfn.glGetProgramInfoLog(prog, sizeof(log) - 1, &n, log);
		print("TangerineTrees: program link error: %s", log);
		glfn.glDeleteProgram(prog);
		return 0;
	}
	return prog;
}

static void dropBuildingSwaps(bool contextLost);

static void resetGLHandlesForNewContext() {
	dropBuildingSwaps(true); // the old context's textures are gone with it
	gTerrainProg = 0;
	gStructProg = 0;
	gShapeProg = 0;
	gVbo = 0;
	gEbo = 0;
	gVao = 0;
	gVboCapacityVerts = 0;
	gEboCapacityIndices = 0;
	gMatMapTex = 0;
	gPhysLutTex = 0;
	gTileArrayTex = 0;
	gLightMapTex = 0;
	gNormalArrayTex = 0;
	gDetailArrayTex = 0;
	gSkyTex = 0;
	gSkyFbo = 0;
	gSceneFbo = 0;
	gSceneValid = false;
	gFxaaProg = 0;
	gFxaaFailed = false;
	gSharpProg = 0;
	gSharpFailed = false;
	gBloomProg = gBloomFbo = 0;
	gBloomFailed = false;
	gBloomW = gBloomH = 0;
	gFxaaTexW = gFxaaTexH = 0;
	gMistDist = 0.0f;
	gMapNormalsEpoch = 0;
	gMapNormalsBlock = NULL;
	gSkyPbo[0] = gSkyPbo[1] = 0;
	gSkyPboPrimed[0] = gSkyPboPrimed[1] = false;
	gSkyPboIdx = 0;
	gHasSkyAvg = false;
	gSkyBlitValid = false;
	gSkyPboTimerInit = false;
	gLastSkyVp[0] = gLastSkyVp[1] = 0;
	gHasTileArray = false;
	gHasNormalArray = false;
	gHasDetailArray = false;
	gHasSkyTex = false;
	gTileArrayRes = 0;
	gTileSliceCount = 0;
	gOverrideCount = 0;
	gNormalOverrideCount = 0;
	gLastBlock = NULL;
	gLastMatMap = NULL;
	gLastMatList = NULL;
	gStream.stage = StreamIdle;
	gStream.glAllocated = false;
	gGlReady = false;
	gGlFailed = false;
}

#ifdef TANGERINE_TEST
static void releaseGLResources() {
	if (gGlReady) {
		if (gTerrainProg) glfn.glDeleteProgram(gTerrainProg);
		if (gStructProg) glfn.glDeleteProgram(gStructProg);
		if (gShapeProg) glfn.glDeleteProgram(gShapeProg);
		if (gVbo) glfn.glDeleteBuffers(1, &gVbo);
		if (gEbo) glfn.glDeleteBuffers(1, &gEbo);
		if (gVao) glfn.glDeleteVertexArrays(1, &gVao);
		if (gMatMapTex) glDeleteTextures(1, &gMatMapTex);
		if (gPhysLutTex) glDeleteTextures(1, &gPhysLutTex);
		if (gTileArrayTex) glDeleteTextures(1, &gTileArrayTex);
		if (gLightMapTex) glDeleteTextures(1, &gLightMapTex);
		if (gNormalArrayTex) glDeleteTextures(1, &gNormalArrayTex);
		if (gDetailArrayTex) glDeleteTextures(1, &gDetailArrayTex);
		if (gSkyTex) glDeleteTextures(1, &gSkyTex);
		if (gSkyFbo && glfn.hasFboBlit) glfn.glDeleteFramebuffers(1, &gSkyFbo);
		if (gSceneFbo) {
			glfn.glDeleteFramebuffers(1, &gSceneFbo);
			glDeleteTextures(1, &TEX_ID_SCENE);
		}
		if (gMapNormalsEpoch) glDeleteTextures(1, &TEX_ID_MAPNORMALS);
		if (gFxaaProg) glfn.glDeleteProgram(gFxaaProg);
		if (gSharpProg) glfn.glDeleteProgram(gSharpProg);
		if (gBloomProg) glfn.glDeleteProgram(gBloomProg);
		if (gBloomFbo) glfn.glDeleteFramebuffers(1, &gBloomFbo);
		if (gBloomW) {
			const GLuint ids[2] = { TEX_ID_BLOOM_A, TEX_ID_BLOOM_B };
			glDeleteTextures(2, ids);
		}
		if (gFxaaTexW) glDeleteTextures(1, &TEX_ID_FXAA);
		if (glfn.hasPbo && (gSkyPbo[0] || gSkyPbo[1])) glfn.glDeleteBuffers(2, gSkyPbo);
	}
	resetGLHandlesForNewContext();
	gLastContext = NULL;
}
#endif

// Self-contained RAII GL state guard for texture & mipmap uploads (prevents unpack/PBO/binding leaks, M08).
struct ScopedGlUploadState {
	GLint prevActive;
	GLint prevTex0, prevTex1, prevTex2Arr, prevTex3, prevTex4Arr, prevTex5Arr;
	GLint prevUnpackAlign, prevUnpackRowLen, prevUnpackSkipPix, prevUnpackSkipRows;
	GLint prevUnpackBuf;
	bool savedUnpackBuf;

	ScopedGlUploadState()
		: prevActive(GL_TEXTURE0), prevTex0(0), prevTex1(0), prevTex2Arr(0),
		  prevTex3(0), prevTex4Arr(0), prevTex5Arr(0),
		  prevUnpackAlign(4), prevUnpackRowLen(0), prevUnpackSkipPix(0), prevUnpackSkipRows(0),
		  prevUnpackBuf(0), savedUnpackBuf(false) {
		glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
		glfn.glActiveTexture(GL_TEXTURE0); glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);
		glfn.glActiveTexture(GL_TEXTURE1); glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex1);
		glfn.glActiveTexture(GL_TEXTURE2); glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex2Arr);
		glfn.glActiveTexture(GL_TEXTURE3); glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex3);
		glfn.glActiveTexture(GL_TEXTURE4); glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex4Arr);
		glfn.glActiveTexture(GL_TEXTURE5); glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex5Arr);
		glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlign);
		glGetIntegerv(GL_UNPACK_ROW_LENGTH, &prevUnpackRowLen);
		glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &prevUnpackSkipPix);
		glGetIntegerv(GL_UNPACK_SKIP_ROWS, &prevUnpackSkipRows);
		if (glfn.hasPbo) {
			glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prevUnpackBuf);
			if (prevUnpackBuf != 0) glfn.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
			savedUnpackBuf = true;
		}
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
		glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
		glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
	}

	~ScopedGlUploadState() {
		if (savedUnpackBuf && prevUnpackBuf != 0) {
			glfn.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)prevUnpackBuf);
		}
		glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlign);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, prevUnpackRowLen);
		glPixelStorei(GL_UNPACK_SKIP_PIXELS, prevUnpackSkipPix);
		glPixelStorei(GL_UNPACK_SKIP_ROWS, prevUnpackSkipRows);
		glfn.glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTex5Arr);
		glfn.glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTex4Arr);
		glfn.glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex3);
		glfn.glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTex2Arr);
		glfn.glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex1);
		glfn.glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex0);
		glfn.glActiveTexture((GLenum)prevActive);
	}
};

static bool ensureGLReady() {
	HGLRC cur = wglGetCurrentContext();
	if (!cur) return false;

	// Detect both HGLRC changes AND reused HGLRC handles after Alt-Tab destruction (M10).
	bool ctxRecreated = (cur != gLastContext);
	if (!ctxRecreated && gGlReady) {
		if ((glfn.glIsProgram && !glfn.glIsProgram(gTerrainProg)) ||
			(glfn.glIsVertexArray && !glfn.glIsVertexArray(gVao))) {
			ctxRecreated = true;
		}
	}
	if (ctxRecreated) {
		resetGLHandlesForNewContext();
		gLastContext = cur;
	}

	if (gGlReady) return true;
	// Never retry or flood console every frame on a context where GL 3.3 init failed (H05).
	if (gGlFailed) return false;

	if (!loadGLFuncs()) {
		gGlFailed = true;
		print("TangerineTrees: OpenGL 3.3 extensions unavailable.");
		return false;
	}

	const char* ver = (const char*)glGetString(GL_VERSION);
	const char* ren = (const char*)glGetString(GL_RENDERER);
	gGlVersionStr = ver ? ver : "unknown";
	gGlRendererStr = ren ? ren : "unknown";

	gTerrainProg = buildProgram(TERRAIN_VERT_SRC, TERRAIN_FRAG_SRC);
	if (!gTerrainProg) {
		gGlFailed = true;
		return false;
	}

	gLocMatMap = glfn.glGetUniformLocation(gTerrainProg, "uMatMap");
	gLocPhysLut = glfn.glGetUniformLocation(gTerrainProg, "uPhysLut");
	gLocTileArray = glfn.glGetUniformLocation(gTerrainProg, "uTileArray");
	gLocLightMap = glfn.glGetUniformLocation(gTerrainProg, "uLightMap");
	gLocNormalArray = glfn.glGetUniformLocation(gTerrainProg, "uNormalArray");
	gLocDetailArray = glfn.glGetUniformLocation(gTerrainProg, "uDetailArray");
	gLocSkyTex = glfn.glGetUniformLocation(gTerrainProg, "uSkyTex");
	gLocMode = glfn.glGetUniformLocation(gTerrainProg, "uMode");
	gLocHasTileArray = glfn.glGetUniformLocation(gTerrainProg, "uHasTileArray");
	gLocHasNormalArray = glfn.glGetUniformLocation(gTerrainProg, "uHasNormalArray");
	gLocHasDetailArray = glfn.glGetUniformLocation(gTerrainProg, "uHasDetailArray");
	gLocHasSkyTex = glfn.glGetUniformLocation(gTerrainProg, "uHasSkyTex");
	gLocTileSliceCount = glfn.glGetUniformLocation(gTerrainProg, "uTileSliceCount");
	gLocSquareSize = glfn.glGetUniformLocation(gTerrainProg, "uSquareSize");
	gLocAlpha = glfn.glGetUniformLocation(gTerrainProg, "uAlpha");
	gLocShowGrid = glfn.glGetUniformLocation(gTerrainProg, "uShowGrid");
	gLocHazeColor = glfn.glGetUniformLocation(gTerrainProg, "uHazeColor");
	gLocStockSky = glfn.glGetUniformLocation(gTerrainProg, "uStockSky");
	gLocDetailStrength = glfn.glGetUniformLocation(gTerrainProg, "uDetailStrength");
	gLocNormalStrength = glfn.glGetUniformLocation(gTerrainProg, "uNormalStrength");
	gLocLightingStrength = glfn.glGetUniformLocation(gTerrainProg, "uLightingStrength");
	gLocSunDir = glfn.glGetUniformLocation(gTerrainProg, "uSunDir");
	gLocViewportOrigin = glfn.glGetUniformLocation(gTerrainProg, "uViewportOrigin");
	gLocViewportSize = glfn.glGetUniformLocation(gTerrainProg, "uViewportSize");
	gLocSkyBlend = glfn.glGetUniformLocation(gTerrainProg, "uSkyBlend");
	gLocSkyClamp = glfn.glGetUniformLocation(gTerrainProg, "uSkyClamp");
	gLocAtmoFog = glfn.glGetUniformLocation(gTerrainProg, "uAtmoFog");
	gLocHazeDist = glfn.glGetUniformLocation(gTerrainProg, "uHazeDist");
	gLocVisDist = glfn.glGetUniformLocation(gTerrainProg, "uVisDist");
	gLocOcclusionStrength = glfn.glGetUniformLocation(gTerrainProg, "uOcclusionStrength");
	gLocSkyAmbient = glfn.glGetUniformLocation(gTerrainProg, "uSkyAmbient");
	gLocFacetStrength = glfn.glGetUniformLocation(gTerrainProg, "uFacetStrength");
	gLocEdgeStrength = glfn.glGetUniformLocation(gTerrainProg, "uEdgeStrength");
	gLocPolyGridStrength = glfn.glGetUniformLocation(gTerrainProg, "uPolyGridStrength");
	gLocPicmip = glfn.glGetUniformLocation(gTerrainProg, "uPicmip");
	gLocSaturation = glfn.glGetUniformLocation(gTerrainProg, "uSaturation");
	gLocShadowLift = glfn.glGetUniformLocation(gTerrainProg, "uShadowLift");
	gLocMist = glfn.glGetUniformLocation(gTerrainProg, "uMist");
	gLocMapNormals = glfn.glGetUniformLocation(gTerrainProg, "uMapNormals");
	gLocHasMapNormals = glfn.glGetUniformLocation(gTerrainProg, "uHasMapNormals");
	gLocMistFade = glfn.glGetUniformLocation(gTerrainProg, "uMistFade");
	gLocSceneTex = glfn.glGetUniformLocation(gTerrainProg, "uSceneTex");

	// Optional: if this fails to build, structures simply keep the stock fog path.
	gStructProg = buildProgram(STRUCT_VERT_SRC, STRUCT_FRAG_SRC, BLD_LIGHT_SRC, STRUCT_MAIN_SRC);
	if (gStructProg) {
		gLocStructHazeDist = glfn.glGetUniformLocation(gStructProg, "uHazeDist");
		gLocStructVisDist = glfn.glGetUniformLocation(gStructProg, "uVisDist");
		gLocStructHazeColor = glfn.glGetUniformLocation(gStructProg, "uHazeColor");
		gLocStructSkyWeight = glfn.glGetUniformLocation(gStructProg, "uSkyWeight");
		gLocStructVpOrigin = glfn.glGetUniformLocation(gStructProg, "uViewportOrigin");
		gLocStructVpSize = glfn.glGetUniformLocation(gStructProg, "uViewportSize");
		gLocStructReliefStrength = glfn.glGetUniformLocation(gStructProg, "uReliefStrength");
		gLocStructGlowStrength = glfn.glGetUniformLocation(gStructProg, "uGlowStrength");
		gLocStructBldDebug = glfn.glGetUniformLocation(gStructProg, "uBldDebug");
		gLocStructSunEye = glfn.glGetUniformLocation(gStructProg, "uSunEye");
		gLocStructUpEye = glfn.glGetUniformLocation(gStructProg, "uUpEye");
		gLocStructSunOn = glfn.glGetUniformLocation(gStructProg, "uSunOn");
		gLocStructMat = glfn.glGetUniformLocation(gStructProg, "uMat");
		gLocStructSunReal = glfn.glGetUniformLocation(gStructProg, "uSunReal");
		gLocStructShine = glfn.glGetUniformLocation(gStructProg, "uShine");
		gLocStructBloomOut = glfn.glGetUniformLocation(gStructProg, "uBloomOut");
		gMatUploaded = 0; // a new program holds no materials yet
		gLocStructAtSeed = glfn.glGetUniformLocation(gStructProg, "uAtSeed");
		gLocStructAtCount = glfn.glGetUniformLocation(gStructProg, "uAtCount");
		gLocStructAtKey = glfn.glGetUniformLocation(gStructProg, "uAtKey");
		gLocStructAtInfo = glfn.glGetUniformLocation(gStructProg, "uAtInfo");
		GLint prevProg = 0;
		glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
		glfn.glUseProgram(gStructProg);
		glfn.glUniform1i(glfn.glGetUniformLocation(gStructProg, "uBase"), 0);
		glfn.glUniform1i(glfn.glGetUniformLocation(gStructProg, "uLight"), 1);
		glfn.glUniform1i(glfn.glGetUniformLocation(gStructProg, "uSkyTex"), 6);
		glfn.glUniform1i(glfn.glGetUniformLocation(gStructProg, "uRelief"), 7);
		glfn.glUseProgram((GLuint)prevProg);
	}
	gShapeProg = buildProgram(NULL, SHAPE_FRAG_SRC, BLD_LIGHT_SRC, SHAPE_MAIN_SRC);
	if (gShapeProg) {
		gLocShapeSkyWeight = glfn.glGetUniformLocation(gShapeProg, "uSkyWeight");
		gLocShapeVpOrigin = glfn.glGetUniformLocation(gShapeProg, "uViewportOrigin");
		gLocShapeVpSize = glfn.glGetUniformLocation(gShapeProg, "uViewportSize");
		gLocShapeRelief = glfn.glGetUniformLocation(gShapeProg, "uReliefStrength");
		gLocShapeDebug = glfn.glGetUniformLocation(gShapeProg, "uBldDebug");
		gLocShapeHasHaze = glfn.glGetUniformLocation(gShapeProg, "uHasHaze");
		gLocShapeSunEye = glfn.glGetUniformLocation(gShapeProg, "uSunEye");
		gLocShapeUpEye = glfn.glGetUniformLocation(gShapeProg, "uUpEye");
		gLocShapeSunOn = glfn.glGetUniformLocation(gShapeProg, "uSunOn");
		gLocShapeSunReal = glfn.glGetUniformLocation(gShapeProg, "uSunReal");
		gLocShapeShine = glfn.glGetUniformLocation(gShapeProg, "uShine");
		gLocShapeMat = glfn.glGetUniformLocation(gShapeProg, "uMat");
		GLint prevProg = 0;
		glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
		glfn.glUseProgram(gShapeProg);
		glfn.glUniform1i(glfn.glGetUniformLocation(gShapeProg, "uBase"), 0);
		glfn.glUniform1i(glfn.glGetUniformLocation(gShapeProg, "uHaze"), 1);
		glfn.glUniform1i(glfn.glGetUniformLocation(gShapeProg, "uSkyTex"), 6);
		glfn.glUniform1i(glfn.glGetUniformLocation(gShapeProg, "uRelief"), 7);
		glfn.glUseProgram((GLuint)prevProg);
	}

	gMatMapTex = TEX_ID_MATMAP;
	gPhysLutTex = TEX_ID_PHYSLUT;
	gTileArrayTex = TEX_ID_TILES;
	gLightMapTex = TEX_ID_LIGHT;
	gNormalArrayTex = TEX_ID_NORMALS;
	gDetailArrayTex = TEX_ID_DETAIL;
	if (glfn.hasFboBlit) {
		GLint prevActive = GL_TEXTURE0, prevTex6 = 0, prevDrawFbo = 0, prevUnpackBuf = 0;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
		if (glfn.hasPbo) {
			glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &prevUnpackBuf);
			if (prevUnpackBuf != 0) glfn.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
		}
		gSkyTex = TEX_ID_SKY;
		glfn.glActiveTexture(GL_TEXTURE6);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);
		glBindTexture(GL_TEXTURE_2D, gSkyTex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kSkyTexW, kSkyTexH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glfn.glGenFramebuffers(1, &gSkyFbo);
		glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gSkyFbo);
		glfn.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gSkyTex, 0);
		GLenum fboStatus = glfn.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
		glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
		glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex6);
		glfn.glActiveTexture((GLenum)prevActive);
		if (glfn.hasPbo && prevUnpackBuf != 0) {
			glfn.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)prevUnpackBuf);
		}
		if (fboStatus != GL_FRAMEBUFFER_COMPLETE) {
			if (gSkyFbo) glfn.glDeleteFramebuffers(1, &gSkyFbo);
			gSkyFbo = 0;
			gSkyTex = 0;
		} else if (glfn.hasPbo) {
			GLint prevPackBuf = 0;
			glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prevPackBuf);
			glfn.glGenBuffers(2, gSkyPbo);
			for (int i = 0; i < 2; ++i) {
				glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, gSkyPbo[i]);
				glfn.glBufferData(GL_PIXEL_PACK_BUFFER, 2 * kSkyPboW * kSkyPboH * 4, NULL, GL_STREAM_READ);
				gSkyPboPrimed[i] = false;
			}
			glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prevPackBuf);
			gSkyPboIdx = 0;
		}
	}

	GLint prevVao = 0, prevBuf = 0;
	glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);

	glfn.glGenVertexArrays(1, &gVao);
	glfn.glGenBuffers(1, &gVbo);
	glfn.glGenBuffers(1, &gEbo);
	glfn.glBindVertexArray(gVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, gVbo);
	glfn.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gEbo);
	glfn.glEnableVertexAttribArray(0);
	glfn.glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(DiagVert), (const void*)0);
	glfn.glEnableVertexAttribArray(1);
	glfn.glVertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, sizeof(DiagVert), (const void*)12);
	glfn.glEnableVertexAttribArray(2);
	glfn.glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(DiagVert), (const void*)16);
	glfn.glEnableVertexAttribArray(3);
	glfn.glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(DiagVert), (const void*)20);
	glfn.glEnableVertexAttribArray(4);
	glfn.glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, sizeof(DiagVert), (const void*)24);
	glfn.glEnableVertexAttribArray(5);
	glfn.glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, sizeof(DiagVert), (const void*)36);
	glfn.glBindVertexArray((GLuint)prevVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prevBuf);

	gGlReady = true;
	return true;
}

// Fast GPU-only downsample (~0.02 ms) of the live rendered sky (stock or MarmaladeSkies)
// taken immediately before stock terrain draws into the viewport backbuffer.
// Rate-limited to ~125 Hz (8 ms) blit/mipmap for crisp zero-lag sky-dissolve tracking during
// fast camera turns and ~10 Hz (100 ms) async PBO readback for distant building/tower fog sync.
// Compute the screen-space UV.y (0=bottom, 1=top) of a sky band just below the projected
// world horizon, adjusted downward with camera pitch so distant 300m structures/bridges
// match the below-horizon haze behind them instead of overhead clouds.
static float computeBelowHorizonSkyUvY(const char* cam, float fallbackCamFwdZ) {
	float cz = isfinite(fallbackCamFwdZ) ? fallbackCamFwdZ : 0.0f;
	if (cz < -1.0f) cz = -1.0f;
	else if (cz > 1.0f) cz = 1.0f;

	const float downPitch = (cz < 0.0f) ? -cz : 0.0f;
	float targetSinZ = -(0.105f + 0.55f * downPitch);
	if (targetSinZ < -0.45f) targetSinZ = -0.45f;
	const float targetCosZ = sqrtf((std::max)(1e-4f, 1.0f - targetSinZ * targetSinZ));

	float horizonUvY = 0.5f;
	float sampleUvY = 0.44f;
	bool usedCameraProj = false;

	if (cam && *(const int*)(cam + 0x04) == 0) {
		const float* m = (const float*)(cam + 0x74);
		const float fWsY = *(const float*)(cam + 0x15c);
		const float fWcX = *(const float*)(cam + 0x160);
		const float fWcY = *(const float*)(cam + 0x164);
		const float fNear = *(const float*)(cam + 0x1a8);
		if (isfinite(fWsY) && isfinite(fWcX) && isfinite(fWcY) && isfinite(fNear) &&
			isfinite(m[2]) && isfinite(m[5]) && isfinite(m[8]) &&
			fabsf(fWsY) > 1e-5f && fabsf(fNear) > 1e-5f) {
			const float camFwdZProj = fWcX * m[2] + fNear * m[5] + fWcY * m[8];
			const float camUpZProj = fWsY * m[8];
			if (fabsf(camUpZProj) > 1e-4f) {
				horizonUvY = 0.5f - 0.5f * (camFwdZProj / camUpZProj);
				const float sinP = (std::max)(-0.999f, (std::min)(0.999f, m[5]));
				const float cosP = sqrtf((std::max)(1e-4f, 1.0f - sinP * sinP));
				const float yCam = targetCosZ * cosP + targetSinZ * sinP;
				const float zCam = targetSinZ * cosP - targetCosZ * sinP;
				const float denom = fWsY * (m[8] / cosP);
				if (yCam > 1e-3f && fabsf(denom) > 1e-5f) {
					const float ndcY = (fNear * (zCam / yCam) - fWcY) / denom;
					sampleUvY = 0.5f + 0.5f * ndcY;
					usedCameraProj = true;
				}
			}
		}
	}

	if (!usedCameraProj) {
		const float sinP = (std::max)(-0.99f, (std::min)(0.99f, cz));
		const float cosP = sqrtf((std::max)(1e-4f, 1.0f - sinP * sinP));
		horizonUvY = 0.5f - 0.5f * (sinP / cosP);
		const float yCam = targetCosZ * cosP + targetSinZ * sinP;
		const float zCam = targetSinZ * cosP - targetCosZ * sinP;
		sampleUvY = (yCam > 1e-3f) ? (0.5f + 0.5f * (zCam / yCam)) : (horizonUvY - 0.08f);
	}

	const float minBelow = 0.75f / (float)kSkyPboH;
	const float maxBelow = 0.22f;
	if (sampleUvY > horizonUvY - minBelow) sampleUvY = horizonUvY - minBelow;
	if (sampleUvY < horizonUvY - maxBelow) sampleUvY = horizonUvY - maxBelow;

	const float halfRow = 0.5f / (float)kSkyPboH;
	if (sampleUvY < halfRow) sampleUvY = halfRow;
	if (sampleUvY > 1.0f - halfRow) sampleUvY = 1.0f - halfRow;
	return sampleUvY;
}

// Downsamples the viewport into a snapshot texture and leaves it bound on the active unit.
static void blitViewportTo(GLuint fbo, GLuint tex, const GLint vp[4]) {
	GLint prevReadFbo = 0, prevDrawFbo = 0;
	GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);

	if (prevScissor) glDisable(GL_SCISSOR_TEST);
	// Read from the active draw framebuffer (where sky was just rendered), then restore both (M07).
	glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevDrawFbo);
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
	glfn.glBlitFramebuffer(vp[0], vp[1], vp[0] + vp[2], vp[1] + vp[3],
		0, 0, kSkyTexW, kSkyTexH, GL_COLOR_BUFFER_BIT, GL_LINEAR);
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
	glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevReadFbo);
	if (prevScissor) glEnable(GL_SCISSOR_TEST);

	glBindTexture(GL_TEXTURE_2D, tex);
	glfn.glGenerateMipmap(GL_TEXTURE_2D);
}

static void captureSkySnapshot(float camFwdZ = 0.0f, const char* cam = NULL) {
	if (!glfn.hasFboBlit || !gSkyFbo || !gSkyTex) {
		gHasSkyTex = false;
		gSkyBlitValid = false;
		return;
	}

	GLint vp[4] = { 0, 0, 0, 0 };
	glGetIntegerv(GL_VIEWPORT, vp);
	if (vp[2] < 16 || vp[3] < 16) return;

	if (gSkySnapFreq.QuadPart == 0) QueryPerformanceFrequency(&gSkySnapFreq);
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	const bool vpChanged = (vp[2] != gLastSkyVp[0] || vp[3] != gLastSkyVp[1]);
	const double sinceBlitMs = (gSkyBlitValid && gSkySnapFreq.QuadPart > 0)
		? ((double)(now.QuadPart - gLastSkyBlitTick.QuadPart) * 1000.0 / (double)gSkySnapFreq.QuadPart)
		: 1e9;
	if (gSkyBlitValid && !vpChanged && sinceBlitMs < 8.0) {
		gHasSkyTex = true;
		return;
	}
	gLastSkyBlitTick = now;
	gLastSkyVp[0] = vp[2];
	gLastSkyVp[1] = vp[3];

	GLint prevActive = GL_TEXTURE0, prevTex6 = 0;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
	glfn.glActiveTexture(GL_TEXTURE6);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);

	blitViewportTo(gSkyFbo, gSkyTex, vp);

	// Read back the 32x16 mip (level 3 = 2048 bytes) via double-buffered async PBO at ~40 Hz (25 ms)
	// to sync Tribes' global world fog color (buildings/bases/towers) with the live horizon sky.
	const double sincePboMs = (gSkyPboTimerInit && gSkySnapFreq.QuadPart > 0)
		? ((double)(now.QuadPart - gLastSkyPboTick.QuadPart) * 1000.0 / (double)gSkySnapFreq.QuadPart)
		: 1e9;
	if ((gWorldHazeSync || gMist) && (!gHasSkyAvg || sincePboMs >= 25.0)) {
		gLastSkyPboTick = now;
		gSkyPboTimerInit = true;
		++gSkyAvgFrame;
		GLint prevPackAlign = 4, prevPackRowLen = 0, prevPackSkipPix = 0, prevPackSkipRows = 0;
		glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlign);
		glGetIntegerv(GL_PACK_ROW_LENGTH, &prevPackRowLen);
		glGetIntegerv(GL_PACK_SKIP_PIXELS, &prevPackSkipPix);
		glGetIntegerv(GL_PACK_SKIP_ROWS, &prevPackSkipRows);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
		glPixelStorei(GL_PACK_SKIP_ROWS, 0);

		const int kMipBytes = kSkyPboW * kSkyPboH * 4;
		uint8_t mip5[2 * kMipBytes] = {}; // what stands behind distant objects, then the raw sky
		const auto readMips = [&](uint8_t* dst) {
			glGetTexImage(GL_TEXTURE_2D, kSkyPboMip, GL_RGBA, GL_UNSIGNED_BYTE, dst + kMipBytes);
			// With the haze bank on, distant objects stand in front of last frame's sky + bank.
			const bool bank = gMist && gMistDist > 0.0f && gSceneFbo;
			if (bank) glBindTexture(GL_TEXTURE_2D, TEX_ID_SCENE);
			glGetTexImage(GL_TEXTURE_2D, kSkyPboMip, GL_RGBA, GL_UNSIGNED_BYTE, dst);
			if (bank) glBindTexture(GL_TEXTURE_2D, gSkyTex);
		};
		bool haveSample = false;

		if (glfn.hasPbo && gSkyPbo[0] && gSkyPbo[1]) {
			GLint prevPackBuf = 0;
			glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prevPackBuf);
			if (!gHasSkyAvg) {
				// First frame only: sync read so frame 1 immediately gets the right sky haze
				glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
				readMips(mip5);
				haveSample = true;
			} else {
				const int readIdx = gSkyPboIdx ^ 1;
				if (gSkyPboPrimed[readIdx]) {
					glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, gSkyPbo[readIdx]);
					const void* mapped = glfn.glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
					if (mapped) {
						memcpy(mip5, mapped, sizeof(mip5));
						haveSample = true;
						glfn.glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
					}
				}
			}
			// Queue async readback into current PBO (returns immediately, zero pipeline flush)
			glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, gSkyPbo[gSkyPboIdx]);
			readMips((uint8_t*)0); // offsets into the PBO
			gSkyPboPrimed[gSkyPboIdx] = true;
			gSkyPboIdx ^= 1;
			glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prevPackBuf);
		} else {
			readMips(mip5);
			haveSample = true;
		}

		glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlign);
		glPixelStorei(GL_PACK_ROW_LENGTH, prevPackRowLen);
		glPixelStorei(GL_PACK_SKIP_PIXELS, prevPackSkipPix);
		glPixelStorei(GL_PACK_SKIP_ROWS, prevPackSkipRows);

		if (haveSample) {
			// Sample just below the projected world horizon (adjusted downward with camera pitch) across
			// the central 50% horizontal span so distant structures match the sky/haze directly behind them.
			const float sampleUvY = computeBelowHorizonSkyUvY(cam, camFwdZ);
			const float sy = sampleUvY * (float)kSkyPboH - 0.5f;
			int y0 = (int)floorf(sy);
			float fy = sy - (float)y0;
			if (y0 < 0) { y0 = 0; fy = 0.0f; }
			if (y0 >= kSkyPboH - 1) { y0 = kSkyPboH - 1; fy = 0.0f; }
			const int y1 = (y0 + 1 < kSkyPboH) ? (y0 + 1) : y0;

			// Is the raw sky there the map's own haze colour? A quarter of the row is enough, as objects inside a base
			// can hide some of it. Clamped to the bottom row, the horizon is off screen: keep the last answer.
			if (sampleUvY > 0.5f / (float)kSkyPboH) {
				int same = 0;
				for (int x = 0; x < kSkyPboW; ++x) {
					const uint8_t* c = mip5 + kMipBytes + (y0 * kSkyPboW + x) * 4;
					const float skyRgb[3] = { c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f };
					same += fabsf(skyRgb[0] - gFrameStockHaze[0]) < 0.025f && fabsf(skyRgb[1] - gFrameStockHaze[1]) < 0.025f &&
						fabsf(skyRgb[2] - gFrameStockHaze[2]) < 0.025f;
				}
				const float target = (same >= kSkyPboW / 4) ? 1.0f : 0.0f;
				gStockSky = gHasSkyAvg ? gStockSky + (target - gStockSky) * 0.2f : target;
			}

			const int xStart = kSkyPboW / 4;
			const int xEnd = kSkyPboW - xStart;
			float r0 = 0.0f, g0 = 0.0f, b0 = 0.0f;
			float r1 = 0.0f, g1 = 0.0f, b1 = 0.0f;
			for (int x = xStart; x < xEnd; ++x) {
				const int i0 = (y0 * kSkyPboW + x) * 4;
				const int i1 = (y1 * kSkyPboW + x) * 4;
				r0 += mip5[i0 + 0] * (1.0f / 255.0f);
				g0 += mip5[i0 + 1] * (1.0f / 255.0f);
				b0 += mip5[i0 + 2] * (1.0f / 255.0f);
				r1 += mip5[i1 + 0] * (1.0f / 255.0f);
				g1 += mip5[i1 + 1] * (1.0f / 255.0f);
				b1 += mip5[i1 + 2] * (1.0f / 255.0f);
			}
			const float invSpan = 1.0f / (float)(xEnd - xStart);
			const float w0 = 1.0f - fy;
			const float r = (r0 * w0 + r1 * fy) * invSpan;
			const float g = (g0 * w0 + g1 * fy) * invSpan;
			const float b = (b0 * w0 + b1 * fy) * invSpan;

			// Keep full horizon chroma and true dark-sky black level (matching terrain far dissolve skyExact).
			const float sr = (std::max)(0.0f, (std::min)(1.0f, r));
			const float sg = (std::max)(0.0f, (std::min)(1.0f, g));
			const float sb = (std::max)(0.0f, (std::min)(1.0f, b));
			if (!gHasSkyAvg) {
				gSkyHorizAvg[0] = sr;
				gSkyHorizAvg[1] = sg;
				gSkyHorizAvg[2] = sb;
				gHasSkyAvg = true;
			} else {
				const float smooth = 0.55f;
				gSkyHorizAvg[0] += (sr - gSkyHorizAvg[0]) * smooth;
				gSkyHorizAvg[1] += (sg - gSkyHorizAvg[1]) * smooth;
				gSkyHorizAvg[2] += (sb - gSkyHorizAvg[2]) * smooth;
			}
		}
	}

	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex6);
	glfn.glActiveTexture((GLenum)prevActive);
	gSkyBlitValid = true;
	gHasSkyTex = true;
}

static void applyAnisoToTileArray() {
	if (glfn.maxAniso > 1.0f) {
		float clamped = (std::max)(1.0f, (std::min)(glfn.maxAniso, gAniso));
		float auxAniso = (std::min)(clamped, 4.0f);
		if (gHasTileArray && gTileArrayTex) {
			glfn.glActiveTexture(GL_TEXTURE2);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gTileArrayTex);
			glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, clamped);
		}
		if (gHasNormalArray && gNormalArrayTex) {
			glfn.glActiveTexture(GL_TEXTURE4);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
			glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, auxAniso);
		}
		if (gHasDetailArray && gDetailArrayTex) {
			glfn.glActiveTexture(GL_TEXTURE5);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gDetailArrayTex);
			glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, auxAniso);
		}
	}
	gAnisoDirty = false;
}

static bool pollAsyncDecodeJob() {
	if (!gAsyncJob) return true;
	if (InterlockedCompareExchange(&gAsyncJob->done, 0, 0) == 0) return false;
	const bool cancelled = (InterlockedCompareExchange(&gAsyncJob->cancel, 0, 0) != 0);
	if (!cancelled) {
		for (size_t i = 0; i < gAsyncJob->reqs.size(); ++i) {
			if (gAsyncJob->okFlags[i]) {
				putCachedImage(gAsyncJob->reqs[i].path, std::move(gAsyncJob->results[i]));
			}
		}
		evictImageCacheIfNeeded();
	}
	if (gAsyncJob->thread) CloseHandle(gAsyncJob->thread);
	delete gAsyncJob;
	gAsyncJob = NULL;
	if (gClearCacheWhenJobIdle) {
		gClearCacheWhenJobIdle = false;
		clearImageCache();
		gForceReupload = true;
	}
	return true;
}

// Upload up to maxSlicesPerStep dense slices to GL (keeps per-frame upload < 2ms on Alt-Tab & first load!).
// Caller must hold ScopedGlUploadState.
static void stepIncrementalGpuUpload(int maxSlicesPerStep) {
	if (gStream.stage != StreamUploading || gStream.denseCount <= 0) return;

	LARGE_INTEGER tb0, tb1, tbFreq;
	QueryPerformanceFrequency(&tbFreq);
	QueryPerformanceCounter(&tb0);

	const int targetRes = gStream.targetRes;
	const int mipLevels = gStream.mipLevels;
	const int denseCount = gStream.denseCount;

	if (!gStream.glAllocated) {
		// Reserve compact dense 2D array storage (albedo + normals) and upload tiny 4-slice detail array
		glfn.glActiveTexture(GL_TEXTURE2);
		glBindTexture(GL_TEXTURE_2D_ARRAY, gTileArrayTex);
		for (int lvl = 0; lvl < mipLevels; ++lvl) {
			const int lw = (std::max)(1, targetRes >> lvl);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, lvl, GL_RGBA8, lw, lw, denseCount,
				0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		}
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BASE_LEVEL, 0);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, mipLevels - 1);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		if (gStream.normalLoaded > 0) {
			glfn.glActiveTexture(GL_TEXTURE4);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, targetRes, targetRes, denseCount,
				0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		}

		// Unit 5: 6-slice world-space seamless micro-detail array (grass, sand, path, concrete, snow, ice)
		gHasDetailArray = false;
		static const int kDetailSlices = 6;
		const CachedImage* detImgs[kDetailSlices] = {};
		int detRes = 0, detFound = 0;
		for (int s = 0; s < kDetailSlices; ++s) {
			if (s < (int)gStream.detPaths.size() && !gStream.detPaths[(size_t)s].empty()) {
				auto it = gImageCache.find(gStream.detPaths[(size_t)s]);
				if (it != gImageCache.end() && it->second.w == it->second.h && it->second.w >= 64) {
					detImgs[s] = &it->second;
					if (it->second.w > detRes) detRes = it->second.w;
					detFound++;
				}
			}
		}
		if (detFound > 0 && detRes >= 64 && detRes <= 1024) {
			glfn.glActiveTexture(GL_TEXTURE5);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gDetailArrayTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, detRes, detRes, kDetailSlices,
				0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
			std::vector<uint8_t> detBuf((size_t)detRes * (size_t)detRes * 4);
			std::vector<uint8_t> neutralDet((size_t)detRes * (size_t)detRes * 4, 128);
			for (int s = 0; s < kDetailSlices; ++s) {
				const CachedImage* dimg = detImgs[s];
				if (dimg && !dimg->rgba.empty()) {
					if (dimg->w == detRes && dimg->h == detRes) {
						glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, s, detRes, detRes, 1,
							GL_RGBA, GL_UNSIGNED_BYTE, dimg->rgba.data());
					} else {
						resizeRgbaBilinear(dimg->rgba.data(), dimg->w, dimg->h, detBuf.data(), detRes, detRes);
						glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, s, detRes, detRes, 1,
							GL_RGBA, GL_UNSIGNED_BYTE, detBuf.data());
					}
				} else {
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, s, detRes, detRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, neutralDet.data());
				}
			}
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
			glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
			glfn.glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
			gHasDetailArray = true;
		}
		gStream.glAllocated = true;
	}

	const int endSlice = (std::min)(denseCount, gStream.nextSlice + maxSlicesPerStep);
	std::vector<uint8_t> sliceBuf;
	std::vector<uint8_t> neutralNrm;
	std::vector<std::vector<uint8_t>> scratchMips;

	glfn.glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D_ARRAY, gTileArrayTex);
	for (int d = gStream.nextSlice; d < endSlice; ++d) {
		const std::vector<std::vector<uint8_t>>* mipsToUpload = NULL;
		const std::string& tpath = gStream.tilePaths[(size_t)d];
		if (!tpath.empty()) {
			auto it = gImageCache.find(tpath);
			if (it != gImageCache.end() && it->second.mipRes == targetRes && (int)it->second.mips.size() == mipLevels) {
				mipsToUpload = &it->second.mips;
			}
		}
		if (!mipsToUpload) {
			if (!gStream.stockTiles[(size_t)d].empty() && gStream.stockW[(size_t)d] > 0) {
				if (gStream.stockW[(size_t)d] == targetRes && gStream.stockH[(size_t)d] == targetRes) {
					buildLinearSrgbMipChain(gStream.stockTiles[(size_t)d].data(), targetRes, scratchMips);
				} else {
					sliceBuf.resize((size_t)targetRes * (size_t)targetRes * 4);
					resizeRgbaBilinear(gStream.stockTiles[(size_t)d].data(), gStream.stockW[(size_t)d], gStream.stockH[(size_t)d],
						sliceBuf.data(), targetRes, targetRes);
					buildLinearSrgbMipChain(sliceBuf.data(), targetRes, scratchMips);
				}
			} else {
				sliceBuf.assign((size_t)targetRes * (size_t)targetRes * 4, 128);
				buildLinearSrgbMipChain(sliceBuf.data(), targetRes, scratchMips);
			}
			mipsToUpload = &scratchMips;
		}
		for (int lvl = 0; lvl < mipLevels; ++lvl) {
			const int lw = (std::max)(1, targetRes >> lvl);
			glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, lvl, 0, 0, d, lw, lw, 1,
				GL_RGBA, GL_UNSIGNED_BYTE, (*mipsToUpload)[(size_t)lvl].data());
		}
	}

	if (gStream.normalLoaded > 0) {
		glfn.glActiveTexture(GL_TEXTURE4);
		glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
		for (int d = gStream.nextSlice; d < endSlice; ++d) {
			const std::string& npath = gStream.nrmPaths[(size_t)d];
			const CachedImage* nimg = NULL;
			if (!npath.empty()) {
				auto it = gImageCache.find(npath);
				if (it != gImageCache.end() && !it->second.rgba.empty() && it->second.w > 0) nimg = &it->second;
			}
			if (nimg) {
				if (nimg->w == targetRes && nimg->h == targetRes) {
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, d, targetRes, targetRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, nimg->rgba.data());
				} else {
					sliceBuf.resize((size_t)targetRes * (size_t)targetRes * 4);
					resizeRgbaBilinear(nimg->rgba.data(), nimg->w, nimg->h, sliceBuf.data(), targetRes, targetRes);
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, d, targetRes, targetRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, sliceBuf.data());
				}
			} else {
				if (neutralNrm.empty()) {
					neutralNrm.resize((size_t)targetRes * (size_t)targetRes * 4);
					for (size_t p = 0; p < (size_t)targetRes * (size_t)targetRes; ++p) {
						neutralNrm[p * 4 + 0] = 128;
						neutralNrm[p * 4 + 1] = 128;
						neutralNrm[p * 4 + 2] = 220;
						neutralNrm[p * 4 + 3] = 240;
					}
				}
				glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, d, targetRes, targetRes, 1,
					GL_RGBA, GL_UNSIGNED_BYTE, neutralNrm.data());
			}
		}
	}

	gStream.nextSlice = endSlice;

	QueryPerformanceCounter(&tb1);
	double batchMs = (tbFreq.QuadPart > 0)
		? ((double)(tb1.QuadPart - tb0.QuadPart) * 1000.0 / (double)tbFreq.QuadPart)
		: 0.0;
	if (batchMs > gStream.maxBatchMs) gStream.maxBatchMs = batchMs;

	if (gStream.nextSlice >= denseCount) {
		if (gStream.normalLoaded > 0) {
			glfn.glActiveTexture(GL_TEXTURE4);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
			glfn.glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
			gHasNormalArray = true;
		}
		gHasTileArray = true;
		gTileArrayRes = targetRes;
		gTileSliceCount = denseCount;
		gOverrideCount = gStream.overrideLoaded;
		gNormalOverrideCount = gStream.normalLoaded;
		gStream.stage = StreamIdle;
		applyAnisoToTileArray();

		char msg[160];
		snprintf(msg, sizeof(msg), "ready %d/%d dense slices (%dx%d, %d ov, %d nrm) - peak batch %.1fms",
			denseCount, gStream.sliceCount, targetRes, targetRes,
			gStream.overrideLoaded, gStream.normalLoaded, gStream.maxBatchMs);
		print("TangerineTrees: %s", msg);
	}
}

static void syncMaterialTextures(const void* block, const uint8_t* matMap, const void* matList,
	const std::string* overrideDirArg = NULL) {
	if (!block || !matMap || !matList || !gGlReady) return;
	const uint32_t hash = quickHashMatMap(matMap, 256 * 256 * 2);

	// Fast path: same map & block - advance any in-progress async decode or incremental GPU upload!
	if (!gForceReupload && block == gLastBlock && matMap == gLastMatMap &&
		matList == gLastMatList && hash == gLastMatMapHash) {
		if (gStream.stage == StreamWaitAsync) {
			if (!pollAsyncDecodeJob()) return;
			if (gForceReupload) {
				// Reload was requested while worker was running; fall through to restart cleanly
			} else {
				gStream.stage = StreamUploading;
				gStream.nextSlice = 0;
				gStream.glAllocated = false;
			}
		}
		if (gStream.stage == StreamUploading) {
			ScopedGlUploadState glGuard;
#ifdef TANGERINE_TEST
			stepIncrementalGpuUpload(256);
#else
			stepIncrementalGpuUpload(4);
#endif
			return;
		}
		if (gAnisoDirty) {
			ScopedGlUploadState glGuard;
			applyAnisoToTileArray();
		}
		return;
	}

	// If a prior background worker is still running for an obsolete map/reload, signal cancel and wait non-blockingly.
	if (gAsyncJob) {
		InterlockedExchange(&gAsyncJob->cancel, 1);
		if (!pollAsyncDecodeJob()) return;
	}

	gForceReupload = false;
	gLastBlock = block;
	gLastMatMap = matMap;
	gLastMatList = matList;
	gLastMatMapHash = hash;
	gCacheEpoch++;

	ensureSrgbLut();

	// Count squares per material index
	uint32_t counts[256] = {};
	for (int i = 0; i < 256 * 256; ++i) {
		const uint8_t flags = matMap[i * 2];
		const uint8_t idx = matMap[i * 2 + 1];
		if ((flags & 0x38) == 0) counts[idx]++;
	}

	const int baseIdx = *(const int*)((const char*)matList + 0x08);
	const char* matArray = *(const char* const*)((const char*)matList + 0x20);
	const int matCount = *(const int*)((const char*)matList + 0x28);
	const bool validMatList = (matArray != NULL && baseIdx >= 0 && matCount > 0 && matCount <= 4096);
	gMatListCount = validMatList ? matCount : 0;

	// Scan optional override PNGs from plugins\TangerineTrees\textures\*.png
	std::map<std::string, std::string> overridesByStem;
	std::string ovDir = overrideDirArg ? *overrideDirArg : getTextureOverrideDir();
	scanOverrideTextures(ovDir, overridesByStem);

	uint8_t lutRgba[256 * 4];
	memset(lutRgba, 0, sizeof(lutRgba));
	memset(gMatRecords, 0, sizeof(gMatRecords));

	const int sliceCount = validMatList ? (std::min)(matCount, 256) : 0;
	uint8_t sliceRemap[256] = {};
	std::vector<int> usedMats;
	usedMats.reserve(64);
	for (int i = 0; i < sliceCount; ++i) {
		if (counts[i] > 0) {
			sliceRemap[i] = (uint8_t)usedMats.size();
			usedMats.push_back(i);
		}
	}
	const int denseCount = (int)usedMats.size();

	// Prepare streaming metadata (< 0.5ms on main thread — ZERO PNG decoding here!)
	gStream = StreamUploadState();
	gStream.stage = StreamIdle;
	gStream.sliceCount = sliceCount;
	gStream.denseCount = denseCount;
	gStream.usedMats = usedMats;
	gStream.tilePaths.resize((size_t)denseCount);
	gStream.nrmPaths.resize((size_t)denseCount);
	gStream.stockTiles.resize((size_t)denseCount);
	gStream.stockW.assign((size_t)denseCount, 0);
	gStream.stockH.assign((size_t)denseCount, 0);
	gStream.detPaths.resize(6);

	int targetRes = 128;
	int overrideLoaded = 0;
	int normalLoaded = 0;

	for (int i = 0; i < 256; ++i) {
		MaterialRecord& rec = gMatRecords[i];
		rec.index = (uint8_t)i;
		rec.squareCount = counts[i];
		rec.fType = 0;
		rec.elasticity = 1.0f;
		rec.friction = 1.0f;
		rec.tileClass = 2;
		rec.hasOverride = 0;

		if (matArray && i < sliceCount) {
			const char* m = matArray + (size_t)(baseIdx + i) * 0x48;
			memcpy(rec.mapFile, m + 0x18, 32);
			rec.mapFile[32] = '\0';
			const int fType = *(const int*)(m + 0x38);
			const float elast = *(const float*)(m + 0x3c);
			const float frict = *(const float*)(m + 0x40);
			const int useDef = *(const int*)(m + 0x44);

			rec.fType = (uint8_t)((fType >= 0 && fType < 256) ? fType : 0);
			rec.tileClass = classifyTileName(rec.mapFile);
			if (useDef != 0 && fType >= 0 && fType < 16) {
#ifdef TANGERINE_TEST
				fallbackDefaultMatProps(fType, rec.friction, rec.elasticity);
#else
				float df = DEFAULT_MAT_PROPS[fType * 2];
				float de = DEFAULT_MAT_PROPS[fType * 2 + 1];
				if (df > 0.0f && de > 0.0f) {
					rec.friction = df;
					rec.elasticity = de;
				} else {
					fallbackDefaultMatProps(fType, rec.friction, rec.elasticity);
				}
#endif
			} else {
				rec.elasticity = elast;
				rec.friction = frict;
			}

			if (rec.squareCount > 0) {
				const int d = (int)sliceRemap[i];
				std::string stem = lowerStemOf(rec.mapFile);
				auto it = overridesByStem.find(stem);
				bool hasOv = false;
				if (it != overridesByStem.end()) {
					int pw = 0, ph = 0;
					auto cit = gImageCache.find(it->second);
					if (cit != gImageCache.end() && cit->second.w == cit->second.h && cit->second.w >= 4) {
						pw = cit->second.w; ph = cit->second.h;
					} else {
						probePngDimensions(it->second, pw, ph);
					}
					if (pw >= 4 && pw == ph) {
						gStream.tilePaths[(size_t)d] = it->second;
						rec.hasOverride = 1;
						overrideLoaded++;
						if (pw > targetRes) targetRes = pw;
						hasOv = true;
					}
				}
				if (!hasOv) {
					const char* resObj = *(const char* const*)(m + 0x00);
					const char* gfxBmp = resObj ? *(const char* const*)(resObj + 0x14) : NULL;
					int sw = 0, sh = 0;
					if (extractGfxBitmapRgba(gfxBmp, gStream.stockTiles[(size_t)d], sw, sh)) {
						gStream.stockW[(size_t)d] = sw;
						gStream.stockH[(size_t)d] = sh;
						if (sw > targetRes && sw <= 1024) targetRes = sw;
					}
				}
				auto itNrm = overridesByStem.find(stem + "_nrm");
				if (itNrm != overridesByStem.end()) {
					int nw = 0, nh = 0;
					auto cit = gImageCache.find(itNrm->second);
					if (cit != gImageCache.end() && cit->second.w == cit->second.h && cit->second.w >= 4) {
						nw = cit->second.w; nh = cit->second.h;
					} else {
						probePngDimensions(itNrm->second, nw, nh);
					}
					if (nw >= 4 && nw == nh) {
						gStream.nrmPaths[(size_t)d] = itNrm->second;
						normalLoaded++;
					}
				}
			}
		}

		const float eNorm = (std::max)(0.0f, (std::min)(1.0f, rec.elasticity / 2.0f));
		const float fNorm = (std::max)(0.0f, (std::min)(1.0f, rec.friction / 2.5f));
		lutRgba[i * 4 + 0] = rec.fType;
		lutRgba[i * 4 + 1] = (uint8_t)(eNorm * 255.0f + 0.5f);
		lutRgba[i * 4 + 2] = (uint8_t)(fNorm * 255.0f + 0.5f);
		lutRgba[i * 4 + 3] = rec.tileClass;
	}

	if (targetRes > 1024) targetRes = 1024;
	if (targetRes < 128) targetRes = 128;
	gStream.targetRes = targetRes;
	gStream.mipLevels = calcMipLevels(targetRes);
	gStream.overrideLoaded = overrideLoaded;
	gStream.normalLoaded = normalLoaded;

	// Scan detail textures (grass, sand, path, concrete, snow, ice)
	{
		static const char* kDetNames[6] = {
			"detail_grass", "detail_sand", "detail_path", "detail_concrete",
			"detail_snow", "detail_ice"
		};
		std::map<std::string, std::string> detByStem;
		scanOverrideTextures(getDetailTextureDir(), detByStem);
		for (int s = 0; s < 6; ++s) {
			auto it = detByStem.find(kDetNames[s]);
			if (it != detByStem.end()) gStream.detPaths[(size_t)s] = it->second;
		}
	}

	// Upload tiny map-level lookup textures immediately (< 0.5ms -> diagnostic Modes 1..4 work right away!)
	ScopedGlUploadState glGuard;

	std::vector<uint8_t> matMapRgb(256 * 256 * 3);
	for (int i = 0; i < 256 * 256; ++i) {
		const uint8_t flags = matMap[i * 2];
		const uint8_t idx = matMap[i * 2 + 1];
		matMapRgb[i * 3 + 0] = flags;
		matMapRgb[i * 3 + 1] = idx;
		matMapRgb[i * 3 + 2] = sliceRemap[idx];
	}
	glfn.glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, gMatMapTex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 256, 256, 0, GL_RGB, GL_UNSIGNED_BYTE, matMapRgb.data());

	glfn.glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, gPhysLutTex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, lutRgba);

	const char* lmBmp = *(const char* const*)((const char*)block + 0x0c);
	std::vector<uint8_t> lmRgb;
	int lmW = 0, lmH = 0;
	glfn.glActiveTexture(GL_TEXTURE3);
	glBindTexture(GL_TEXTURE_2D, gLightMapTex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	if (extractLightmapRgb(lmBmp, lmRgb, lmW, lmH)) {
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, lmW, lmH, 0, GL_RGB, GL_UNSIGNED_BYTE, lmRgb.data());
	} else {
		uint8_t white[3] = { 255, 255, 255 };
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, 1, 1, 0, GL_RGB, GL_UNSIGNED_BYTE, white);
	}

	gHasTileArray = false;
	gHasNormalArray = false;
	gHasDetailArray = false;
	gTileArrayRes = 0;
	gTileSliceCount = 0;
	gOverrideCount = overrideLoaded;
	gNormalOverrideCount = normalLoaded;

	if (denseCount <= 0) return;

	// Build list of PNGs missing from RAM cache (to decode + linear-mipmap off-thread!)
	std::vector<AsyncDecodeJob::Req> missing;
	for (int d = 0; d < denseCount; ++d) {
		if (!gStream.tilePaths[(size_t)d].empty() &&
			!isImageCachedAndFresh(gStream.tilePaths[(size_t)d], true, targetRes)) {
			missing.push_back({ gStream.tilePaths[(size_t)d], true });
		}
		if (!gStream.nrmPaths[(size_t)d].empty() &&
			!isImageCachedAndFresh(gStream.nrmPaths[(size_t)d], false, targetRes)) {
			missing.push_back({ gStream.nrmPaths[(size_t)d], false });
		}
	}
	for (size_t s = 0; s < gStream.detPaths.size(); ++s) {
		if (!gStream.detPaths[s].empty() &&
			!isImageCachedAndFresh(gStream.detPaths[s], false, 0)) {
			missing.push_back({ gStream.detPaths[s], false });
		}
	}

	if (!missing.empty()) {
		AsyncDecodeJob* job = new AsyncDecodeJob();
		job->targetRes = targetRes;
		job->reqs = std::move(missing);
		job->cancel = 0;
		job->done = 0;
		job->thread = NULL;
#ifdef TANGERINE_TEST
		asyncDecodeWorker(job);
		gAsyncJob = job;
		pollAsyncDecodeJob();
		gStream.stage = StreamUploading;
		stepIncrementalGpuUpload(256);
#else
		gAsyncJob = job;
		job->thread = CreateThread(NULL, 0, asyncDecodeWorker, job, 0, NULL);
		if (!job->thread) {
			// Fallback if thread creation fails
			asyncDecodeWorker(job);
			pollAsyncDecodeJob();
			gStream.stage = StreamUploading;
			stepIncrementalGpuUpload(4);
		} else {
			gStream.stage = StreamWaitAsync;
		}
#endif
	} else {
		// 100% RAM cache hit (e.g., Alt-Tab context recreate!): stream incrementally at 4 slices/frame!
		gStream.stage = StreamUploading;
#ifdef TANGERINE_TEST
		stepIncrementalGpuUpload(256);
#else
		stepIncrementalGpuUpload(4);
#endif
	}
}

static void writeMaterialsDump() {
	char path[MAX_PATH] = {};
	if (gDllModule && GetModuleFileNameA(gDllModule, path, MAX_PATH) > 0) {
		char* slash = strrchr(path, '\\');
		if (slash) strcpy_s(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "TangerineTrees_materials.txt");
	} else {
		strcpy_s(path, sizeof(path), "TangerineTrees_materials.txt");
	}

	std::vector<MaterialRecord> used;
	for (int i = 0; i < 256; ++i) {
		if (gMatRecords[i].squareCount > 0) used.push_back(gMatRecords[i]);
	}
	std::sort(used.begin(), used.end(), [](const MaterialRecord& a, const MaterialRecord& b) {
		return a.squareCount > b.squareCount;
	});

	FILE* fp = NULL;
	fopen_s(&fp, path, "w");
	if (fp) {
		fprintf(fp, "# TangerineTrees %s live material dump (DML entries=%d, used=%zu, overrides=%d, array=%dx%d)\n",
			VERSION, gMatListCount, used.size(), gOverrideCount, gTileArrayRes, gTileArrayRes);
		fprintf(fp, "%-4s %-7s %-16s %-13s %-5s %-6s %-6s %-10s %-8s\n",
			"Idx", "Squares", "MapFile", "PhysicalType", "fType", "Elast", "Frict", "Class", "Override");
	}

	char hdr[192];
	snprintf(hdr, sizeof(hdr), "TangerineTrees: %zu used materials (of %d in DML, %d overrides, array %dx%d). Writing %s",
		used.size(), gMatListCount, gOverrideCount, gTileArrayRes, gTileArrayRes, path);
	print("%s", hdr);

	const char* classNames[3] = { "Base", "Transition", "Path/Spec" };
	int printed = 0;
	for (const auto& r : used) {
		const char* cname = classNames[r.tileClass < 3 ? r.tileClass : 2];
		if (fp) {
			fprintf(fp, "%-4u %-7u %-16s %-13s %-5u %-6.2f %-6.2f %-10s %-8s\n",
				r.index, r.squareCount, r.mapFile, materialTypeName(r.fType),
				r.fType, r.elasticity, r.friction, cname, r.hasOverride ? "PNG" : "stock");
		}
		if (printed < 12) {
			char line[160];
			snprintf(line, sizeof(line), "  [%3u] %5u sq | %-14s | %-11s (e=%.2f f=%.2f) %s%s",
				r.index, r.squareCount, r.mapFile, materialTypeName(r.fType),
				r.elasticity, r.friction, cname, r.hasOverride ? " [PNG]" : "");
			print("%s", line);
			printed++;
		}
	}
	if (fp) fclose(fp);
}

// ---------------------------------------------------------------------------------------
// Haze bank (SetMist): plain haze at the map's visibleDistance, drawn between sky and terrain. Far terrain
// dissolves into exactly this, so hills emerge from haze instead of fading in over open sky. It is the same
// height in every direction (one pair of heights per map), so it never shows terrain shape.

static bool ensureSceneTarget() {
	if (gSceneFbo) return true;
	if (!glfn.hasFboBlit) return false;
	GLint prevDrawFbo = 0, prevActive = GL_TEXTURE0;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
	glfn.glActiveTexture(GL_TEXTURE6);
	GLint prevTex6 = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);
	glBindTexture(GL_TEXTURE_2D, TEX_ID_SCENE);
	{
		ScopedGlUploadState glGuard;
		glfn.glActiveTexture(GL_TEXTURE6);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kSkyTexW, kSkyTexH, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	}
	glfn.glActiveTexture(GL_TEXTURE6);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glfn.glGenFramebuffers(1, &gSceneFbo);
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gSceneFbo);
	glfn.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, TEX_ID_SCENE, 0);
	const bool ok = glfn.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex6);
	glfn.glActiveTexture((GLenum)prevActive);
	if (!ok) {
		glfn.glDeleteFramebuffers(1, &gSceneFbo);
		gSceneFbo = 0;
	}
	return ok;
}

// Terrain pass: remember what the next drawMist needs. visDist 0 = nothing to draw.
static void prepareMist(const void* block, float terrainZ, float visDist) {
	gMistDist = visDist;
	if (visDist <= 0.0f || gMistEpoch == gCacheEpoch) return;
	// The engine expands every grid size to 257x257 heights here (createFileFromGridFile).
	std::vector<float> h((const float*)((const char*)block + 0x18), (const float*)((const char*)block + 0x18) + 257 * 257);
	for (float& v : h) if (!isfinite(v)) v = 0.0f;
	// Solid up to the map's median ground height, gone a little above its highest hill.
	std::nth_element(h.begin(), h.begin() + h.size() / 2, h.end());
	gMistFade[0] = h[h.size() / 2] + terrainZ;
	gMistFade[1] = *std::max_element(h.begin() + h.size() / 2, h.end()) + terrainZ + 0.1f * visDist;
	gMistEpoch = gCacheEpoch;
}

// Runs before the frame's first building or terrain, with the world view matrix on GL_MODELVIEW. The sky writes
// real depth, a sphere at about 0.93 x visibleDistance, and some objects inside a base are already drawn, so the
// bank is a sphere just in front of the sky with an ordinary depth test. gTerrainProg still holds the last
// terrain pass's uniforms.
static void drawMist() {
	if (!gMist || gMistDist <= 0.0f || !ensureSceneTarget()) return;

	GLint prevProgram = 0, prevVao = 0, prevSampler = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
	glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT | GL_TEXTURE_BIT | GL_CURRENT_BIT);
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_FALSE);
	glDisable(GL_CULL_FACE);
	glDisable(GL_STENCIL_TEST);
	glEnable(GL_BLEND);
	if (glfn.hasSeparateBlendEq) glfn.glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
	if (glfn.hasSeparateBlend)
		glfn.glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
	else
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_COLOR_LOGIC_OP);
	glDisable(GL_POLYGON_STIPPLE);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glfn.glActiveTexture(GL_TEXTURE6);
	if (glfn.hasSamplers) {
		glGetIntegerv(GL_SAMPLER_BINDING, &prevSampler);
		if (prevSampler) glfn.glBindSampler(6, 0);
	}
	glBindTexture(GL_TEXTURE_2D, gSkyTex);
	glfn.glUseProgram(gTerrainProg);
	glfn.glBindVertexArray(0);

	float m[16];
	glGetFloatv(GL_MODELVIEW_MATRIX, m); // rigid, so the camera's world position is -R^T * t
	const float camX = -(m[0] * m[12] + m[1] * m[13] + m[2] * m[14]);
	const float camY = -(m[4] * m[12] + m[5] * m[13] + m[6] * m[14]);
	const float camZ = -(m[8] * m[12] + m[9] * m[13] + m[10] * m[14]);
	const float r = 0.85f * gMistDist;
	const float from = -1.5707963f, to = atan2f(gMistFade[1] - camZ, gMistDist); // straight down to fully faded

	glfn.glUniform1i(gLocMist, 1);
	glfn.glUniform2f(gLocMistFade, gMistFade[0] - camZ, gMistFade[1] - camZ);
	glfn.glUniform1i(gLocSceneTex, 6);
	// Sines and cosines once, not four per vertex: they were half the bank's CPU time.
	static float cosA[48], sinA[48];
	if (sinA[12] == 0.0f)
		for (int i = 0; i < 48; ++i) {
			const float a = 6.2831853f * (float)i / 48.0f;
			cosA[i] = cosf(a);
			sinA[i] = sinf(a);
		}
	float cosE[13], sinE[13];
	for (int k = 0; k <= 12; ++k) {
		const float e = from + (to - from) * (float)k / 12.0f;
		cosE[k] = cosf(e);
		sinE[k] = sinf(e);
	}
	for (int j = 0; j < 12; ++j) {
		glBegin(GL_QUAD_STRIP);
		for (int i = 0; i <= 48; ++i)
			for (int k = j; k <= j + 1; ++k)
				glVertex3f(camX + cosA[i % 48] * cosE[k] * r, camY + sinA[i % 48] * cosE[k] * r, camZ + sinE[k] * r);
		glEnd();
	}
	glfn.glUniform1i(gLocMist, 0);

	GLint vp[4] = { 0, 0, 0, 0 };
	glGetIntegerv(GL_VIEWPORT, vp);
	blitViewportTo(gSceneFbo, TEX_ID_SCENE, vp);
	gSceneValid = true;

	glfn.glUseProgram((GLuint)prevProgram);
	glfn.glBindVertexArray((GLuint)prevVao);
	if (prevSampler) glfn.glBindSampler(6, (GLuint)prevSampler);
	glPopAttrib();
}

// Samples the sky and draws the haze bank over it. Must run before the frame's first building or terrain.
static void drawBackdrop(const char* camera) {
	float camFwdZ = *(const float*)(camera + 0x74 + 5 * sizeof(float));
	if (!isfinite(camFwdZ)) camFwdZ = 0.0f;
	captureSkySnapshot((std::max)(-1.0f, (std::min)(1.0f, camFwdZ)), camera);
	if (gSkyBlend > 0.001f && gHasSkyTex) drawMist();
}

// ---------------------------------------------------------------------------------------
// FXAA: smooths polygon edges of the finished 3D view, before the HUD is drawn over it. The view is copied to
// TEX_ID_FXAA and drawn back through a luma edge filter (after Lottes' FXAA 3.11 quality algorithm): pixels whose
// neighbourhood has no contrast are copied unchanged; along an edge, each pixel is shifted across it by how far it
// lies from the edge's ends, so a stair-step becomes a gradient. Alpha in the frame is left as it was.

static const char* kFxaaVS =
"#version 330 compatibility\n"
"void main() { gl_Position = gl_Vertex; }\n";

static const char* kFxaaFS =
"#version 330 compatibility\n"
"uniform sampler2D uTex;\n"
"uniform vec2 uRcp;\n"    // 1 / copied size
"uniform vec2 uOrigin;\n" // window position of the copy's first pixel
"out vec4 fragColor;\n"
"float luma(vec2 uv) { return dot(texture(uTex, uv).rgb, vec3(0.299, 0.587, 0.114)); }\n"
"float lumaAt(vec2 uv, int x, int y) { return luma(uv + vec2(x, y) * uRcp); }\n"
"void main() {\n"
"    vec2 uv = (gl_FragCoord.xy - uOrigin) * uRcp;\n"
"    vec3 rgbM = texture(uTex, uv).rgb;\n"
"    float lM = dot(rgbM, vec3(0.299, 0.587, 0.114));\n"
"    float lN = lumaAt(uv, 0, 1), lS = lumaAt(uv, 0, -1), lE = lumaAt(uv, 1, 0), lW = lumaAt(uv, -1, 0);\n"
"    float lMax = max(lM, max(max(lN, lS), max(lE, lW)));\n"
"    float lMin = min(lM, min(min(lN, lS), min(lE, lW)));\n"
"    float range = lMax - lMin;\n"
"    if (range < max(0.0312, lMax * 0.125)) { fragColor = vec4(rgbM, 1.0); return; }\n"
"    float lNW = lumaAt(uv, -1, 1), lNE = lumaAt(uv, 1, 1), lSW = lumaAt(uv, -1, -1), lSE = lumaAt(uv, 1, -1);\n"
     // Sub-pixel: a lone bright or dark pixel is blended toward its neighbourhood.
"    float lAvg = (2.0 * (lN + lS + lE + lW) + lNW + lNE + lSW + lSE) / 12.0;\n"
"    float sub = smoothstep(0.0, 1.0, clamp(abs(lAvg - lM) / range, 0.0, 1.0));\n"
"    sub = sub * sub * 0.75;\n"
     // A horizontal edge changes down the columns: second differences of the W, centre and E columns.
"    float edgeH = abs(lNW + lSW - 2.0 * lW) + 2.0 * abs(lN + lS - 2.0 * lM) + abs(lNE + lSE - 2.0 * lE);\n"
"    float edgeV = abs(lNW + lNE - 2.0 * lN) + 2.0 * abs(lW + lE - 2.0 * lM) + abs(lSW + lSE - 2.0 * lS);\n"
"    bool horz = edgeH >= edgeV;\n"
"    float l1 = horz ? lS : lW, l2 = horz ? lN : lE;\n"
"    float g1 = abs(l1 - lM), g2 = abs(l2 - lM);\n"
"    float stepLen = horz ? uRcp.y : uRcp.x;\n"
"    float lLocal, grad;\n"
"    if (g1 >= g2) { stepLen = -stepLen; lLocal = 0.5 * (l1 + lM); grad = g1; }\n"
"    else { lLocal = 0.5 * (l2 + lM); grad = g2; }\n"
"    vec2 cuv = uv + (horz ? vec2(0.0, stepLen) : vec2(stepLen, 0.0)) * 0.5;\n"
"    vec2 off = horz ? vec2(uRcp.x, 0.0) : vec2(0.0, uRcp.y);\n"
"    float gScaled = grad * 0.25;\n"
"    vec2 uv1 = cuv - off, uv2 = cuv + off;\n"
"    float e1 = luma(uv1) - lLocal, e2 = luma(uv2) - lLocal;\n"
"    bool d1 = abs(e1) >= gScaled, d2 = abs(e2) >= gScaled;\n"
"    const float Q[10] = float[](1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 4.0, 8.0);\n"
"    for (int i = 0; i < 10 && !(d1 && d2); ++i) {\n"
"        if (!d1) { uv1 -= off * Q[i]; e1 = luma(uv1) - lLocal; d1 = abs(e1) >= gScaled; }\n"
"        if (!d2) { uv2 += off * Q[i]; e2 = luma(uv2) - lLocal; d2 = abs(e2) >= gScaled; }\n"
"    }\n"
"    float dist1 = horz ? uv.x - uv1.x : uv.y - uv1.y;\n"
"    float dist2 = horz ? uv2.x - uv.x : uv2.y - uv.y;\n"
"    bool closer1 = dist1 < dist2;\n"
"    float px = 0.5 - min(dist1, dist2) / (dist1 + dist2);\n"
"    bool correct = ((closer1 ? e1 : e2) < 0.0) != (lM < lLocal);\n"
"    float o = max(correct ? px : 0.0, sub);\n"
"    fragColor = vec4(texture(uTex, uv + (horz ? vec2(0.0, stepLen) : vec2(stepLen, 0.0)) * o).rgb, 1.0);\n"
"}\n";

// Sharpening after FXAA (or alone): the contrast-adaptive kernel of AMD FidelityFX CAS (MIT licence,
// GPUOpen-Effects/FidelityFX-CAS, ffx_cas.h, the non-scaling path). Each channel's negative cross weight shrinks as the
// 3x3 neighbourhood nears black or white, so flat areas stay exact and strong edges (FXAA's, a glow's) gain no halo.
static const char* kSharpFS =
"#version 330 compatibility\n"
"uniform sampler2D uTex;\n"
"uniform vec2 uRcp;\n"
"uniform vec2 uOrigin;\n"
"uniform float uSharp;\n" // 0..1
"out vec4 fragColor;\n"
"vec3 at(vec2 uv, int x, int y) { return texture(uTex, uv + vec2(x, y) * uRcp).rgb; }\n"
"void main() {\n"
"    vec2 uv = (gl_FragCoord.xy - uOrigin) * uRcp;\n"
"    vec3 a = at(uv, -1, 1), b = at(uv, 0, 1), c = at(uv, 1, 1);\n"
"    vec3 d = at(uv, -1, 0), e = at(uv, 0, 0), f = at(uv, 1, 0);\n"
"    vec3 g = at(uv, -1, -1), h = at(uv, 0, -1), i = at(uv, 1, -1);\n"
"    vec3 mn = min(min(min(d, e), min(f, b)), h), mx = max(max(max(d, e), max(f, b)), h);\n"
"    mn += min(mn, min(min(a, c), min(g, i)));\n"
"    mx += max(mx, max(max(a, c), max(g, i)));\n"
"    vec3 amp = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1e-5)), 0.0, 1.0));\n"
"    vec3 w = amp * (-1.0 / mix(8.0, 5.0, uSharp));\n"
"    fragColor = vec4(clamp((e + w * (b + d + f + h)) / (1.0 + 4.0 * w), 0.0, 1.0), 1.0);\n"
"}\n";

static bool ensureSharpen() {
	if (gSharpProg) return true;
	if (gSharpFailed) return false;
	gSharpProg = buildProgram(kFxaaVS, kSharpFS);
	if (!gSharpProg) {
		gSharpFailed = true;
		print("TangerineTrees: sharpening unavailable on this driver.");
		return false;
	}
	gLocSharpTex = glfn.glGetUniformLocation(gSharpProg, "uTex");
	gLocSharpRcp = glfn.glGetUniformLocation(gSharpProg, "uRcp");
	gLocSharpOrigin = glfn.glGetUniformLocation(gSharpProg, "uOrigin");
	gLocSharpAmount = glfn.glGetUniformLocation(gSharpProg, "uSharp");
	return true;
}

// Bloom: the remastered buildings' glow cores (marked in the frame's alpha by the building shader, below 0.7) spill
// light over whatever is around them on screen. Mode 0 shrinks the marked colour to a quarter of the view (an exact 4x4
// box of texels, so a light moving by a pixel brightens its neighbours smoothly), mode 1 blurs it (a Gaussian along
// uDir, run across and then down; sigma a fixed share of the view's height), mode 2 adds it to the frame. Without an alpha channel the
// frame reads alpha 1 everywhere: nothing is marked and nothing changes.
static const char* kBloomFS =
"#version 330 compatibility\n"
"uniform sampler2D uTex;\n"
"uniform int uMode;\n"
"uniform vec2 uDir;\n"     // blur direction in texels
"uniform float uSigma;\n"  // blur sigma in texels
"uniform vec2 uRcp;\n"     // composite: 1 / view size
"uniform vec2 uOrigin;\n"  // composite: window position of the view's first pixel
"uniform float uAmount;\n"
"out vec4 fragColor;\n"
"void main() {\n"
"    ivec2 p = ivec2(gl_FragCoord.xy);\n"
"    if (uMode == 0) {\n"
"        ivec2 size = textureSize(uTex, 0);\n"
"        vec3 sum = vec3(0.0);\n"
"        for (int y = 0; y < 4; ++y)\n"
"            for (int x = 0; x < 4; ++x) {\n"
"                vec4 t = texelFetch(uTex, min(p * 4 + ivec2(x, y), size - 1), 0);\n"
"                sum += t.rgb * clamp(1.0 - t.a / 0.7, 0.0, 1.0);\n"
"            }\n"
"        fragColor = vec4(sum / 16.0, 1.0);\n"
"    } else if (uMode == 1) {\n"
"        ivec2 size = textureSize(uTex, 0);\n"
"        int r = int(ceil(uSigma * 3.0));\n"
"        vec3 sum = vec3(0.0);\n"
"        float wsum = 0.0;\n"
"        for (int i = -r; i <= r; ++i) {\n"
"            float w = exp(-0.5 * float(i * i) / (uSigma * uSigma));\n"
"            sum += w * texelFetch(uTex, clamp(p + ivec2(uDir) * i, ivec2(0), size - 1), 0).rgb;\n"
"            wsum += w;\n"
"        }\n"
"        fragColor = vec4(sum / wsum, 1.0);\n"
"    } else if (uMode == 2) {\n"
"        fragColor = vec4(texture(uTex, (gl_FragCoord.xy - uOrigin) * uRcp).rgb * uAmount, 1.0);\n"
"    } else {\n" // debug: the mark's weight, from the view's copy
"        fragColor = vec4(vec3(clamp(1.0 - texelFetch(uTex, ivec2(gl_FragCoord.xy - uOrigin), 0).a / 0.7, 0.0, 1.0)), 1.0);\n"
"    }\n"
"}\n";

static bool ensureBloom() {
	if (gBloomProg) return true;
	if (gBloomFailed) return false;
	gBloomProg = buildProgram(kFxaaVS, kBloomFS);
	if (gBloomProg) glfn.glGenFramebuffers(1, &gBloomFbo);
	if (!gBloomProg || !gBloomFbo) {
		gBloomFailed = true;
		print("TangerineTrees: bloom unavailable on this driver.");
		return false;
	}
	gLocBloomTex = glfn.glGetUniformLocation(gBloomProg, "uTex");
	gLocBloomMode = glfn.glGetUniformLocation(gBloomProg, "uMode");
	gLocBloomDir = glfn.glGetUniformLocation(gBloomProg, "uDir");
	gLocBloomSigma = glfn.glGetUniformLocation(gBloomProg, "uSigma");
	gLocBloomRcp = glfn.glGetUniformLocation(gBloomProg, "uRcp");
	gLocBloomOrigin = glfn.glGetUniformLocation(gBloomProg, "uOrigin");
	gLocBloomAmount = glfn.glGetUniformLocation(gBloomProg, "uAmount");
	return true;
}

static bool ensureFxaa() {
	if (gFxaaProg) return true;
	if (gFxaaFailed) return false;
	gFxaaProg = buildProgram(kFxaaVS, kFxaaFS);
	if (!gFxaaProg) {
		gFxaaFailed = true;
		print("TangerineTrees: FXAA unavailable on this driver.");
		return false;
	}
	gLocFxaaTex = glfn.glGetUniformLocation(gFxaaProg, "uTex");
	gLocFxaaRcp = glfn.glGetUniformLocation(gFxaaProg, "uRcp");
	gLocFxaaOrigin = glfn.glGetUniformLocation(gFxaaProg, "uOrigin");
	return true;
}

// Filters the window rectangle x, y, w, h (GL window coordinates, origin bottom left) of the current draw buffer:
// FXAA (gFxaa), then sharpening (gSharpen > 0) of FXAA's result, then bloom (gBloom > 0) added over it. Restores every
// state it touches.
static void applyFxaa(GLint x, GLint y, GLsizei w, GLsizei h) {
	const bool fxaa = gFxaa && ensureFxaa(), sharpen = gSharpen > 0.0f && ensureSharpen();
	const bool bloom = gBloom > 0.0f && ensureBloom();
	if (w < 16 || h < 16 || !(fxaa || sharpen || bloom)) return;
	GLint prevProgram = 0, prevVao = 0, prevActive = GL_TEXTURE0, prevTex = 0, prevSampler = 0;
	GLint prevReadFbo = 0, prevDrawFbo = 0, prevReadBuf = GL_BACK, prevDrawBuf = GL_BACK;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
	glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
	glGetIntegerv(GL_READ_BUFFER, &prevReadBuf);
	glGetIntegerv(GL_DRAW_BUFFER, &prevDrawBuf);
	glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT | GL_TEXTURE_BIT |
		GL_CURRENT_BIT | GL_VIEWPORT_BIT | GL_SCISSOR_BIT | GL_STENCIL_BUFFER_BIT);
	glfn.glActiveTexture(GL_TEXTURE7);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
	if (glfn.hasSamplers) {
		glGetIntegerv(GL_SAMPLER_BINDING, &prevSampler);
		if (prevSampler) glfn.glBindSampler(7, 0);
	}

	// Copy the view from the buffer being drawn.
	glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevDrawFbo);
	glReadBuffer((GLenum)prevDrawBuf);
	glBindTexture(GL_TEXTURE_2D, TEX_ID_FXAA);
	if (gFxaaTexW != w || gFxaaTexH != h) {
		ScopedGlUploadState glGuard;
		glfn.glActiveTexture(GL_TEXTURE7);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		gFxaaTexW = w;
		gFxaaTexH = h;
	}
	glfn.glActiveTexture(GL_TEXTURE7);
	glBindTexture(GL_TEXTURE_2D, TEX_ID_FXAA);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);

	// Draw it back filtered: no depth, blend or test of any kind; colour only, alpha kept.
	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);
	glDisable(GL_BLEND);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_COLOR_LOGIC_OP);
	glDisable(GL_POLYGON_STIPPLE);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glDisable(GL_FOG);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
	glViewport(x, y, w, h);
	glfn.glBindVertexArray(0);
	auto fullScreen = []() {
		glBegin(GL_QUADS);
		glVertex2f(-1.0f, -1.0f);
		glVertex2f(1.0f, -1.0f);
		glVertex2f(1.0f, 1.0f);
		glVertex2f(-1.0f, 1.0f);
		glEnd();
	};
	bool copied = false; // TEX_ID_FXAA holds the view (its alpha, the bloom mark, is never changed by these passes)
	if (fxaa) {
		glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, w, h);
		copied = true;
		glfn.glUseProgram(gFxaaProg);
		glfn.glUniform1i(gLocFxaaTex, 7);
		glfn.glUniform2f(gLocFxaaRcp, 1.0f / (float)w, 1.0f / (float)h);
		glfn.glUniform2f(gLocFxaaOrigin, (float)x, (float)y);
		fullScreen();
	}
	if (sharpen) {
		glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, w, h);
		copied = true;
		glfn.glUseProgram(gSharpProg);
		glfn.glUniform1i(gLocSharpTex, 7);
		glfn.glUniform2f(gLocSharpRcp, 1.0f / (float)w, 1.0f / (float)h);
		glfn.glUniform2f(gLocSharpOrigin, (float)x, (float)y);
		glfn.glUniform1f(gLocSharpAmount, (std::min)(gSharpen, 1.0f));
		fullScreen();
	}
	if (bloom) {
		if (!copied) glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x, y, w, h);
		const GLint bw = w / 4, bh = h / 4;
		bool ok = true;
		if (gBloomW != bw || gBloomH != bh) {
			for (GLuint id : { TEX_ID_BLOOM_A, TEX_ID_BLOOM_B }) {
				{
					ScopedGlUploadState glGuard;
					glfn.glActiveTexture(GL_TEXTURE7);
					glBindTexture(GL_TEXTURE_2D, id);
					glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, bw, bh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
				}
				glfn.glActiveTexture(GL_TEXTURE7);
				glBindTexture(GL_TEXTURE_2D, id);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
				glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
			}
			gBloomW = bw;
			gBloomH = bh;
			glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gBloomFbo);
			glfn.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, TEX_ID_BLOOM_A, 0);
			ok = glfn.glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
			if (!ok) {
				gBloomFailed = true;
				print("TangerineTrees: bloom unavailable on this driver (render target).");
			}
		}
		if (ok) {
			glfn.glUseProgram(gBloomProg);
			glfn.glUniform1i(gLocBloomTex, 7);
			glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gBloomFbo);
			glViewport(0, 0, bw, bh);
			// The view's glow, shrunk: TEX_ID_FXAA -> A; blurred across: A -> B; and down: B -> A.
			auto step = [&](GLuint src, GLuint dst, int mode, float dx, float dy) {
				glfn.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
				glBindTexture(GL_TEXTURE_2D, src);
				glfn.glUniform1i(gLocBloomMode, mode);
				glfn.glUniform2f(gLocBloomDir, dx, dy);
				fullScreen();
			};
			glfn.glUniform1f(gLocBloomSigma, (std::max)(1.0f, bh * 0.015f)); // 16 px at 1080
			step(TEX_ID_FXAA, TEX_ID_BLOOM_A, 0, 0.0f, 0.0f);
			step(TEX_ID_BLOOM_A, TEX_ID_BLOOM_B, 1, 1.0f, 0.0f);
			step(TEX_ID_BLOOM_B, TEX_ID_BLOOM_A, 1, 0.0f, 1.0f);
			// Added over the view, colour only.
			glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
			glViewport(x, y, w, h);
			glBindTexture(GL_TEXTURE_2D, TEX_ID_BLOOM_A);
			glfn.glUniform1i(gLocBloomMode, 2);
			glfn.glUniform2f(gLocBloomRcp, 1.0f / (float)(bw * 4), 1.0f / (float)(bh * 4));
			glfn.glUniform2f(gLocBloomOrigin, (float)x, (float)y);
			glfn.glUniform1f(gLocBloomAmount, gBloomDebug == 2 ? 1.0f : gBloom);
			if (gBloomDebug == 1) { // the marks alone, white on black
				glBindTexture(GL_TEXTURE_2D, TEX_ID_FXAA);
				glfn.glUniform1i(gLocBloomMode, 3);
			} else if (gBloomDebug != 2) { // 2: the bloom alone, in place of the view
				glEnable(GL_BLEND);
				glBlendFunc(GL_ONE, GL_ONE);
			}
			fullScreen();
		}
	}

	glfn.glUseProgram((GLuint)prevProgram);
	glfn.glBindVertexArray((GLuint)prevVao);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
	if (prevSampler) glfn.glBindSampler(7, (GLuint)prevSampler);
	glReadBuffer((GLenum)prevReadBuf);
	glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevReadFbo);
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
	glPopAttrib();
	glfn.glActiveTexture((GLenum)prevActive);
}

// Heights are stored row by row (y major), and full-detail squares with x + y even take the (x,y)-(x+1,y+1) diagonal.
static const bool kHeightsYMajor = true;
static const bool kEvenSquaresMain = true;

// Builds the per-map normals texture once per map (gCacheEpoch), on unit 0 inside the upload guard.
static void uploadMapNormals(const void* block, int squareSize) {
	gMapNormalsEpoch = gCacheEpoch;
	gMapNormalsBlock = block;
	const float* src = (const float*)((const char*)block + 0x18);
	std::vector<float> h(src, src + 257 * 257);
	for (float& v : h) if (!isfinite(v)) v = 0.0f;
	std::vector<float> tex;
	buildMapNormals(h.data(), (float)squareSize, kHeightsYMajor, kEvenSquaresMain, tex);
	ScopedGlUploadState guard;
	glfn.glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, TEX_ID_MAPNORMALS);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 256, 256, 0, GL_RGBA, GL_FLOAT, tex.data());
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

// Terrain drop (TangerineTrees::SetTerrainDrop): where the ground rises a little through a building's floor, the line
// where they cross flickers as the view moves. At the Raindance bridge's south end (expbridge, deck at local z 0.5) the
// full-detail ground pokes up to 14 cm through the deck over about 37 m² of shallow slope. 1.40's terrain heights shift by
// a centimetre or two as the camera moves or turns (level of detail and its blending), which sweeps that crossing line
// back and forth across the patch; 1.50 draws fixed full-detail terrain, so its line stays put. Remaster mode lowers the
// world by this many metres while the engine draws its terrain and the terrain pass colours it, so the floor wins
// wherever the ground overlaps it by less than that; a polygon offset of 8 depth steps covers the depth buffer's own
// steps, which grow with distance squared and pass several centimetres seen from far away (4 still let a 14.5 cm ridge
// through at 15 cm, seen from 80 m up 150 m away). The default clears the bridge's 14 cm; anything on the ground is
// drawn that much above the visible ground, and far away the ground yields to what is buried about 8 steps under it.
static const float kTerrainDropDefault = 0.15f;
static float gTerrainDrop = kTerrainDropDefault;
static const float kTerrainDropUnits = 8.0f;
static float gTerrainUnitsNow = 0.0f; // depth steps the engine's terrain was pushed back this frame

struct TerrainDrop {
	bool on = false;
	GLint mode = GL_MODELVIEW;
	GLfloat mv[16] = {};
	GLboolean offsetWas = GL_FALSE;
	GLfloat factor = 0.0f, units = 0.0f;
	explicit TerrainDrop(bool wanted) {
		on = wanted && gTerrainDrop > 0.0f;
		gTerrainUnitsNow = on ? kTerrainDropUnits : 0.0f;
		if (!on) return;
		glGetIntegerv(GL_MATRIX_MODE, &mode);
		glMatrixMode(GL_MODELVIEW);
		glGetFloatv(GL_MODELVIEW_MATRIX, mv);
		glTranslatef(0.0f, 0.0f, -gTerrainDrop); // world z is up; post-multiplied, so in world space
		glMatrixMode((GLenum)mode);
		offsetWas = glIsEnabled(GL_POLYGON_OFFSET_FILL);
		glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &factor);
		glGetFloatv(GL_POLYGON_OFFSET_UNITS, &units);
		glEnable(GL_POLYGON_OFFSET_FILL);
		glPolygonOffset(0.0f, kTerrainDropUnits);
	}
	~TerrainDrop() {
		gTerrainUnitsNow = 0.0f;
		if (!on) return;
		glMatrixMode(GL_MODELVIEW);
		glLoadMatrixf(mv);
		glMatrixMode((GLenum)mode);
		if (!offsetWas) glDisable(GL_POLYGON_OFFSET_FILL);
		glPolygonOffset(factor, units);
	}
	TerrainDrop(const TerrainDrop&) = delete;
	TerrainDrop& operator=(const TerrainDrop&) = delete;
};

static void renderTerrainPass(void* renderImage, char* surface) {
	if (!ensureGLReady()) return;

	const char* trs = (const char*)(*TERRAIN_RENDER_STATE_PTR);
	if (!trs) return;

	const void* block = *(const void* const*)(trs + 0x58b0);
	const int squareSize = *(const int*)(trs + 0x58b4);
	const TerrainEdge* edges = *(const TerrainEdge* const*)(trs + 0x4020);
	const float* verts = *(const float* const*)(trs + 0x4044);
	// +0x58c0 = orthographic camera: the engine skips the haze pass, so the array is stale there.
	const float* hazeVals = trs[0x58c0] ? nullptr : *(const float* const*)(trs + 0x4058);
	const int vertCount = *(const int*)(trs + 0x5940);
	const int edgeCount = *(const int*)(trs + 0x5944);

	if (!block || squareSize <= 0 || squareSize > 1024 || !edges || !verts ||
		vertCount <= 0 || vertCount > 262144 || edgeCount <= 0 || edgeCount > 524288) return;

	const uint8_t* matMap = *(const uint8_t* const*)((const char*)block + 0x00);
	const void* matList = *(const void* const*)((const char*)block + 0x04);
	if (!matMap || !matList) return;

	// Sync map lookup & incrementally stream Mode 5 textures inside ScopedGlUploadState.
	// While Mode 5 textures are decoding off-thread or streaming, return immediately before
	// mesh extraction so stock terrain renders at full FPS with zero wasted work!
	syncMaterialTextures(block, matMap, matList);
	if (gDumpRequested) {
		gDumpRequested = false;
		writeMaterialsDump();
	}
	if (gMode == 5 && !gHasTileArray) return;

	LARGE_INTEGER t0, t1, freq;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&t0);

	// Collect exact stock geometry across all 3 LOD tiers from TerrainRenderState.
	// Fast indexed path for Mode 5 (when triangle edge lines are off, i.e. all 7 presets):
	// uploads only unique vertices (~6x smaller VBO + 6x fewer vertex shader invocations).
	const bool useIndexed = (gMode == 5 && gEdgeStrength <= 0.001f && vertCount <= 65535 && gEbo != 0);
	const bool needSmoothNormals = (gMode == 5 &&
		(gNormalStrength > 0.001f || gLightingStrength > 0.001f || gOcclusionStrength > 0.001f || gFacetStrength > 0.001f));
	// The indexed path reads normals from the per-map texture instead of rebuilding them each frame.
	if (useIndexed && (gMapNormalsEpoch != gCacheEpoch || gMapNormalsBlock != block)) uploadMapNormals(block, squareSize);
	const bool mapNormals = useIndexed && needSmoothNormals && gMapNormalsEpoch != 0; // else flat, as before

	gVerts.clear();
	gVertIds.clear();
	gIndices.clear();

	int l0Count = 0;
	const int bucketCount = *(const int*)(trs + 0x5860);
	const void* const* buckets = *(const void* const* const*)(trs + 0x5870);
	const int l0DynCount = *(const int*)(trs + 0x5874);
	const uint16_t* const* l0DynList = *(const uint16_t* const* const*)(trs + 0x5884);
	const int midCount = *(const int*)(trs + 0x589c);
	const uint16_t* const* midList = *(const uint16_t* const* const*)(trs + 0x58ac);
	const int farCount = *(const int*)(trs + 0x5888);
	const uint16_t* const* farList = *(const uint16_t* const* const*)(trs + 0x5898);

	if (useIndexed) {
		gIndices.reserve(24576);
		if (buckets && bucketCount > 0 && bucketCount <= 256) {
			for (int b = 0; b < bucketCount; ++b) {
				const char* bucket = (const char*)buckets[b];
				if (!bucket) continue;
				const int sqN = *(const int*)(bucket + 0x04);
				const uint16_t* const* sqList = *(const uint16_t* const* const*)(bucket + 0x14);
				if (!sqList || sqN <= 0 || sqN > 65536) continue;
				emitLevel0ListIdx(sqList, sqN, edges, edgeCount, vertCount, gIndices);
				l0Count += sqN;
			}
		}
		if (l0DynList && l0DynCount > 0 && l0DynCount <= 65536)
			emitLevel0ListIdx(l0DynList, l0DynCount, edges, edgeCount, vertCount, gIndices);
		if (midList && midCount > 0 && midCount <= 65536) {
			for (int s = 0; s < midCount; ++s) {
				emitSubdividedSquareIdx(midList[s], edges, edgeCount, vertCount, gIndices);
			}
		}
		if (farList && farCount > 0 && farCount <= 65536) {
			for (int s = 0; s < farCount; ++s) {
				emitSubdividedSquareIdx(farList[s], edges, edgeCount, vertCount, gIndices);
			}
		}
		if (!gIndices.empty()) {
			gVerts.resize((size_t)vertCount);
			for (int v = 0; v < vertCount; ++v) {
				const float* p = verts + (size_t)v * 4;
				DiagVert& dv = gVerts[(size_t)v];
				dv.x = p[0]; dv.y = p[1]; dv.z = p[2];
				dv.haze = hazeVals ? hazeVals[v] : 1.0f;
				dv.tier = 0.0f;
				dv.sqLevel = 0.0f;
				dv.nx = 0.0f; dv.ny = 0.0f; dv.nz = 1.0f;
				dv.occ = 1.0f;
			}
			if (needSmoothNormals && !mapNormals) {
				computeSmoothNormalsIndexed(gVerts, gIndices, vertCount, (float)squareSize, gSmoothNormals);
			}
		}
	} else {
		gVerts.reserve(24576);
		gVertIds.reserve(24576);
		if (buckets && bucketCount > 0 && bucketCount <= 256) {
			for (int b = 0; b < bucketCount; ++b) {
				const char* bucket = (const char*)buckets[b];
				if (!bucket) continue;
				const int sqN = *(const int*)(bucket + 0x04);
				const uint16_t* const* sqList = *(const uint16_t* const* const*)(bucket + 0x14);
				if (!sqList || sqN <= 0 || sqN > 65536) continue;
				for (int s = 0; s < sqN; ++s) {
					emitLevel0Square(sqList[s], edges, edgeCount, verts, hazeVals, vertCount, 0.0f, gVerts, &gVertIds);
					l0Count++;
				}
			}
		}
		if (l0DynList && l0DynCount > 0 && l0DynCount <= 65536) {
			for (int s = 0; s < l0DynCount; ++s) {
				emitLevel0Square(l0DynList[s], edges, edgeCount, verts, hazeVals, vertCount, 0.0f, gVerts, &gVertIds);
			}
		}
		if (midList && midCount > 0 && midCount <= 65536) {
			for (int s = 0; s < midCount; ++s) {
				emitSubdividedSquare(midList[s], edges, edgeCount, verts, hazeVals, vertCount, 1.0f, gVerts, &gVertIds);
			}
		}
		if (farList && farCount > 0 && farCount <= 65536) {
			for (int s = 0; s < farCount; ++s) {
				emitSubdividedSquare(farList[s], edges, edgeCount, verts, hazeVals, vertCount, 2.0f, gVerts, &gVertIds);
			}
		}
		if (needSmoothNormals) {
			computeSmoothNormals(gVerts, gVertIds, vertCount, (float)squareSize, gSmoothNormals);
		}
	}

	gStats.squareSize = squareSize;
	gStats.trsVertCount = vertCount;
	gStats.level0Squares = l0Count;
	gStats.level0DynSquares = l0DynCount;
	gStats.midSquares = midCount;
	gStats.farSquares = farCount;
	gStats.emittedTris = useIndexed ? (int)(gIndices.size() / 3) : (int)(gVerts.size() / 3);

	if (useIndexed ? gIndices.empty() : gVerts.empty()) return;

	// Save OpenGL state explicitly (hardened against M05/M06/M09/L04 state leaks).
	GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
	GLboolean prevDepthMask = GL_TRUE;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
	GLint prevDepthFunc = GL_LESS;
	glGetIntegerv(GL_DEPTH_FUNC, &prevDepthFunc);
	GLboolean prevCull = glIsEnabled(GL_CULL_FACE);
	GLboolean prevStencil = glIsEnabled(GL_STENCIL_TEST);
	GLboolean prevColorMask[4] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
	glGetBooleanv(GL_COLOR_WRITEMASK, prevColorMask);
	GLboolean prevLogicOp = glIsEnabled(GL_COLOR_LOGIC_OP);
	GLboolean prevPolyStipple = glIsEnabled(GL_POLYGON_STIPPLE);
	GLboolean prevBlend = glIsEnabled(GL_BLEND);
	GLint prevBlendSrcRgb = GL_SRC_ALPHA, prevBlendDstRgb = GL_ONE_MINUS_SRC_ALPHA;
	GLint prevBlendSrcAlpha = GL_SRC_ALPHA, prevBlendDstAlpha = GL_ONE_MINUS_SRC_ALPHA;
	if (glfn.hasSeparateBlend) {
		glGetIntegerv(GL_BLEND_SRC_RGB, &prevBlendSrcRgb);
		glGetIntegerv(GL_BLEND_DST_RGB, &prevBlendDstRgb);
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevBlendSrcAlpha);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &prevBlendDstAlpha);
	} else {
		glGetIntegerv(GL_BLEND_SRC, &prevBlendSrcRgb);
		glGetIntegerv(GL_BLEND_DST, &prevBlendDstRgb);
	}
	GLint prevBlendEqRgb = GL_FUNC_ADD, prevBlendEqAlpha = GL_FUNC_ADD;
	if (glfn.hasSeparateBlendEq) {
		glGetIntegerv(GL_BLEND_EQUATION_RGB, &prevBlendEqRgb);
		glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &prevBlendEqAlpha);
	}
	GLboolean prevAlphaTest = glIsEnabled(GL_ALPHA_TEST);
	GLboolean prevFog = glIsEnabled(GL_FOG);
	GLboolean prevLighting = glIsEnabled(GL_LIGHTING);
	GLboolean prevPolyOffset = glIsEnabled(GL_POLYGON_OFFSET_FILL);
	GLfloat prevOffsetFactor = 0.0f, prevOffsetUnits = 0.0f;
	glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &prevOffsetFactor);
	glGetFloatv(GL_POLYGON_OFFSET_UNITS, &prevOffsetUnits);
	GLint prevPolyMode[2] = { GL_FILL, GL_FILL };
	glGetIntegerv(GL_POLYGON_MODE, prevPolyMode);
	GLint prevMatrixMode = GL_MODELVIEW;
	glGetIntegerv(GL_MATRIX_MODE, &prevMatrixMode);
	GLint prevProgram = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
	GLint prevActiveTex = GL_TEXTURE0;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
	GLint prevTex0 = 0, prevTex1 = 0, prevTex2Arr = 0, prevTex3 = 0, prevTex4Arr = 0, prevTex5Arr = 0, prevTex6 = 0;
	GLint prevSamplers[7] = { 0, 0, 0, 0, 0, 0, 0 };
	glfn.glActiveTexture(GL_TEXTURE0);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[0]); if (prevSamplers[0]) glfn.glBindSampler(0, 0); }
	glfn.glActiveTexture(GL_TEXTURE1);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex1);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[1]); if (prevSamplers[1]) glfn.glBindSampler(1, 0); }
	glfn.glActiveTexture(GL_TEXTURE2);
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex2Arr);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[2]); if (prevSamplers[2]) glfn.glBindSampler(2, 0); }
	glfn.glActiveTexture(GL_TEXTURE3);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex3);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[3]); if (prevSamplers[3]) glfn.glBindSampler(3, 0); }
	glfn.glActiveTexture(GL_TEXTURE4);
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex4Arr);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[4]); if (prevSamplers[4]) glfn.glBindSampler(4, 0); }
	glfn.glActiveTexture(GL_TEXTURE5);
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex5Arr);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[5]); if (prevSamplers[5]) glfn.glBindSampler(5, 0); }
	glfn.glActiveTexture(GL_TEXTURE6);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);
	if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSamplers[6]); if (prevSamplers[6]) glfn.glBindSampler(6, 0); }
	GLint prevVao = 0, prevArrayBuf = 0;
	glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);

	const float* tm = (const float*)((const char*)renderImage + 0xc4 + 4);
	const float glMat[16] = {
		tm[0], tm[1], tm[2], 0.0f,
		tm[3], tm[4], tm[5], 0.0f,
		tm[6], tm[7], tm[8], 0.0f,
		tm[9], tm[10], tm[11], 1.0f
	};

	float hazeRgb[3] = { 0.5f, 0.5f, 0.5f };
	if (gHasFrameStockHaze) {
		memcpy(hazeRgb, gFrameStockHaze, sizeof(hazeRgb));
	} else if (surface) {
		memcpy(hazeRgb, surface + 0x30, sizeof(hazeRgb));
	}

	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glMultMatrixf(glMat);

	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_FALSE);
	glEnable(GL_POLYGON_OFFSET_FILL);
	// Constant bias only: a slope factor pulls steep far slopes forward over the near crest's outline. One step in
	// front of the engine's terrain depth, wherever the terrain drop pushed it.
	glPolygonOffset(0.0f, gTerrainUnitsNow - 1.0f);
	glDisable(GL_CULL_FACE);
	glDisable(GL_STENCIL_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDisable(GL_COLOR_LOGIC_OP);
	glDisable(GL_POLYGON_STIPPLE);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_FOG);
	glDisable(GL_LIGHTING);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

	if (gMode != 5 && gAlpha < 0.999f) {
		glEnable(GL_BLEND);
		if (glfn.hasSeparateBlendEq) glfn.glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
		if (glfn.hasSeparateBlend)
			glfn.glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
		else
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	} else {
		glDisable(GL_BLEND);
	}

	glfn.glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, gMatMapTex);
	glfn.glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, gPhysLutTex);
	glfn.glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D_ARRAY, gTileArrayTex);
	glfn.glActiveTexture(GL_TEXTURE3);
	glBindTexture(GL_TEXTURE_2D, gLightMapTex);
	glfn.glActiveTexture(GL_TEXTURE4);
	glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
	glfn.glActiveTexture(GL_TEXTURE5);
	glBindTexture(GL_TEXTURE_2D_ARRAY, gDetailArrayTex);
	glfn.glActiveTexture(GL_TEXTURE6);
	glBindTexture(GL_TEXTURE_2D, gSkyTex);

	GLint vp[4] = { 0, 0, 800, 600 };
	glGetIntegerv(GL_VIEWPORT, vp);

	glfn.glUseProgram(gTerrainProg);
	if (gLocMatMap >= 0) glfn.glUniform1i(gLocMatMap, 0);
	if (gLocPhysLut >= 0) glfn.glUniform1i(gLocPhysLut, 1);
	if (gLocTileArray >= 0) glfn.glUniform1i(gLocTileArray, 2);
	if (gLocLightMap >= 0) glfn.glUniform1i(gLocLightMap, 3);
	if (gLocNormalArray >= 0) glfn.glUniform1i(gLocNormalArray, 4);
	if (gLocDetailArray >= 0) glfn.glUniform1i(gLocDetailArray, 5);
	if (gLocSkyTex >= 0) glfn.glUniform1i(gLocSkyTex, 6);
	if (gLocMode >= 0) glfn.glUniform1i(gLocMode, gMode);
	if (gLocHasTileArray >= 0) glfn.glUniform1i(gLocHasTileArray, gHasTileArray ? 1 : 0);
	if (gLocHasNormalArray >= 0) glfn.glUniform1i(gLocHasNormalArray, gHasNormalArray ? 1 : 0);
	if (gLocHasDetailArray >= 0) glfn.glUniform1i(gLocHasDetailArray, gHasDetailArray ? 1 : 0);
	if (gLocHasSkyTex >= 0) glfn.glUniform1i(gLocHasSkyTex, gHasSkyTex ? 1 : 0);
	if (gLocTileSliceCount >= 0) glfn.glUniform1i(gLocTileSliceCount, gTileSliceCount);
	if (gLocSquareSize >= 0) glfn.glUniform1f(gLocSquareSize, (float)squareSize);
	if (gLocAlpha >= 0) glfn.glUniform1f(gLocAlpha, gAlpha);
	if (gLocShowGrid >= 0) glfn.glUniform1i(gLocShowGrid, gShowGrid ? 1 : 0);
	if (gLocHazeColor >= 0) glfn.glUniform3f(gLocHazeColor, hazeRgb[0], hazeRgb[1], hazeRgb[2]);
	if (gLocStockSky >= 0) glfn.glUniform1f(gLocStockSky, gStockSky);
	if (gLocDetailStrength >= 0) glfn.glUniform1f(gLocDetailStrength, gDetailStrength);
	if (gLocNormalStrength >= 0) glfn.glUniform1f(gLocNormalStrength, gNormalStrength);
	if (gLocLightingStrength >= 0) glfn.glUniform1f(gLocLightingStrength, gLightingStrength);
	if (gLocSunDir >= 0) glfn.glUniform3f(gLocSunDir, gSunDir[0], gSunDir[1], gSunDir[2]);
	if (gLocViewportOrigin >= 0) glfn.glUniform2f(gLocViewportOrigin, (float)vp[0], (float)vp[1]);
	if (gLocViewportSize >= 0) glfn.glUniform2f(gLocViewportSize, (float)vp[2], (float)vp[3]);
	// Read Tribes 1.40 live [hazeDistance, visibleDistance] from TerrainRenderState
	// (+0x59e0=visibleDist, +0x59e4=hazeDist, +0x59e8=1/(visibleDist-hazeDist)) with self-verification.
	float trsVisDist = 0.0f, trsHazeDist = 0.0f;
	{
		const float vd = *(const float*)(trs + 0x59e0);
		const float hd = *(const float*)(trs + 0x59e4);
		const float invSpan = *(const float*)(trs + 0x59e8);
		if (isfinite(vd) && isfinite(hd) && isfinite(invSpan) &&
			vd > 20.0f && vd < 100000.0f && hd >= 0.0f && vd > hd + 1.0f &&
			fabsf(invSpan * (vd - hd) - 1.0f) < 0.02f) {
			trsVisDist = vd;
			trsHazeDist = hd;
		}
	}

	gLastTrsHazeDist = trsHazeDist;
	gLastTrsVisDist = trsVisDist;
	if (gLocSkyBlend >= 0) glfn.glUniform1f(gLocSkyBlend, gSkyBlend);
	if (gLocSkyClamp >= 0) glfn.glUniform1i(gLocSkyClamp, gSkyClamp ? 1 : 0);
	if (gLocAtmoFog >= 0) glfn.glUniform1f(gLocAtmoFog, gAtmoFog);
	if (gLocHazeDist >= 0) glfn.glUniform1f(gLocHazeDist, trsHazeDist);
	if (gLocVisDist >= 0) glfn.glUniform1f(gLocVisDist, trsVisDist);
	if (gLocOcclusionStrength >= 0) glfn.glUniform1f(gLocOcclusionStrength, gOcclusionStrength);
	if (gLocSkyAmbient >= 0) glfn.glUniform1f(gLocSkyAmbient, gSkyAmbient);
	if (gLocFacetStrength >= 0) glfn.glUniform1f(gLocFacetStrength, gFacetStrength);
	if (gLocEdgeStrength >= 0) glfn.glUniform1f(gLocEdgeStrength, gEdgeStrength);
	if (gLocPolyGridStrength >= 0) glfn.glUniform1f(gLocPolyGridStrength, gPolyGridStrength);
	if (gLocPicmip >= 0) glfn.glUniform1f(gLocPicmip, gPicmip);
	if (gLocSaturation >= 0) glfn.glUniform1f(gLocSaturation, gSaturation);
	if (gLocShadowLift >= 0) glfn.glUniform1f(gLocShadowLift, gShadowLift);

	// Far terrain dissolves into what is behind it: the haze bank snapshot when there is one, else the sky.
	GLint prevTex7 = 0, prevSampler7 = 0;
	if (gSceneValid) {
		glfn.glActiveTexture(GL_TEXTURE7);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex7);
		glBindTexture(GL_TEXTURE_2D, TEX_ID_SCENE);
		if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSampler7); if (prevSampler7) glfn.glBindSampler(7, 0); }
	}
	glfn.glUniform1i(gLocSceneTex, gSceneValid ? 7 : 6);
	GLint prevTex8 = 0, prevSampler8 = 0;
	if (mapNormals) {
		glfn.glActiveTexture(GL_TEXTURE8);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex8);
		glBindTexture(GL_TEXTURE_2D, TEX_ID_MAPNORMALS);
		if (glfn.hasSamplers) { glGetIntegerv(GL_SAMPLER_BINDING, &prevSampler8); if (prevSampler8) glfn.glBindSampler(8, 0); }
	}
	if (gLocMapNormals >= 0) glfn.glUniform1i(gLocMapNormals, 8);
	if (gLocHasMapNormals >= 0) glfn.glUniform1i(gLocHasMapNormals, mapNormals ? 1 : 0);

	glfn.glBindVertexArray(gVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, gVbo);
	const size_t needed = gVerts.size();
	if (needed > gVboCapacityVerts) {
		gVboCapacityVerts = (std::max)(needed, gVboCapacityVerts * 2 + 4096);
	}
	glfn.glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(gVboCapacityVerts * sizeof(DiagVert)), NULL, GL_STREAM_DRAW);
	glfn.glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(needed * sizeof(DiagVert)), gVerts.data());
	if (useIndexed) {
		glfn.glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gEbo);
		const size_t neededIdx = gIndices.size();
		if (neededIdx > gEboCapacityIndices) {
			gEboCapacityIndices = (std::max)(neededIdx, gEboCapacityIndices * 2 + 8192);
		}
		glfn.glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(gEboCapacityIndices * sizeof(uint16_t)), NULL, GL_STREAM_DRAW);
		glfn.glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr)(neededIdx * sizeof(uint16_t)), gIndices.data());
		glDrawElements(GL_TRIANGLES, (GLsizei)neededIdx, GL_UNSIGNED_SHORT, (const void*)0);
	} else {
		glDrawArrays(GL_TRIANGLES, 0, (GLsizei)needed);
	}

	if (gSceneValid) {
		glfn.glActiveTexture(GL_TEXTURE7);
		glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex7);
		if (prevSampler7) glfn.glBindSampler(7, (GLuint)prevSampler7);
	}
	if (mapNormals) {
		glfn.glActiveTexture(GL_TEXTURE8);
		glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex8);
		if (prevSampler8) glfn.glBindSampler(8, (GLuint)prevSampler8);
		if (gLocHasMapNormals >= 0) glfn.glUniform1i(gLocHasMapNormals, 0); // drawMist reuses the program
	}
	prepareMist(block, tm[11], (gMode == 5 && gHasSkyTex) ? trsVisDist : 0.0f);

	glPopMatrix();

	// Restore OpenGL state cleanly.
	glfn.glBindVertexArray((GLuint)prevVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prevArrayBuf);
	glfn.glUseProgram((GLuint)prevProgram);
	glfn.glActiveTexture(GL_TEXTURE6);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex6);
	glfn.glActiveTexture(GL_TEXTURE5);
	glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTex5Arr);
	glfn.glActiveTexture(GL_TEXTURE4);
	glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTex4Arr);
	glfn.glActiveTexture(GL_TEXTURE3);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex3);
	glfn.glActiveTexture(GL_TEXTURE2);
	glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTex2Arr);
	glfn.glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex1);
	glfn.glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex0);
	if (glfn.hasSamplers) {
		for (int u = 0; u < 7; ++u) {
			if (prevSamplers[u]) glfn.glBindSampler((GLuint)u, (GLuint)prevSamplers[u]);
		}
	}
	glfn.glActiveTexture((GLenum)prevActiveTex);
	glMatrixMode((GLenum)prevMatrixMode);
	glPolygonMode(GL_FRONT, (GLenum)prevPolyMode[0]);
	glPolygonMode(GL_BACK, (GLenum)prevPolyMode[1]);
	if (prevPolyOffset) glEnable(GL_POLYGON_OFFSET_FILL); else glDisable(GL_POLYGON_OFFSET_FILL);
	glPolygonOffset(prevOffsetFactor, prevOffsetUnits);
	if (prevDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
	glDepthFunc((GLenum)prevDepthFunc);
	glDepthMask(prevDepthMask);
	if (prevCull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
	if (prevStencil) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
	glColorMask(prevColorMask[0], prevColorMask[1], prevColorMask[2], prevColorMask[3]);
	if (prevLogicOp) glEnable(GL_COLOR_LOGIC_OP); else glDisable(GL_COLOR_LOGIC_OP);
	if (prevPolyStipple) glEnable(GL_POLYGON_STIPPLE); else glDisable(GL_POLYGON_STIPPLE);
	if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
	if (glfn.hasSeparateBlend)
		glfn.glBlendFuncSeparate((GLenum)prevBlendSrcRgb, (GLenum)prevBlendDstRgb,
			(GLenum)prevBlendSrcAlpha, (GLenum)prevBlendDstAlpha);
	else
		glBlendFunc((GLenum)prevBlendSrcRgb, (GLenum)prevBlendDstRgb);
	if (glfn.hasSeparateBlendEq)
		glfn.glBlendEquationSeparate((GLenum)prevBlendEqRgb, (GLenum)prevBlendEqAlpha);
	if (prevAlphaTest) glEnable(GL_ALPHA_TEST); else glDisable(GL_ALPHA_TEST);
	if (prevFog) glEnable(GL_FOG); else glDisable(GL_FOG);
	if (prevLighting) glEnable(GL_LIGHTING); else glDisable(GL_LIGHTING);

	QueryPerformanceCounter(&t1);
	gStats.lastRenderMs = (freq.QuadPart > 0)
		? ((double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart)
		: 0.0;
}

// ---------------------------------------------------------------------------------------
// Structure fog: binds gStructProg around one stock interior draw. Only the program and unit 6 are held
// across that draw. The engine caches its active unit, so each half restores the unit it found.
struct StructFogState { GLint program, tex6, sampler6, tex7, sampler7; bool relief; };

// The structure program's bloom mark: whether this building may mark at all, and whether the uniform is on now.
static bool gStructMarkable = false, gStructBloomOut = false;

// A bloom mark is written as the fragment's alpha, so only where alpha lands as is: no alpha test, alpha writes on,
// blend off or replacing (a translucent material would read the mark as its opacity).
static bool bloomMarkAllowed() {
	if (glIsEnabled(GL_ALPHA_TEST)) return false;
	GLboolean mask[4] = {};
	glGetBooleanv(GL_COLOR_WRITEMASK, mask);
	GLint src = GL_ONE, dst = GL_ZERO;
	if (glIsEnabled(GL_BLEND)) {
		glGetIntegerv(GL_BLEND_SRC_ALPHA, &src);
		glGetIntegerv(GL_BLEND_DST_ALPHA, &dst);
	}
	return mask[3] && src == GL_ONE && dst == GL_ZERO;
}

// Per building batch, with the structure program bound: follows the material state the engine set for this batch.
static void updateStructBloomMark() {
	const bool on = gStructMarkable && bloomMarkAllowed();
	if (on == gStructBloomOut) return;
	gStructBloomOut = on;
	glfn.glUniform1f(gLocStructBloomOut, on ? 1.0f : 0.0f);
}

// fogSync: the world haze sync is live, so fog may turn to sky. relief: a swapped building texture may be drawn; then
// the program also runs without a sky snapshot, with fog left at the engine's own colour.
// shape: one shape (elevator) batch with gShapeProg instead; hazed: the batch carries the engine's haze layer.
static bool beginStructureFog(const char* surface, StructFogState& st, bool fogSync = true, bool relief = false,
	bool shape = false, bool hazed = false) {
	const bool antiTile = !shape && gAntiTile && gAtCount > 0 && glfn.glUniform4fv;
	relief = relief && gBldReliefTex && (gBldRelief > 0.0f || (gBldGlow > 0.0f && !shape) || antiTile);
	if (!gGlReady || !(shape ? gShapeProg : gStructProg) || wglGetCurrentContext() != gLastContext) return false;
	const float hazeDist = *(const float*)(surface + 0x28);
	const float visDist = *(const float*)(surface + 0x2c);
	const float* haze = (const float*)(surface + 0x30);
	if (!isfinite(hazeDist) || !isfinite(visDist) || hazeDist < 0.0f || visDist > 100000.0f ||
		visDist < hazeDist + 1.0f || !isfinite(haze[0]) || !isfinite(haze[1]) || !isfinite(haze[2])) return false;
	// The terrain pass takes the snapshot; with no terrain drawn for 250 ms it is stale, so use stock fog.
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	GLint vp[4] = { 0, 0, 0, 0 };
	glGetIntegerv(GL_VIEWPORT, vp);
	const bool sky = fogSync && gSkyTex && gSkyBlitValid && gSkySnapFreq.QuadPart > 0 &&
		(now.QuadPart - gLastSkyBlitTick.QuadPart) * 4 <= gSkySnapFreq.QuadPart &&
		vp[2] == gLastSkyVp[0] && vp[3] == gLastSkyVp[1];
	if (!sky && !relief) return false;

	GLint active = GL_TEXTURE0;
	st.program = st.tex6 = st.sampler6 = st.tex7 = st.sampler7 = 0;
	st.relief = relief;
	glGetIntegerv(GL_CURRENT_PROGRAM, &st.program);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	glfn.glActiveTexture(GL_TEXTURE6);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &st.tex6);
	glBindTexture(GL_TEXTURE_2D, !sky ? 0 : gSceneValid ? TEX_ID_SCENE : gSkyTex);
	if (glfn.hasSamplers) {
		glGetIntegerv(GL_SAMPLER_BINDING, &st.sampler6);
		if (st.sampler6) glfn.glBindSampler(6, 0);
	}
	if (relief) {
		glfn.glActiveTexture(GL_TEXTURE7);
		glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &st.tex7);
		glBindTexture(GL_TEXTURE_2D_ARRAY, gBldReliefTex);
		if (glfn.hasSamplers) {
			glGetIntegerv(GL_SAMPLER_BINDING, &st.sampler7);
			if (st.sampler7) glfn.glBindSampler(7, 0);
		}
	}
	glfn.glActiveTexture((GLenum)active);

	const float k = 1.0f - (std::max)(0.0f, (std::min)(1.0f, gSkyBlend));
	// Sun-facing relief: the map's sun (else the terrain's fixed one) and world up, turned into the camera's space.
	const bool sunOn = relief && gBldNormals && gViewTick.QuadPart && gSkySnapFreq.QuadPart > 0 &&
		(now.QuadPart - gViewTick.QuadPart) * 4 <= gSkySnapFreq.QuadPart;
	float sun[3] = { gSunDir[0], gSunDir[1], gSunDir[2] };
	bool sunReal = false; // the map's own sun, not the fallback: only then are there sun highlights
	if (sunOn && *gPlanetShadows) {
		const float* d = gPlanetShadowDir;
		const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (isfinite(len) && len > 0.5f && len < 2.0f) {
			for (int i = 0; i < 3; ++i) sun[i] = -d[i] / len;
			sunReal = true;
		}
	}
	const float* r = gViewRot;
	const float sunEye[3] = { r[0] * sun[0] + r[3] * sun[1] + r[6] * sun[2],
		r[1] * sun[0] + r[4] * sun[1] + r[7] * sun[2], r[2] * sun[0] + r[5] * sun[1] + r[8] * sun[2] };
	if (shape) {
		glfn.glUseProgram(gShapeProg);
		glfn.glUniform1f(gLocShapeSkyWeight, sky ? 1.0f - k * k * k * k : 0.0f);
		glfn.glUniform1f(gLocShapeRelief, relief ? gBldRelief : 0.0f);
		glfn.glUniform1f(gLocShapeDebug, (float)gBldDebug);
		glfn.glUniform1f(gLocShapeHasHaze, hazed ? 1.0f : 0.0f);
		glfn.glUniform2f(gLocShapeVpOrigin, (float)vp[0], (float)vp[1]);
		glfn.glUniform2f(gLocShapeVpSize, (float)vp[2], (float)vp[3]);
		glfn.glUniform3f(gLocShapeSunEye, sunEye[0], sunEye[1], sunEye[2]);
		glfn.glUniform3f(gLocShapeUpEye, r[6], r[7], r[8]);
		glfn.glUniform1f(gLocShapeSunOn, sunOn ? 1.0f : 0.0f);
		glfn.glUniform1f(gLocShapeSunReal, sunReal ? 1.0f : 0.0f);
		glfn.glUniform1f(gLocShapeShine, gBldShine);
		if (gShapeMatUploaded != gMatVersion) {
			glfn.glUniform4fv(gLocShapeMat, 64, gMatCode);
			gShapeMatUploaded = gMatVersion;
		}
		return true;
	}
	glfn.glUseProgram(gStructProg);
	glfn.glUniform1f(gLocStructHazeDist, hazeDist);
	glfn.glUniform1f(gLocStructVisDist, visDist);
	glfn.glUniform3f(gLocStructHazeColor, haze[0], haze[1], haze[2]);
	glfn.glUniform1f(gLocStructSkyWeight, sky ? 1.0f - k * k * k * k : 0.0f); // same blend as the terrain's far layer
	glfn.glUniform1f(gLocStructReliefStrength, relief ? gBldRelief : 0.0f);
	glfn.glUniform1f(gLocStructGlowStrength, relief ? gBldGlow : 0.0f);
	glfn.glUniform1f(gLocStructBldDebug, (float)gBldDebug);
	glfn.glUniform1f(gLocStructSunReal, sunReal ? 1.0f : 0.0f);
	glfn.glUniform1f(gLocStructShine, gBldShine);
	// Bloom mark only where alpha is written as is. The state here is what the previous draw left: the engine sets
	// each material's blend and alpha test just before its batch, so the flush hook checks again per batch.
	gStructMarkable = relief && gBloom > 0.0f;
	gStructBloomOut = gStructMarkable && bloomMarkAllowed();
	glfn.glUniform1f(gLocStructBloomOut, gStructBloomOut ? 1.0f : 0.0f);
	if (gMatUploaded != gMatVersion) {
		glfn.glUniform4fv(gLocStructMat, 64, gMatCode);
		gMatUploaded = gMatVersion;
	}
	glfn.glUniform3f(gLocStructSunEye, sunEye[0], sunEye[1], sunEye[2]);
	glfn.glUniform3f(gLocStructUpEye, r[6], r[7], r[8]);
	glfn.glUniform1f(gLocStructSunOn, sunOn ? 1.0f : 0.0f);
	glfn.glUniform1i(gLocStructAtCount, relief && antiTile ? gAtCount : 0);
	if (relief && antiTile) {
		glfn.glUniform1f(gLocStructAtSeed, gAtSeed);
		glfn.glUniform4fv(gLocStructAtKey, gAtCount, gAtKey);
		glfn.glUniform4fv(gLocStructAtInfo, gAtCount, gAtInfo);
	}
	glfn.glUniform2f(gLocStructVpOrigin, (float)vp[0], (float)vp[1]);
	glfn.glUniform2f(gLocStructVpSize, (float)vp[2], (float)vp[3]);
	return true;
}

static void endStructureFog(const StructFogState& st) {
	GLint active = GL_TEXTURE0;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	glfn.glActiveTexture(GL_TEXTURE6);
	glBindTexture(GL_TEXTURE_2D, (GLuint)st.tex6);
	if (st.sampler6) glfn.glBindSampler(6, (GLuint)st.sampler6);
	if (st.relief) {
		glfn.glActiveTexture(GL_TEXTURE7);
		glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)st.tex7);
		if (st.sampler7) glfn.glBindSampler(7, (GLuint)st.sampler7);
	}
	glfn.glActiveTexture((GLenum)active);
	glfn.glUseProgram((GLuint)st.program);
}

// ---------------------------------------------------------------------------------------
// Building remaster: puts remastered pixels into the engine's own building textures, keeping the engine's texture
// name, so the stock draw and the structure-fog shader use them unchanged. Files: plugins\TangerineTrees\buildings\
// <name>.png (master) and <name>.ref.png (the in-game original it replaces, used to recognise it), plus optional
// <name>.ref2.png .. ref9.png for other copies the engine makes of the same texture (Broadside loads cold_32b twice).
// 1.40's TextureCache (FUN_00426ba0) appends every name it creates to an array (count +0x08, names +0x18, cache at
// Surface+0x2e4); its flush (FUN_00427050) deletes them all and bumps a generation counter. So one int read per
// frame tells when the swaps are gone, and only names added since the last frame are inspected.
static const volatile int* gTexGeneration = (const volatile int*)0x006c7354;
static const char* gBldSurface = NULL; // OpenGL::Surface, taken from the interior hook
static bool gBldSupported = false;     // the engine code above matches 1.40
static bool gBldEnabled = true;        // TangerineTrees::SetBuildings
static unsigned gStructDraws[2] = {};  // interior draws without / with the structure shader, since the last Info
static unsigned gShapeDraws[2] = {};   // elevator batches without / with the shape shader, since the last Info
static unsigned gFieldDraws = 0;       // force field batches marked for bloom, since the last Info
static GLint gFieldBlend[2] = {};      // the last marked batch's colour blend factors

// Force fields glow: while one draws, only the alpha blend factors change, to ZERO, ZERO, so every pixel it covers
// leaves alpha 0, the bloom pass's full mark; its colour blends as stock. Nothing changes when bloom is off or alpha
// is not written. endFieldMark puts back the factors read here.
struct FieldMarkState { GLint src, dst, srcA, dstA; };
static bool beginFieldMark(FieldMarkState& st) {
	GLboolean mask[4] = {};
	glGetBooleanv(GL_COLOR_WRITEMASK, mask);
	if (gBloom <= 0.0f || !glfn.hasSeparateBlend || !mask[3] || !glIsEnabled(GL_BLEND)) return false;
	glGetIntegerv(GL_BLEND_SRC_RGB, &st.src);
	glGetIntegerv(GL_BLEND_DST_RGB, &st.dst);
	glGetIntegerv(GL_BLEND_SRC_ALPHA, &st.srcA);
	glGetIntegerv(GL_BLEND_DST_ALPHA, &st.dstA);
	glfn.glBlendFuncSeparate(st.src, st.dst, GL_ZERO, GL_ZERO);
	gFieldBlend[0] = st.src;
	gFieldBlend[1] = st.dst;
	++gFieldDraws;
	return true;
}
static void endFieldMark(const FieldMarkState& st) {
	glfn.glBlendFuncSeparate(st.src, st.dst, st.srcA, st.dstA);
}

// Only the references of every master stay loaded. Tribes has a 2 GB address space and all 170 decoded masters took
// 820 MB of it, which starved the terrain's own decode (it crashed AntHill). A master is decoded on a worker thread
// when the map uses it, and decoded masters no swap uses are freed once they pass gBldBudget.
struct BldMaster {
	std::string name;
	int rw = 0, rh = 0, mw = 0, mh = 0;
	std::vector<std::vector<float>> refs;   // in-game originals (rw x rh) as grey, zero mean, unit length
	// Decoded only when the map uses it (mips not empty):
	std::vector<uint8_t> avg;               // master box-averaged to rw x rh, for the colour fit
	std::vector<std::vector<uint8_t>> mips; // master mip chain, RGBA
	std::vector<uint8_t> relief;            // BLD_RELIEF square, RGBA: RG = brightness slope, as height
	int layer = -1;                         // its layer in TEX_ID_BLDRELIEF
	bool glow = false;                      // relief BA hold a glow mask
	bool antiTile = false;                  // listed in antitile.csv: frame x, y, lock x, y, turns in at
	float at[5] = {};
	uint8_t mat = 0;                        // materials.csv: metal * 16 + roughness, each 0..15 (0 = not listed)
	bool requested = false;                 // queued or being decoded
	bool failed = false;                    // its master did not decode: never asked for again
};
static const int BLD_RELIEF = 512;
struct BldSwap {
	GLuint name;
	int master;
	int swapLevels;
	GLint minFilter;
	GLfloat aniso;
	std::vector<int> lw, lh;
	std::vector<std::vector<uint8_t>> px; // the engine's own levels, for the restore
};
struct BldLoad { std::string dir; std::vector<BldMaster> out; volatile LONG done; volatile LONG decoded; DWORD started; bool outOfMemory; };
// Masters to decode; out[k] carries name and reference size in, the decoded pixels out.
struct BldDecode { std::string dir; std::vector<int> idx; std::vector<BldMaster> out; std::vector<uint8_t> ok; volatile LONG done; };
struct BldPending { GLuint name; int master; std::vector<uint8_t> live; }; // matched, waiting for its master's decode
static std::vector<BldMaster> gBldMasters;
static std::vector<BldSwap> gBldSwaps;
static BldLoad* gBldLoad = NULL;
static bool gBldLoaded = false;
static std::string gBldDir;
static BldDecode* gBldDecode = NULL;          // at most one decode in flight
static std::vector<int> gBldQueue;            // masters waiting for the next decode
static std::vector<BldPending> gBldPending;
static size_t gBldBudget = 256u << 20;        // decoded bytes kept before unused masters are freed
static int gBldGeneration = INT_MIN; // INT_MIN: nothing swapped or scanned
static int gBldScanned = 0;          // names of the engine's array already inspected

static bool gBldReliefFailed = false;
static int gBldReliefCap = 0;          // layers allocated in TEX_ID_BLDRELIEF
static std::vector<int> gBldFreeLayers; // layers of freed masters, reused before new ones
static int gBldLayers = 0;              // layers handed out
static void dropBuildingSwaps(bool contextLost) { // forget, without GL: the names are dead or about to be reused
	gBldSwaps.clear();
	gBldPending.clear();
	gBldScanned = 0;
	gBldGeneration = INT_MIN;
	if (contextLost) {
		gBldSurface = NULL;
		gBldReliefTex = 0;
		gBldReliefCap = 0;
		gBldReliefFailed = false;
	}
}

static bool greyUnit(const uint8_t* rgba, size_t n, std::vector<float>& out) {
	out.resize(n);
	double mean = 0.0, ss = 0.0;
	for (size_t i = 0; i < n; ++i) {
		out[i] = 0.299f * rgba[i * 4] + 0.587f * rgba[i * 4 + 1] + 0.114f * rgba[i * 4 + 2];
		mean += out[i];
	}
	mean /= (double)n;
	for (float& v : out) { v -= (float)mean; ss += (double)v * v; }
	if (ss < 1e-3) return false;
	const float k = (float)(1.0 / sqrt(ss));
	for (float& v : out) v *= k;
	return true;
}

// Box-averages an RGBA image down by whole factors fx, fy.
static void boxDownRgba(const uint8_t* src, int w, int fx, int fy, uint8_t* dst, int ow, int oh) {
	const int n = fx * fy;
	for (int y = 0; y < oh; ++y)
		for (int x = 0; x < ow; ++x)
			for (int c = 0; c < 4; ++c) {
				int sum = 0;
				for (int j = 0; j < fy; ++j)
					for (int i = 0; i < fx; ++i) sum += src[(((size_t)(y * fy + j) * w) + x * fx + i) * 4 + c];
				dst[((size_t)y * ow + x) * 4 + c] = (uint8_t)((sum + n / 2) / n);
			}
}

// Brightness of an RGBA image, resampled bilinearly (wrapping) to a BLD_RELIEF square.
static void resampleLuma(const uint8_t* img, int w, int h, std::vector<float>& out) {
	const int n = BLD_RELIEF;
	out.resize((size_t)n * n);
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x) {
			const float fx = (x + 0.5f) * w / n - 0.5f, fy = (y + 0.5f) * h / n - 0.5f;
			const int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
			const float ax = fx - x0, ay = fy - y0;
			float v = 0.0f;
			for (int j = 0; j < 2; ++j)
				for (int i = 0; i < 2; ++i) {
					const uint8_t* p = img + ((size_t)((y0 + j + h) % h) * w + (x0 + i + w) % w) * 4;
					v += (i ? ax : 1.0f - ax) * (j ? ay : 1.0f - ay) * (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]);
				}
			out[(size_t)y * n + x] = v;
		}
}

// The recognisable part of a master: its name and first reference.
static bool makeBuildingRef(const std::string& name, const uint8_t* ref, int rw, int rh, BldMaster& m) {
	if (rw <= 0 || rh <= 0) return false;
	m.refs.assign(1, {});
	if (!greyUnit(ref, (size_t)rw * rh, m.refs[0])) return false;
	m.name = name;
	m.rw = rw; m.rh = rh;
	return true;
}

static bool buildMasterPixels(const uint8_t* mas, int mw, int mh, BldMaster& m);

#ifdef TANGERINE_TEST
static bool makeBuildingMaster(const std::string& name, const uint8_t* ref, int rw, int rh,
	const uint8_t* mas, int mw, int mh, BldMaster& m) {
	return makeBuildingRef(name, ref, rw, rh, m) && buildMasterPixels(mas, mw, mh, m);
}
#endif

// Decodes the master's pixels into m (whose rw, rh are set): colour-fit average, mip chain and relief.
static bool buildMasterPixels(const uint8_t* mas, int mw, int mh, BldMaster& m) {
	const int rw = m.rw, rh = m.rh;
	if (rw <= 0 || rh <= 0 || mw < rw || mh < rh || mw % rw || mh % rh || (mw & (mw - 1)) || (mh & (mh - 1)))
		return false;
	m.mw = mw; m.mh = mh;
	m.avg.resize((size_t)rw * rh * 4);
	boxDownRgba(mas, mw, mw / rw, mh / rh, m.avg.data(), rw, rh);
	m.mips.assign(1, std::vector<uint8_t>(mas, mas + (size_t)mw * mh * 4));
	for (int w = mw, h = mh; w > 1 || h > 1;) {
		const int fx = w > 1 ? 2 : 1, fy = h > 1 ? 2 : 1;
		std::vector<uint8_t> next((size_t)(w / fx) * (h / fy) * 4);
		boxDownRgba(m.mips.back().data(), w, fx, fy, next.data(), w / fx, h / fy);
		m.mips.push_back(std::move(next));
		w /= fx; h /= fy;
	}
	// Relief: brightness read as height, resampled (wrapping) to a BLD_RELIEF square. RG holds its slope per master
	// pixel, 128 + 127 * slope / 32: a painted bevel (about 8 levels a pixel) gives a quarter of full scale.
	const int n = BLD_RELIEF;
	std::vector<float> lum;
	resampleLuma(mas, mw, mh, lum);
	m.relief.resize((size_t)n * n * 4);
	for (int y = 0; y < n; ++y)
		for (int x = 0; x < n; ++x) {
			const float sx = (lum[(size_t)y * n + (x + 1) % n] - lum[(size_t)y * n + (x + n - 1) % n]) * 0.5f * n / mw;
			const float sy = (lum[(size_t)((y + 1) % n) * n + x] - lum[(size_t)((y + n - 1) % n) * n + x]) * 0.5f * n / mh;
			uint8_t* o = &m.relief[((size_t)y * n + x) * 4];
			o[0] = (uint8_t)lroundf(128.0f + 127.0f * (std::max)(-1.0f, (std::min)(1.0f, sx / 32.0f)));
			o[1] = (uint8_t)lroundf(128.0f + 127.0f * (std::max)(-1.0f, (std::min)(1.0f, sy / 32.0f)));
			o[2] = 0; // glow halo, from name_glow.png
			o[3] = 0; // glow core
		}
	return true;
}

// name_glow.png (white where the painted light emits): A = the mask, B = a halo spread about 1/40 of the texture
// around it. Both wrap like the texture.
static void addBuildingGlow(const uint8_t* mask, int w, int h, BldMaster& m) {
	const int n = BLD_RELIEF;
	std::vector<float> core, a, b;
	resampleLuma(mask, w, h, core);
	a = core;
	b.resize(a.size());
	const int r = n / 40;
	for (int pass = 0; pass < 6; ++pass) { // three box passes each way: close to a Gaussian
		const bool rows = pass % 2 == 0;
		for (int line = 0; line < n; ++line) {
			float sum = 0.0f;
			for (int k = -r; k <= r; ++k) sum += rows ? a[(size_t)line * n + (k + n) % n] : a[(size_t)((k + n) % n) * n + line];
			for (int k = 0; k < n; ++k) {
				(rows ? b[(size_t)line * n + k] : b[(size_t)k * n + line]) = sum / (2 * r + 1);
				const int add = (k + r + 1) % n, sub = (k - r + n) % n;
				sum += (rows ? a[(size_t)line * n + add] : a[(size_t)add * n + line]) -
					(rows ? a[(size_t)line * n + sub] : a[(size_t)sub * n + line]);
			}
		}
		a.swap(b);
	}
	for (size_t i = 0; i < core.size(); ++i) {
		m.relief[i * 4 + 2] = (uint8_t)lroundf((std::min)(255.0f, a[i]));
		m.relief[i * 4 + 3] = (uint8_t)lroundf((std::min)(255.0f, core[i]));
	}
	m.glow = true;
}

// One BLD_RELIEF layer per decoded master in TEX_ID_BLDRELIEF. Gives each newly decoded master a layer and uploads
// it; the array is reallocated (doubling, at most 254 layers) when it is full, after a context loss and at first use.
// A master keeps its layer while decoded: the swapped texture's alpha names it.
static bool syncBuildingRelief() {
	std::vector<int> added;
	for (int i = 0; i < (int)gBldMasters.size(); ++i)
		if (!gBldMasters[i].mips.empty() && gBldMasters[i].layer < 0) added.push_back(i);
	if (added.empty() && (gBldReliefTex || gBldLayers == 0)) return true;
	if (!glfn.glTexImage3D || !glfn.glTexSubImage3D || !glfn.glGenerateMipmap) return false;
	for (int i : added) {
		if (!gBldFreeLayers.empty()) { gBldMasters[i].layer = gBldFreeLayers.back(); gBldFreeLayers.pop_back(); }
		else if (gBldLayers < 254) gBldMasters[i].layer = gBldLayers++;
	}
	added.erase(std::remove_if(added.begin(), added.end(), [](int i) { return gBldMasters[i].layer < 0; }), added.end());
	if (added.empty() && gBldReliefTex) return true; // the array is full: the rest draw without relief
	const int n = BLD_RELIEF;
	const bool rebuild = !gBldReliefTex || gBldLayers > gBldReliefCap;
	ScopedGlUploadState guard;
	glfn.glActiveTexture(GL_TEXTURE7);
	GLint prev = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prev);
	while (glGetError() != GL_NO_ERROR) {}
	glBindTexture(GL_TEXTURE_2D_ARRAY, TEX_ID_BLDRELIEF);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
	if (rebuild) {
		int cap = 16;
		while (cap < gBldLayers) cap *= 2;
		gBldReliefCap = (std::min)(cap, 254);
		glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, n, n, gBldReliefCap, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	}
	for (int i = 0; i < (int)gBldMasters.size(); ++i) {
		const BldMaster& m = gBldMasters[i];
		if (m.layer >= 0 && !m.mips.empty() && (rebuild || std::find(added.begin(), added.end(), i) != added.end()))
			glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, m.layer, n, n, 1, GL_RGBA, GL_UNSIGNED_BYTE, m.relief.data());
	}
	glfn.glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
	if (glfn.maxAniso > 1.0f)
		glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, (std::max)(1.0f, (std::min)(glfn.maxAniso, gAniso)));
	glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prev);
	if (glGetError() != GL_NO_ERROR) {
		for (BldMaster& m : gBldMasters) m.layer = -1;
		gBldLayers = 0;
		gBldFreeLayers.clear();
		gBldReliefTex = 0;
		return false;
	}
	gBldReliefTex = TEX_ID_BLDRELIEF;
	return true;
}

// Another in-game copy of the master's texture; it must have the first reference's size.
static bool addBuildingRef(BldMaster& m, const uint8_t* ref, int w, int h) {
	std::vector<float> g;
	if (w != m.rw || h != m.rh || !greyUnit(ref, (size_t)w * h, g)) return false;
	m.refs.push_back(std::move(g));
	return true;
}

static void loadBuildingMasters(BldLoad* job);

// Tribes has a 2 GB address space; an exception escaping this thread would close the game, so a failed allocation
// drops every reference and leaves the buildings stock.
static DWORD WINAPI buildingLoadWorker(LPVOID param) {
	BldLoad* job = (BldLoad*)param;
	try {
		loadBuildingMasters(job);
	} catch (...) {
		std::vector<BldMaster>().swap(job->out);
		job->outOfMemory = true;
	}
	InterlockedExchange(&job->done, 1);
	return 0;
}

static void loadBuildingMasters(BldLoad* job) {
	WicSession wic;
	// antitile.csv: name,frame_x,frame_y,lock_x,lock_y,turns (exported from the DTS Skinner's anti-tiling list).
	std::map<std::string, std::array<float, 5>> antiTile;
	if (FILE* fp = fopen((job->dir + "\\antitile.csv").c_str(), "r")) {
		char line[256], name[96];
		std::array<float, 5> v;
		while (fgets(line, sizeof(line), fp))
			if (sscanf(line, "%95[^,],%f,%f,%f,%f,%f", name, &v[0], &v[1], &v[2], &v[3], &v[4]) == 6) antiTile[name] = v;
		fclose(fp);
	}
	// materials.csv: name,metal,roughness (0..1 each), for shine on swapped building textures.
	std::map<std::string, uint8_t> materials;
	if (FILE* fp = fopen((job->dir + "\\materials.csv").c_str(), "r")) {
		char line[256], name[96];
		float metal = 0.0f, rough = 0.0f;
		while (fgets(line, sizeof(line), fp))
			if (sscanf(line, "%95[^,],%f,%f", name, &metal, &rough) == 3 && isfinite(metal) && isfinite(rough)) {
				const int mq = (int)lroundf((std::max)(0.0f, (std::min)(1.0f, metal)) * 15.0f);
				const int rq = (std::max)(1, (int)lroundf((std::max)(0.0f, (std::min)(1.0f, rough)) * 15.0f));
				materials[name] = (uint8_t)(mq * 16 + rq); // roughness at least 1, so a listed entry is never 0
			}
		fclose(fp);
	}
	WIN32_FIND_DATAA fd;
	HANDLE f = FindFirstFileA((job->dir + "\\*.ref.png").c_str(), &fd);
	if (f != INVALID_HANDLE_VALUE) {
		do {
			const std::string file(fd.cFileName);
			const std::string name = file.substr(0, file.size() - 8);
			CachedImage ref;
			BldMaster m;
			if (GetFileAttributesA((job->dir + "\\" + name + ".png").c_str()) != INVALID_FILE_ATTRIBUTES &&
				decodeImageRgbaWic(wic, job->dir + "\\" + file, ref) &&
				makeBuildingRef(name, ref.rgba.data(), ref.w, ref.h, m)) {
				for (int k = 2; k <= 9; ++k) {
					CachedImage extra;
					if (!decodeImageRgbaWic(wic, job->dir + "\\" + name + ".ref" + std::to_string(k) + ".png", extra)) break;
					addBuildingRef(m, extra.rgba.data(), extra.w, extra.h);
				}
				auto at = antiTile.find(name);
				if (at != antiTile.end()) { m.antiTile = true; std::copy(at->second.begin(), at->second.end(), m.at); }
				auto mat = materials.find(name);
				if (mat != materials.end()) m.mat = mat->second;
				job->out.push_back(std::move(m));
				InterlockedIncrement(&job->decoded);
			}
		} while (FindNextFileA(f, &fd));
		FindClose(f);
	}
}

// Decodes the requested masters and their glow masks. Each fails alone: out of memory, it stays stock.
static DWORD WINAPI buildingDecodeWorker(LPVOID param) {
	BldDecode* job = (BldDecode*)param;
	WicSession wic;
	for (size_t k = 0; k < job->out.size(); ++k) {
		BldMaster& m = job->out[k];
		try {
			CachedImage mas;
			if (!decodeImageRgbaWic(wic, job->dir + "\\" + m.name + ".png", mas) ||
				!buildMasterPixels(mas.rgba.data(), mas.w, mas.h, m))
				continue;
			mas = CachedImage();
			CachedImage glow;
			if (decodeImageRgbaWic(wic, job->dir + "\\" + m.name + "_glow.png", glow) && glow.w > 0 && glow.h > 0)
				addBuildingGlow(glow.rgba.data(), glow.w, glow.h, m);
			job->ok[k] = 1;
		} catch (...) {
			m = BldMaster();
		}
	}
	InterlockedExchange(&job->done, 1);
	return 0;
}

static size_t decodedBytes(const BldMaster& m) {
	size_t b = m.avg.size() + m.relief.size();
	for (const std::vector<uint8_t>& level : m.mips) b += level.size();
	return b;
}

// Frees decoded masters no swap or pending swap uses, once the decoded total passes gBldBudget. The engine's swapped
// texture holds its own copy, so a master is only needed again for a later copy of the same texture.
static void evictBuildingMasters() {
	size_t total = 0;
	for (const BldMaster& m : gBldMasters) total += decodedBytes(m);
	for (int i = 0; i < (int)gBldMasters.size() && total > gBldBudget; ++i) {
		BldMaster& m = gBldMasters[i];
		if (m.mips.empty() || m.requested) continue;
		bool used = false;
		for (const BldSwap& s : gBldSwaps) used |= s.master == i;
		for (const BldPending& p : gBldPending) used |= p.master == i;
		if (used) continue;
		total -= decodedBytes(m);
		std::vector<uint8_t>().swap(m.avg);
		std::vector<std::vector<uint8_t>>().swap(m.mips);
		std::vector<uint8_t>().swap(m.relief);
		if (m.layer >= 0) gBldFreeLayers.push_back(m.layer);
		m.layer = -1;
		m.glow = false;
	}
}

// Takes a finished decode's masters and starts the next one. No GL.
static void pumpBuildingDecode() {
	if (gBldDecode && InterlockedCompareExchange(&gBldDecode->done, 0, 0) != 0) {
		for (size_t k = 0; k < gBldDecode->idx.size(); ++k) {
			BldMaster& m = gBldMasters[gBldDecode->idx[k]];
			BldMaster& d = gBldDecode->out[k];
			m.requested = false;
			if (!gBldDecode->ok[k]) { m.failed = true; continue; }
			m.mw = d.mw; m.mh = d.mh;
			m.avg.swap(d.avg);
			m.mips.swap(d.mips);
			m.relief.swap(d.relief);
			m.glow = d.glow;
		}
		delete gBldDecode;
		gBldDecode = NULL;
		evictBuildingMasters();
	}
	if (gBldDecode || gBldQueue.empty()) return;
	BldDecode* job = new BldDecode();
	job->dir = gBldDir;
	job->idx.swap(gBldQueue);
	for (int i : job->idx) {
		BldMaster m;
		m.name = gBldMasters[i].name;
		m.rw = gBldMasters[i].rw;
		m.rh = gBldMasters[i].rh;
		job->out.push_back(std::move(m));
	}
	job->ok.assign(job->idx.size(), 0);
	job->done = 0;
	gBldDecode = job;
	HANDLE t = CreateThread(NULL, 0, buildingDecodeWorker, job, 0, NULL);
	if (t) CloseHandle(t);
	else job->done = 1; // every master in it is marked failed
}

// The engine's texture name array, or false when the surface or cache does not look like 1.40's.
static bool readTexCache(const char* surface, const GLuint*& names, int& count) {
	if (!surface || !isReadableMemoryRange(surface + 0x2e4, sizeof(void*))) return false;
	const char* cache = *(const char* const*)(surface + 0x2e4);
	if (!cache || !isReadableMemoryRange(cache, 0x20)) return false;
	count = *(const int*)(cache + 0x08);
	const int cap = *(const int*)(cache + 0x0c);
	names = *(const GLuint* const*)(cache + 0x18);
	return count >= 0 && count <= cap && cap < (1 << 20) &&
		(count == 0 || isReadableMemoryRange(names, (size_t)count * sizeof(GLuint)));
}

// Puts master m into the texture bound on unit 0, with each channel scaled so the master's average matches the
// engine's level 0 (`live`): the map's palette keeps its look. Saves the engine's levels and filter in s.
static bool swapBuildingTexture(GLuint name, const BldMaster& m, const std::vector<uint8_t>& live, BldSwap& s) {
	s.name = name;
	for (int level = 0; level < 16; ++level) {
		GLint w = 0, h = 0;
		glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &w);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &h);
		if (w <= 0 || h <= 0) break;
		s.lw.push_back(w);
		s.lh.push_back(h);
		s.px.emplace_back((size_t)w * h * 4);
		glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, s.px.back().data());
	}
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &s.minFilter);
	s.aniso = 1.0f;
	if (glfn.maxAniso > 1.0f) glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &s.aniso);
	if (glGetError() != GL_NO_ERROR || s.px.empty()) return false;

	double sl[3] = {}, sm[3] = {};
	for (size_t i = 0; i < m.avg.size(); i += 4)
		for (int c = 0; c < 3; ++c) { sl[c] += live[i + c]; sm[c] += m.avg[i + c]; }
	uint8_t lut[3][256];
	for (int c = 0; c < 3; ++c) {
		const double g = sm[c] > 0.0 ? (std::max)(0.25, (std::min)(4.0, sl[c] / sm[c])) : 1.0;
		for (int v = 0; v < 256; ++v) lut[c][v] = (uint8_t)(std::min)(255.0, v * g + 0.5);
	}
	// The structure shader finds the relief layer from alpha; the stock draw is opaque either way.
	const uint8_t alpha = gBldReliefTex && m.layer >= 0 && m.layer < 254 ? (uint8_t)(254 - m.layer) : 255;
	std::vector<uint8_t> buf;
	for (size_t level = 0; level < m.mips.size(); ++level) {
		const std::vector<uint8_t>& src = m.mips[level];
		buf.resize(src.size());
		for (size_t i = 0; i < src.size(); i += 4) {
			buf[i] = lut[0][src[i]];
			buf[i + 1] = lut[1][src[i + 1]];
			buf[i + 2] = lut[2][src[i + 2]];
			buf[i + 3] = alpha;
		}
		glTexImage2D(GL_TEXTURE_2D, (GLint)level, GL_RGBA8, (std::max)(1, m.mw >> level), (std::max)(1, m.mh >> level),
			0, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
	}
	s.swapLevels = (int)m.mips.size();
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
	if (glfn.maxAniso > 1.0f)
		glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, (std::max)(1.0f, (std::min)(glfn.maxAniso, gAniso)));
	return glGetError() == GL_NO_ERROR;
}

// Puts the engine's pixels back, unless the engine has flushed its cache since: then the names are not ours to touch.
static void restoreBuildingSwaps() {
	if (!gBldSwaps.empty() && *gTexGeneration == gBldGeneration) {
		ScopedGlUploadState guard;
		glfn.glActiveTexture(GL_TEXTURE0);
		for (const BldSwap& s : gBldSwaps) {
			if (!glIsTexture(s.name)) continue;
			glBindTexture(GL_TEXTURE_2D, s.name);
			for (size_t level = 0; level < s.px.size(); ++level)
				glTexImage2D(GL_TEXTURE_2D, (GLint)level, GL_RGBA8, s.lw[level], s.lh[level], 0, GL_RGBA,
					GL_UNSIGNED_BYTE, s.px[level].data());
			for (int level = (int)s.px.size(); level < s.swapLevels; ++level) // the master's extra levels
				glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, 0, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, s.minFilter);
			if (glfn.maxAniso > 1.0f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, s.aniso);
		}
	}
	dropBuildingSwaps(false);
}

// Runs once per frame. Costs two int reads, ensureGLReady's two GL queries and a pass over the master list when
// nothing is new; inspects at most 64 new names, reads back at most 4 of them and swaps at most one texture per frame.
// A match whose master is not decoded yet is queued; the swap follows when the worker has it.
// Loading needs no GL, so it starts at the first Mode 5 frame (usually the menu), not when the terrain first sets
// up GL: spawned inside a base, the terrain is not drawn and the references never loaded.
static void tickBuildings() {
	if (!gBldSupported) return;
	if (!gBldEnabled || gMode != 5) {
		if (gBldGeneration != INT_MIN && gGlReady && wglGetCurrentContext() == gLastContext) restoreBuildingSwaps();
		return;
	}
	if (!gBldLoaded) {
		if (!gBldLoad) {
			gBldLoad = new BldLoad();
			gBldLoad->dir = gBldDir = getPluginSubdir("TangerineTrees\\buildings");
			gBldLoad->done = 0;
			gBldLoad->decoded = 0;
			gBldLoad->started = GetTickCount();
			gBldLoad->outOfMemory = false;
			HANDLE t = CreateThread(NULL, 0, buildingLoadWorker, gBldLoad, 0, NULL);
			if (t) CloseHandle(t);
			else gBldLoad->done = 1;
			return;
		}
		if (InterlockedCompareExchange(&gBldLoad->done, 0, 0) == 0) return;
		gBldMasters = std::move(gBldLoad->out);
		const DWORD ms = GetTickCount() - gBldLoad->started;
		const bool outOfMemory = gBldLoad->outOfMemory;
		delete gBldLoad;
		gBldLoad = NULL;
		gBldLoaded = true;
		if (outOfMemory) print("TangerineTrees: building references not loaded, out of memory");
		else print("TangerineTrees: %s building references loaded in %s ms", std::to_string(gBldMasters.size()).c_str(),
			std::to_string(ms).c_str());
	}
	pumpBuildingDecode();
	if (!ensureGLReady()) return;
	if (!gBldReliefFailed) gBldReliefFailed = !syncBuildingRelief(); // before any swap, which carries the layer
	gAtCount = 0; // the anti-tiled masters by the relief layer their swapped textures' alpha names
	for (const BldMaster& m : gBldMasters)
		if (m.antiTile && m.layer >= 0 && gAtCount < 16) {
			const float key[4] = { (float)m.layer, m.at[4], 0.0f, 0.0f }, info[4] = { m.at[0], m.at[1], m.at[2], m.at[3] };
			std::copy(key, key + 4, gAtKey + gAtCount * 4);
			std::copy(info, info + 4, gAtInfo + gAtCount * 4);
			++gAtCount;
		}
	{ // each relief layer's material, uploaded to the shader only when it changes
		float codes[256] = {};
		for (const BldMaster& m : gBldMasters)
			if (m.layer >= 0 && m.layer < 256) codes[m.layer] = (float)m.mat;
		if (memcmp(codes, gMatCode, sizeof(codes))) { memcpy(gMatCode, codes, sizeof(codes)); ++gMatVersion; }
	}
	const GLuint* names = NULL;
	int count = 0;
	if (gBldMasters.empty() || !readTexCache(gBldSurface, names, count)) return;
	if (*gTexGeneration != gBldGeneration || count < gBldScanned) {
		dropBuildingSwaps(false); // flushed: the engine deleted every name
		gBldGeneration = *gTexGeneration;
	}
	// A pending match whose master has arrived takes this frame's swap; one whose master failed is dropped.
	int ready = -1;
	for (int i = 0; i < (int)gBldPending.size() && ready < 0;) {
		const BldMaster& m = gBldMasters[gBldPending[i].master];
		if (m.requested) ++i;
		else if (m.mips.empty()) gBldPending.erase(gBldPending.begin() + i);
		else ready = i;
	}
	if (ready < 0 && gBldScanned >= count) return;

	ScopedGlUploadState guard;
	glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glPixelStorei(GL_PACK_SKIP_ROWS, 0);
	glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
	GLint packBuf = 0;
	if (glfn.hasPbo) {
		glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuf);
		if (packBuf) glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	}
	glfn.glActiveTexture(GL_TEXTURE0);
	while (glGetError() != GL_NO_ERROR) {}
	if (ready >= 0) {
		BldPending p = std::move(gBldPending[ready]);
		gBldPending.erase(gBldPending.begin() + ready);
		BldSwap s;
		if (glIsTexture(p.name)) {
			glBindTexture(GL_TEXTURE_2D, p.name);
			if (swapBuildingTexture(p.name, gBldMasters[p.master], p.live, s)) {
				s.master = p.master;
				gBldSwaps.push_back(std::move(s));
			}
		}
	}
	std::vector<uint8_t> live;
	std::vector<float> grey;
	for (int inspected = 0, readbacks = 0; ready < 0 && gBldScanned < count && inspected < 64 && readbacks < 4;
		++inspected) {
		const GLuint name = names[gBldScanned++];
		if (!glIsTexture(name)) continue;
		glBindTexture(GL_TEXTURE_2D, name);
		GLint w = 0, h = 0, fmt = 0;
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt);
		bool sized = false;
		for (const BldMaster& m : gBldMasters) sized |= m.rw == w && m.rh == h;
		if (!sized || fmt != GL_RGBA8 || glGetError() != GL_NO_ERROR) continue;
		live.resize((size_t)w * h * 4);
		glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, live.data());
		++readbacks;
		bool opaque = true;
		for (size_t i = 3; i < live.size() && opaque; i += 4) opaque = live[i] == 255;
		if (glGetError() != GL_NO_ERROR || !opaque || !greyUnit(live.data(), (size_t)w * h, grey)) continue;
		// A true match correlates 1.000 on every map measured; look-alike textures reach 0.96.
		int best = -1;
		float bestCorr = 0.99f;
		for (int k = 0; k < (int)gBldMasters.size(); ++k) {
			const BldMaster& m = gBldMasters[k];
			if (m.rw != w || m.rh != h) continue;
			for (const std::vector<float>& ref : m.refs) {
				float c = 0.0f;
				for (size_t i = 0; i < grey.size(); ++i) c += grey[i] * ref[i];
				if (c >= bestCorr) { bestCorr = c; best = k; }
			}
		}
		if (best < 0 || gBldMasters[best].failed) continue;
		BldMaster& m = gBldMasters[best];
		if (m.mips.empty()) { // decode it; swap when it arrives
			if (!m.requested) { m.requested = true; gBldQueue.push_back(best); }
			gBldPending.push_back({ name, best, live });
			continue;
		}
		BldSwap s;
		if (swapBuildingTexture(name, m, live, s)) {
			s.master = best;
			gBldSwaps.push_back(std::move(s));
		}
		break; // one upload per frame
	}
	if (packBuf) glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)packBuf);
	glPopClientAttrib();
}

#ifndef TANGERINE_TEST
// InteriorShape::RenderImage::render vtable hook: recolours fog only. Scoping, culling, geometry and the
// stock fog amount are untouched, and any failed check leaves the stock draw exactly as it was.
static void* gOrigInteriorRender = NULL;
static bool gInStructure = false; // a building is drawing with the structure program; its batches pass the flush hook

static void __fastcall hookInteriorRender(void* self, void* /*edx*/, void* rc) {
	StructFogState st;
	bool active = false;
	if (rc) gBldSurface = *(const char* const*)rc;
	gAtSeed = (float)(((uintptr_t)self >> 4) % 1021); // each building keeps its render image while it exists
	// With the camera inside a building the engine draws that building before the terrain, so the sky has to be
	// sampled and the haze bank drawn here: at the terrain it would be painted over the walls.
	if (self && rc && gBackdrop == BackdropPending && gMode == 5 && gHasTileArray && gSkyBlend > 0.001f) {
		const char* surface = *(const char* const*)rc;
		const char* camera = *((const char* const*)rc + 1);
		if (surface && camera && *(const int*)(camera + 0x04) == 0 &&
			(*(void* const* const*)surface)[0x144 / 4] == SET_DEPTH_MODE && ensureGLReady()) {
			gSceneValid = false;
			drawBackdrop(camera);
			gBackdrop = BackdropDone;
		}
	}
	// gHasLastWrittenWorldHaze: the Mode 5 world haze sync (SetWorldHaze) is live right now.
	const bool fogSync = gWorldHazeSync && gHasLastWrittenWorldHaze && !gSkyClamp;
	const bool relief = gBldReliefTex && !gBldSwaps.empty();
	if (self && rc && gMode == 5 && (fogSync || relief) &&
		// The multitexture path must serve every batch: the glBegin path blends one layer per pass instead.
		*GFX_HAS_VERTEX_ARRAYS && *GFX_USE_VERTEX_ARRAYS && *GFX_MIN_ARRAY_INDICES <= 0) {
		const char* surface = *(const char* const*)rc;
		const char* camera = *((const char* const*)rc + 1);
		active = surface && camera && *(const int*)(camera + 0x04) == 0 &&
			(*(void* const* const*)surface)[0x144 / 4] == SET_DEPTH_MODE &&
			*(const int*)(surface + 0x170) >= 3 && // base + lightmap + haze fit in one pass
			beginStructureFog(surface, st, fogSync, relief);
	}
	++gStructDraws[active ? 1 : 0];
	if (!active) {
		((TerrainRenderFn)gOrigInteriorRender)(self, rc);
		return;
	}
	gInStructure = true;
	((TerrainRenderFn)gOrigInteriorRender)(self, rc);
	gInStructure = false;
	endStructureFog(st);
}

// Moveables (elevators) carry building textures but are shapes, drawn with the engine's GL lighting. While one renders,
// each batch it flushes goes through the shape program; every other draw, and every batch that is not a single opaque
// MODULATE layer plus the optional haze layer (shadows, translucency), stays stock.
static void* gOrigShapeRender = NULL;
static void* gOrigSurfaceFlush = NULL;
static bool gShapeFogSync = false, gShapeRelief = false, gInMoveable = false, gInForceField = false;
typedef void(__thiscall* SurfaceFlushFn)(void* self, int prim, int* idx, int* verts, int* normals, int* uvs,
	int* colors, int* haze, int arrays);

static void __fastcall hookShapeRender(void* self, void* /*edx*/, void* rc) {
	// The main image sits at ShapeBase+0x2ac; Car keeps an array of these images elsewhere, so check the owner.
	const char* owner = self ? (const char*)self - 0x2ac : NULL;
	const bool moveable = owner && *(void* const*)owner == MOVEABLE_VTABLE;
	// Force fields: in stock scripts the six DoorForceField datablocks are the only Moveables with isTranslucent, a byte
	// at datablock +0xf4 (StaticBaseData::unpack) that StaticShape's query (0x004dde10) reads through owner +0x7e8.
	const char* data = moveable ? *(const char* const*)(owner + 0x7e8) : NULL;
	gInForceField = data && data[0xf4] != 0 && gMode > 0;
	gShapeFogSync = gWorldHazeSync && gHasLastWrittenWorldHaze && !gSkyClamp;
	gShapeRelief = gBldReliefTex && !gBldSwaps.empty();
	const char* surface = rc ? *(const char* const*)rc : NULL;
	const char* camera = rc ? *((const char* const*)rc + 1) : NULL;
	if (!moveable || gMode != 5 ||
		!(gShapeFogSync || gShapeRelief) || !*GFX_HAS_VERTEX_ARRAYS || !*GFX_USE_VERTEX_ARRAYS ||
		*GFX_MIN_ARRAY_INDICES > 0 || !surface || !camera || *(const int*)(camera + 0x04) != 0 ||
		(*(void* const* const*)surface)[0x144 / 4] != SET_DEPTH_MODE || glIsEnabled(GL_FOG)) {
		((TerrainRenderFn)gOrigShapeRender)(self, rc);
		gInForceField = false;
		return;
	}
	gInMoveable = true;
	((TerrainRenderFn)gOrigShapeRender)(self, rc);
	gInMoveable = gInForceField = false;
}

// OpenGL::Surface::drawSurfaceToBitmap (0x00424790): uvs = four texcoord arrays {count, cap, -, -, data}, haze = the
// per-vertex haze amounts (1 = none). Its layer count and haze test are repeated here exactly.
static void __fastcall hookSurfaceFlush(void* self, void* /*edx*/, int prim, int* idx, int* verts, int* normals,
	int* uvs, int* colors, int* haze, int arrays) {
	// Buildings: ITRRender::renderSurfacesOGLSP (0x004f8840) sets each material's state, then flushes here.
	if (gInStructure) updateStructBloomMark();
	FieldMarkState fm;
	const bool marked = gInForceField && beginFieldMark(fm);
	if (!gInMoveable) {
		((SurfaceFlushFn)gOrigSurfaceFlush)(self, prim, idx, verts, normals, uvs, colors, haze, arrays);
		if (marked) endFieldMark(fm);
		return;
	}
	const char* s = (const char*)self;
	int layers = *(const int*)(s + 0x244) == *(const int*)(s + 0x180);
	for (int i = 0; i < 4; ++i) layers += uvs[i * 5] != 0;
	bool hazed = false;
	for (int i = 0; i < haze[0] && !hazed; ++i) hazed = ((const float*)haze[4])[i] != 1.0f;
	StructFogState st;
	const bool active = layers == 1 && *(const int*)(s + 0x264) == 1 /* MODULATE */ && *(const int*)(s + 0x154) == 0 &&
		*(const int*)(s + 0x170) >= 2 && beginStructureFog(s, st, gShapeFogSync, gShapeRelief, true, hazed);
	++gShapeDraws[active ? 1 : 0];
	((SurfaceFlushFn)gOrigSurfaceFlush)(self, prim, idx, verts, normals, uvs, colors, haze, arrays);
	if (active) endStructureFog(st);
	if (marked) endFieldMark(fm);
}

// ITRInstance::setDetailByPixels (0x004f3890, "Box3F::contains" in the export) picks an interior's detail level from
// its size on screen and relights it at each change. The size comes from the depth of the base's centre along the view,
// so near a big base the level, and its lighting, flip as the camera moves or turns. Its one call, in
// InteriorShape::RenderImage::render, is redirected here; scaling the size keeps every level to k times its range.
static void* const ITR_DETAIL_BY_PIXELS = (void*)0x004f3890;
static BYTE* const ITR_DETAIL_CALL = (BYTE*)0x0049db11; // e8 rel32, after fstp [esp] of the pixel size
typedef void(__fastcall* DetailByPixelsFn)(void* itr, void* edx, float pixels);

static void __fastcall hookDetailByPixels(void* itr, void* edx, float pixels) {
	if (gMode == 5) pixels *= gBldDetailRange;
	((DetailByPixelsFn)ITR_DETAIL_BY_PIXELS)(itr, edx, pixels);
}

static bool patchDetailCall() {
	static const BYTE before[3] = { 0xd9, 0x1c, 0x24 };
	BYTE* call = ITR_DETAIL_CALL;
	if (!isReadableMemoryRange(call - 3, 8) || memcmp(call - 3, before, 3) != 0 || call[0] != 0xe8) return false;
	if ((BYTE*)ITR_DETAIL_BY_PIXELS != call + 5 + *(const int32_t*)(call + 1)) return false;
	DWORD previous, ignored;
	if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &previous)) return false;
	*(int32_t*)(call + 1) = (int32_t)((BYTE*)hookDetailByPixels - (call + 5)); // setup runs at a frame's end, between draws
	VirtualProtect(call + 1, 4, previous, &ignored);
	FlushInstructionCache(GetCurrentProcess(), call, 5);
	return true;
}

// SimGui::TSControl::onRender (0x005578a0) draws the 3D view, then calls SimGui::Control::onRender, which draws its
// child controls: the HUD. That one call is redirected here, so FXAA runs on the finished view and never on the HUD.
static void* const CONTROL_RENDER = (void*)0x00546890;   // SimGui::Control::onRender
static BYTE* const TS_HUD_CALL = (BYTE*)0x00557cb3;       // e8 rel32, after push eax/ecx/edx/ebp, mov ecx, esi
typedef void(__fastcall* ControlRenderFn)(void* ctl, void* edx, int* surface, int a, int* b, int* c);

static void __fastcall hookTsHudRender(void* ctl, void* edx, int* surface, int a, int* b, int* c) {
	if ((gFxaa || gSharpen > 0.0f || gBloom > 0.0f) && gMode > 0 && gGlReady && ctl && wglGetCurrentContext() == gLastContext) {
		// The control's rectangle in window pixels (Control::localToGlobalCoord: positions summed up the parents).
		// The top control (the canvas content) spans the window, so its extent is the window's size.
		const char* p = (const char*)ctl;
		const char* root = p;
		int left = 0, top = 0;
		for (int depth = 0; p && depth < 64; ++depth, p = *(const char* const*)(p + 0xcc)) {
			left += *(const int*)(p + 0x1f0);
			top += *(const int*)(p + 0x1f4);
			root = p;
		}
		const int w = *(const int*)((const char*)ctl + 0x1f8), h = *(const int*)((const char*)ctl + 0x1fc);
		const int winW = *(const int*)(root + 0x1f8), winH = *(const int*)(root + 0x1fc);
		const int x0 = (std::max)(0, left), x1 = (std::min)(winW, left + w);
		const int y0 = (std::max)(0, top), y1 = (std::min)(winH, top + h);
		if (x1 > x0 && y1 > y0) applyFxaa(x0, winH - y1, x1 - x0, y1 - y0);
	}
	((ControlRenderFn)CONTROL_RENDER)(ctl, edx, surface, a, b, c);
}

static bool patchTsHudCall() {
	static const BYTE before[6] = { 0x50, 0x51, 0x52, 0x55, 0x8b, 0xce };
	BYTE* call = TS_HUD_CALL;
	if (!isReadableMemoryRange(call - 6, 11) || memcmp(call - 6, before, 6) != 0 || call[0] != 0xe8) return false;
	if ((BYTE*)CONTROL_RENDER != call + 5 + *(const int32_t*)(call + 1)) return false;
	DWORD previous, ignored;
	if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &previous)) return false;
	*(int32_t*)(call + 1) = (int32_t)((BYTE*)hookTsHudRender - (call + 5)); // setup runs at a frame's end, between draws
	VirtualProtect(call + 1, 4, previous, &ignored);
	FlushInstructionCache(GetCurrentProcess(), call, 5);
	return true;
}
#endif

// ---------------------------------------------------------------------------------------
// SimTerrain::RenderImage::render vtable hook.

static void* gOrigTerrainRender = NULL;

static bool rgbMatchesApprox(const float a[3], const float b[3]) {
	return fabsf(a[0] - b[0]) < 1e-4f && fabsf(a[1] - b[1]) < 1e-4f && fabsf(a[2] - b[2]) < 1e-4f;
}

static void __fastcall hookTerrainRender(void* self, void* /*edx*/, void* rc) {
	// Capture live rendered sky (stock or MarmaladeSkies) BEFORE stock terrain overdraws the viewport,
	// and optionally sync Tribes' global world fog color (surface +0x30) so distant bases/buildings
	// share the exact same atmospheric horizon haze as the terrain behind them!
	gHasSkyTex = gSkyBlitValid;
	gHasFrameStockHaze = false;
	if (gBackdrop != BackdropDone) gSceneValid = false;
	if (rc && self) {
		char* camPre = *((char**)rc + 1);
		char* surfPre = *(char**)rc;
		void* setterPre = surfPre ? (*(void***)surfPre)[0x144 / 4] : NULL;
		const bool eligiblePre = (camPre && *(int*)(camPre + 0x04) == 0 && setterPre == SET_DEPTH_MODE);
		if (eligiblePre) {
			float curSurfHaze[3];
			memcpy(curSurfHaze, surfPre + 0x30, sizeof(curSurfHaze));
			for (int i = 0; i < 3; ++i) {
				if (!isfinite(curSurfHaze[i])) curSurfHaze[i] = 0.5f;
				else if (curSurfHaze[i] < 0.0f) curSurfHaze[i] = 0.0f;
				else if (curSurfHaze[i] > 1.0f) curSurfHaze[i] = 1.0f;
			}
			// Distinguish an engine/Sky::render refresh from our own prior override (M03).
			if (!gHasLastWrittenWorldHaze || !rgbMatchesApprox(curSurfHaze, gLastWrittenWorldHaze)) {
				memcpy(gMapStockHaze, curSurfHaze, sizeof(gMapStockHaze));
				gHasMapStockHaze = true;
				gHasLastWrittenWorldHaze = false;
			}
			const bool wantSkySync = (gMode == 5 && gHasTileArray && (gSkyBlend > 0.001f || gSkyAmbient > 0.001f));
			if (wantSkySync && ensureGLReady()) {
				memcpy(gFrameStockHaze, gHasMapStockHaze ? gMapStockHaze : curSurfHaze, sizeof(gFrameStockHaze));
				gHasFrameStockHaze = true;
				if (gBackdrop != BackdropDone) drawBackdrop(camPre);
				gBackdrop = BackdropUsed;
#ifndef TANGERINE_TEST
				if (gWorldHazeSync && gHasSkyAvg && gSkyBlend > 0.001f) {
					const float b = (std::max)(0.0f, (std::min)(1.0f, gSkyBlend));
					const float skyLum = 0.299f * gSkyHorizAvg[0] + 0.587f * gSkyHorizAvg[1] + 0.114f * gSkyHorizAvg[2];
					const float stockLum = (std::max)(0.299f * gFrameStockHaze[0] + 0.587f * gFrameStockHaze[1] + 0.114f * gFrameStockHaze[2], 1e-4f);
					const float adaptT = (b >= 0.5f) ? 1.0f : (b * 2.0f);
					const float adaptW = adaptT * adaptT * (3.0f - 2.0f * adaptT);
					const float cappedLum = (std::min)(stockLum, skyLum * 1.15f + 0.02f);
					const float targetLum = stockLum + (cappedLum - stockLum) * adaptW;
					const float stockScale = targetLum / stockLum;
					const float oneMinusB = 1.0f - b;
					const float oneMinusB2 = oneMinusB * oneMinusB;
					const float bWorld = 1.0f - oneMinusB2 * oneMinusB2;
					float synced[3] = {
						(std::min)(1.0f, (std::max)(0.0f, gFrameStockHaze[0] * stockScale * (1.0f - bWorld) + gSkyHorizAvg[0] * bWorld)),
						(std::min)(1.0f, (std::max)(0.0f, gFrameStockHaze[1] * stockScale * (1.0f - bWorld) + gSkyHorizAvg[1] * bWorld)),
						(std::min)(1.0f, (std::max)(0.0f, gFrameStockHaze[2] * stockScale * (1.0f - bWorld) + gSkyHorizAvg[2] * bWorld))
					};
					setSurfaceHazeColor(surfPre, synced);
					memcpy(gLastWrittenWorldHaze, synced, sizeof(gLastWrittenWorldHaze));
					gHasLastWrittenWorldHaze = true;
				} else if (gHasLastWrittenWorldHaze && gHasMapStockHaze) {
					setSurfaceHazeColor(surfPre, gMapStockHaze);
					gHasLastWrittenWorldHaze = false;
				}
#endif
			}
#ifndef TANGERINE_TEST
			else if (gHasLastWrittenWorldHaze && gHasMapStockHaze) {
				// Restore original map haze cleanly on skyless maps when disabled or worldHaze=0 (M03/L01).
				setSurfaceHazeColor(surfPre, gMapStockHaze);
				gHasLastWrittenWorldHaze = false;
			}
#endif
		}
	}

	if (rc && self) { // the camera's own matrix, for sun-facing building relief
		float m[16];
		glGetFloatv(GL_MODELVIEW_MATRIX, m);
		for (int c = 0; c < 3; ++c)
			for (int i = 0; i < 3; ++i) gViewRot[c * 3 + i] = m[c * 4 + i];
		QueryPerformanceCounter(&gViewTick);
	}
	TerrainDrop drop(gMode == 5 && rc && self); // until return: the engine's terrain and the terrain pass
	((TerrainRenderFn)gOrigTerrainRender)(self, rc);

	if ((gMode == 0 && !gDumpRequested) || !rc || !self) return;

	char* camera = *((char**)rc + 1);
	if (!camera || *(int*)(camera + 0x04) != 0) return;

	char* surface = *(char**)rc;
	void* setter = surface ? (*(void***)surface)[0x144 / 4] : NULL;
	if (setter != SET_DEPTH_MODE) return;

	if (gMode == 0 && gDumpRequested) {
		const char* trs = (const char*)(*TERRAIN_RENDER_STATE_PTR);
		if (trs) {
			const void* block = *(const void* const*)(trs + 0x58b0);
			if (block) {
				const uint8_t* matMap = *(const uint8_t* const*)((const char*)block + 0x00);
				const void* matList = *(const void* const*)((const char*)block + 0x04);
				if (matMap && matList && ensureGLReady()) {
					syncMaterialTextures(block, matMap, matList);
					gDumpRequested = false;
					writeMaterialsDump();
				}
			}
		}
		return;
	}

	renderTerrainPass(self, surface);
}

// ---------------------------------------------------------------------------------------
// Console commands (strict finite-number validation per M20; zero GL calls on console thread).

static bool parseFiniteFloat(const char* text, float& out) {
	if (!text) return false;
	while (*text && isspace((unsigned char)*text)) ++text;
	if (!*text) return false;
	char* end = NULL;
	double val = strtod(text, &end);
	if (end == text) return false;
	while (*end && isspace((unsigned char)*end)) ++end;
	if (*end != '\0') return false;
	if (!isfinite(val) || val > (double)FLT_MAX || val < -(double)FLT_MAX) return false;
	out = (float)val;
	return true;
}

static bool parseStrictInt(const char* text, int& out) {
	if (!text) return false;
	while (*text && isspace((unsigned char)*text)) ++text;
	if (!*text) return false;
	char* end = NULL;
	long val = strtol(text, &end, 10);
	if (end == text) return false;
	while (*end && isspace((unsigned char)*end)) ++end;
	if (*end != '\0') return false;
	if (val < INT_MIN || val > INT_MAX) return false;
	out = (int)val;
	return true;
}

static void setConsoleVarSafe(const char* name, const char* value) {
#ifndef TANGERINE_TEST
	if (*CONSOLE) setVariable(name, value);
#else
	(void)name;
	(void)value;
#endif
}

static const char* modeName(int m) {
	switch (m) {
	case 0: return "0 (Stock)";
	case 1: return "1 (Physical Material)";
	case 2: return "2 (Grenade Elasticity)";
	case 3: return "3 (LOD Render Tier)";
	case 4: return "4 (Orientation & Transitions)";
	case 5: return "5 (Remaster)";
	default: return "Unknown";
	}
}

static void setMode(int m) {
	if (m < 0) m = 0;
	if (m > 5) m = 5;
	gMode = m;
	if (m > 0) gLastActiveMode = m;
	setConsoleVarSafe("TangerineTrees::Mode", modeName(gMode));
	setConsoleVarSafe("TangerineTrees::Enabled", gMode > 0 ? "True" : "False");
	print("TangerineTrees: mode = %s", modeName(gMode));
}

static const char* __cdecl cmdEnable(void*, int, int, const char**) {
	setMode(gLastActiveMode > 0 ? gLastActiveMode : 5);
	return "True";
}

static const char* __cdecl cmdDisable(void*, int, int, const char**) {
	setMode(0);
	return "True";
}

static const char* __cdecl cmdToggle(void*, int, int, const char**) {
	setMode(gMode == 0 ? (gLastActiveMode > 0 ? gLastActiveMode : 5) : 0);
	return gMode > 0 ? "True" : "False";
}

static const char* __cdecl cmdMode(void*, int, int argc, const char** argv) {
	int m = 0;
	if (argc < 2 || !parseStrictInt(argv[1], m)) {
		print("Usage: TangerineTrees::Mode(0=Stock|1=PhysMat|2=Elasticity|3=LOD|4=Orient|5=Remaster); current=%s",
			modeName(gMode));
		return "False";
	}
	setMode(m);
	return "True";
}

static const char* __cdecl cmdNextMode(void*, int, int, const char**) {
	setMode((gMode + 1) % 6);
	return "True";
}

static const char* __cdecl cmdSetAlpha(void*, int, int argc, const char** argv) {
	float a = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], a)) return "False";
	if (a < 0.0f) a = 0.0f;
	if (a > 1.0f) a = 1.0f;
	gAlpha = a;
	char buf[48];
	snprintf(buf, sizeof(buf), "%.2f", gAlpha);
	print("TangerineTrees: alpha = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetGrid(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gShowGrid = v != 0;
	print("TangerineTrees: 8m square grid = %s", gShowGrid ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetAniso(void*, int, int argc, const char** argv) {
	float a = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], a)) return "False";
	if (a < 1.0f) a = 1.0f;
	if (a > 16.0f) a = 16.0f;
	gAniso = a;
	gAnisoDirty = true;
	char buf[48];
	snprintf(buf, sizeof(buf), "%.0fx (max %.0fx)", gAniso, glfn.maxAniso);
	print("TangerineTrees: anisotropy = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetDetail(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gDetailStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gDetailStrength);
	print("TangerineTrees: world detail strength = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetNormals(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gNormalStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gNormalStrength);
	print("TangerineTrees: normal relief strength = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetLighting(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gLightingStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gLightingStrength);
	print("TangerineTrees: material lighting/AO strength = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSunDir(void*, int, int argc, const char** argv) {
	float x = 0.0f, y = 0.0f, z = 0.0f;
	if (argc < 4 || !parseFiniteFloat(argv[1], x) || !parseFiniteFloat(argv[2], y) || !parseFiniteFloat(argv[3], z))
		return "False";
	double lenSq = (double)x * (double)x + (double)y * (double)y + (double)z * (double)z;
	if (!isfinite(lenSq) || lenSq < 1e-8) return "False";
	double invLen = 1.0 / sqrt(lenSq);
	gSunDir[0] = (float)((double)x * invLen);
	gSunDir[1] = (float)((double)y * invLen);
	gSunDir[2] = (float)((double)z * invLen);
	char buf[64];
	snprintf(buf, sizeof(buf), "(%.3f, %.3f, %.3f)", gSunDir[0], gSunDir[1], gSunDir[2]);
	print("TangerineTrees: sun direction = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSkyBlend(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 1.0f) v = 1.0f;
	gSkyBlend = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gSkyBlend);
	print("TangerineTrees: sky horizon dissolve blend = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSkyClamp(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gSkyClamp = v != 0;
	print("TangerineTrees: far sky-dissolve horizon clamp = %s",
		gSkyClamp ? "on (legacy safeY)" : "off (exact screenUv.y)");
	return "True";
}

static const char* __cdecl cmdSetAtmoFog(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gAtmoFog = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gAtmoFog);
	print("TangerineTrees: layer-1 atmospheric & valley height fog = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetOcclusion(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gOcclusionStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gOcclusionStrength);
	print("TangerineTrees: macro terrain occlusion = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSkyAmbient(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 1.0f) v = 1.0f;
	gSkyAmbient = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gSkyAmbient);
	print("TangerineTrees: sky shadow ambient fill = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetWorldHaze(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gWorldHazeSync = v != 0;
	gHasSkyAvg = false;
	print("TangerineTrees: world/building haze sync = %s", gWorldHazeSync ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetMist(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gMist = v != 0;
	print("TangerineTrees: horizon haze bank = %s", gMist ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetFxaa(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gFxaa = v != 0;
	print("TangerineTrees: FXAA = %s", gFxaa ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetSharpen(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 0.0f || v > 1.0f) return "False";
	gSharpen = v;
	print("TangerineTrees: sharpening = %s", std::to_string(lroundf(v * 100.0f)).c_str());
	return "True";
}

static const char* __cdecl cmdSetBloom(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 0.0f || v > 4.0f) return "False";
	gBloom = v;
	print("TangerineTrees: bloom = %s%%", std::to_string(lroundf(v * 100.0f)).c_str());
	return "True";
}

static const char* __cdecl cmdSetBloomDebug(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v) || v < 0 || v > 2) return "False";
	gBloomDebug = v;
	print("TangerineTrees: bloom debug view = %s", v == 1 ? "glow marks" : v == 2 ? "bloom alone" : "off");
	return "True";
}

static const char* __cdecl cmdSetTerrainDrop(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 0.0f || v > 0.5f) return "False";
	gTerrainDrop = v;
	print("TangerineTrees: terrain drop = %s cm", std::to_string(lroundf(v * 100.0f)).c_str());
	return "True";
}

static const char* __cdecl cmdSetAntiTile(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gAntiTile = v != 0;
	print("TangerineTrees: building anti-tiling = %s", gAntiTile ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetFacets(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gFacetStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gFacetStrength);
	print("TangerineTrees: polygon face facet contrast = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetEdges(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gEdgeStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gEdgeStrength);
	print("TangerineTrees: polygon triangle edge lines = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetPolyGrid(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gPolyGridStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gPolyGridStrength);
	print("TangerineTrees: competitive 8m square grid = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetPicmip(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 9.0f) v = 9.0f;
	gPicmip = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.1f", gPicmip);
	print("TangerineTrees: picmip LOD clamp = %s (0=full 512px, 9=flat 1x1)", buf);
	return "True";
}

static const char* __cdecl cmdSetSaturation(void*, int, int argc, const char** argv) {
	float v = 1.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gSaturation = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gSaturation);
	print("TangerineTrees: terrain saturation = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetShadowLift(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v)) return "False";
	if (v < 0.0f) v = 0.0f;
	if (v > 1.0f) v = 1.0f;
	gShadowLift = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gShadowLift);
	print("TangerineTrees: terrain shadow lift & matte fade = %s", buf);
	return "True";
}

struct BenchState {
	bool active;
	bool hasPrev;
	int targetFrames;
	LARGE_INTEGER freq;
	LARGE_INTEGER prevTick;
	std::string label;
	std::vector<double> frameMs;
	std::vector<double> passMs;
};
static BenchState gBench = {};

static double percentileOf(const std::vector<double>& sorted, double p) {
	if (sorted.empty()) return 0.0;
	double idx = p * (double)(sorted.size() - 1);
	size_t i = (size_t)(idx + 0.5);
	if (i >= sorted.size()) i = sorted.size() - 1;
	return sorted[i];
}

// ---------------------------------------------------------------------------------------
// Texture census (read only): DumpTextures() writes every 2D texture the engine has loaded to <dir>\<name>.tga
// with index.csv, at the next frame, so building textures can be matched to their names offline.
static bool gDumpTexturesPending = false;

static bool writeTgaRgba(const std::string& path, int w, int h, const unsigned char* rgba) {
	FILE* f = NULL;
	if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
	const unsigned char hdr[18] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		(unsigned char)(w & 255), (unsigned char)(w >> 8), (unsigned char)(h & 255), (unsigned char)(h >> 8), 32, 8 };
	fwrite(hdr, 1, sizeof(hdr), f);
	std::vector<unsigned char> row((size_t)w * 4);
	for (int y = 0; y < h; ++y) { // GL rows start at the bottom, as TGA's default origin does
		const unsigned char* s = rgba + (size_t)y * w * 4;
		for (int x = 0; x < w; ++x) {
			row[x * 4 + 0] = s[x * 4 + 2];
			row[x * 4 + 1] = s[x * 4 + 1];
			row[x * 4 + 2] = s[x * 4 + 0];
			row[x * 4 + 3] = s[x * 4 + 3];
		}
		fwrite(row.data(), 1, row.size(), f);
	}
	return fclose(f) == 0;
}

// Names below 16384 only: the engine's own textures. Returns how many were written.
static int dumpTextures(const std::string& dir) {
	CreateDirectoryA(dir.c_str(), NULL);
	FILE* idx = NULL;
	if (fopen_s(&idx, (dir + "\\index.csv").c_str(), "w") != 0 || !idx) return 0;
	fprintf(idx, "name,width,height,internalFormat,levels,fnv1a\n");
	GLint active = GL_TEXTURE0, prevTex = 0, prevPackBuf = 0;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
	glfn.glActiveTexture(GL_TEXTURE0);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
	if (glfn.hasPbo) {
		glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prevPackBuf);
		if (prevPackBuf) glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	}
	glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glPixelStorei(GL_PACK_ROW_LENGTH, 0);
	glPixelStorei(GL_PACK_SKIP_ROWS, 0);
	glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
	while (glGetError() != GL_NO_ERROR) {}
	std::vector<unsigned char> px;
	int written = 0;
	for (GLuint name = 1; name < 16384; ++name) {
		if (!glIsTexture(name)) continue;
		glBindTexture(GL_TEXTURE_2D, name);
		if (glGetError() != GL_NO_ERROR) continue; // another target
		GLint w = 0, h = 0, fmt = 0;
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
		glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &fmt);
		if (w <= 0 || h <= 0 || w > 4096 || h > 4096) continue;
		int levels = 1;
		for (GLint lw = 0; levels < 16; ++levels) {
			lw = 0;
			glGetTexLevelParameteriv(GL_TEXTURE_2D, levels, GL_TEXTURE_WIDTH, &lw);
			if (lw <= 0) break;
		}
		px.resize((size_t)w * h * 4);
		glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
		if (glGetError() != GL_NO_ERROR) continue;
		uint32_t hash = 2166136261u;
		for (unsigned char b : px) hash = (hash ^ b) * 16777619u;
		char file[32];
		snprintf(file, sizeof(file), "\\%u.tga", name);
		if (!writeTgaRgba(dir + file, w, h, px.data())) continue;
		fprintf(idx, "%u,%d,%d,0x%04x,%d,%08x\n", name, w, h, fmt, levels, hash);
		++written;
	}
	glPopClientAttrib();
	if (prevPackBuf) glfn.glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)prevPackBuf);
	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
	glfn.glActiveTexture((GLenum)active);
	fclose(idx);
	return written;
}

static const char* __cdecl cmdSetBuildings(void*, int, int argc, const char** argv) {
	int v = 0;
	if (argc < 2 || !parseStrictInt(argv[1], v)) return "False";
	gBldEnabled = v != 0; // the swap or restore happens at the next frame
	print("TangerineTrees: building remaster = %s", gBldEnabled ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetBuildingRelief(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 0.0f || v > 4.0f) return "False";
	gBldRelief = v;
	char text[32];
	snprintf(text, sizeof(text), "%.2f", gBldRelief);
	print("TangerineTrees: building relief = %s", text);
	return "True";
}

static const char* __cdecl cmdSetBuildingGlow(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 0.0f || v > 4.0f) return "False";
	gBldGlow = v;
	char text[32];
	snprintf(text, sizeof(text), "%.2f", gBldGlow);
	print("TangerineTrees: building glow = %s", text);
	return "True";
}

// Debug view 1: swapped building textures tinted green, the engine's own magenta (a swap without a relief layer
// also shows magenta). 2: grey = the relief's light factor alone (mid grey = unchanged). 3: the shine alone (black =
// none). Only interior draws that run the structure shader are shown.
static const char* __cdecl cmdSetBuildingDebug(void*, int, int argc, const char** argv) {
	if (argc < 2 || !argv[1][0] || argv[1][1] || argv[1][0] < '0' || argv[1][0] > '3') return "False";
	gBldDebug = argv[1][0] - '0';
	print("TangerineTrees: building debug view %s",
		gBldDebug == 3 ? "shine" : gBldDebug == 2 ? "relief light" : gBldDebug ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetBuildingShine(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 0.0f || v > 4.0f) return "False";
	gBldShine = v;
	char text[32];
	snprintf(text, sizeof(text), "%.2f", gBldShine);
	print("TangerineTrees: building shine = %s", text);
	return "True";
}

static const char* __cdecl cmdSetBuildingNormals(void*, int, int argc, const char** argv) {
	if (argc < 2 || (strcmp(argv[1], "0") && strcmp(argv[1], "1"))) return "False";
	gBldNormals = argv[1][0] == '1';
	print("TangerineTrees: building relief lit by %s", gBldNormals ? "the map's sun" : "the top left");
	return "True";
}

static const char* __cdecl cmdSetBuildingDetail(void*, int, int argc, const char** argv) {
	float v = 0.0f;
	if (argc < 2 || !parseFiniteFloat(argv[1], v) || v < 1.0f || v > 64.0f) return "False";
	gBldDetailRange = v; // 1 = stock; levels change at the next draw
	char text[32];
	snprintf(text, sizeof(text), "%.2f", gBldDetailRange);
	print("TangerineTrees: building detail range = x%s", text);
	return "True";
}

static const char* __cdecl cmdDumpTextures(void*, int, int, const char**) {
	gDumpTexturesPending = true; // GL work waits for the next frame
	return "True";
}

static void tickDumpTextures() {
	if (!gDumpTexturesPending || !gGlReady || wglGetCurrentContext() != gLastContext) return;
	gDumpTexturesPending = false;
	const std::string dir = getPluginSubdir("TangerineTrees\\census");
	CreateDirectoryA(getPluginSubdir("TangerineTrees").c_str(), NULL);
	char buf[MAX_PATH + 64];
	snprintf(buf, sizeof(buf), "%d textures to %s", dumpTextures(dir), dir.c_str());
	print("TangerineTrees: census wrote %s", buf);
}

static void tickBench() {
	if (!gBench.active || gBench.freq.QuadPart <= 0) return;
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (!gBench.hasPrev) {
		gBench.prevTick = now;
		gBench.hasPrev = true;
		return;
	}
	double dtMs = (double)(now.QuadPart - gBench.prevTick.QuadPart) * 1000.0 / (double)gBench.freq.QuadPart;
	if (dtMs < 0.0) dtMs = 0.0;
	gBench.prevTick = now;
	gBench.frameMs.push_back(dtMs);
	gBench.passMs.push_back(gMode > 0 ? gStats.lastRenderMs : 0.0);

	if ((int)gBench.frameMs.size() >= gBench.targetFrames) {
		gBench.active = false;
		double sumF = 0.0, sumP = 0.0;
		for (size_t i = 0; i < gBench.frameMs.size(); ++i) {
			sumF += gBench.frameMs[i];
			sumP += gBench.passMs[i];
		}
		const double n = (double)gBench.frameMs.size();
		const double avgF = sumF / n;
		const double avgFps = (avgF > 1e-4) ? (1000.0 / avgF) : 0.0;
		const double avgP = sumP / n;

		std::sort(gBench.frameMs.begin(), gBench.frameMs.end());
		std::sort(gBench.passMs.begin(), gBench.passMs.end());
		const double p50 = percentileOf(gBench.frameMs, 0.50);
		const double p95 = percentileOf(gBench.frameMs, 0.95);
		const double p99 = percentileOf(gBench.frameMs, 0.99);
		const double maxF = gBench.frameMs.back();
		const double passP99 = percentileOf(gBench.passMs, 0.99);

		char line[256];
		snprintf(line, sizeof(line),
			"TangerineTrees BENCH [%s | %s | N=%d]: avg=%.1f FPS (%.2fms) | P50=%.2fms P95=%.2fms P99=%.2fms max=%.2fms | passAvg=%.3fms passP99=%.3fms",
			gBench.label.c_str(), modeName(gMode), (int)gBench.frameMs.size(),
			avgFps, avgF, p50, p95, p99, maxF, avgP, passP99);
		print("%s", line);
	}
}

static const char* __cdecl cmdBench(void*, int, int argc, const char** argv) {
	int frames = 240;
	if (argc >= 2 && argv[1] && argv[1][0]) {
		if (!parseStrictInt(argv[1], frames)) return "False";
		if (frames < 30) frames = 30;
		if (frames > 2000) frames = 2000;
	}
	gBench.label = (argc >= 3 && argv[2] && argv[2][0]) ? argv[2] : modeName(gMode);
	gBench.targetFrames = frames;
	gBench.frameMs.clear();
	gBench.frameMs.reserve((size_t)frames);
	gBench.passMs.clear();
	gBench.passMs.reserve((size_t)frames);
	QueryPerformanceFrequency(&gBench.freq);
	gBench.hasPrev = false;
	gBench.active = true;
	char buf[96];
	snprintf(buf, sizeof(buf), "%d frames (%s)", frames, gBench.label.c_str());
	print("TangerineTrees: started benchmark for %s", buf);
	return "True";
}

struct VisualPreset {
	const char* name;
	const char* desc;
	float aniso;
	float detail;
	float normals;
	float lighting;
	float occlusion;
	float skyBlend;
	float atmoFog;
	float skyAmbient;
	float facets;
	float edges;
	float polyGrid;
	float picmip;
	float saturation;
	float shadowLift;
	bool worldHaze;
};

static const VisualPreset kPresets[] = {
	{ "balanced",    "Natural balanced remaster (default)",               8.0f, 0.85f, 0.95f, 0.85f, 0.90f, 0.85f, 1.00f, 0.38f, 0.00f, 0.00f, 0.00f, 0.0f, 1.00f, 0.00f, true },
	{ "punchy",      "Bold relief, deep valleys & warm mineral sheen",    8.0f, 1.25f, 1.50f, 1.40f, 1.55f, 0.88f, 1.15f, 0.45f, 0.00f, 0.00f, 0.00f, 0.0f, 1.00f, 0.00f, true },
	{ "competitive", "Clean ski clarity, subtle slope facets, no noise",  8.0f, 0.00f, 0.45f, 0.00f, 0.35f, 0.72f, 0.35f, 0.10f, 0.30f, 0.00f, 0.00f, 0.0f, 1.00f, 0.00f, true },
	{ "classic",     "Pure crisp 512px tiles + stock lightmap & sky fog", 8.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.80f, 0.50f, 0.00f, 0.00f, 0.00f, 0.00f, 0.0f, 1.00f, 0.00f, true },
	{ "atmospheric", "Deep MarmaladeSkies shadow fill & horizon blend",   8.0f, 0.75f, 1.15f, 1.00f, 1.65f, 0.96f, 1.40f, 0.85f, 0.00f, 0.00f, 0.00f, 0.0f, 1.00f, 0.00f, true },
	{ "hyper",       "Hyper-competitive capper: crisp 8m grid + sharp 512",8.0f, 0.75f, 0.80f, 0.65f, 0.45f, 0.75f, 0.30f, 0.10f, 0.35f, 0.00f, 1.00f, 0.0f, 1.00f, 0.00f, true },
	{ "picmip",      "Quake picmip: faded matte ground, slope shading, no grid", 8.0f, 0.00f, 0.00f, 0.00f, 0.35f, 0.75f, 0.30f, 0.08f, 0.42f, 0.00f, 0.00f, 4.5f, 0.52f, 0.45f, true },
};
static const int kPresetCount = (int)(sizeof(kPresets) / sizeof(kPresets[0]));
static int gCurrentPreset = 0;

static void syncStatusVars() {
	setConsoleVarSafe("TangerineTrees::Mode", modeName(gMode));
	setConsoleVarSafe("TangerineTrees::Preset", kPresets[gCurrentPreset].name);
	setConsoleVarSafe("TangerineTrees::Enabled", gMode > 0 ? "True" : "False");
}

static int resolvePresetIndex(const char* arg) {
	if (!arg || !arg[0]) return -1;
	while (*arg && isspace((unsigned char)*arg)) ++arg;
	if (!*arg) return -1;
	char* endp = NULL;
	long num = strtol(arg, &endp, 10);
	if (endp && endp != arg) {
		while (*endp && isspace((unsigned char)*endp)) ++endp;
		if (*endp == '\0' && num >= 1 && num <= kPresetCount) return (int)num - 1;
	}
	std::string q;
	for (const char* s = arg; *s; ++s) {
		if (!isspace((unsigned char)*s)) q.push_back((char)tolower((unsigned char)*s));
	}
	if (q.empty()) return -1;
	// Friendly & backward-compatible preset aliases
	if (q == "albedo") q = "classic";
	if (q == "subtle") q = "competitive";
	if (q == "capper" || q == "grid" || q == "hyper-competitive" || q == "hypercompetitive" || q == "hypercomp" || q == "poly") q = "hyper";
	if (q == "quake" || q == "flat" || q == "fade" || q == "faded" || q == "clean" || q == "low") q = "picmip";
	for (int i = 0; i < kPresetCount; ++i) {
		if (strncmp(kPresets[i].name, q.c_str(), q.size()) == 0) return i;
	}
	return -1;
}

static void applyPresetInternal(int idx, bool announce, bool autoEnable) {
	if (idx < 0) idx = 0;
	if (idx >= kPresetCount) idx = kPresetCount - 1;
	const VisualPreset& p = kPresets[idx];
	gCurrentPreset = idx;
	gAniso = p.aniso;
	gAnisoDirty = true;
	gDetailStrength = p.detail;
	gNormalStrength = p.normals;
	gLightingStrength = p.lighting;
	gOcclusionStrength = p.occlusion;
	gSkyBlend = p.skyBlend;
	gAtmoFog = p.atmoFog;
	gSkyAmbient = p.skyAmbient;
	gFacetStrength = p.facets;
	gEdgeStrength = p.edges;
	gPolyGridStrength = p.polyGrid;
	gPicmip = p.picmip;
	gSaturation = p.saturation;
	gShadowLift = p.shadowLift;
	gWorldHazeSync = p.worldHaze;
	gHasSkyAvg = false;
	if (autoEnable && gMode == 0) setMode(5);
	syncStatusVars();
	if (announce) {
		char buf[160];
		snprintf(buf, sizeof(buf), "[%d/%d] %s - %s", idx + 1, kPresetCount, p.name, p.desc);
		print("TangerineTrees: preset %s", buf);
	}
}

static void applyPreset(int idx) {
	applyPresetInternal(idx, true, true);
}

static const char* __cdecl cmdPreset(void*, int, int argc, const char** argv) {
	if (argc < 2 || !argv[1] || !argv[1][0]) {
		char buf[160];
		snprintf(buf, sizeof(buf), "[%d/%d] %s (use ListPresets() or Preset(1..%d|name))",
			gCurrentPreset + 1, kPresetCount, kPresets[gCurrentPreset].name, kPresetCount);
		print("TangerineTrees: current preset %s", buf);
		return kPresets[gCurrentPreset].name;
	}
	int idx = resolvePresetIndex(argv[1]);
	if (idx >= 0) {
		applyPreset(idx);
		return kPresets[gCurrentPreset].name;
	}
	print("TangerineTrees: unknown preset '%s' (run TangerineTrees::ListPresets();)", argv[1]);
	return "False";
}

static const char* __cdecl cmdNextPreset(void*, int, int, const char**) {
	applyPreset((gCurrentPreset + 1) % kPresetCount);
	return kPresets[gCurrentPreset].name;
}

static const char* __cdecl cmdListPresets(void*, int, int, const char**) {
	print("TangerineTrees presets (use TangerineTrees::Preset(1..7 | name), NextPreset(), Save()):");
	for (int i = 0; i < kPresetCount; ++i) {
		char line[160];
		snprintf(line, sizeof(line), "  %s[%d] %-12s - %s",
			(i == gCurrentPreset ? "*" : " "), i + 1, kPresets[i].name, kPresets[i].desc);
		print("%s", line);
	}
	return "True";
}

// Lets scripts such as the terrain menu read what the other commands set.
static const char* __cdecl cmdGet(void*, int, int argc, const char** argv) {
	static char result[32];
	std::string key = argc > 1 && argv[1] ? argv[1] : "";
	for (char& c : key) c = (char)tolower((unsigned char)c);
	float v;
	if (key == "presetname") return kPresets[gCurrentPreset].name;
	if (key == "enabled") v = gMode > 0 ? 1.0f : 0.0f;
	else if (key == "preset") v = (float)(gCurrentPreset + 1);
	else if (key == "presetcount") v = (float)kPresetCount;
	else if (key == "aniso") v = gAniso;
	else if (key == "detail") v = gDetailStrength;
	else if (key == "normals") v = gNormalStrength;
	else if (key == "lighting") v = gLightingStrength;
	else if (key == "occlusion") v = gOcclusionStrength;
	else if (key == "skyblend") v = gSkyBlend;
	else if (key == "atmofog") v = gAtmoFog;
	else if (key == "mist") v = gMist ? 1.0f : 0.0f;
	else if (key == "fxaa") v = gFxaa ? 1.0f : 0.0f;
	else if (key == "sharpen") v = gSharpen;
	else if (key == "bloom") v = gBloom;
	else if (key == "antitile") v = gAntiTile ? 1.0f : 0.0f;
	else if (key == "buildingnormals") v = gBldNormals ? 1.0f : 0.0f;
	else if (key == "terraindrop") v = gTerrainDrop;
	else if (key == "facets") v = gFacetStrength;
	else if (key == "polygrid") v = gPolyGridStrength;
	else if (key == "picmip") v = gPicmip;
	else if (key == "saturation") v = gSaturation;
	else if (key == "shadowlift") v = gShadowLift;
	else {
		print("TangerineTrees::Get(enabled | preset | presetname | presetcount | aniso | detail | normals | lighting | "
			"occlusion | skyblend | atmofog | mist | facets | polygrid | picmip | saturation | shadowlift)");
		return "";
	}
	snprintf(result, sizeof(result), "%g", v);
	return result;
}

// ---------------------------------------------------------------------------------------
// Preferences persistence: plugins\TangerineTrees.ini

static std::string trimPrefText(const std::string& s) {
	size_t a = 0;
	while (a < s.size() && isspace((unsigned char)s[a])) ++a;
	size_t b = s.size();
	while (b > a && isspace((unsigned char)s[b - 1])) --b;
	std::string out = s.substr(a, b - a);
	if (out.size() >= 2 && ((out.front() == '"' && out.back() == '"') ||
		(out.front() == '\'' && out.back() == '\''))) {
		out = out.substr(1, out.size() - 2);
	}
	return out;
}

static std::string lowerAsciiStr(const std::string& s) {
	std::string out;
	out.reserve(s.size());
	for (char c : s) out.push_back((char)tolower((unsigned char)c));
	return out;
}

static bool parseBoolText(const char* text, bool& out) {
	if (!text) return false;
	std::string t = lowerAsciiStr(trimPrefText(text));
	if (t == "1" || t == "true" || t == "yes" || t == "on") { out = true; return true; }
	if (t == "0" || t == "false" || t == "no" || t == "off") { out = false; return true; }
	return false;
}

static void resetToDefaults() {
	gMode = 5;
	gLastActiveMode = 5;
	gAlpha = 0.55f;
	gMist = true;
	gFxaa = true;
	gSharpen = 0.3f;
	gBloom = 1.0f;
	gAntiTile = true;
	gTerrainDrop = kTerrainDropDefault;
	gShowGrid = true;
	gSkyClamp = false;
	gSunDir[0] = -0.6124f;
	gSunDir[1] = 0.3536f;
	gSunDir[2] = 0.7071f;
	applyPresetInternal(0, false, false);
}

static float clampFloat(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static bool applyPrefEntries(const std::map<std::string, std::string>& rawEntries) {
	if (rawEntries.empty()) return false;
	std::map<std::string, std::string> kv;
	for (const auto& p : rawEntries) {
		std::string k = lowerAsciiStr(trimPrefText(p.first));
		std::string v = trimPrefText(p.second);
		if (!k.empty() && !v.empty()) kv[k] = v;
	}
	if (kv.empty()) return false;

	bool anyApplied = false;

	// 1. Apply preset first so explicit per-knob overrides win regardless of file order.
	auto itPreset = kv.find("preset");
	if (itPreset != kv.end()) {
		int idx = resolvePresetIndex(itPreset->second.c_str());
		if (idx >= 0) {
			applyPresetInternal(idx, false, false);
			anyApplied = true;
		}
	}

	// 2. Apply Enabled, then Mode (explicit Mode overrides Enabled).
	auto itEnabled = kv.find("enabled");
	if (itEnabled != kv.end()) {
		bool en = true;
		if (parseBoolText(itEnabled->second.c_str(), en)) {
			gMode = en ? (gLastActiveMode > 0 ? gLastActiveMode : 5) : 0;
			anyApplied = true;
		}
	}
	auto itMode = kv.find("mode");
	if (itMode != kv.end()) {
		int m = 5;
		if (parseStrictInt(itMode->second.c_str(), m)) {
			if (m < 0) m = 0;
			if (m > 5) m = 5;
			gMode = m;
			if (m > 0) gLastActiveMode = m;
			anyApplied = true;
		}
	}

	// 3. Apply any fine-tuning overrides.
	float fv = 0.0f;
	bool bv = false;
	auto tryFloat = [&](const char* key, float& dst, float lo, float hi) -> bool {
		auto it = kv.find(key);
		if (it != kv.end() && parseFiniteFloat(it->second.c_str(), fv)) {
			dst = clampFloat(fv, lo, hi);
			anyApplied = true;
			return true;
		}
		return false;
	};
	auto tryBool = [&](const char* key, bool& dst) -> bool {
		auto it = kv.find(key);
		if (it != kv.end() && parseBoolText(it->second.c_str(), bv)) {
			dst = bv;
			anyApplied = true;
			return true;
		}
		return false;
	};

	if (tryFloat("aniso", gAniso, 1.0f, 16.0f)) gAnisoDirty = true;
	tryFloat("detail", gDetailStrength, 0.0f, 2.0f);
	tryFloat("terraindrop", gTerrainDrop, 0.0f, 0.5f);
	tryFloat("sharpen", gSharpen, 0.0f, 1.0f);
	tryFloat("bloom", gBloom, 0.0f, 4.0f);
	tryFloat("normals", gNormalStrength, 0.0f, 2.0f);
	tryFloat("lighting", gLightingStrength, 0.0f, 2.0f);
	tryFloat("occlusion", gOcclusionStrength, 0.0f, 2.0f);
	tryFloat("skyblend", gSkyBlend, 0.0f, 1.0f);
	tryFloat("atmofog", gAtmoFog, 0.0f, 2.0f);
	tryFloat("skyambient", gSkyAmbient, 0.0f, 1.0f);
	tryFloat("facets", gFacetStrength, 0.0f, 2.0f);
	tryFloat("edges", gEdgeStrength, 0.0f, 2.0f);
	tryFloat("polygrid", gPolyGridStrength, 0.0f, 2.0f);
	tryFloat("picmip", gPicmip, 0.0f, 9.0f);
	tryFloat("saturation", gSaturation, 0.0f, 2.0f);
	tryFloat("shadowlift", gShadowLift, 0.0f, 1.0f);
	tryFloat("alpha", gAlpha, 0.0f, 1.0f);
	if (tryBool("worldhaze", gWorldHazeSync)) gHasSkyAvg = false;
	tryBool("mist", gMist);
	tryBool("fxaa", gFxaa);
	tryBool("antitile", gAntiTile);
	tryBool("grid", gShowGrid);

	auto itSun = kv.find("sundir");
	if (itSun != kv.end()) {
		std::string s = itSun->second;
		for (char& c : s) { if (c == ',') c = ' '; }
		float sx = 0.0f, sy = 0.0f, sz = 0.0f;
		if (sscanf_s(s.c_str(), "%f %f %f", &sx, &sy, &sz) == 3 &&
			isfinite(sx) && isfinite(sy) && isfinite(sz)) {
			double lenSq = (double)sx * sx + (double)sy * sy + (double)sz * sz;
			if (isfinite(lenSq) && lenSq >= 1e-8) {
				double inv = 1.0 / sqrt(lenSq);
				gSunDir[0] = (float)(sx * inv);
				gSunDir[1] = (float)(sy * inv);
				gSunDir[2] = (float)(sz * inv);
				anyApplied = true;
			}
		}
	}

	syncStatusVars();
	return anyApplied;
}

static std::string getPrefsPath() {
	char path[MAX_PATH] = {};
	if (gDllModule && GetModuleFileNameA(gDllModule, path, MAX_PATH) > 0) {
		char* slash = strrchr(path, '\\');
		if (slash) {
			strcpy_s(slash + 1, sizeof(path) - (size_t)(slash + 1 - path), "TangerineTrees.ini");
			return std::string(path);
		}
	}
	return "TangerineTrees.ini";
}

static bool loadPrefsFromFile(const std::string& path) {
	FILE* fp = NULL;
	if (fopen_s(&fp, path.c_str(), "r") != 0 || !fp) return false;
	std::map<std::string, std::string> entries;
	char line[512];
	while (fgets(line, sizeof(line), fp)) {
		std::string s = trimPrefText(line);
		if (s.empty() || s[0] == '#' || s[0] == ';' || s[0] == '[') continue;
		if (s.size() >= 2 && s[0] == '/' && s[1] == '/') continue;
		size_t eq = s.find('=');
		if (eq == std::string::npos) continue;
		std::string k = trimPrefText(s.substr(0, eq));
		std::string v = trimPrefText(s.substr(eq + 1));
		// Strip trailing inline comments (# or //)
		size_t cpos = v.find("//");
		if (cpos != std::string::npos) v = trimPrefText(v.substr(0, cpos));
		cpos = v.find('#');
		if (cpos != std::string::npos) v = trimPrefText(v.substr(0, cpos));
		if (!k.empty() && !v.empty()) entries[k] = v;
	}
	fclose(fp);
	return applyPrefEntries(entries);
}

static bool savePrefsToFile(const std::string& path) {
	FILE* fp = NULL;
	if (fopen_s(&fp, path.c_str(), "w") != 0 || !fp) return false;
	const VisualPreset& p = kPresets[gCurrentPreset];
	fprintf(fp, "# TangerineTrees %s settings (written by TangerineTrees::Save())\n", VERSION);
	fprintf(fp, "[Settings]\n");
	fprintf(fp, "Enabled=%s\n", gMode > 0 ? "true" : "false");
	fprintf(fp, "Mode=%d\n", gMode);
	fprintf(fp, "Preset=%s\n", p.name);
	if (fabsf(gAniso - p.aniso) > 1e-3f) fprintf(fp, "Aniso=%.0f\n", gAniso);
	if (fabsf(gDetailStrength - p.detail) > 1e-3f) fprintf(fp, "Detail=%.2f\n", gDetailStrength);
	if (fabsf(gNormalStrength - p.normals) > 1e-3f) fprintf(fp, "Normals=%.2f\n", gNormalStrength);
	if (fabsf(gLightingStrength - p.lighting) > 1e-3f) fprintf(fp, "Lighting=%.2f\n", gLightingStrength);
	if (fabsf(gOcclusionStrength - p.occlusion) > 1e-3f) fprintf(fp, "Occlusion=%.2f\n", gOcclusionStrength);
	if (fabsf(gSkyBlend - p.skyBlend) > 1e-3f) fprintf(fp, "SkyBlend=%.2f\n", gSkyBlend);
	if (fabsf(gAtmoFog - p.atmoFog) > 1e-3f) fprintf(fp, "AtmoFog=%.2f\n", gAtmoFog);
	if (fabsf(gSkyAmbient - p.skyAmbient) > 1e-3f) fprintf(fp, "SkyAmbient=%.2f\n", gSkyAmbient);
	if (fabsf(gFacetStrength - p.facets) > 1e-3f) fprintf(fp, "Facets=%.2f\n", gFacetStrength);
	if (fabsf(gEdgeStrength - p.edges) > 1e-3f) fprintf(fp, "Edges=%.2f\n", gEdgeStrength);
	if (fabsf(gPolyGridStrength - p.polyGrid) > 1e-3f) fprintf(fp, "PolyGrid=%.2f\n", gPolyGridStrength);
	if (fabsf(gPicmip - p.picmip) > 1e-3f) fprintf(fp, "Picmip=%.2f\n", gPicmip);
	if (fabsf(gSaturation - p.saturation) > 1e-3f) fprintf(fp, "Saturation=%.2f\n", gSaturation);
	if (fabsf(gShadowLift - p.shadowLift) > 1e-3f) fprintf(fp, "ShadowLift=%.2f\n", gShadowLift);
	if (gWorldHazeSync != p.worldHaze) fprintf(fp, "WorldHaze=%s\n", gWorldHazeSync ? "true" : "false");
	if (fabsf(gAlpha - 0.55f) > 1e-3f) fprintf(fp, "Alpha=%.2f\n", gAlpha);
	if (!gMist) fprintf(fp, "Mist=false\n");
	if (!gFxaa) fprintf(fp, "Fxaa=false\n");
	if (fabsf(gSharpen - 0.3f) > 1e-3f) fprintf(fp, "Sharpen=%.2f\n", gSharpen);
	if (fabsf(gBloom - 1.0f) > 1e-3f) fprintf(fp, "Bloom=%.2f\n", gBloom);
	if (!gAntiTile) fprintf(fp, "AntiTile=false\n");
	if (fabsf(gTerrainDrop - kTerrainDropDefault) > 1e-5f) fprintf(fp, "TerrainDrop=%g\n", gTerrainDrop);
	if (!gShowGrid) fprintf(fp, "Grid=false\n");
	if (fabsf(gSunDir[0] - (-0.6124f)) > 1e-3f || fabsf(gSunDir[1] - 0.3536f) > 1e-3f || fabsf(gSunDir[2] - 0.7071f) > 1e-3f)
		fprintf(fp, "SunDir=%.4f %.4f %.4f\n", gSunDir[0], gSunDir[1], gSunDir[2]);
	fclose(fp);
	return true;
}

static void loadAllPrefs(bool announce) {
	resetToDefaults();
	const std::string path = getPrefsPath();
	bool fromIni = loadPrefsFromFile(path);
	syncStatusVars();
	if (announce) {
		char buf[160];
		snprintf(buf, sizeof(buf), "mode=%s, preset=%s (%s)",
			modeName(gMode), kPresets[gCurrentPreset].name,
			fromIni ? "TangerineTrees.ini" : "defaults");
		print("TangerineTrees: loaded prefs: %s", buf);
	}
}

static const char* __cdecl cmdSavePrefs(void*, int, int, const char**) {
	const std::string path = getPrefsPath();
	if (!savePrefsToFile(path)) {
		print("TangerineTrees: failed to save prefs to %s", path.c_str());
		return "False";
	}
	print("TangerineTrees: saved prefs to %s (preset=%s)", path.c_str(), kPresets[gCurrentPreset].name);
	return "True";
}

static const char* __cdecl cmdLoadPrefs(void*, int, int, const char**) {
	loadAllPrefs(true);
	return "True";
}

static const char* __cdecl cmdResetPrefs(void*, int, int, const char**) {
	resetToDefaults();
	print("TangerineTrees: reset to defaults (Mode 5, preset balanced). Run Save() to persist.");
	return "True";
}

static const char* __cdecl cmdReload(void*, int, int, const char**) {
	if (gAsyncJob) {
		InterlockedExchange(&gAsyncJob->cancel, 1);
		gClearCacheWhenJobIdle = true;
	} else {
		clearImageCache();
		gForceReupload = true;
	}
	print("TangerineTrees: cleared RAM cache & queued zero-stall texture reload.");
	return "True";
}

static const char* __cdecl cmdDumpMaterials(void*, int, int, const char**) {
	gForceReupload = true;
	gDumpRequested = true;
	print("TangerineTrees: queued live material dump on next terrain frame.");
	return "True";
}

static const char* __cdecl cmdInfo(void*, int, int, const char**) {
	const char* ver = gGlVersionStr.empty() ? "not yet rendered" : gGlVersionStr.c_str();
	print("TangerineTrees %s | GL: %s", VERSION, ver);
	if (!gGlRendererStr.empty()) print("  Renderer: %s", gGlRendererStr.c_str());
	char line[400];
	snprintf(line, sizeof(line),
		"  Mode: %s | preset=%s [%d/%d] | aniso=%.0fx | det=%.2f nrm=%.2f lit=%.2f | sky=%.2f fog=%.2f occ=%.2f amb=%.2f | fac=%.2f grd=%.2f | pic=%.1f sat=%.2f lift=%.2f",
		modeName(gMode), kPresets[gCurrentPreset].name, gCurrentPreset + 1, kPresetCount,
		gAniso,
		gDetailStrength, gNormalStrength, gLightingStrength,
		gSkyBlend, gAtmoFog, gOcclusionStrength, gSkyAmbient,
		gFacetStrength, gPolyGridStrength,
		gPicmip, gSaturation, gShadowLift);
	print("%s", line);
	snprintf(line, sizeof(line),
		"  Arrays: albedo=%s(%dx%d x%d, %d ov) | normals=%s(%d) | detail=%s | skySnap=%s | cache=%zu (%.1fMB)",
		gHasTileArray ? "ready" : "off", gTileArrayRes, gTileArrayRes, gTileSliceCount, gOverrideCount,
		gHasNormalArray ? "ready" : "off", gNormalOverrideCount,
		gHasDetailArray ? "ready" : "off",
		gHasSkyTex ? "ready" : "off",
		gImageCache.size(), (double)gImageCacheBytes / (1024.0 * 1024.0));
	print("%s", line);
	snprintf(line, sizeof(line),
		"  Frame: sqSize=%dm verts=%d tris=%d (L0=%d L0dyn=%d Mid=%d Far=%d) | fogRange=%.0f..%.0fm | pass=%.3fms",
		gStats.squareSize, gStats.trsVertCount, gStats.emittedTris,
		gStats.level0Squares, gStats.level0DynSquares, gStats.midSquares, gStats.farSquares,
		gLastTrsHazeDist, gLastTrsVisDist, gStats.lastRenderMs);
	print("%s", line);
	int decoded = 0;
	size_t decodedMb = 0;
	for (const BldMaster& m : gBldMasters) {
		decoded += !m.mips.empty();
		decodedMb += decodedBytes(m);
	}
	snprintf(line, sizeof(line), "  Buildings: %s | masters=%d decoded=%d (%d MB, %d queued) swapped=%d | engine names "
		"scanned=%d | relief %.2f %s, glow %.2f on %d | detail range x%.1f%s | interior draws stock=%u shader=%u | elevator batches stock=%u shader=%u",
		!gBldSupported ? "unavailable" : gBldEnabled ? "on" : "off", (int)gBldMasters.size(), decoded,
		(int)(decodedMb >> 20), (int)gBldPending.size(), (int)gBldSwaps.size(),
		gBldScanned, gBldRelief, gBldReliefTex ? "uploaded" : gBldReliefFailed ? "failed" : "pending",
		gBldGlow, (int)std::count_if(gBldMasters.begin(), gBldMasters.end(), [](const BldMaster& m) { return m.glow; }),
		gBldDetailRange, gBldDetailPatched ? "" : " (unavailable)", gStructDraws[0], gStructDraws[1],
		gShapeDraws[0], gShapeDraws[1]);
	print("%s", line);
	snprintf(line, sizeof(line), "  Force field batches marked for bloom: %u (blend 0x%x 0x%x)", gFieldDraws,
		(unsigned)gFieldBlend[0], (unsigned)gFieldBlend[1]);
	print("%s", line);
	gFieldDraws = 0;
	if (!gBldLoaded) {
		if (gBldLoad)
			snprintf(line, sizeof(line), "  Buildings loading: %ld decoded in %lu ms", gBldLoad->decoded,
				GetTickCount() - gBldLoad->started);
		else
			snprintf(line, sizeof(line), "  Buildings loading: not started");
		print("%s", line);
	}
	gStructDraws[0] = gStructDraws[1] = gShapeDraws[0] = gShapeDraws[1] = 0;
	return "True";
}

#ifndef TANGERINE_TEST

static bool gCommandsAdded = false;

static void addCommands() {
	void* console = *CONSOLE;
	if (!console || gCommandsAdded) return;
	addCommand(console, 0, "TangerineTrees::Enable", cmdEnable, 0);
	addCommand(console, 0, "TangerineTrees::Disable", cmdDisable, 0);
	addCommand(console, 0, "TangerineTrees::Toggle", cmdToggle, 0);
	addCommand(console, 0, "TangerineTrees::Mode", cmdMode, 0);
	addCommand(console, 0, "TangerineTrees::NextMode", cmdNextMode, 0);
	addCommand(console, 0, "TangerineTrees::SetAlpha", cmdSetAlpha, 0);
	addCommand(console, 0, "TangerineTrees::SetGrid", cmdSetGrid, 0);
	addCommand(console, 0, "TangerineTrees::SetAniso", cmdSetAniso, 0);
	addCommand(console, 0, "TangerineTrees::SetDetail", cmdSetDetail, 0);
	addCommand(console, 0, "TangerineTrees::SetNormals", cmdSetNormals, 0);
	addCommand(console, 0, "TangerineTrees::SetLighting", cmdSetLighting, 0);
	addCommand(console, 0, "TangerineTrees::SetSunDir", cmdSetSunDir, 0);
	addCommand(console, 0, "TangerineTrees::SetSkyBlend", cmdSetSkyBlend, 0);
	addCommand(console, 0, "TangerineTrees::SetSkyClamp", cmdSetSkyClamp, 0);
	addCommand(console, 0, "TangerineTrees::SetAtmoFog", cmdSetAtmoFog, 0);
	addCommand(console, 0, "TangerineTrees::SetOcclusion", cmdSetOcclusion, 0);
	addCommand(console, 0, "TangerineTrees::SetSkyAmbient", cmdSetSkyAmbient, 0);
	addCommand(console, 0, "TangerineTrees::SetWorldHaze", cmdSetWorldHaze, 0);
	addCommand(console, 0, "TangerineTrees::SetMist", cmdSetMist, 0);
	addCommand(console, 0, "TangerineTrees::SetFxaa", cmdSetFxaa, 0);
	addCommand(console, 0, "TangerineTrees::SetAntiTile", cmdSetAntiTile, 0);
	addCommand(console, 0, "TangerineTrees::SetTerrainDrop", cmdSetTerrainDrop, 0);
	addCommand(console, 0, "TangerineTrees::SetSharpen", cmdSetSharpen, 0);
	addCommand(console, 0, "TangerineTrees::SetBloom", cmdSetBloom, 0);
	addCommand(console, 0, "TangerineTrees::SetBloomDebug", cmdSetBloomDebug, 0);
	addCommand(console, 0, "TangerineTrees::SetFacets", cmdSetFacets, 0);
	addCommand(console, 0, "TangerineTrees::SetEdges", cmdSetEdges, 0);
	addCommand(console, 0, "TangerineTrees::SetPolyGrid", cmdSetPolyGrid, 0);
	addCommand(console, 0, "TangerineTrees::SetPicmip", cmdSetPicmip, 0);
	addCommand(console, 0, "TangerineTrees::SetSaturation", cmdSetSaturation, 0);
	addCommand(console, 0, "TangerineTrees::SetShadowLift", cmdSetShadowLift, 0);
	addCommand(console, 0, "TangerineTrees::Preset", cmdPreset, 0);
	addCommand(console, 0, "TangerineTrees::NextPreset", cmdNextPreset, 0);
	addCommand(console, 0, "TangerineTrees::ListPresets", cmdListPresets, 0);
	addCommand(console, 0, "TangerineTrees::Get", cmdGet, 0);
	addCommand(console, 0, "TangerineTrees::Save", cmdSavePrefs, 0);
	addCommand(console, 0, "TangerineTrees::SavePrefs", cmdSavePrefs, 0);
	addCommand(console, 0, "TangerineTrees::Load", cmdLoadPrefs, 0);
	addCommand(console, 0, "TangerineTrees::LoadPrefs", cmdLoadPrefs, 0);
	addCommand(console, 0, "TangerineTrees::ResetPrefs", cmdResetPrefs, 0);
	addCommand(console, 0, "TangerineTrees::Bench", cmdBench, 0);
	addCommand(console, 0, "TangerineTrees::DumpTextures", cmdDumpTextures, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildings", cmdSetBuildings, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildingRelief", cmdSetBuildingRelief, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildingGlow", cmdSetBuildingGlow, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildingDebug", cmdSetBuildingDebug, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildingNormals", cmdSetBuildingNormals, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildingShine", cmdSetBuildingShine, 0);
	addCommand(console, 0, "TangerineTrees::SetBuildingDetail", cmdSetBuildingDetail, 0);
	addCommand(console, 0, "TangerineTrees::Reload", cmdReload, 0);
	addCommand(console, 0, "TangerineTrees::DumpMaterials", cmdDumpMaterials, 0);
	addCommand(console, 0, "TangerineTrees::Info", cmdInfo, 0);
	setVariable("TangerineTrees::Version", VERSION);
	syncStatusVars();
	gCommandsAdded = true;
}

static void* gOldEndFrame = NULL;
static bool gStarted = false;
enum HookResult { HookFailed, HookInstalled, HookProtectionError };
static volatile LONG gBootstrap = HookFailed;

static void __stdcall onFrame();
static void frameHook();

static HookResult installHook(void** slot, void* hook, void*& predecessor) {
	DWORD previous;
	if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &previous)) return HookFailed;
	bool installed = false;
	__try {
		for (int attempt = 0; attempt < 8; ++attempt) {
			void* current = *(void* volatile*)slot;
			if (!current || current == hook) break;
			predecessor = current;
			if (InterlockedCompareExchangePointer(slot, hook, current) == current) {
				installed = true;
				break;
			}
		}
	} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ?
		EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
	}
	DWORD ignored;
	BOOL restored = VirtualProtect(slot, sizeof(*slot), previous, &ignored);
	if (!installed) return HookFailed;
	return restored ? HookInstalled : HookProtectionError;
}

static void setup() {
	if (!isSupportedTribesExe()) {
		setVariable("TangerineTrees::Loaded", "False");
		print("TangerineTrees: unsupported Tribes.exe.");
		return;
	}
	HookResult result = installHook(TERRAIN_RENDER_SLOT, (void*)hookTerrainRender, gOrigTerrainRender);
	if (result == HookFailed) {
		setVariable("TangerineTrees::Loaded", "False");
		print("TangerineTrees: could not install SimTerrain::RenderImage::render hook.");
		return;
	}
	if (result == HookProtectionError)
		print("TangerineTrees: could not restore terrain vtable page protection.");
	if (!isInteriorHookSupported() ||
		installHook(INTERIOR_RENDER_SLOT, (void*)hookInteriorRender, gOrigInteriorRender) == HookFailed)
		print("TangerineTrees: structure sky fog unavailable; structures keep the flat haze colour.");
	// Elevators: the flush hook first, so the render hook never flags a draw nothing will handle.
	static const BYTE shapeFn[12] = { 0x8b, 0x44, 0x24, 0x04, 0xd9, 0xe8, 0x83, 0xec, 0x28, 0x53, 0x55, 0x56 };
	static const BYTE flushFn12[12] = { 0x83, 0xec, 0x28, 0x8b, 0x44, 0x24, 0x34, 0x8b, 0x00, 0x83, 0x05, 0x78 };
	if (!gOrigInteriorRender || !isReadableMemoryRange(SHAPE_RENDER_ORIG, 12) ||
		!isReadableMemoryRange(SURFACE_FLUSH_ORIG, 12) || !isReadableMemoryRange(SHAPE_RENDER_SLOT, sizeof(void*)) ||
		!isReadableMemoryRange(SURFACE_FLUSH_SLOT, sizeof(void*)) || memcmp(SHAPE_RENDER_ORIG, shapeFn, 12) != 0 ||
		memcmp(SURFACE_FLUSH_ORIG, flushFn12, 12) != 0 ||
		installHook(SURFACE_FLUSH_SLOT, (void*)hookSurfaceFlush, gOrigSurfaceFlush) == HookFailed ||
		installHook(SHAPE_RENDER_SLOT, (void*)hookShapeRender, gOrigShapeRender) == HookFailed)
		print("TangerineTrees: elevator shading unavailable; elevators draw stock.");
	gBldDetailPatched = patchDetailCall();
	if (!gBldDetailPatched) print("TangerineTrees: building detail range unavailable on this Tribes.exe.");
	if (!patchTsHudCall()) print("TangerineTrees: FXAA unavailable on this Tribes.exe.");
	// Building remaster: the texture cache's flush (generation counter, name count) and bind (Surface+0x2e4).
	static const BYTE flushFn[13] = { 0x83, 0x05, 0x54, 0x73, 0x6c, 0x00, 0x01, 0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x08 };
	static const BYTE bindFn[13] = { 0x53, 0x55, 0x8b, 0x6c, 0x24, 0x0c, 0x56, 0x8b, 0xb5, 0xe4, 0x02, 0x00, 0x00 };
	gBldSupported = gOrigInteriorRender && isReadableMemoryRange((const void*)0x00427050, 13) &&
		isReadableMemoryRange((const void*)0x00423c30, 13) && isReadableMemoryRange((const void*)gTexGeneration, 4) &&
		memcmp((const void*)0x00427050, flushFn, 13) == 0 && memcmp((const void*)0x00423c30, bindFn, 13) == 0;
	if (!gBldSupported) print("TangerineTrees: building remaster unavailable on this Tribes.exe.");

	setVariable("TangerineTrees::Loaded", "True");
	if (*CONSOLE)
		consolePrintf(*CONSOLE, 6, "TangerineTrees %s loaded (Mode %s, preset %s)",
			VERSION, modeName(gMode), kPresets[gCurrentPreset].name);
}

static void __stdcall onFrame() {
	if (!gStarted) {
		if (gBootstrap == HookFailed || !*CONSOLE) return;
		gStarted = true;
		// Pin this DLL for process lifetime before exposing permanent hooks/commands/workers (H04).
		HMODULE pinned = NULL;
		GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
			(LPCSTR)&onFrame, &pinned);
		if (gBootstrap == HookProtectionError)
			print("TangerineTrees: could not restore endFrame page protection.");
		addCommands();
		loadAllPrefs(false);
		setup();
	}
	// Reap completed background decode workers even when disabled or outside a mission (H01).
	pollAsyncDecodeJob();
	tickBench();
	tickDumpTextures();
	tickBuildings();
	gBackdrop = BackdropPending;
}

__declspec(naked) static void frameHook() {
	__asm {
		pushfd
		pushad
		call onFrame
		popad
		popfd
		jmp dword ptr [gOldEndFrame]
	}
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
	if (reason == DLL_PROCESS_ATTACH) {
		gDllModule = hModule;
		if (!isSupportedTribesExe()) return TRUE;
		InterlockedExchange(&gBootstrap, installHook(ENDFRAME_SLOT, (void*)frameHook, gOldEndFrame));
	}
	return TRUE;
}

#endif // !TANGERINE_TEST
