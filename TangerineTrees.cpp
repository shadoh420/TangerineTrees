// TangerineTrees: OpenGL terrain inspection and remaster plugin for Tribes 1.40 (AfterHope 1.41 exe).
//
// Features (v0.3 — Step 1 Diagnostics + Step 2 Remaster + Step 3 World Detail + Step 4 Normal/PBR Lighting):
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
//  TangerineTrees::SetHaze(0|1)
//  TangerineTrees::SetAniso(1..16)
//  TangerineTrees::SetDetail(0..2)
//  TangerineTrees::SetNormals(0..2)
//  TangerineTrees::SetLighting(0..2)
//  TangerineTrees::SetSunDir(x, y, z)
//  TangerineTrees::SetSkyBlend(0..1)
//  TangerineTrees::SetOcclusion(0..2)
//  TangerineTrees::SetSkyAmbient(0..1)
//  TangerineTrees::SetWorldHaze(0|1)
//  TangerineTrees::Preset(nameOrIndex) / NextPreset() / ListPresets()
//  TangerineTrees::Bench([frames], [label])
//  TangerineTrees::Reload()
//  TangerineTrees::Info()
//  TangerineTrees::DumpMaterials()

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <gl/GL.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

static const char* VERSION = "0.4.0-sky-atmo";

// ---------------------------------------------------------------------------------------
// Tribes 1.40 addresses (AfterHope 1.41 exe, image base 0x400000).

static void** const CONSOLE = (void**)0x006e284c;
static void** const ENDFRAME_SLOT = (void**)0x00660c64;           // SimGame::endFrame vtable slot
static void** const TERRAIN_RENDER_SLOT = (void**)0x00667940;     // SimTerrain::RenderImage::render vtable slot
static void* const TERRAIN_RENDER_ORIG = (void*)0x00534ef0;       // SimTerrain::RenderImage::render
static void* const SET_DEPTH_MODE = (void*)0x00423390;            // OpenGL GFXSurface vtable +0x144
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

static bool isSupportedTribesExe() {
	static const BYTE expectedTerrain[12] = {
		0x81, 0xec, 0x84, 0x00, 0x00, 0x00, 0x55, 0x8b, 0xe9, 0x8b, 0x85, 0xc0
	};
	static const BYTE expectedDepth[4] = { 0x8b, 0x44, 0x24, 0x04 };
	if ((DWORD)GetModuleHandleA(NULL) != 0x400000) return false;
	if (memcmp(TERRAIN_RENDER_ORIG, expectedTerrain, sizeof(expectedTerrain)) != 0) return false;
	if (memcmp(SET_DEPTH_MODE, expectedDepth, sizeof(expectedDepth)) != 0) return false;
	return true;
}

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
#define GL_ACTIVE_TEXTURE                   0x84E0
#define GL_CLAMP_TO_EDGE                    0x812F
#define GL_ARRAY_BUFFER                     0x8892
#define GL_ARRAY_BUFFER_BINDING             0x8894
#define GL_STREAM_DRAW                      0x88E0
#define GL_VERTEX_ARRAY_BINDING             0x85B5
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
typedef GLint(APIENTRY* PFNGLGETUNIFORMLOCATIONPROC)(GLuint, const GLchar*);
typedef void(APIENTRY* PFNGLUNIFORM1FPROC)(GLint, GLfloat);
typedef void(APIENTRY* PFNGLUNIFORM1IPROC)(GLint, GLint);
typedef void(APIENTRY* PFNGLUNIFORM2FPROC)(GLint, GLfloat, GLfloat);
typedef void(APIENTRY* PFNGLUNIFORM3FPROC)(GLint, GLfloat, GLfloat, GLfloat);
typedef void(APIENTRY* PFNGLACTIVETEXTUREPROC)(GLenum);
typedef void(APIENTRY* PFNGLGENBUFFERSPROC)(GLsizei, GLuint*);
typedef void(APIENTRY* PFNGLBINDBUFFERPROC)(GLenum, GLuint);
typedef void(APIENTRY* PFNGLBUFFERDATAPROC)(GLenum, GLsizeiptr, const void*, GLenum);
typedef void(APIENTRY* PFNGLBUFFERSUBDATAPROC)(GLenum, GLintptr, GLsizeiptr, const void*);
typedef void(APIENTRY* PFNGLDELETEBUFFERSPROC)(GLsizei, const GLuint*);
typedef void(APIENTRY* PFNGLGENVERTEXARRAYSPROC)(GLsizei, GLuint*);
typedef void(APIENTRY* PFNGLBINDVERTEXARRAYPROC)(GLuint);
typedef void(APIENTRY* PFNGLDELETEVERTEXARRAYSPROC)(GLsizei, const GLuint*);
typedef void(APIENTRY* PFNGLENABLEVERTEXATTRIBARRAYPROC)(GLuint);
typedef void(APIENTRY* PFNGLVERTEXATTRIBPOINTERPROC)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
typedef void(APIENTRY* PFNGLTEXIMAGE3DPROC)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void(APIENTRY* PFNGLTEXSUBIMAGE3DPROC)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void(APIENTRY* PFNGLGENERATEMIPMAPPROC)(GLenum);
typedef void(APIENTRY* PFNGLGENFRAMEBUFFERSPROC)(GLsizei, GLuint*);
typedef void(APIENTRY* PFNGLBINDFRAMEBUFFERPROC)(GLenum, GLuint);
typedef void(APIENTRY* PFNGLDELETEFRAMEBUFFERSPROC)(GLsizei, const GLuint*);
typedef void(APIENTRY* PFNGLFRAMEBUFFERTEXTURE2DPROC)(GLenum, GLenum, GLenum, GLuint, GLint);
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
	PFNGLGETUNIFORMLOCATIONPROC glGetUniformLocation;
	PFNGLUNIFORM1FPROC glUniform1f;
	PFNGLUNIFORM1IPROC glUniform1i;
	PFNGLUNIFORM2FPROC glUniform2f;
	PFNGLUNIFORM3FPROC glUniform3f;
	PFNGLACTIVETEXTUREPROC glActiveTexture;
	PFNGLGENBUFFERSPROC glGenBuffers;
	PFNGLBINDBUFFERPROC glBindBuffer;
	PFNGLBUFFERDATAPROC glBufferData;
	PFNGLBUFFERSUBDATAPROC glBufferSubData;
	PFNGLDELETEBUFFERSPROC glDeleteBuffers;
	PFNGLGENVERTEXARRAYSPROC glGenVertexArrays;
	PFNGLBINDVERTEXARRAYPROC glBindVertexArray;
	PFNGLDELETEVERTEXARRAYSPROC glDeleteVertexArrays;
	PFNGLENABLEVERTEXATTRIBARRAYPROC glEnableVertexAttribArray;
	PFNGLVERTEXATTRIBPOINTERPROC glVertexAttribPointer;
	PFNGLTEXIMAGE3DPROC glTexImage3D;
	PFNGLTEXSUBIMAGE3DPROC glTexSubImage3D;
	PFNGLGENERATEMIPMAPPROC glGenerateMipmap;
	PFNGLGENFRAMEBUFFERSPROC glGenFramebuffers;
	PFNGLBINDFRAMEBUFFERPROC glBindFramebuffer;
	PFNGLDELETEFRAMEBUFFERSPROC glDeleteFramebuffers;
	PFNGLFRAMEBUFFERTEXTURE2DPROC glFramebufferTexture2D;
	PFNGLBLITFRAMEBUFFERPROC glBlitFramebuffer;
	float maxAniso;
	bool hasFboBlit;
	bool ready;
};

static GLFuncs glfn;

static PROC validGLProc(PROC proc) {
	const ULONG_PTR v = (ULONG_PTR)proc;
	return (v <= 3 || v == (ULONG_PTR)-1) ? NULL : proc;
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
	LOAD_GL(glGetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC);
	LOAD_GL(glUniform1f, PFNGLUNIFORM1FPROC);
	LOAD_GL(glUniform1i, PFNGLUNIFORM1IPROC);
	LOAD_GL(glUniform2f, PFNGLUNIFORM2FPROC);
	LOAD_GL(glUniform3f, PFNGLUNIFORM3FPROC);
	LOAD_GL(glActiveTexture, PFNGLACTIVETEXTUREPROC);
	LOAD_GL(glGenBuffers, PFNGLGENBUFFERSPROC);
	LOAD_GL(glBindBuffer, PFNGLBINDBUFFERPROC);
	LOAD_GL(glBufferData, PFNGLBUFFERDATAPROC);
	LOAD_GL(glBufferSubData, PFNGLBUFFERSUBDATAPROC);
	LOAD_GL(glDeleteBuffers, PFNGLDELETEBUFFERSPROC);
	LOAD_GL(glGenVertexArrays, PFNGLGENVERTEXARRAYSPROC);
	LOAD_GL(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC);
	LOAD_GL(glDeleteVertexArrays, PFNGLDELETEVERTEXARRAYSPROC);
	LOAD_GL(glEnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC);
	LOAD_GL(glVertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC);
	LOAD_GL(glTexImage3D, PFNGLTEXIMAGE3DPROC);
	LOAD_GL(glTexSubImage3D, PFNGLTEXSUBIMAGE3DPROC);
	LOAD_GL(glGenerateMipmap, PFNGLGENERATEMIPMAPPROC);
	LOAD_GL(glGenFramebuffers, PFNGLGENFRAMEBUFFERSPROC);
	LOAD_GL(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC);
	LOAD_GL(glDeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC);
	LOAD_GL(glFramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC);
	LOAD_GL(glBlitFramebuffer, PFNGLBLITFRAMEBUFFERPROC);
#undef LOAD_GL

	glfn.maxAniso = 1.0f;
	const char* exts = (const char*)glGetString(GL_EXTENSIONS);
	if (exts && strstr(exts, "GL_EXT_texture_filter_anisotropic")) {
		GLfloat ma = 1.0f;
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &ma);
		if (ma >= 1.0f && ma <= 64.0f) glfn.maxAniso = ma;
	}

	glfn.hasFboBlit = glfn.glGenFramebuffers && glfn.glBindFramebuffer &&
		glfn.glDeleteFramebuffers && glfn.glFramebufferTexture2D && glfn.glBlitFramebuffer;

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

// Decode a PNG/BMP file into top-down RGBA8 via Windows Imaging Component (zero external deps).
static bool loadImageRgbaWic(const std::string& path, std::vector<uint8_t>& outRgba, int& outW, int& outH) {
	outRgba.clear();
	outW = outH = 0;

	int wlen = MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, NULL, 0);
	if (wlen <= 1) return false;
	std::wstring wpath((size_t)wlen, L'\0');
	MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, &wpath[0], wlen);

	HRESULT hrInit = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	bool didInit = (hrInit == S_OK || hrInit == S_FALSE);

	IWICImagingFactory* factory = NULL;
	IWICBitmapDecoder* decoder = NULL;
	IWICBitmapFrameDecode* frame = NULL;
	IWICFormatConverter* conv = NULL;
	bool ok = false;

	HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&factory));
	if (SUCCEEDED(hr) && factory) {
		hr = factory->CreateDecoderFromFilename(wpath.c_str(), NULL, GENERIC_READ,
			WICDecodeMetadataCacheOnDemand, &decoder);
	}
	if (SUCCEEDED(hr) && decoder) {
		hr = decoder->GetFrame(0, &frame);
	}
	if (SUCCEEDED(hr) && frame) {
		UINT w = 0, h = 0;
		hr = frame->GetSize(&w, &h);
		if (SUCCEEDED(hr) && w >= 4 && h >= 4 && w <= 2048 && h <= 2048) {
			hr = factory->CreateFormatConverter(&conv);
			if (SUCCEEDED(hr) && conv) {
				hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
					WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
				if (SUCCEEDED(hr)) {
					outRgba.resize((size_t)w * (size_t)h * 4);
					hr = conv->CopyPixels(NULL, w * 4, (UINT)outRgba.size(), outRgba.data());
					if (SUCCEEDED(hr)) {
						outW = (int)w;
						outH = (int)h;
						ok = true;
					}
				}
			}
		}
	}

	if (conv) conv->Release();
	if (frame) frame->Release();
	if (decoder) decoder->Release();
	if (factory) factory->Release();
	if (didInit) CoUninitialize();
	return ok;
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

static inline void pushVert(std::vector<DiagVert>& out, std::vector<uint16_t>* outIds,
	const float* verts, const float* hazeVals,
	uint16_t vIdx, int vertCount, float tier, float sqLevel) {
	if ((int)vIdx >= vertCount) return;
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
	pushVert(out, outIds, verts, hazeVals, v[0], vertCount, tier, 0.0f);
	pushVert(out, outIds, verts, hazeVals, v[1], vertCount, tier, 0.0f);
	pushVert(out, outIds, verts, hazeVals, v[2], vertCount, tier, 0.0f);
	pushVert(out, outIds, verts, hazeVals, v[0], vertCount, tier, 0.0f);
	pushVert(out, outIds, verts, hazeVals, v[2], vertCount, tier, 0.0f);
	pushVert(out, outIds, verts, hazeVals, v[3], vertCount, tier, 0.0f);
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
		pushVert(out, outIds, verts, hazeVals, loopVerts[0], vertCount, tier, sqLevel);
		pushVert(out, outIds, verts, hazeVals, loopVerts[k], vertCount, tier, sqLevel);
		pushVert(out, outIds, verts, hazeVals, loopVerts[k + 1], vertCount, tier, sqLevel);
	}
}

// Compute smooth area-weighted classic heightfield vertex normals AND subtle macro
// terrain concavity/ridge occlusion directly from the exact emitted TerrainRenderState mesh.
static void computeSmoothNormals(std::vector<DiagVert>& verts, const std::vector<uint16_t>& ids,
	int vertCount, float squareSize, std::vector<float>& accum) {
	if (verts.empty() || ids.size() != verts.size() || vertCount <= 0) return;
	// Pack 6 floats per vertex: [nx, ny, nz, neighborZSum, neighborCount, selfZ]
	accum.assign((size_t)vertCount * 6, 0.0f);

	const size_t n = verts.size();
	for (size_t i = 0; i + 2 < n; i += 3) {
		const DiagVert& a = verts[i];
		const DiagVert& b = verts[i + 1];
		const DiagVert& c = verts[i + 2];
		const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
		const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
		float fnx = e1y * e2z - e1z * e2y;
		float fny = e1z * e2x - e1x * e2z;
		float fnz = e1x * e2y - e1y * e2x;
		if (fnz < 0.0f) { fnx = -fnx; fny = -fny; fnz = -fnz; }
		const uint16_t i0 = ids[i], i1 = ids[i + 1], i2 = ids[i + 2];
		if ((int)i0 < vertCount) {
			float* p = &accum[(size_t)i0 * 6];
			p[0] += fnx; p[1] += fny; p[2] += fnz;
			p[3] += b.z + c.z; p[4] += 2.0f; p[5] = a.z;
		}
		if ((int)i1 < vertCount) {
			float* p = &accum[(size_t)i1 * 6];
			p[0] += fnx; p[1] += fny; p[2] += fnz;
			p[3] += a.z + c.z; p[4] += 2.0f; p[5] = b.z;
		}
		if ((int)i2 < vertCount) {
			float* p = &accum[(size_t)i2 * 6];
			p[0] += fnx; p[1] += fny; p[2] += fnz;
			p[3] += a.z + b.z; p[4] += 2.0f; p[5] = c.z;
		}
	}

	const float invSq = 1.0f / (std::max)(squareSize, 1.0f);
	for (int v = 0; v < vertCount; ++v) {
		float* p = &accum[(size_t)v * 6];
		const float len2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
		if (len2 > 1e-10f) {
			const float inv = 1.0f / sqrtf(len2);
			p[0] *= inv; p[1] *= inv; p[2] *= inv;
		} else {
			p[0] = 0.0f; p[1] = 0.0f; p[2] = 1.0f;
		}
		// Concavity: positive in valley troughs (neighbors higher), negative on ridge crests
		float occ = 1.0f;
		if (p[4] > 0.5f) {
			const float avgZ = p[3] / p[4];
			const float conc = (avgZ - p[5]) * invSq;
			occ = 1.0f - conc * 0.42f;
			if (occ < 0.78f) occ = 0.78f;
			if (occ > 1.07f) occ = 1.07f;
		}
		p[3] = occ;
	}

	for (size_t i = 0; i < n; ++i) {
		const uint16_t id = ids[i];
		if ((int)id < vertCount) {
			const float* p = &accum[(size_t)id * 6];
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
"out float vViewDist;\n"
"void main() {\n"
"    vLocalPos = aPos;\n"
"    vHaze = aHaze;\n"
"    vTier = aTier;\n"
"    vSqLevel = aSqLevel;\n"
"    vNormal = aNormal;\n"
"    vOcc = aOcc;\n"
"    vec3 viewPos = (gl_ModelViewMatrix * vec4(aPos, 1.0)).xyz;\n"
"    vViewDist = length(viewPos);\n"
"    vec3 vView = -viewPos;\n"
"    mat3 mv3 = mat3(gl_ModelViewMatrix);\n"
"    vViewDirLocal = vec3(dot(mv3[0], vView), dot(mv3[1], vView), dot(mv3[2], vView));\n"
"    gl_Position = gl_ModelViewProjectionMatrix * vec4(aPos, 1.0);\n"
"}\n";

static const char* TERRAIN_FRAG_SRC =
"#version 330 compatibility\n"
"uniform sampler2D uMatMap;\n"          // unit 0: 256x256 RG8 (R=flags, G=matIdx)
"uniform sampler2D uPhysLut;\n"         // unit 1: 256x1 RGBA8 (R=fType, G=elast/2, B=frict/2.5, A=tileClass)
"uniform sampler2DArray uTileArray;\n"  // unit 2: NxNxC RGBA8 trilinear+aniso clamped albedo array
"uniform sampler2D uLightMap;\n"        // unit 3: 256x256 RGB8 stock baked terrain lightmap (GL_REPEAT)
"uniform sampler2DArray uNormalArray;\n"// unit 4: NxNxC RGBA8 (R=nx, G=ny, B=roughness, A=microAO)
"uniform sampler2DArray uDetailArray;\n"// unit 5: 512x512x4 RGBA8 world-space micro-detail (grass,sand,path,conc)
"uniform sampler2D uSkyTex;\n"          // unit 6: 64x32 mipmapped live rendered sky snapshot (stock or MarmaladeSkies)
"uniform int uMode;\n"                  // 1=PhysMat, 2=Elasticity, 3=LODTier, 4=Orient/Trans, 5=Remaster
"uniform int uHasTileArray;\n"
"uniform int uHasNormalArray;\n"
"uniform int uHasDetailArray;\n"
"uniform int uHasSkyTex;\n"
"uniform int uTileSliceCount;\n"
"uniform float uSquareSize;\n"
"uniform float uAlpha;\n"
"uniform int uShowGrid;\n"
"uniform int uUseHaze;\n"
"uniform vec3 uHazeColor;\n"
"uniform float uDetailStrength;\n"
"uniform float uNormalStrength;\n"
"uniform float uLightingStrength;\n"
"uniform vec3 uSunDir;\n"
"uniform vec2 uViewportOrigin;\n"
"uniform vec2 uViewportSize;\n"
"uniform float uSkyBlend;\n"
"uniform float uOcclusionStrength;\n"
"uniform float uSkyAmbient;\n"
"in vec3 vLocalPos;\n"
"in float vHaze;\n"
"in float vTier;\n"
"in float vSqLevel;\n"
"in vec3 vNormal;\n"
"in float vOcc;\n"
"in vec3 vViewDirLocal;\n"
"in float vViewDist;\n"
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
"    float warmEarth = smoothstep(0.08, 0.20, rg + (alb.b - 0.28) * 0.35);\n"
"    float isPathHue = smoothstep(0.16, 0.26, rg) * smoothstep(0.28, 0.38, rb);\n"
"    float pathBias = (tileClass == 2 || fType == 14) ? 1.0 : 0.0;\n"
"    float wPath = warmEarth * max(isPathHue, pathBias * smoothstep(0.11, 0.20, rg));\n"
"    float wSand = max(warmEarth - wPath, 0.0);\n"
"    float wGrass = max(1.0 - warmEarth, 0.0);\n"
"    vec4 w = vec4(wGrass, wSand, wPath, 0.0) * (1.0 - wConc) + vec4(0.0, 0.0, 0.0, wConc);\n"
"    float s = w.x + w.y + w.z + w.w;\n"
"    return (s > 1e-4) ? (w / s) : vec4(1.0, 0.0, 0.0, 0.0);\n"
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
"        int slice = clamp(matIdx, 0, uTileSliceCount - 1);\n"
"        vec2 uv = authoredTileUv(cellUv, orient);\n"
"        vec2 duvX = authoredTileGrad(dGridX, orient);\n"
"        vec2 duvY = authoredTileGrad(dGridY, orient);\n"
"        vec3 albedo = textureGrad(uTileArray, vec3(uv, float(slice)), duvX, duvY).rgb;\n"
"        // Exact Tribes 1.40 lightmap UV (0x005755b0: (grid + 0.5) / 256.0) + display-space base.\n"
"        vec3 light = texture(uLightMap, (grid + 0.5) / 256.0).rgb;\n"
"\n"
"        // Step 3: Distance-faded continuous world-space micro-detail (breaks 8m tiling up close, zero shimmer far).\n"
"        vec2 detNrmWorld = vec2(0.0);\n"
"        float detRoughDelta = 0.0;\n"
"        float detailFade = 1.0 - smoothstep(14.0, 62.0, vViewDist);\n"
"        if (uHasDetailArray != 0 && uDetailStrength > 0.001 && detailFade > 0.005) {\n"
"            vec4 dw = classifyDetailWeights(albedo, fType, tileClass);\n"
"            // 2.22m world repeat (incommensurate with 8.0m tile grid) with smooth trilinear+aniso filtering.\n"
"            vec2 detUv = vLocalPos.xy * 0.45;\n"
"            vec4 dSample = vec4(0.5);\n"
"            vec4 acc = vec4(0.0);\n"
"            if (dw.x > 0.01) acc += dw.x * texture(uDetailArray, vec3(detUv, 0.0));\n"
"            if (dw.y > 0.01) acc += dw.y * texture(uDetailArray, vec3(detUv, 1.0));\n"
"            if (dw.z > 0.01) acc += dw.z * texture(uDetailArray, vec3(detUv, 2.0));\n"
"            if (dw.w > 0.01) acc += dw.w * texture(uDetailArray, vec3(detUv, 3.0));\n"
"            dSample = acc;\n"
"            float detAmt = detailFade * uDetailStrength;\n"
"            albedo *= clamp(1.0 + (dSample.r - 0.5) * 0.52 * detAmt, 0.72, 1.32);\n"
"            detNrmWorld = (dSample.gb - 0.5) * 2.0 * detAmt;\n"
"            detRoughDelta = (dSample.a - 0.5) * 0.14 * detAmt;\n"
"        }\n"
"\n"
"        // Step 4: Per-material normal map, roughness, micro-AO & restrained stock-anchored directional lighting.\n"
"        vec3 col = albedo * light;\n"
"        if (uNormalStrength > 0.001 || uLightingStrength > 0.001) {\n"
"            vec3 Nmacro = normalize(vNormal + vec3(0.0, 0.0, 1e-5));\n"
"            vec3 T = normalize(vec3(1.0, 0.0, 0.0) - Nmacro * Nmacro.x);\n"
"            vec3 B = normalize(cross(Nmacro, T));\n"
"\n"
"            vec2 nWorldXY = vec2(0.0);\n"
"            float rough = 0.85;\n"
"            float microAO = 1.0;\n"
"            if (uHasNormalArray != 0) {\n"
"                vec4 ns = textureGrad(uNormalArray, vec3(uv, float(slice)), duvX, duvY);\n"
"                vec2 nTex = ns.rg * 2.0 - 1.0;\n"
"                // Exact inverse-Jacobian orientation transform into terrain-local XY (zero seam across 8 orients).\n"
"                vec2 jX = authoredTileGrad(vec2(1.0, 0.0), orient);\n"
"                vec2 jY = authoredTileGrad(vec2(0.0, 1.0), orient);\n"
"                nWorldXY = vec2(dot(nTex, jX), dot(nTex, jY));\n"
"                rough = clamp(ns.b + detRoughDelta, 0.25, 0.98);\n"
"                microAO = ns.a;\n"
"            }\n"
"\n"
"            // Gently taper high-freq normal amplitude at extreme distance so hazy ridges stay silky smooth.\n"
"            float nrmDistFade = mix(0.35, 1.0, 1.0 - smoothstep(45.0, 150.0, vViewDist));\n"
"            vec2 nTotal = (nWorldXY + detNrmWorld * 0.55) * (0.85 * uNormalStrength * nrmDistFade);\n"
"            vec3 N = normalize(Nmacro + T * nTotal.x + B * nTotal.y);\n"
"\n"
"            vec3 L = normalize(uSunDir);\n"
"            vec3 V = normalize(vViewDirLocal + vec3(0.0, 0.0, 1e-5));\n"
"            vec3 H = normalize(L + V);\n"
"\n"
"            float lmLum = dot(light, vec3(0.299, 0.587, 0.114));\n"
"            float sunVis = smoothstep(0.20, 0.65, lmLum);\n"
"            float ndlMacro = max(dot(Nmacro, L), 0.0);\n"
"            float ndlMicro = max(dot(N, L), 0.0);\n"
"\n"
"            // Zero-mean differential micro-relief: preserves exact macro slope brightness & apparent angle.\n"
"            float bumpDiff = (ndlMicro - ndlMacro) * 1.15 * sunVis;\n"
"            // Subtle micro-AO crevice depth (centered near 0.95 so average brightness stays locked).\n"
"            float aoFactor = mix(1.0, clamp(microAO / 0.95, 0.72, 1.08), clamp(uLightingStrength, 0.0, 1.5) * 0.85);\n"
"\n"
"            // Restrained roughness-driven specular (matte grass, softly gleaming sand grains & packed dirt).\n"
"            float gloss = 1.0 - rough;\n"
"            float specPow = mix(6.0, 56.0, gloss * gloss);\n"
"            float ndh = max(dot(N, H), 0.0);\n"
"            float fresnel = pow(1.0 - max(dot(N, V), 0.0), 4.0);\n"
"            float specTerm = pow(ndh, specPow) * (0.025 + 0.16 * gloss * gloss) * (0.40 + 0.60 * fresnel);\n"
"            specTerm *= sunVis * smoothstep(0.0, 0.20, ndlMicro) * uLightingStrength;\n"
"\n"
"            // Gentle warm-sun / cool-sky directional micro-contrast to lift 1998 flat look while respecting lightmap.\n"
"            vec3 sunTint = vec3(1.05, 1.00, 0.91);\n"
"            col = albedo * light * aoFactor * clamp(1.0 + bumpDiff, 0.55, 1.48) + sunTint * specTerm;\n"
"        }\n"
"\n"
"        // Step 5a: Subtle macro terrain concavity/ridge occlusion (deepens valleys, lifts crests cleanly).\n"
"        if (uOcclusionStrength > 0.001) {\n"
"            float macroOcc = mix(1.0, clamp(vOcc, 0.78, 1.07), clamp(uOcclusionStrength, 0.0, 2.0) * 0.85);\n"
"            col *= macroOcc;\n"
"        }\n"
"\n"
"        // Step 5b: Restrained sky-hemisphere ambient fill in shadows (strictly chroma-limited so\n"
"        // grass/sand/dirt stay immediately distinguishable even under strong purple/colored skies).\n"
"        if (uHasSkyTex != 0 && uSkyAmbient > 0.001) {\n"
"            float lmLum2 = dot(light, vec3(0.299, 0.587, 0.114));\n"
"            float shadowWeight = 1.0 - smoothstep(0.22, 0.70, lmLum2);\n"
"            vec3 skyAvg = textureLod(uSkyTex, vec2(0.5, 0.84), 4.0).rgb;\n"
"            float sLum = dot(skyAvg, vec3(0.299, 0.587, 0.114));\n"
"            vec3 skySoft = mix(vec3(max(sLum, 0.25)), skyAvg, 0.28);\n"
"            col += albedo * skySoft * (0.14 * shadowWeight * clamp(uSkyAmbient, 0.0, 1.0));\n"
"        }\n"
"\n"
"        // Step 5c: Directional atmospheric perspective & live sky-integrated horizon haze (with stock fallback).\n"
"        if (uUseHaze != 0) {\n"
"            vec3 hazeCol = uHazeColor;\n"
"            if (uHasSkyTex != 0 && uSkyBlend > 0.001) {\n"
"                vec2 screenUv = clamp((gl_FragCoord.xy - uViewportOrigin) / max(uViewportSize, vec2(1.0)), 0.0, 1.0);\n"
"                // Always sample the fresh upper sky band directly above this ridge's horizontal azimuth\n"
"                // so stock skies never sample stale terrain pixels below the horizon.\n"
"                vec2 skyUv = vec2(screenUv.x, clamp(max(screenUv.y + 0.08, 0.74), 0.74, 0.94));\n"
"                vec3 skyHoriz = textureLod(uSkyTex, skyUv, 2.2).rgb;\n"
"                float hLum = dot(skyHoriz, vec3(0.299, 0.587, 0.114));\n"
"                vec3 skyTuned = mix(vec3(hLum), skyHoriz, 0.65);\n"
"                skyTuned = max(skyTuned, vec3(0.16, 0.16, 0.21));\n"
"                hazeCol = mix(uHazeColor, skyTuned, clamp(uSkyBlend, 0.0, 1.0));\n"
"            }\n"
"            float midAerial = smoothstep(55.0, 210.0, vViewDist) * 0.14 * clamp(uSkyBlend, 0.0, 1.0);\n"
"            col = mix(col, hazeCol, midAerial);\n"
"            float vis = clamp(vHaze, 0.0, 1.0);\n"
"            col = mix(hazeCol, col, vis);\n"
"        }\n"
"        fragColor = vec4(clamp(col, 0.0, 1.0), 1.0);\n"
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
"    vec3 nrm = normalize(cross(dpx, dpy) + vec3(0.0, 0.0, 1e-6));\n"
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
"    if (uUseHaze != 0) {\n"
"        float vis = clamp(vHaze, 0.0, 1.0);\n"
"        col = mix(uHazeColor, col, vis);\n"
"    }\n"
"\n"
"    fragColor = vec4(col, clamp(uAlpha, 0.0, 1.0));\n"
"}\n";

// ---------------------------------------------------------------------------------------
// Runtime state & GL resources.

static int gMode = 0;          // 0=Stock, 1=PhysMat, 2=Elasticity, 3=LODTier, 4=Orient, 5=Remaster
static int gLastActiveMode = 5;
static float gAlpha = 0.55f;
static bool gShowGrid = true;
static bool gUseHaze = true;
static float gAniso = 16.0f;
static bool gAnisoDirty = false;
static float gDetailStrength = 1.0f;
static float gNormalStrength = 1.0f;
static float gLightingStrength = 1.0f;
static float gSunDir[3] = { -0.6124f, 0.3536f, 0.7071f }; // DangerousCrossing baked sun (az=60, inc=45)
static float gSkyBlend = 0.78f;
static float gOcclusionStrength = 1.0f;
static float gSkyAmbient = 0.45f;
static bool gWorldHazeSync = true;
static float gSkyHorizAvg[3] = { 0.5f, 0.5f, 0.5f };
static bool gHasSkyAvg = false;
static unsigned int gSkyAvgFrame = 0;
static float gFrameStockHaze[3] = { 0.5f, 0.5f, 0.5f };
static bool gHasFrameStockHaze = false;
static bool gForceReupload = false;
static bool gDumpRequested = false;

static HGLRC gLastContext = NULL;
static bool gGlReady = false;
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
static GLint gLocUseHaze = -1;
static GLint gLocHazeColor = -1;
static GLint gLocDetailStrength = -1;
static GLint gLocNormalStrength = -1;
static GLint gLocLightingStrength = -1;
static GLint gLocSunDir = -1;
static GLint gLocViewportOrigin = -1;
static GLint gLocViewportSize = -1;
static GLint gLocSkyBlend = -1;
static GLint gLocOcclusionStrength = -1;
static GLint gLocSkyAmbient = -1;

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
static size_t gVboCapacityVerts = 0;

static const void* gLastBlock = NULL;
static const uint8_t* gLastMatMap = NULL;
static const void* gLastMatList = NULL;
static uint32_t gLastMatMapHash = 0;

static std::vector<DiagVert> gVerts;
static std::vector<uint16_t> gVertIds;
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

static GLuint compileShader(GLenum type, const char* src) {
	GLuint sh = glfn.glCreateShader(type);
	if (!sh) return 0;
	glfn.glShaderSource(sh, 1, &src, NULL);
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

static GLuint buildProgram(const char* vsrc, const char* fsrc) {
	GLuint vs = compileShader(GL_VERTEX_SHADER, vsrc);
	if (!vs) return 0;
	GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsrc);
	if (!fs) {
		glfn.glDeleteShader(vs);
		return 0;
	}
	GLuint prog = glfn.glCreateProgram();
	glfn.glAttachShader(prog, vs);
	glfn.glAttachShader(prog, fs);
	glfn.glLinkProgram(prog);
	glfn.glDeleteShader(vs);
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

#ifdef TANGERINE_TEST
static void releaseGLResources() {
	if (gGlReady) {
		if (gTerrainProg) glfn.glDeleteProgram(gTerrainProg);
		if (gVbo) glfn.glDeleteBuffers(1, &gVbo);
		if (gVao) glfn.glDeleteVertexArrays(1, &gVao);
		if (gMatMapTex) glDeleteTextures(1, &gMatMapTex);
		if (gPhysLutTex) glDeleteTextures(1, &gPhysLutTex);
		if (gTileArrayTex) glDeleteTextures(1, &gTileArrayTex);
		if (gLightMapTex) glDeleteTextures(1, &gLightMapTex);
		if (gNormalArrayTex) glDeleteTextures(1, &gNormalArrayTex);
		if (gDetailArrayTex) glDeleteTextures(1, &gDetailArrayTex);
		if (gSkyTex) glDeleteTextures(1, &gSkyTex);
		if (gSkyFbo && glfn.hasFboBlit) glfn.glDeleteFramebuffers(1, &gSkyFbo);
	}
	gTerrainProg = 0;
	gVbo = 0;
	gVao = 0;
	gVboCapacityVerts = 0;
	gMatMapTex = 0;
	gPhysLutTex = 0;
	gTileArrayTex = 0;
	gLightMapTex = 0;
	gNormalArrayTex = 0;
	gDetailArrayTex = 0;
	gSkyTex = 0;
	gSkyFbo = 0;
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
	gGlReady = false;
}
#endif

static bool ensureGLReady() {
	HGLRC cur = wglGetCurrentContext();
	if (!cur) return false;
	if (cur != gLastContext) {
		gTerrainProg = 0;
		gVbo = 0;
		gVao = 0;
		gVboCapacityVerts = 0;
		gMatMapTex = 0;
		gPhysLutTex = 0;
		gTileArrayTex = 0;
		gLightMapTex = 0;
		gNormalArrayTex = 0;
		gDetailArrayTex = 0;
		gSkyTex = 0;
		gSkyFbo = 0;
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
		gGlReady = false;
		gLastContext = cur;
	}
	if (gGlReady) return true;
	if (!loadGLFuncs()) {
		print("TangerineTrees: OpenGL 3.3 extensions unavailable.");
		return false;
	}

	const char* ver = (const char*)glGetString(GL_VERSION);
	const char* ren = (const char*)glGetString(GL_RENDERER);
	gGlVersionStr = ver ? ver : "unknown";
	gGlRendererStr = ren ? ren : "unknown";

	gTerrainProg = buildProgram(TERRAIN_VERT_SRC, TERRAIN_FRAG_SRC);
	if (!gTerrainProg) return false;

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
	gLocUseHaze = glfn.glGetUniformLocation(gTerrainProg, "uUseHaze");
	gLocHazeColor = glfn.glGetUniformLocation(gTerrainProg, "uHazeColor");
	gLocDetailStrength = glfn.glGetUniformLocation(gTerrainProg, "uDetailStrength");
	gLocNormalStrength = glfn.glGetUniformLocation(gTerrainProg, "uNormalStrength");
	gLocLightingStrength = glfn.glGetUniformLocation(gTerrainProg, "uLightingStrength");
	gLocSunDir = glfn.glGetUniformLocation(gTerrainProg, "uSunDir");
	gLocViewportOrigin = glfn.glGetUniformLocation(gTerrainProg, "uViewportOrigin");
	gLocViewportSize = glfn.glGetUniformLocation(gTerrainProg, "uViewportSize");
	gLocSkyBlend = glfn.glGetUniformLocation(gTerrainProg, "uSkyBlend");
	gLocOcclusionStrength = glfn.glGetUniformLocation(gTerrainProg, "uOcclusionStrength");
	gLocSkyAmbient = glfn.glGetUniformLocation(gTerrainProg, "uSkyAmbient");

	glGenTextures(1, &gMatMapTex);
	glGenTextures(1, &gPhysLutTex);
	glGenTextures(1, &gTileArrayTex);
	glGenTextures(1, &gLightMapTex);
	glGenTextures(1, &gNormalArrayTex);
	glGenTextures(1, &gDetailArrayTex);
	if (glfn.hasFboBlit) {
		GLint prevActive = GL_TEXTURE0, prevTex6 = 0, prevDrawFbo = 0;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
		glGenTextures(1, &gSkyTex);
		glfn.glActiveTexture(GL_TEXTURE6);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);
		glBindTexture(GL_TEXTURE_2D, gSkyTex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glfn.glGenFramebuffers(1, &gSkyFbo);
		glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gSkyFbo);
		glfn.glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gSkyTex, 0);
		glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
		glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex6);
		glfn.glActiveTexture((GLenum)prevActive);
	}

	GLint prevVao = 0, prevBuf = 0;
	glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevBuf);

	glfn.glGenVertexArrays(1, &gVao);
	glfn.glGenBuffers(1, &gVbo);
	glfn.glBindVertexArray(gVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, gVbo);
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

// Fast GPU-only downsample (~0.015 ms) of the live rendered sky (stock or MarmaladeSkies)
// taken immediately before stock terrain draws into the viewport backbuffer.
static void captureSkySnapshot() {
	gHasSkyTex = false;
	if (!glfn.hasFboBlit || !gSkyFbo || !gSkyTex) return;

	GLint vp[4] = { 0, 0, 0, 0 };
	glGetIntegerv(GL_VIEWPORT, vp);
	if (vp[2] < 16 || vp[3] < 16) return;

	GLint prevReadFbo = 0, prevDrawFbo = 0, prevActive = GL_TEXTURE0, prevTex6 = 0;
	GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFbo);
	glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActive);
	glfn.glActiveTexture(GL_TEXTURE6);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);

	if (prevScissor) glDisable(GL_SCISSOR_TEST);
	glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevReadFbo);
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gSkyFbo);
	glfn.glBlitFramebuffer(vp[0], vp[1], vp[0] + vp[2], vp[1] + vp[3],
		0, 0, 64, 32, GL_COLOR_BUFFER_BIT, GL_LINEAR);
	glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)prevDrawFbo);
	glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)prevReadFbo);
	if (prevScissor) glEnable(GL_SCISSOR_TEST);

	glBindTexture(GL_TEXTURE_2D, gSkyTex);
	glfn.glGenerateMipmap(GL_TEXTURE_2D);

	// Read back the tiny 4x2 mip (level 4 = 32 bytes) every 3rd frame (or first frame)
	// to sync Tribes' global world fog color (buildings/bases/bridges) with the live sky!
	if (gWorldHazeSync && (!gHasSkyAvg || (++gSkyAvgFrame % 3) == 0)) {
		GLint prevPackAlign = 4, prevPackRowLen = 0, prevPackSkipPix = 0, prevPackSkipRows = 0;
		glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlign);
		glGetIntegerv(GL_PACK_ROW_LENGTH, &prevPackRowLen);
		glGetIntegerv(GL_PACK_SKIP_PIXELS, &prevPackSkipPix);
		glGetIntegerv(GL_PACK_SKIP_ROWS, &prevPackSkipRows);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glPixelStorei(GL_PACK_ROW_LENGTH, 0);
		glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
		glPixelStorei(GL_PACK_SKIP_ROWS, 0);

		uint8_t mip4[4 * 2 * 4] = {};
		glGetTexImage(GL_TEXTURE_2D, 4, GL_RGBA, GL_UNSIGNED_BYTE, mip4);

		glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlign);
		glPixelStorei(GL_PACK_ROW_LENGTH, prevPackRowLen);
		glPixelStorei(GL_PACK_SKIP_PIXELS, prevPackSkipPix);
		glPixelStorei(GL_PACK_SKIP_ROWS, prevPackSkipRows);

		// Average the upper sky band (row y=1 of the 4x2 mip: top 50% of viewport)
		float r = 0.0f, g = 0.0f, b = 0.0f;
		for (int x = 0; x < 4; ++x) {
			const int idx = (1 * 4 + x) * 4;
			r += mip4[idx + 0] * (1.0f / 255.0f);
			g += mip4[idx + 1] * (1.0f / 255.0f);
			b += mip4[idx + 2] * (1.0f / 255.0f);
		}
		r *= 0.25f; g *= 0.25f; b *= 0.25f;

		// Apply the exact same restrained atmospheric curve as the terrain fragment shader
		const float hLum = 0.299f * r + 0.587f * g + 0.114f * b;
		float sr = (std::max)(hLum + (r - hLum) * 0.65f, 0.16f);
		float sg = (std::max)(hLum + (g - hLum) * 0.65f, 0.16f);
		float sb = (std::max)(hLum + (b - hLum) * 0.65f, 0.21f);
		gSkyHorizAvg[0] = sr;
		gSkyHorizAvg[1] = sg;
		gSkyHorizAvg[2] = sb;
		gHasSkyAvg = true;
	}

	glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex6);
	glfn.glActiveTexture((GLenum)prevActive);
	gHasSkyTex = true;
}

static void applyAnisoToTileArray() {
	if (glfn.maxAniso > 1.0f) {
		float clamped = (std::max)(1.0f, (std::min)(glfn.maxAniso, gAniso));
		if (gHasTileArray && gTileArrayTex) {
			glfn.glActiveTexture(GL_TEXTURE2);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gTileArrayTex);
			glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, clamped);
		}
		if (gHasNormalArray && gNormalArrayTex) {
			glfn.glActiveTexture(GL_TEXTURE4);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
			glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, clamped);
		}
		if (gHasDetailArray && gDetailArrayTex) {
			glfn.glActiveTexture(GL_TEXTURE5);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gDetailArrayTex);
			glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY_EXT, clamped);
		}
	}
	gAnisoDirty = false;
}

static void syncMaterialTextures(const void* block, const uint8_t* matMap, const void* matList,
	const std::string* overrideDirArg = NULL) {
	if (!block || !matMap || !matList) return;
	const uint32_t hash = quickHashMatMap(matMap, 256 * 256 * 2);
	if (!gForceReupload && block == gLastBlock && matMap == gLastMatMap &&
		matList == gLastMatList && hash == gLastMatMapHash) {
		if (gAnisoDirty) applyAnisoToTileArray();
		return;
	}
	gForceReupload = false;
	gLastBlock = block;
	gLastMatMap = matMap;
	gLastMatList = matList;
	gLastMatMapHash = hash;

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
	gMatListCount = matCount;

	// Scan optional override PNGs from plugins\TangerineTrees\textures\*.png
	std::map<std::string, std::string> overridesByStem;
	std::string ovDir = overrideDirArg ? *overrideDirArg : getTextureOverrideDir();
	scanOverrideTextures(ovDir, overridesByStem);

	uint8_t lutRgba[256 * 4];
	memset(lutRgba, 0, sizeof(lutRgba));
	memset(gMatRecords, 0, sizeof(gMatRecords));

	const int sliceCount = (matCount > 0) ? (std::min)(matCount, 256) : 0;
	std::vector<std::vector<uint8_t>> rawTiles((size_t)sliceCount);
	std::vector<int> rawW((size_t)sliceCount, 0);
	std::vector<int> rawH((size_t)sliceCount, 0);
	std::vector<std::vector<uint8_t>> rawNormals((size_t)sliceCount);
	std::vector<int> rawNrmW((size_t)sliceCount, 0);
	std::vector<int> rawNrmH((size_t)sliceCount, 0);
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

			// Only decode & upload textures actually used by this map's terrain block (counts[i] > 0).
			if (rec.squareCount > 0) {
				// Try override PNG first, then fall back to live stock GFXBitmap
				bool loaded = false;
				std::string stem = lowerStemOf(rec.mapFile);
				auto it = overridesByStem.find(stem);
				if (it != overridesByStem.end()) {
					int ow = 0, oh = 0;
					if (loadImageRgbaWic(it->second, rawTiles[(size_t)i], ow, oh) && ow == oh) {
						rawW[(size_t)i] = ow;
						rawH[(size_t)i] = oh;
						rec.hasOverride = 1;
						overrideLoaded++;
						if (ow > targetRes) targetRes = ow;
						loaded = true;
					}
				}
				if (!loaded) {
					const char* resObj = *(const char* const*)(m + 0x00);
					const char* gfxBmp = resObj ? *(const char* const*)(resObj + 0x14) : NULL;
					int sw = 0, sh = 0;
					if (extractGfxBitmapRgba(gfxBmp, rawTiles[(size_t)i], sw, sh)) {
						rawW[(size_t)i] = sw;
						rawH[(size_t)i] = sh;
						if (sw > targetRes && sw <= 1024) targetRes = sw;
					}
				}
				// Optional matched normal/roughness/AO map: <stem>_nrm.png
				auto itNrm = overridesByStem.find(stem + "_nrm");
				if (itNrm != overridesByStem.end()) {
					int nw = 0, nh = 0;
					if (loadImageRgbaWic(itNrm->second, rawNormals[(size_t)i], nw, nh) && nw == nh) {
						rawNrmW[(size_t)i] = nw;
						rawNrmH[(size_t)i] = nh;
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

	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);

	// Unit 0: 256x256 MaterialMap (RG8: R=flags, G=matIdx)
	glfn.glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, gMatMapTex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, 256, 256, 0, GL_RG, GL_UNSIGNED_BYTE, matMap);

	// Unit 1: 256x1 PhysicalMaterialLUT (RGBA8)
	glfn.glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, gPhysLutTex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, lutRgba);

	// Unit 2: GL_TEXTURE_2D_ARRAY of all terrain tiles (stock + remastered overrides)
	gHasTileArray = false;
	gTileArrayRes = 0;
	gTileSliceCount = 0;
	gOverrideCount = overrideLoaded;
	if (sliceCount > 0) {
		glfn.glActiveTexture(GL_TEXTURE2);
		glBindTexture(GL_TEXTURE_2D_ARRAY, gTileArrayTex);
		glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, targetRes, targetRes, sliceCount,
			0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

		std::vector<uint8_t> sliceBuf((size_t)targetRes * (size_t)targetRes * 4);
		std::vector<uint8_t> fallbackGray((size_t)targetRes * (size_t)targetRes * 4, 128);
		for (int i = 0; i < sliceCount; ++i) {
			if (counts[i] == 0) continue;
			if (!rawTiles[(size_t)i].empty() && rawW[(size_t)i] > 0 && rawH[(size_t)i] > 0) {
				if (rawW[(size_t)i] == targetRes && rawH[(size_t)i] == targetRes) {
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, targetRes, targetRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, rawTiles[(size_t)i].data());
				} else {
					resizeRgbaBilinear(rawTiles[(size_t)i].data(), rawW[(size_t)i], rawH[(size_t)i],
						sliceBuf.data(), targetRes, targetRes);
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, targetRes, targetRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, sliceBuf.data());
				}
			} else {
				glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, targetRes, targetRes, 1,
					GL_RGBA, GL_UNSIGNED_BYTE, fallbackGray.data());
			}
		}
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glfn.glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
		gHasTileArray = true;
		gTileArrayRes = targetRes;
		gTileSliceCount = sliceCount;
		applyAnisoToTileArray();
	}

	// Unit 3: 256x256 stock terrain lightmap (TerrainBlock + 0x0c, decoded identically to 0x00426720)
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

	// Unit 4: GL_TEXTURE_2D_ARRAY of matched Normal/Roughness/AO maps (<stem>_nrm.png)
	gHasNormalArray = false;
	gNormalOverrideCount = normalLoaded;
	if (sliceCount > 0 && normalLoaded > 0) {
		glfn.glActiveTexture(GL_TEXTURE4);
		glBindTexture(GL_TEXTURE_2D_ARRAY, gNormalArrayTex);
		glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, targetRes, targetRes, sliceCount,
			0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);

		std::vector<uint8_t> sliceBuf((size_t)targetRes * (size_t)targetRes * 4);
		std::vector<uint8_t> neutralNrm((size_t)targetRes * (size_t)targetRes * 4);
		for (size_t p = 0; p < (size_t)targetRes * (size_t)targetRes; ++p) {
			neutralNrm[p * 4 + 0] = 128; // nx = 0
			neutralNrm[p * 4 + 1] = 128; // ny = 0
			neutralNrm[p * 4 + 2] = 220; // rough = 0.86 (matte default)
			neutralNrm[p * 4 + 3] = 255; // ao = 1.0
		}
		for (int i = 0; i < sliceCount; ++i) {
			if (counts[i] == 0) continue;
			if (!rawNormals[(size_t)i].empty() && rawNrmW[(size_t)i] > 0 && rawNrmH[(size_t)i] > 0) {
				if (rawNrmW[(size_t)i] == targetRes && rawNrmH[(size_t)i] == targetRes) {
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, targetRes, targetRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, rawNormals[(size_t)i].data());
				} else {
					resizeRgbaBilinear(rawNormals[(size_t)i].data(), rawNrmW[(size_t)i], rawNrmH[(size_t)i],
						sliceBuf.data(), targetRes, targetRes);
					glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, targetRes, targetRes, 1,
						GL_RGBA, GL_UNSIGNED_BYTE, sliceBuf.data());
				}
			} else {
				glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, i, targetRes, targetRes, 1,
					GL_RGBA, GL_UNSIGNED_BYTE, neutralNrm.data());
			}
		}
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glfn.glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
		gHasNormalArray = true;
	}

	// Unit 5: 4-slice world-space seamless micro-detail GL_TEXTURE_2D_ARRAY (grass, sand, path, concrete)
	gHasDetailArray = false;
	{
		static const char* kDetNames[4] = { "detail_grass", "detail_sand", "detail_path", "detail_concrete" };
		std::map<std::string, std::string> detByStem;
		scanOverrideTextures(getDetailTextureDir(), detByStem);
		std::vector<uint8_t> detRaw[4];
		int detW[4] = {}, detH[4] = {};
		int detRes = 0;
		int detFound = 0;
		for (int s = 0; s < 4; ++s) {
			auto it = detByStem.find(kDetNames[s]);
			if (it != detByStem.end()) {
				if (loadImageRgbaWic(it->second, detRaw[s], detW[s], detH[s]) && detW[s] == detH[s]) {
					if (detW[s] > detRes) detRes = detW[s];
					detFound++;
				}
			}
		}
		if (detFound > 0 && detRes >= 64 && detRes <= 1024) {
			glfn.glActiveTexture(GL_TEXTURE5);
			glBindTexture(GL_TEXTURE_2D_ARRAY, gDetailArrayTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, detRes, detRes, 4,
				0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
			std::vector<uint8_t> detBuf((size_t)detRes * (size_t)detRes * 4);
			std::vector<uint8_t> neutralDet((size_t)detRes * (size_t)detRes * 4, 128);
			for (int s = 0; s < 4; ++s) {
				if (!detRaw[s].empty() && detW[s] > 0) {
					if (detW[s] == detRes && detH[s] == detRes) {
						glfn.glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, s, detRes, detRes, 1,
							GL_RGBA, GL_UNSIGNED_BYTE, detRaw[s].data());
					} else {
						resizeRgbaBilinear(detRaw[s].data(), detW[s], detH[s], detBuf.data(), detRes, detRes);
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
	}

	applyAnisoToTileArray();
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

static void renderTerrainPass(void* renderImage, char* surface) {
	if (!ensureGLReady()) return;

	const char* trs = (const char*)(*TERRAIN_RENDER_STATE_PTR);
	if (!trs) return;

	const void* block = *(const void* const*)(trs + 0x58b0);
	const int squareSize = *(const int*)(trs + 0x58b4);
	const TerrainEdge* edges = *(const TerrainEdge* const*)(trs + 0x4020);
	const float* verts = *(const float* const*)(trs + 0x4044);
	const float* hazeVals = *(const float* const*)(trs + 0x4058);
	const int vertCount = *(const int*)(trs + 0x5940);
	const int edgeCount = *(const int*)(trs + 0x5944);

	if (!block || squareSize <= 0 || !edges || !verts || vertCount <= 0 || edgeCount <= 0) return;

	const uint8_t* matMap = *(const uint8_t* const*)((const char*)block + 0x00);
	const void* matList = *(const void* const*)((const char*)block + 0x04);
	if (!matMap || !matList) return;

	LARGE_INTEGER t0, t1, freq;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&t0);

	// Collect exact stock geometry across all 3 LOD tiers from TerrainRenderState.
	gVerts.clear();
	gVerts.reserve(24576);
	gVertIds.clear();
	gVertIds.reserve(24576);

	int l0Count = 0;
	const int bucketCount = *(const int*)(trs + 0x5860);
	const void* const* buckets = *(const void* const* const*)(trs + 0x5870);
	if (buckets && bucketCount > 0 && bucketCount <= 256) {
		for (int b = 0; b < bucketCount; ++b) {
			const char* bucket = (const char*)buckets[b];
			if (!bucket) continue;
			const int sqN = *(const int*)(bucket + 0x04);
			const uint16_t* const* sqList = *(const uint16_t* const* const*)(bucket + 0x14);
			if (!sqList || sqN <= 0) continue;
			for (int s = 0; s < sqN; ++s) {
				emitLevel0Square(sqList[s], edges, edgeCount, verts, hazeVals, vertCount, 0.0f, gVerts, &gVertIds);
				l0Count++;
			}
		}
	}

	const int l0DynCount = *(const int*)(trs + 0x5874);
	const uint16_t* const* l0DynList = *(const uint16_t* const* const*)(trs + 0x5884);
	if (l0DynList && l0DynCount > 0) {
		for (int s = 0; s < l0DynCount; ++s) {
			emitLevel0Square(l0DynList[s], edges, edgeCount, verts, hazeVals, vertCount, 0.0f, gVerts, &gVertIds);
		}
	}

	const int midCount = *(const int*)(trs + 0x589c);
	const uint16_t* const* midList = *(const uint16_t* const* const*)(trs + 0x58ac);
	if (midList && midCount > 0) {
		for (int s = 0; s < midCount; ++s) {
			emitSubdividedSquare(midList[s], edges, edgeCount, verts, hazeVals, vertCount, 1.0f, gVerts, &gVertIds);
		}
	}

	const int farCount = *(const int*)(trs + 0x5888);
	const uint16_t* const* farList = *(const uint16_t* const* const*)(trs + 0x5898);
	if (farList && farCount > 0) {
		for (int s = 0; s < farCount; ++s) {
			emitSubdividedSquare(farList[s], edges, edgeCount, verts, hazeVals, vertCount, 2.0f, gVerts, &gVertIds);
		}
	}

	computeSmoothNormals(gVerts, gVertIds, vertCount, (float)squareSize, gSmoothNormals);

	gStats.squareSize = squareSize;
	gStats.trsVertCount = vertCount;
	gStats.level0Squares = l0Count;
	gStats.level0DynSquares = l0DynCount;
	gStats.midSquares = midCount;
	gStats.farSquares = farCount;
	gStats.emittedTris = (int)(gVerts.size() / 3);

	if (gVerts.empty()) return;

	// Save OpenGL state explicitly (same discipline as MarmaladeSkies).
	GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
	GLboolean prevDepthMask = GL_TRUE;
	glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
	GLint prevDepthFunc = GL_LESS;
	glGetIntegerv(GL_DEPTH_FUNC, &prevDepthFunc);
	GLboolean prevCull = glIsEnabled(GL_CULL_FACE);
	GLboolean prevBlend = glIsEnabled(GL_BLEND);
	GLint prevBlendSrc = GL_SRC_ALPHA, prevBlendDst = GL_ONE_MINUS_SRC_ALPHA;
	glGetIntegerv(GL_BLEND_SRC, &prevBlendSrc);
	glGetIntegerv(GL_BLEND_DST, &prevBlendDst);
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
	glfn.glActiveTexture(GL_TEXTURE0);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);
	glfn.glActiveTexture(GL_TEXTURE1);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex1);
	glfn.glActiveTexture(GL_TEXTURE2);
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex2Arr);
	glfn.glActiveTexture(GL_TEXTURE3);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex3);
	glfn.glActiveTexture(GL_TEXTURE4);
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex4Arr);
	glfn.glActiveTexture(GL_TEXTURE5);
	glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTex5Arr);
	glfn.glActiveTexture(GL_TEXTURE6);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex6);
	GLint prevVao = 0, prevArrayBuf = 0;
	glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuf);
	GLint prevUnpackAlign = 4, prevUnpackRowLen = 0, prevUnpackSkipPix = 0, prevUnpackSkipRows = 0;
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevUnpackAlign);
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &prevUnpackRowLen);
	glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &prevUnpackSkipPix);
	glGetIntegerv(GL_UNPACK_SKIP_ROWS, &prevUnpackSkipRows);

	syncMaterialTextures(block, matMap, matList);
	if (gDumpRequested) {
		gDumpRequested = false;
		writeMaterialsDump();
	}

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
	glPolygonOffset(-0.5f, -1.0f);
	glDisable(GL_CULL_FACE);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_FOG);
	glDisable(GL_LIGHTING);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

	if (gMode != 5 && gAlpha < 0.999f) {
		glEnable(GL_BLEND);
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
	if (gLocUseHaze >= 0) glfn.glUniform1i(gLocUseHaze, gUseHaze ? 1 : 0);
	if (gLocHazeColor >= 0) glfn.glUniform3f(gLocHazeColor, hazeRgb[0], hazeRgb[1], hazeRgb[2]);
	if (gLocDetailStrength >= 0) glfn.glUniform1f(gLocDetailStrength, gDetailStrength);
	if (gLocNormalStrength >= 0) glfn.glUniform1f(gLocNormalStrength, gNormalStrength);
	if (gLocLightingStrength >= 0) glfn.glUniform1f(gLocLightingStrength, gLightingStrength);
	if (gLocSunDir >= 0) glfn.glUniform3f(gLocSunDir, gSunDir[0], gSunDir[1], gSunDir[2]);
	if (gLocViewportOrigin >= 0) glfn.glUniform2f(gLocViewportOrigin, (float)vp[0], (float)vp[1]);
	if (gLocViewportSize >= 0) glfn.glUniform2f(gLocViewportSize, (float)vp[2], (float)vp[3]);
	if (gLocSkyBlend >= 0) glfn.glUniform1f(gLocSkyBlend, gSkyBlend);
	if (gLocOcclusionStrength >= 0) glfn.glUniform1f(gLocOcclusionStrength, gOcclusionStrength);
	if (gLocSkyAmbient >= 0) glfn.glUniform1f(gLocSkyAmbient, gSkyAmbient);

	glfn.glBindVertexArray(gVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, gVbo);
	const size_t needed = gVerts.size();
	if (needed > gVboCapacityVerts) {
		gVboCapacityVerts = (std::max)(needed, gVboCapacityVerts * 2 + 4096);
	}
	glfn.glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(gVboCapacityVerts * sizeof(DiagVert)), NULL, GL_STREAM_DRAW);
	glfn.glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(needed * sizeof(DiagVert)), gVerts.data());
	glDrawArrays(GL_TRIANGLES, 0, (GLsizei)needed);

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
	glfn.glActiveTexture((GLenum)prevActiveTex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, prevUnpackAlign);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, prevUnpackRowLen);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, prevUnpackSkipPix);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, prevUnpackSkipRows);
	glMatrixMode((GLenum)prevMatrixMode);
	glPolygonMode(GL_FRONT, (GLenum)prevPolyMode[0]);
	glPolygonMode(GL_BACK, (GLenum)prevPolyMode[1]);
	if (prevPolyOffset) glEnable(GL_POLYGON_OFFSET_FILL); else glDisable(GL_POLYGON_OFFSET_FILL);
	glPolygonOffset(prevOffsetFactor, prevOffsetUnits);
	if (prevDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
	glDepthFunc((GLenum)prevDepthFunc);
	glDepthMask(prevDepthMask);
	if (prevCull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
	if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
	glBlendFunc((GLenum)prevBlendSrc, (GLenum)prevBlendDst);
	if (prevAlphaTest) glEnable(GL_ALPHA_TEST); else glDisable(GL_ALPHA_TEST);
	if (prevFog) glEnable(GL_FOG); else glDisable(GL_FOG);
	if (prevLighting) glEnable(GL_LIGHTING); else glDisable(GL_LIGHTING);

	QueryPerformanceCounter(&t1);
	gStats.lastRenderMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

// ---------------------------------------------------------------------------------------
// SimTerrain::RenderImage::render vtable hook.

static void* gOrigTerrainRender = NULL;

static void __fastcall hookTerrainRender(void* self, void* /*edx*/, void* rc) {
	// Capture live rendered sky (stock or MarmaladeSkies) BEFORE stock terrain overdraws the viewport,
	// and optionally sync Tribes' global world fog color (surface +0x30) so distant bases/buildings
	// share the exact same atmospheric horizon haze as the terrain behind them!
	gHasSkyTex = false;
	gHasFrameStockHaze = false;
	if (gMode == 5 && (gSkyBlend > 0.001f || gSkyAmbient > 0.001f) && rc && self) {
		char* camPre = *((char**)rc + 1);
		char* surfPre = *(char**)rc;
		void* setterPre = surfPre ? (*(void***)surfPre)[0x144 / 4] : NULL;
		if (camPre && *(int*)(camPre + 0x04) == 0 && setterPre == SET_DEPTH_MODE && ensureGLReady()) {
			memcpy(gFrameStockHaze, surfPre + 0x30, sizeof(gFrameStockHaze));
			gHasFrameStockHaze = true;
			captureSkySnapshot();
#ifndef TANGERINE_TEST
			if (gWorldHazeSync && gHasSkyAvg && gSkyBlend > 0.001f) {
				const float b = (std::max)(0.0f, (std::min)(1.0f, gSkyBlend));
				float synced[3] = {
					gFrameStockHaze[0] * (1.0f - b) + gSkyHorizAvg[0] * b,
					gFrameStockHaze[1] * (1.0f - b) + gSkyHorizAvg[1] * b,
					gFrameStockHaze[2] * (1.0f - b) + gSkyHorizAvg[2] * b
				};
				setSurfaceHazeColor(surfPre, synced);
			}
#endif
		}
	}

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
// Console commands.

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
	setVariable("TangerineTrees::Mode", modeName(gMode));
	setVariable("TangerineTrees::Enabled", gMode > 0 ? "True" : "False");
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
	if (argc < 2) {
		print("Usage: TangerineTrees::Mode(0=Stock|1=PhysMat|2=Elasticity|3=LOD|4=Orient|5=Remaster); current=%s",
			modeName(gMode));
		return "False";
	}
	setMode(atoi(argv[1]));
	return "True";
}

static const char* __cdecl cmdNextMode(void*, int, int, const char**) {
	setMode((gMode + 1) % 6);
	return "True";
}

static const char* __cdecl cmdSetAlpha(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float a = (float)atof(argv[1]);
	if (a < 0.0f) a = 0.0f;
	if (a > 1.0f) a = 1.0f;
	gAlpha = a;
	char buf[48];
	snprintf(buf, sizeof(buf), "%.2f", gAlpha);
	print("TangerineTrees: alpha = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetGrid(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	gShowGrid = atoi(argv[1]) != 0;
	print("TangerineTrees: 8m square grid = %s", gShowGrid ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetHaze(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	gUseHaze = atoi(argv[1]) != 0;
	print("TangerineTrees: terrain haze = %s", gUseHaze ? "on" : "off");
	return "True";
}

static const char* __cdecl cmdSetAniso(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float a = (float)atof(argv[1]);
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
	if (argc < 2) return "False";
	float v = (float)atof(argv[1]);
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gDetailStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gDetailStrength);
	print("TangerineTrees: world detail strength = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetNormals(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float v = (float)atof(argv[1]);
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gNormalStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gNormalStrength);
	print("TangerineTrees: normal relief strength = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetLighting(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float v = (float)atof(argv[1]);
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gLightingStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gLightingStrength);
	print("TangerineTrees: material lighting/AO strength = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSunDir(void*, int, int argc, const char** argv) {
	if (argc < 4) return "False";
	float x = (float)atof(argv[1]);
	float y = (float)atof(argv[2]);
	float z = (float)atof(argv[3]);
	float len = sqrtf(x * x + y * y + z * z);
	if (len < 1e-4f) return "False";
	gSunDir[0] = x / len;
	gSunDir[1] = y / len;
	gSunDir[2] = z / len;
	char buf[64];
	snprintf(buf, sizeof(buf), "(%.3f, %.3f, %.3f)", gSunDir[0], gSunDir[1], gSunDir[2]);
	print("TangerineTrees: sun direction = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSkyBlend(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float v = (float)atof(argv[1]);
	if (v < 0.0f) v = 0.0f;
	if (v > 1.0f) v = 1.0f;
	gSkyBlend = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gSkyBlend);
	print("TangerineTrees: sky horizon haze blend = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetOcclusion(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float v = (float)atof(argv[1]);
	if (v < 0.0f) v = 0.0f;
	if (v > 2.0f) v = 2.0f;
	gOcclusionStrength = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gOcclusionStrength);
	print("TangerineTrees: macro terrain occlusion = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetSkyAmbient(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	float v = (float)atof(argv[1]);
	if (v < 0.0f) v = 0.0f;
	if (v > 1.0f) v = 1.0f;
	gSkyAmbient = v;
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f", gSkyAmbient);
	print("TangerineTrees: sky shadow ambient fill = %s", buf);
	return "True";
}

static const char* __cdecl cmdSetWorldHaze(void*, int, int argc, const char** argv) {
	if (argc < 2) return "False";
	gWorldHazeSync = atoi(argv[1]) != 0;
	gHasSkyAvg = false;
	print("TangerineTrees: world/building haze sync = %s", gWorldHazeSync ? "on" : "off");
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

static void tickBench() {
	if (!gBench.active) return;
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (!gBench.hasPrev) {
		gBench.prevTick = now;
		gBench.hasPrev = true;
		return;
	}
	double dtMs = (double)(now.QuadPart - gBench.prevTick.QuadPart) * 1000.0 / (double)gBench.freq.QuadPart;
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
	if (argc >= 2) {
		frames = atoi(argv[1]);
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
	float skyAmbient;
	bool worldHaze;
};

static const VisualPreset kPresets[] = {
	{ "balanced",    "Natural balanced remaster (default)",         16.0f, 1.00f, 1.00f, 1.00f, 1.00f, 0.78f, 0.45f, true  },
	{ "punchy",      "Crisp detail, stronger relief & sand sheen",  16.0f, 1.35f, 1.45f, 1.35f, 1.25f, 0.82f, 0.50f, true  },
	{ "competitive", "Clean high-contrast ski & material clarity",  16.0f, 0.85f, 1.10f, 0.90f, 0.85f, 0.50f, 0.25f, true  },
	{ "subtle",      "Closest to stock lighting with crisp 512px",  16.0f, 0.60f, 0.65f, 0.60f, 0.55f, 0.35f, 0.15f, true  },
	{ "albedo",      "Pure 512px albedo + stock lightmap & haze",   16.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, false },
};
static const int kPresetCount = (int)(sizeof(kPresets) / sizeof(kPresets[0]));
static int gCurrentPreset = 0;

static void applyPreset(int idx) {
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
	gSkyAmbient = p.skyAmbient;
	gWorldHazeSync = p.worldHaze;
	gHasSkyAvg = false;
	if (gMode == 0) setMode(5);
	setVariable("TangerineTrees::Preset", p.name);
	char buf[160];
	snprintf(buf, sizeof(buf), "[%d/%d] %s — %s", idx + 1, kPresetCount, p.name, p.desc);
	print("TangerineTrees: preset %s", buf);
}

static const char* __cdecl cmdPreset(void*, int, int argc, const char** argv) {
	if (argc < 2 || !argv[1] || !argv[1][0]) {
		char buf[160];
		snprintf(buf, sizeof(buf), "[%d/%d] %s (use ListPresets() or Preset(1..%d|name))",
			gCurrentPreset + 1, kPresetCount, kPresets[gCurrentPreset].name, kPresetCount);
		print("TangerineTrees: current preset %s", buf);
		return kPresets[gCurrentPreset].name;
	}
	const char* arg = argv[1];
	char* endp = NULL;
	long num = strtol(arg, &endp, 10);
	if (endp && *endp == '\0' && num >= 1 && num <= kPresetCount) {
		applyPreset((int)num - 1);
		return kPresets[gCurrentPreset].name;
	}
	std::string q;
	for (const char* s = arg; *s; ++s) q.push_back((char)tolower((unsigned char)*s));
	for (int i = 0; i < kPresetCount; ++i) {
		if (strncmp(kPresets[i].name, q.c_str(), q.size()) == 0) {
			applyPreset(i);
			return kPresets[gCurrentPreset].name;
		}
	}
	print("TangerineTrees: unknown preset '%s' (run TangerineTrees::ListPresets();)", arg);
	return "False";
}

static const char* __cdecl cmdNextPreset(void*, int, int, const char**) {
	applyPreset((gCurrentPreset + 1) % kPresetCount);
	return kPresets[gCurrentPreset].name;
}

static const char* __cdecl cmdListPresets(void*, int, int, const char**) {
	print("TangerineTrees presets (use TangerineTrees::Preset(1..5 | name) or NextPreset()):");
	for (int i = 0; i < kPresetCount; ++i) {
		char line[160];
		snprintf(line, sizeof(line), "  %s[%d] %-12s - %s",
			(i == gCurrentPreset ? "*" : " "), i + 1, kPresets[i].name, kPresets[i].desc);
		print("%s", line);
	}
	return "True";
}

static const char* __cdecl cmdReload(void*, int, int, const char**) {
	gForceReupload = true;
	print("TangerineTrees: queued texture array & material reload.");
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
	char line[220];
	snprintf(line, sizeof(line),
		"  Mode: %s | haze=%s | aniso=%.0fx | det=%.2f nrm=%.2f lit=%.2f | sky=%.2f occ=%.2f amb=%.2f",
		modeName(gMode), gUseHaze ? "on" : "off", gAniso,
		gDetailStrength, gNormalStrength, gLightingStrength,
		gSkyBlend, gOcclusionStrength, gSkyAmbient);
	print("%s", line);
	snprintf(line, sizeof(line),
		"  Arrays: albedo=%s(%dx%d x%d, %d ov) | normals=%s(%d) | detail=%s | skySnap=%s",
		gHasTileArray ? "ready" : "off", gTileArrayRes, gTileArrayRes, gTileSliceCount, gOverrideCount,
		gHasNormalArray ? "ready" : "off", gNormalOverrideCount,
		gHasDetailArray ? "ready" : "off",
		gHasSkyTex ? "ready" : "off");
	print("%s", line);
	snprintf(line, sizeof(line),
		"  Frame: sqSize=%dm verts=%d tris=%d (L0=%d L0dyn=%d Mid=%d Far=%d) | pass=%.3fms",
		gStats.squareSize, gStats.trsVertCount, gStats.emittedTris,
		gStats.level0Squares, gStats.level0DynSquares, gStats.midSquares, gStats.farSquares,
		gStats.lastRenderMs);
	print("%s", line);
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
	addCommand(console, 0, "TangerineTrees::SetHaze", cmdSetHaze, 0);
	addCommand(console, 0, "TangerineTrees::SetAniso", cmdSetAniso, 0);
	addCommand(console, 0, "TangerineTrees::SetDetail", cmdSetDetail, 0);
	addCommand(console, 0, "TangerineTrees::SetNormals", cmdSetNormals, 0);
	addCommand(console, 0, "TangerineTrees::SetLighting", cmdSetLighting, 0);
	addCommand(console, 0, "TangerineTrees::SetSunDir", cmdSetSunDir, 0);
	addCommand(console, 0, "TangerineTrees::SetSkyBlend", cmdSetSkyBlend, 0);
	addCommand(console, 0, "TangerineTrees::SetOcclusion", cmdSetOcclusion, 0);
	addCommand(console, 0, "TangerineTrees::SetSkyAmbient", cmdSetSkyAmbient, 0);
	addCommand(console, 0, "TangerineTrees::SetWorldHaze", cmdSetWorldHaze, 0);
	addCommand(console, 0, "TangerineTrees::Preset", cmdPreset, 0);
	addCommand(console, 0, "TangerineTrees::NextPreset", cmdNextPreset, 0);
	addCommand(console, 0, "TangerineTrees::ListPresets", cmdListPresets, 0);
	addCommand(console, 0, "TangerineTrees::Bench", cmdBench, 0);
	addCommand(console, 0, "TangerineTrees::Reload", cmdReload, 0);
	addCommand(console, 0, "TangerineTrees::DumpMaterials", cmdDumpMaterials, 0);
	addCommand(console, 0, "TangerineTrees::Info", cmdInfo, 0);
	setVariable("TangerineTrees::Version", VERSION);
	setVariable("TangerineTrees::Mode", modeName(gMode));
	setVariable("TangerineTrees::Preset", kPresets[gCurrentPreset].name);
	setVariable("TangerineTrees::Enabled", "False");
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

	setVariable("TangerineTrees::Loaded", "True");
	if (*CONSOLE)
		consolePrintf(*CONSOLE, 6, "TangerineTrees %s loaded (Mode 0=Stock, Mode 1..4=Diag, Mode 5=Remaster)", VERSION);
}

static void __stdcall onFrame() {
	if (!gStarted) {
		if (gBootstrap == HookFailed || !*CONSOLE) return;
		gStarted = true;
		if (gBootstrap == HookProtectionError)
			print("TangerineTrees: could not restore endFrame page protection.");
		addCommands();
		setup();
	}
	tickBench();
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
