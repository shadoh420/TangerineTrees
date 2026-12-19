// Hidden OpenGL smoke test for TangerineTrees:
//  - Verifies GLSL 330 compatibility shaders compile & link on this GPU driver
//  - Verifies classifyTileName, emitLevel0Square, emitSubdividedSquare, RGB444 lightmap decode
//  - Verifies Modes 1..4 (Diagnostic) AND Mode 5 (Texture2DArray + textureGrad + lightmap + 8 orientations)
//  - Verifies zero GL errors and exact per-quadrant pixel readbacks

#define TANGERINE_TEST
#include "../TangerineTrees.cpp"

static int gFailures = 0;

static void check(bool cond, const char* msg) {
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", msg);
		gFailures++;
	} else {
		printf("PASS: %s\n", msg);
	}
}

static void testLogic() {
	check(classifyTileName("lCCCC.BMP") == 0, "classify lCCCC.BMP == base");
	check(classifyTileName("lCCCC4.BMP") == 0, "classify lCCCC4.BMP == base");
	check(classifyTileName("lFFFF3.BMP") == 0, "classify lFFFF3.BMP == base");
	check(classifyTileName("lCCFF.BMP") == 1, "classify lCCFF.BMP == transition");
	check(classifyTileName("lNNFF.BMP") == 1, "classify lNNFF.BMP == transition");
	check(classifyTileName("lCFFF.BMP") == 1, "classify lCFFF.BMP == transition");
	check(classifyTileName("lPath1.bmp") == 2, "classify lPath1.bmp == path/special");
	check(classifyTileName("lPathCURVE2.bmp") == 2, "classify lPathCURVE2.bmp == path/special");

	// Verify RGB444 lightmap decode matches 0x00426720 (| 0x0f)
	std::vector<uint16_t> lmPixels(256 * 256, 0x0842); // R=8->0x8f, G=4->0x4f, B=2->0x2f
	char fakeLm[0x64] = {};
	*(int*)(fakeLm + 0x10) = 256;
	*(int*)(fakeLm + 0x14) = 256;
	*(int*)(fakeLm + 0x1c) = 16;
	*(const uint16_t**)(fakeLm + 0x30) = lmPixels.data();
	std::vector<uint8_t> lmRgb;
	int lmW = 0, lmH = 0;
	check(extractLightmapRgb(fakeLm, lmRgb, lmW, lmH) && lmW == 256 && lmH == 256 &&
		lmRgb[0] == 0x8f && lmRgb[1] == 0x4f && lmRgb[2] == 0x2f,
		"extractLightmapRgb matches 0x00426720 RGB444 | 0x0f");

	// Verify Level 0 & subdivided square emission
	float verts[16] = { 0, 8, 10, 0,  8, 8, 11, 0,  8, 0, 12, 0,  0, 0, 13, 0 };
	float haze[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	TerrainEdge edges[4] = { {0,1,0xffff,0}, {1,2,0xffff,0}, {3,2,0xffff,0}, {0,3,0xffff,0} };
	uint16_t sq[12] = {};
	sq[0] = 0; sq[1] = 1; sq[2] = 2; sq[3] = 3;
	std::vector<DiagVert> out;
	emitLevel0Square(sq, edges, 4, verts, haze, 4, 0.0f, out);
	check(out.size() == 6 && out[0].z == 10.0f && out[1].z == 11.0f && out[2].z == 12.0f,
		"emitLevel0Square emits 6 verts");

	float verts5[20] = { 0, 8, 10, 0,  8, 8, 11, 0,  8, 0, 12, 0,  0, 0, 13, 0,  4, 8, 15, 0 };
	float haze5[5] = { 1, 1, 1, 1, 1 };
	TerrainEdge edges6[6] = { {0,1,4,4}, {1,2,0xffff,0}, {3,2,0xffff,0}, {0,3,0xffff,0}, {0,4,0xffff,0}, {4,1,0xffff,0} };
	out.clear();
	emitSubdividedSquare(sq, edges6, 6, verts5, haze5, 5, 1.0f, out);
	check(out.size() == 9, "emitSubdividedSquare with 1 split edge emits 3 fan triangles");

	// Verify linear-light mipmap generator preserves emitted luminance across mips (eliminates 10-15m ring!)
	{
		ensureSrgbLut();
		std::vector<uint8_t> checker(16 * 16 * 4, 255);
		for (int y = 0; y < 16; ++y) {
			for (int x = 0; x < 16; ++x) {
				uint8_t v = ((x ^ y) & 1) ? 224 : 32; // high-contrast checkerboard
				size_t p = ((size_t)y * 16 + (size_t)x) * 4;
				checker[p + 0] = v; checker[p + 1] = v; checker[p + 2] = v; checker[p + 3] = 255;
			}
		}
		std::vector<std::vector<uint8_t>> mips;
		buildLinearSrgbMipChain(checker.data(), 16, mips);
		// Gamma average would be (224+32)/2 = 128; linear-light average is ~166!
		check(mips.size() == 5 && mips[1][0] >= 163 && mips[1][0] <= 169 && abs((int)mips[2][0] - (int)mips[1][0]) <= 1,
			"buildLinearSrgbMipChain preserves exact linear luminance across mip 0..4");
	}

	// Verify atomic triangle emission: an out-of-range vertex drops the whole triangle so size % 3 == 0 ALWAYS
	{
		std::vector<DiagVert> badOut;
		TerrainEdge badEdges[4] = { {0, 1, 0xffff, 0}, {1, 2, 0xffff, 0}, {3, 99, 0xffff, 0}, {0, 3, 0xffff, 0} };
		emitLevel0Square(sq, badEdges, 4, verts, haze, 4, 0.0f, badOut);
		check((badOut.size() % 3) == 0 && badOut.size() == 0,
			"emitLevel0Square drops invalid triangles atomically (size % 3 == 0)");
	}

	// Verify strict console float/int parsing rejects NaN/Inf/garbage (M20)
	{
		float fv = 0.0f;
		int iv = 0;
		check(!parseFiniteFloat("nan", fv) && !parseFiniteFloat("inf", fv) &&
			!parseFiniteFloat("-inf", fv) && !parseFiniteFloat("1.5abc", fv) &&
			parseFiniteFloat(" 0.85 ", fv) && fabsf(fv - 0.85f) < 1e-5f,
			"parseFiniteFloat rejects NaN/Inf/garbage and parses finite floats");
		check(!parseStrictInt("abc", iv) && !parseStrictInt("12x", iv) &&
			parseStrictInt(" 5 ", iv) && iv == 5,
			"parseStrictInt rejects garbage and parses strict integers");
		const float prevDet = gDetailStrength;
		const char* nanArgv[2] = { "SetDetail", "nan" };
		const char* res = cmdSetDetail(NULL, 0, 2, nanArgv);
		check(strcmp(res, "False") == 0 && gDetailStrength == prevDet,
			"cmdSetDetail rejects NaN without poisoning gDetailStrength");
	}

	// Verify LRU cache eviction drops old epochs while preserving active map epoch
	{
		clearImageCache();
		gCacheEpoch = 10;
		CachedImage oldImg = {};
		oldImg.w = 64; oldImg.h = 64;
		oldImg.rgba.resize(kMaxImageCacheBytes / 2 + 1024, 1);
		putCachedImage("old_map_tile.png", std::move(oldImg));
		gCacheEpoch = 11;
		CachedImage curImg = {};
		curImg.w = 64; curImg.h = 64;
		curImg.rgba.resize(kMaxImageCacheBytes / 2 + 1024, 2);
		putCachedImage("cur_map_tile.png", std::move(curImg));
		evictImageCacheIfNeeded();
		check(gImageCache.find("old_map_tile.png") == gImageCache.end() &&
			gImageCache.find("cur_map_tile.png") != gImageCache.end() &&
			gImageCacheBytes <= kMaxImageCacheBytes,
			"LRU image cache evicts old map epoch while keeping current map resident");
		clearImageCache();
	}

	// Verify all 7 visual presets have live sky-fog sync enabled (zero white-fog regression)
	{
		bool allSynced = (kPresetCount == 7);
		for (int i = 0; i < kPresetCount; ++i) {
			if (!kPresets[i].worldHaze || kPresets[i].skyBlend < 0.60f) allSynced = false;
		}
		check(allSynced && kPresets[5].polyGrid >= 0.99f && kPresets[5].facets > 0.3f &&
			kPresets[6].picmip >= 4.0f && kPresets[6].saturation < 0.7f &&
			kPresets[6].shadowLift > 0.2f && kPresets[6].polyGrid == 0.0f,
			"all 7 built-in presets sync distant fog with live sky, preset 6=hyper grid, preset 7=picmip faded");
	}

	// Verify auto-enable default (Mode 5, balanced) and TangerineTrees.ini persistence
	{
		check(gMode == 5 && gCurrentPreset == 0, "default startup is Mode 5 (Remaster), preset balanced");

		applyPresetInternal(6, false, true); // picmip
		gSkyBlend = 0.62f;                   // custom override on top of preset
		gAtmoFog = 1.25f;
		const std::string iniPath = "Release\\test_tangerine_prefs.ini";
		check(savePrefsToFile(iniPath), "savePrefsToFile writes clean .ini");

		resetToDefaults();
		check(gMode == 5 && gCurrentPreset == 0 && fabsf(gPicmip) < 1e-4f && fabsf(gAtmoFog - 1.0f) < 1e-3f,
			"resetToDefaults restores balanced");

		check(loadPrefsFromFile(iniPath), "loadPrefsFromFile reads saved .ini");
		check(gMode == 5 && gCurrentPreset == 6 && fabsf(gPicmip - 4.5f) < 1e-3f &&
			fabsf(gSkyBlend - 0.62f) < 1e-3f && fabsf(gAtmoFog - 1.25f) < 1e-3f && fabsf(gSaturation - 0.52f) < 1e-3f,
			"ini round-trip restores preset and fine-tune override");

		// Verify switching preset in .ini clears stale knobs cleanly
		std::map<std::string, std::string> nextEntries;
		nextEntries["Preset"] = "hyper";
		nextEntries["Enabled"] = "false";
		check(applyPrefEntries(nextEntries), "applyPrefEntries applies preset+enabled");
		check(gMode == 0 && gCurrentPreset == 5 && fabsf(gPolyGridStrength - 1.0f) < 1e-3f &&
			fabsf(gPicmip) < 1e-3f,
			"switching preset in .ini does not leak stale picmip");

		DeleteFileA(iniPath.c_str());
		resetToDefaults();
	}

	{
		// The per-map normals equal the per-frame ones wherever a vertex has all its triangles: a 20x20-square
		// patch of a 257x257 map, built with the same checkerboard diagonals, compared on its inner vertices.
		std::vector<float> h(257 * 257);
		for (int y = 0; y < 257; ++y)
			for (int x = 0; x < 257; ++x) h[y * 257 + x] = 80.0f * sinf(x * 0.21f) * cosf(y * 0.17f) + (float)((x * 7 + y * 13) % 5);
		std::vector<float> tex;
		buildMapNormals(h.data(), 8.0f, true, true, tex);
		const int x0 = 100, y0 = 40, n = 21; // patch corner and vertices per side
		std::vector<DiagVert> patch(n * n);
		for (int j = 0; j < n; ++j)
			for (int i = 0; i < n; ++i) {
				DiagVert& d = patch[j * n + i];
				memset(&d, 0, sizeof(d));
				d.x = (x0 + i) * 8.0f; d.y = (y0 + j) * 8.0f; d.z = h[(y0 + j) * 257 + x0 + i];
			}
		std::vector<uint16_t> idx;
		for (int j = 0; j + 1 < n; ++j)
			for (int i = 0; i + 1 < n; ++i) {
				const uint16_t c[4] = { (uint16_t)(j * n + i), (uint16_t)(j * n + i + 1), (uint16_t)((j + 1) * n + i + 1),
					(uint16_t)((j + 1) * n + i) };
				const int s = (((x0 + i + y0 + j) & 1) == 0) ? 0 : 1;
				idx.insert(idx.end(), { c[s], c[(s + 1) & 3], c[(s + 2) & 3], c[s], c[(s + 2) & 3], c[(s + 3) & 3] });
			}
		std::vector<float> acc;
		computeSmoothNormalsIndexed(patch, idx, n * n, 8.0f, acc);
		float worst = 0.0f;
		for (int j = 1; j + 1 < n; ++j)
			for (int i = 1; i + 1 < n; ++i) {
				const DiagVert& d = patch[j * n + i];
				const float* t = &tex[(size_t)(((y0 + j) << 8) | (x0 + i)) * 4];
				worst = (std::max)(worst, (std::max)((std::max)(fabsf(t[0] - d.nx), fabsf(t[1] - d.ny)),
					(std::max)(fabsf(t[2] - d.nz), fabsf(t[3] - d.occ))));
			}
		printf("Per-map normals: worst difference %.2g\n", worst);
		check(worst < 1e-5f, "per-map normals match the per-frame mesh normals inside the visible mesh");
		const float* edge = &tex[(size_t)((5 << 8) | 0) * 4]; // x = 0 also takes the squares at x = 255
		check(fabsf(edge[0] * edge[0] + edge[1] * edge[1] + edge[2] * edge[2] - 1.0f) < 1e-4f && edge[2] > 0.0f,
			"per-map normals wrap at the grid edge");
	}

	// Level-0 triangle list: rotated squares, a triangle with an out-of-range vertex, a bad edge and a null square.
	{
		const TerrainEdge l0Edges[4] = { {0, 1, 0xffff, 0}, {3, 2, 0xffff, 0}, {5, 9, 0xffff, 0}, {4, 6, 0xffff, 0} };
		uint16_t l0Sq[4][8] = {};
		l0Sq[0][0] = 0; l0Sq[0][2] = 1;
		l0Sq[1][0] = 0; l0Sq[1][2] = 1; l0Sq[1][7] = 1; // flag byte 0x0e: rotate
		l0Sq[2][0] = 2; l0Sq[2][2] = 3;               // vertex 9 is past vertCount 8: first triangle skipped
		l0Sq[3][0] = 7; l0Sq[3][2] = 1;               // edge 7 does not exist
		const uint16_t* list[5] = { l0Sq[0], l0Sq[1], l0Sq[2], l0Sq[3], nullptr };
		std::vector<uint16_t> idx(1, 42);
		emitLevel0ListIdx(list, 5, l0Edges, 4, 8, idx);
		const std::vector<uint16_t> want = { 42, 0, 1, 2, 0, 2, 3, 1, 2, 3, 1, 3, 0, 5, 6, 4 };
		check(idx == want, "level-0 triangle list matches, skips and appends as before");
	}
}

static void testOpenGL() {
	WNDCLASSA wc = {};
	wc.lpfnWndProc = DefWindowProcA;
	wc.hInstance = GetModuleHandleA(NULL);
	wc.lpszClassName = "TangerineTreesSmokeWnd";
	RegisterClassA(&wc);

	HWND hwnd = CreateWindowA(wc.lpszClassName, "smoke", WS_POPUP,
		0, 0, 128, 128, NULL, NULL, wc.hInstance, NULL);
	check(hwnd != NULL, "hidden Win32 window created");
	if (!hwnd) return;

	HDC hdc = GetDC(hwnd);
	PIXELFORMATDESCRIPTOR pfd = {};
	pfd.nSize = sizeof(pfd);
	pfd.nVersion = 1;
	pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
	pfd.iPixelType = PFD_TYPE_RGBA;
	pfd.cColorBits = 32;
	pfd.cDepthBits = 24;
	int pf = ChoosePixelFormat(hdc, &pfd);
	check(pf != 0 && SetPixelFormat(hdc, pf, &pfd), "OpenGL pixel format set");

	HGLRC hglrc = wglCreateContext(hdc);
	check(hglrc != NULL && wglMakeCurrent(hdc, hglrc), "OpenGL context current");
	if (!hglrc) {
		ReleaseDC(hwnd, hdc);
		DestroyWindow(hwnd);
		return;
	}

	check(ensureGLReady(), "ensureGLReady compiled & linked unified terrain shader");
	printf("  GL_VERSION:  %s\n  GL_RENDERER: %s\n  MAX_ANISO:   %.0fx\n",
		gGlVersionStr.c_str(), gGlRendererStr.c_str(), glfn.maxAniso);

	// Synthetic 256x256 MaterialMap
	std::vector<uint8_t> matMap(256 * 256 * 2, 0);
	for (int y = 0; y < 256; ++y) {
		for (int x = 0; x < 256; ++x) {
			uint8_t idx = (uint8_t)(((x / 4) + (y / 4)) & 3);
			uint8_t flags = (uint8_t)((x + y) & 7);
			matMap[(y * 256 + x) * 2 + 0] = flags;
			matMap[(y * 256 + x) * 2 + 1] = idx;
		}
	}

	// Build 4 synthetic 128x128 RGBA stock GFXBitmaps (distinct colors) + fake TS::MaterialList
	std::vector<std::vector<uint8_t>> tilePixels(4);
	uint8_t tileCols[4][4] = {
		{  40, 180,  60, 255 }, // 0: SoftEarth green
		{ 220, 170,  80, 255 }, // 1: Sand tan
		{ 140, 100,  70, 255 }, // 2: PackedEarth brown
		{ 160, 160, 170, 255 }, // 3: Concrete gray
	};
	char fakeBmps[4][0x64] = {};
	char fakeRes[4][0x20] = {};
	std::vector<char> matEntries(4 * 0x48, 0);
	struct InitMat { const char* name; int fType; };
	InitMat init[4] = {
		{ "lCCCC.BMP", 13 },
		{ "lFFFF.BMP", 10 },
		{ "lNNFF.BMP", 14 },
		{ "lGGGG.BMP", 1  },
	};
	for (int i = 0; i < 4; ++i) {
		tilePixels[i].resize(128 * 128 * 4);
		for (int p = 0; p < 128 * 128; ++p) memcpy(&tilePixels[i][p * 4], tileCols[i], 4);
		*(int*)(fakeBmps[i] + 0x10) = 128;
		*(int*)(fakeBmps[i] + 0x14) = 128;
		*(int*)(fakeBmps[i] + 0x18) = 128;
		*(int*)(fakeBmps[i] + 0x1c) = 32;
		*(const uint8_t**)(fakeBmps[i] + 0x30) = tilePixels[i].data();
		*(const char**)(fakeRes[i] + 0x14) = fakeBmps[i];

		char* m = &matEntries[i * 0x48];
		*(const char**)(m + 0x00) = fakeRes[i];
		strcpy_s(m + 0x18, 32, init[i].name);
		*(int*)(m + 0x38) = init[i].fType;
		*(float*)(m + 0x3c) = 0.5f;
		*(float*)(m + 0x40) = 1.0f;
		*(int*)(m + 0x44) = 1;
	}
	char fakeMatList[0x30] = {};
	*(int*)(fakeMatList + 0x08) = 0;
	*(const char**)(fakeMatList + 0x20) = matEntries.data();
	*(int*)(fakeMatList + 0x28) = 4;

	// Build fake 256x256 RGB444 lightmap (0x0888 -> 0x8f = 143/255 ≈ 0.561 brightness)
	std::vector<uint16_t> lmPixels(256 * 256, 0x0888);
	char fakeLm[0x64] = {};
	*(int*)(fakeLm + 0x10) = 256;
	*(int*)(fakeLm + 0x14) = 256;
	*(int*)(fakeLm + 0x1c) = 16;
	*(const uint16_t**)(fakeLm + 0x30) = lmPixels.data();

	char fakeBlock[0x20] = {};
	*(const uint8_t**)(fakeBlock + 0x00) = matMap.data();
	*(const char**)(fakeBlock + 0x04) = fakeMatList;
	*(const char**)(fakeBlock + 0x0c) = fakeLm;

	std::string emptyDir = "C:\\__nonexistent_tangerine_dir__";
	// Hostile inherited GL_PIXEL_UNPACK_BUFFER test (M08): syncMaterialTextures must unbind, upload, and restore!
	GLuint dummyPbo = 0;
	if (glfn.hasPbo) {
		glfn.glGenBuffers(1, &dummyPbo);
		glfn.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, dummyPbo);
		glfn.glBufferData(GL_PIXEL_UNPACK_BUFFER, 256, NULL, GL_STREAM_DRAW);
	}
	syncMaterialTextures(fakeBlock, matMap.data(), fakeMatList, &emptyDir);
	GLint afterUnpackBuf = -1;
	if (glfn.hasPbo) {
		glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &afterUnpackBuf);
		glfn.glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
		glfn.glDeleteBuffers(1, &dummyPbo);
	}
	check(gHasTileArray && gTileArrayRes == 128 && gTileSliceCount == 4 &&
		(!glfn.hasPbo || (GLuint)afterUnpackBuf == dummyPbo),
		"syncMaterialTextures built 128x128x4 Texture2DArray + preserved GL_PIXEL_UNPACK_BUFFER (M08)");

	glViewport(0, 0, 128, 128);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrtho(0, 64, 0, 64, -100, 100);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();

	DiagVert quad[6] = {
		{  0,  0, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
		{ 64,  0, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
		{ 64, 64, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
		{  0,  0, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
		{ 64, 64, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
		{  0, 64, 0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
	};

	// Verify computeSmoothNormals produces upward unit normals + macro concavity occlusion
	{
		std::vector<DiagVert> sv(6);
		for (int i = 0; i < 6; ++i) sv[i] = quad[i];
		sv[1].z = 64.0f; sv[2].z = 64.0f; sv[4].z = 64.0f; // 45-degree slope rising in +X
		std::vector<uint16_t> sids = { 0, 1, 2, 0, 2, 3 };
		std::vector<float> accum;
		computeSmoothNormals(sv, sids, 4, 8.0f, accum);
		check(sv[0].nz > 0.65f && sv[0].nx < -0.65f && fabsf(sv[0].ny) < 0.05f,
			"computeSmoothNormals computes exact upward slope normal (-0.707, 0, 0.707)");
		check(sv[0].occ < 1.0f && sv[1].occ > 1.0f,
			"computeSmoothNormals computes lower occ in trough and higher occ on crest");
	}

	glfn.glBindVertexArray(gVao);
	glfn.glBindBuffer(GL_ARRAY_BUFFER, gVbo);
	glfn.glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);

	for (int mode = 1; mode <= 5; ++mode) {
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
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
		glfn.glUseProgram(gTerrainProg);
		glfn.glUniform1i(gLocMatMap, 0);
		glfn.glUniform1i(gLocPhysLut, 1);
		glfn.glUniform1i(gLocTileArray, 2);
		glfn.glUniform1i(gLocLightMap, 3);
		glfn.glUniform1i(gLocNormalArray, 4);
		glfn.glUniform1i(gLocDetailArray, 5);
		glfn.glUniform1i(gLocSkyTex, 6);
		glfn.glUniform1i(gLocSceneTex, 6);
		glfn.glUniform1i(gLocMode, mode);
		glfn.glUniform1i(gLocHasTileArray, gHasTileArray ? 1 : 0);
		glfn.glUniform1i(gLocHasNormalArray, gHasNormalArray ? 1 : 0);
		glfn.glUniform1i(gLocHasDetailArray, gHasDetailArray ? 1 : 0);
		glfn.glUniform1i(gLocHasSkyTex, 0);
		glfn.glUniform1i(gLocTileSliceCount, gTileSliceCount);
		glfn.glUniform1f(gLocSquareSize, 8.0f);
		glfn.glUniform1f(gLocAlpha, 1.0f);
		glfn.glUniform1i(gLocShowGrid, 1);
		glfn.glUniform3f(gLocHazeColor, 0.5f, 0.5f, 0.5f);
		glfn.glUniform1f(gLocDetailStrength, 0.0f);
		glfn.glUniform1f(gLocNormalStrength, 0.0f);
		glfn.glUniform1f(gLocLightingStrength, 0.0f);
		glfn.glUniform3f(gLocSunDir, -0.6124f, 0.3536f, 0.7071f);
		glfn.glUniform2f(gLocViewportOrigin, 0.0f, 0.0f);
		glfn.glUniform2f(gLocViewportSize, 128.0f, 128.0f);
		glfn.glUniform1f(gLocSkyBlend, 0.0f);
		glfn.glUniform1f(gLocAtmoFog, 0.0f);
		glfn.glUniform1f(gLocHazeDist, 0.0f);
		glfn.glUniform1f(gLocVisDist, 0.0f);
		glfn.glUniform1f(gLocOcclusionStrength, 0.0f);
		glfn.glUniform1f(gLocSkyAmbient, 0.0f);
		glfn.glUniform1f(gLocFacetStrength, 0.0f);
		glfn.glUniform1f(gLocEdgeStrength, 0.0f);
		glfn.glUniform1f(gLocPolyGridStrength, 0.0f);
		glfn.glUniform1f(gLocPicmip, 0.0f);
		glfn.glUniform1f(gLocSaturation, 1.0f);
		glfn.glUniform1f(gLocShadowLift, 0.0f);
		glDrawArrays(GL_TRIANGLES, 0, 6);
		glFinish();

		GLenum err = glGetError();
		unsigned char px[128 * 128 * 4] = {};
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
		int nonBlack = 0;
		for (int i = 0; i < 128 * 128; ++i) {
			if (px[i * 4 + 0] > 10 || px[i * 4 + 1] > 10 || px[i * 4 + 2] > 10) nonBlack++;
		}
		char msg[128];
		snprintf(msg, sizeof(msg), "mode %d rendered cleanly (err=0x%x, litPixels=%d/%d)",
			mode, (unsigned)err, nonBlack, 128 * 128);
		check(err == GL_NO_ERROR && nonBlack > 14000, msg);

		auto samplePx = [&](int cellX, int cellY, unsigned char outRgb[3]) {
			int off = ((cellY * 16 + 8) * 128 + (cellX * 16 + 8)) * 4;
			outRgb[0] = px[off + 0];
			outRgb[1] = px[off + 1];
			outRgb[2] = px[off + 2];
		};

		if (mode == 1) {
			unsigned char cSoft[3], cSand[3], cPacked[3];
			samplePx(1, 1, cSoft); samplePx(5, 1, cSand); samplePx(5, 5, cPacked);
			check(cSoft[1] > cSoft[0] && cSoft[1] > cSoft[2], "Mode 1 SoftEarth green");
			check(cSand[0] > cSand[1] && cSand[1] > cSand[2], "Mode 1 Sand yellow-orange");
			check(cPacked[0] > cPacked[1] && cPacked[2] > cPacked[1], "Mode 1 PackedEarth magenta");
		} else if (mode == 5) {
			// Verify Mode 5 modulates tile albedo by lightmap (0x8f/255 = 0.5608) in display RGB!
			// Tile 0 (40,180,60) * 0.5608 ≈ (22, 101, 34); Tile 1 (220,170,80) * 0.5608 ≈ (123, 95, 45)
			unsigned char c0[3], c1[3];
			samplePx(1, 1, c0); samplePx(5, 1, c1);
			printf("  Mode 5 samples: tile0=(%u,%u,%u) expect~(22,101,34) | tile1=(%u,%u,%u) expect~(123,95,45)\n",
				c0[0], c0[1], c0[2], c1[0], c1[1], c1[2]);
			check(abs((int)c0[0] - 22) <= 2 && abs((int)c0[1] - 101) <= 2 && abs((int)c0[2] - 34) <= 2,
				"Mode 5 tile0 albedo * lightmap exact display-RGB match");
			check(abs((int)c1[0] - 123) <= 2 && abs((int)c1[1] - 95) <= 2 && abs((int)c1[2] - 45) <= 2,
				"Mode 5 tile1 albedo * lightmap exact display-RGB match");

			// Also verify Mode 5 with Steps 3, 4 & 5 (sky snapshot + async PBO + atmospheric haze + occlusion) active
			glClearColor(0.55f, 0.15f, 0.72f, 1.0f); // Simulated purple sky
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			for (int f = 0; f < 14; ++f) captureSkySnapshot();
			check(gHasSkyTex && gHasSkyAvg, "captureSkySnapshot + async PBO readback populated sky snapshot & haze avg");
			glfn.glActiveTexture(GL_TEXTURE6);
			glBindTexture(GL_TEXTURE_2D, gSkyTex);
			glfn.glUniform1i(gLocHasSkyTex, gHasSkyTex ? 1 : 0);
			glfn.glUniform1f(gLocDetailStrength, 0.85f);
			glfn.glUniform1f(gLocNormalStrength, 0.95f);
			glfn.glUniform1f(gLocLightingStrength, 0.85f);
			glfn.glUniform1f(gLocSkyBlend, 0.85f);
			glfn.glUniform1f(gLocAtmoFog, 1.00f);
			glfn.glUniform1f(gLocOcclusionStrength, 0.90f);
			glfn.glUniform1f(gLocSkyAmbient, 0.38f);
			glfn.glUniform1f(gLocFacetStrength, 0.0f);
			glfn.glUniform1f(gLocEdgeStrength, 0.0f);
			glfn.glUniform1f(gLocPolyGridStrength, 0.0f);
			glDrawArrays(GL_TRIANGLES, 0, 6);
			glFinish();
			GLenum errPbr = glGetError();
			check(errPbr == GL_NO_ERROR, "Mode 5 Steps 3+4+5 sky/atmo/occlusion pass GL_NO_ERROR");

			// Also verify Preset 6 (hyper-competitive: sharp remaster + bold 8m grid + facets + triangle creases)
			glfn.glUniform1f(gLocDetailStrength, 0.70f);
			glfn.glUniform1f(gLocNormalStrength, 0.85f);
			glfn.glUniform1f(gLocLightingStrength, 0.65f);
			glfn.glUniform1f(gLocOcclusionStrength, 0.55f);
			glfn.glUniform1f(gLocSkyBlend, 0.75f);
			glfn.glUniform1f(gLocAtmoFog, 0.30f);
			glfn.glUniform1f(gLocSkyAmbient, 0.10f);
			glfn.glUniform1f(gLocFacetStrength, 0.55f);
			glfn.glUniform1f(gLocEdgeStrength, 0.35f);
			glfn.glUniform1f(gLocPolyGridStrength, 1.0f);
			glDrawArrays(GL_TRIANGLES, 0, 6);
			glFinish();
			GLenum errHyper = glGetError();
			check(errHyper == GL_NO_ERROR, "Mode 5 Preset 6 (hyper-competitive 8m grid + facets + edges) GL_NO_ERROR");

			// Also verify Preset 7 (picmip: Quake LOD clamp + faded matte desaturation + lifted shadows, no grid)
			glfn.glUniform1f(gLocDetailStrength, 0.0f);
			glfn.glUniform1f(gLocNormalStrength, 0.0f);
			glfn.glUniform1f(gLocLightingStrength, 0.0f);
			glfn.glUniform1f(gLocOcclusionStrength, 0.35f);
			glfn.glUniform1f(gLocSkyBlend, 0.75f);
			glfn.glUniform1f(gLocAtmoFog, 0.30f);
			glfn.glUniform1f(gLocSkyAmbient, 0.08f);
			glfn.glUniform1f(gLocFacetStrength, 0.42f);
			glfn.glUniform1f(gLocEdgeStrength, 0.0f);
			glfn.glUniform1f(gLocPolyGridStrength, 0.0f);
			glfn.glUniform1f(gLocPicmip, 4.5f);
			glfn.glUniform1f(gLocSaturation, 0.52f);
			glfn.glUniform1f(gLocShadowLift, 0.45f);
			glDrawArrays(GL_TRIANGLES, 0, 6);
			glFinish();
			GLenum errPicmip = glGetError();
			check(errPicmip == GL_NO_ERROR, "Mode 5 Preset 7 (picmip LOD + fade + shadow lift, no grid) GL_NO_ERROR");

			// Verify Two-Layer Sky-Dissolve Fog: dark aurora sky behind bright-haze daytime map
			// must dissolve far ridges (vHaze=0) into exact left/right sky colors with zero gray floor!
			{
				glEnable(GL_SCISSOR_TEST);
				glScissor(0, 0, 64, 128);
				glClearColor(0.03f, 0.02f, 0.08f, 1.0f); // Left half: deep night indigo
				glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
				glScissor(64, 0, 64, 128);
				glClearColor(0.06f, 0.32f, 0.36f, 1.0f); // Right half: teal aurora glow
				glClear(GL_COLOR_BUFFER_BIT);
				glDisable(GL_SCISSOR_TEST);

				gSkyBlitValid = false;
				gHasSkyAvg = false;
				captureSkySnapshot(0.0f);

				// Upload far-clip terrain quad (vHaze = 0.0)
				DiagVert farQuad[6];
				memcpy(farQuad, quad, sizeof(quad));
				for (int i = 0; i < 6; ++i) farQuad[i].haze = 0.0f;
				glfn.glBindBuffer(GL_ARRAY_BUFFER, gVbo);
				glfn.glBufferData(GL_ARRAY_BUFFER, sizeof(farQuad), farQuad, GL_STREAM_DRAW);

				glfn.glActiveTexture(GL_TEXTURE6);
				glBindTexture(GL_TEXTURE_2D, gSkyTex);
				glfn.glUseProgram(gTerrainProg);
				glfn.glUniform1i(gLocHasSkyTex, 1);
				glfn.glUniform3f(gLocHazeColor, 0.72f, 0.78f, 0.84f); // Bright daytime stock haze
				glfn.glUniform1f(gLocSkyBlend, 0.85f);
				glfn.glUniform1f(gLocAtmoFog, 1.00f);
				glfn.glUniform1f(gLocPicmip, 0.0f);
				glfn.glUniform1f(gLocSaturation, 1.0f);
				glfn.glUniform1f(gLocShadowLift, 0.0f);
				glfn.glUniform1f(gLocFacetStrength, 0.0f);
				glDrawArrays(GL_TRIANGLES, 0, 6);
				glFinish();

				unsigned char farPx[128 * 128 * 4] = {};
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, farPx);
				const int offL = (96 * 128 + 20) * 4;
				const int offR = (96 * 128 + 108) * 4;
				printf("  Two-layer far dissolve: left=(%u,%u,%u) right=(%u,%u,%u) avg=(%.3f,%.3f,%.3f)\n",
					farPx[offL], farPx[offL + 1], farPx[offL + 2],
					farPx[offR], farPx[offR + 1], farPx[offR + 2],
					gSkyHorizAvg[0], gSkyHorizAvg[1], gSkyHorizAvg[2]);
				check(farPx[offL] < 18 && farPx[offL + 1] < 18 && farPx[offL + 2] < 32,
					"Far ridge dissolves into dark night sky with zero gray floor cutout");
				check(farPx[offR] < 32 && farPx[offR + 1] > 65 && farPx[offR + 2] > 75,
					"Far ridge tracks spatial teal aurora sky gradient directly behind ridge");
				check(gSkyHorizAvg[0] < 0.14f && gSkyHorizAvg[1] < 0.22f && gSkyHorizAvg[2] < 0.26f,
					"World/building sky haze avg stays dark under night aurora (no 0.16/0.21 gray floor)");

				// Verify uSkyBlend=0.0 still falls back cleanly to pure stock haze
				glfn.glUniform1f(gLocSkyBlend, 0.0f);
				glDrawArrays(GL_TRIANGLES, 0, 6);
				glFinish();
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, farPx);
				check(farPx[offL] > 170 && farPx[offL + 1] > 185 && farPx[offL + 2] > 200,
					"SetSkyBlend(0) cleanly restores pure stock haze fallback");

				// Verify per-pixel radial fog ([uHazeDist, uVisDist]): even if vertex vHaze=1.0,
				// pixels near uVisDist (within clipMargin) reach 100% sky dissolve before tile culling!
				DiagVert radialQuad[6];
				memcpy(radialQuad, quad, sizeof(quad));
				for (int i = 0; i < 6; ++i) {
					radialQuad[i].x += 730.0f; // 730m horizontal distance (inside uVisDist=750m, past farEnd=720m)
					radialQuad[i].haze = 1.0f; // deliberately stale vertex haze
				}
				glfn.glBufferData(GL_ARRAY_BUFFER, sizeof(radialQuad), radialQuad, GL_STREAM_DRAW);
				glMatrixMode(GL_PROJECTION);
				glPushMatrix();
				glLoadIdentity();
				glOrtho(730, 794, 0, 64, -100, 100);
				glfn.glUniform1f(gLocSkyBlend, 0.85f);
				glfn.glUniform1f(gLocHazeDist, 375.0f);
				glfn.glUniform1f(gLocVisDist, 750.0f);
				glDrawArrays(GL_TRIANGLES, 0, 6);
				glFinish();
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, farPx);
				check(farPx[offL] < 18 && farPx[offL + 1] < 18 && farPx[offL + 2] < 32,
					"Per-pixel radial fog reaches 100% sky dissolve before Tribes' uVisDist clip boundary");

				// Map haze is a floor: same quad, now nearer than uHazeDist so our own curve adds no fog.
				// Engine haze 1 (clear) must leave terrain visible; engine haze 0 must fog it completely.
				glfn.glUniform1f(gLocHazeDist, 900.0f);
				glfn.glUniform1f(gLocVisDist, 2000.0f);
				glfn.glUniform1f(gLocAtmoFog, 0.0f);
				glDrawArrays(GL_TRIANGLES, 0, 6);
				glFinish();
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, farPx);
				const int clearSum = farPx[offL] + farPx[offL + 1] + farPx[offL + 2];
				for (int i = 0; i < 6; ++i) radialQuad[i].haze = 0.0f;
				glfn.glBufferData(GL_ARRAY_BUFFER, sizeof(radialQuad), radialQuad, GL_STREAM_DRAW);
				glDrawArrays(GL_TRIANGLES, 0, 6);
				glFinish();
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, farPx);
				printf("  Map haze floor: clear sum=%d, fogged=(%u,%u,%u)\n",
					clearSum, farPx[offL], farPx[offL + 1], farPx[offL + 2]);
				check(clearSum > 100 && farPx[offL] < 18 && farPx[offL + 1] < 18 && farPx[offL + 2] < 32,
					"Terrain is never clearer than the engine's own map haze");
				glfn.glUniform1f(gLocAtmoFog, 1.0f);
				glPopMatrix();
				glMatrixMode(GL_MODELVIEW);
				glfn.glUniform1f(gLocHazeDist, 0.0f);
				glfn.glUniform1f(gLocVisDist, 0.0f);

				// Verify pitched-down perspective camera (KilikenDangerousCrossing3 75..300m):
				// When camera is pitched down 25 deg, projected horizon sits high in the upper magenta
				// sky band (uv.y ~ 0.73), while 290m distant terrain sits below the horizon in the
				// lower dark-slate sky band (uv.y < 0.45). Far dissolve (skyExactUv) must match the
				// actual dark-slate sky behind the ridge (uSkyClamp=0) instead of silhouetting magenta!
				{
					glEnable(GL_SCISSOR_TEST);
					glScissor(0, 0, 128, 64);
					glClearColor(0.10f, 0.18f, 0.24f, 1.0f); // Lower half (below horizon): cool dark slate
					glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
					glScissor(0, 64, 128, 64);
					glClearColor(0.82f, 0.14f, 0.72f, 1.0f); // Upper half (above horizon): bright magenta nebula
					glClear(GL_COLOR_BUFFER_BIT);
					glDisable(GL_SCISSOR_TEST);

					gSkyBlitValid = false;
					captureSkySnapshot(-0.42f);

					// Far ridge quad at x=290m, y=-300..300m, z=-320..0m (below camera at z=150m)
					DiagVert pitchedFarQuad[6] = {
						{ 290.0f, -300.0f, -320.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
						{ 290.0f,  300.0f, -320.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
						{ 290.0f,  300.0f,    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
						{ 290.0f, -300.0f, -320.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
						{ 290.0f,  300.0f,    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
						{ 290.0f, -300.0f,    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f },
					};
					glfn.glBufferData(GL_ARRAY_BUFFER, sizeof(pitchedFarQuad), pitchedFarQuad, GL_STREAM_DRAW);

					// Camera at (0, 0, 150) looking +X pitched down 25 deg (+Z_local = UP)
					const float alignMat[16] = {
						 0.0f,    0.0f, -1.0f, 0.0f, // +X_local -> -Z_eye
						-1.0f,    0.0f,  0.0f, 0.0f, // +Y_local -> -X_eye
						 0.0f,    1.0f,  0.0f, 0.0f, // +Z_local -> +Y_eye
						 0.0f, -150.0f,  0.0f, 1.0f  // cam at z_local = 150m
					};
					glMatrixMode(GL_PROJECTION);
					glPushMatrix();
					glLoadIdentity();
					glFrustum(-1.0, 1.0, -1.0, 1.0, 1.0, 1000.0);
					glMatrixMode(GL_MODELVIEW);
					glPushMatrix();
					glLoadIdentity();
					glRotatef(25.0f, 1.0f, 0.0f, 0.0f);
					glMultMatrixf(alignMat);

					glfn.glActiveTexture(GL_TEXTURE6);
					glBindTexture(GL_TEXTURE_2D, gSkyTex);
					glfn.glUniform1f(gLocSkyBlend, 0.85f);
					glfn.glUniform1f(gLocHazeDist, 75.0f);
					glfn.glUniform1f(gLocVisDist, 300.0f);
					glfn.glUniform1i(gLocSkyClamp, 0);
					glDrawArrays(GL_TRIANGLES, 0, 6);
					glFinish();

					unsigned char pitchPx[128 * 128 * 4] = {};
					glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, pitchPx);
					const int offBelow = (28 * 128 + 64) * 4; // uv.y ~ 0.22, well below horizonUvY ~ 0.73
					printf("  Pitched-down far dissolve (uSkyClamp=0): ridge=(%u,%u,%u) expect~(26,46,61)\n",
						pitchPx[offBelow], pitchPx[offBelow + 1], pitchPx[offBelow + 2]);
					check(pitchPx[offBelow] < 40 && pitchPx[offBelow + 1] > pitchPx[offBelow] + 10 &&
						pitchPx[offBelow + 2] > pitchPx[offBelow + 1],
						"Pitched-down far ridge dissolves into exact screenUv.y sky behind it (no magenta horizon-clamp silhouette)");

					// Verify SetSkyClamp(1) A/B toggle reproduces legacy safeY horizon-clamped sample
					glClear(GL_DEPTH_BUFFER_BIT);
					glfn.glUniform1i(gLocSkyClamp, 1);
					glDrawArrays(GL_TRIANGLES, 0, 6);
					glFinish();
					glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, pitchPx);
					printf("  Pitched-down far dissolve (uSkyClamp=1): ridge=(%u,%u,%u) expect~(209,36,184)\n",
						pitchPx[offBelow], pitchPx[offBelow + 1], pitchPx[offBelow + 2]);
					check(pitchPx[offBelow] > 170 && pitchPx[offBelow] > pitchPx[offBelow + 1] + 110,
						"SetSkyClamp(1) A/B toggle reproduces legacy horizon-clamped far sample");

					glfn.glUniform1i(gLocSkyClamp, 0);
					glfn.glUniform1f(gLocHazeDist, 0.0f);
					glfn.glUniform1f(gLocVisDist, 0.0f);
					glPopMatrix();
					glMatrixMode(GL_PROJECTION);
					glPopMatrix();
					glMatrixMode(GL_MODELVIEW);
				}

				// Verify structure/bridge sky haze (gSkyHorizAvg) samples just below the projected
				// horizon (adjusted for camera pitch & live TS::Camera FOV) rather than overhead clouds:
				{
					// Simulate Dangerous Crossing pitched down ~22 deg at wide FOV (fWsY/fNear = 1.33 -> horizonUvY ~ 0.640):
					char fakeCam[0x1c0] = {};
					*(int*)(fakeCam + 0x04) = 0; // perspective camera
					float* cm = (float*)(fakeCam + 0x74);
					const float sinP = -0.371f;  // ~21.8 deg downward pitch
					const float cosP = sqrtf(1.0f - sinP * sinP);
					cm[0] = 1.0f; cm[1] = 0.0f; cm[2] = 0.0f;
					cm[3] = 0.0f; cm[4] = cosP; cm[5] = sinP;
					cm[6] = 0.0f; cm[7] = -sinP; cm[8] = cosP;
					*(float*)(fakeCam + 0x158) = 2.36f; // fWsX
					*(float*)(fakeCam + 0x15c) = 1.33f; // fWsY (wide FOV)
					*(float*)(fakeCam + 0x160) = 0.0f;  // fWcX
					*(float*)(fakeCam + 0x164) = 0.0f;  // fWcY
					*(float*)(fakeCam + 0x1a8) = 1.0f;  // fNear

					const float uvSamplePitch = computeBelowHorizonSkyUvY(fakeCam, sinP);
					const float uvHorizonPitch = 0.5f - 0.5f * (sinP / (1.33f * cosP)); // ~0.650
					check(uvSamplePitch < uvHorizonPitch - 0.04f && uvSamplePitch > 0.45f,
						"computeBelowHorizonSkyUvY places pitched-down wide-FOV sample cleanly below projected horizon");

					// Render two-band sky split at the projected horizon y = 83/128 (uv.y = 0.648):
					// below horizon = pale neutral haze (0.76, 0.76, 0.76); above horizon = bright green clouds (0.20, 0.85, 0.30)
					glEnable(GL_SCISSOR_TEST);
					glScissor(0, 0, 128, 83);
					glClearColor(0.76f, 0.76f, 0.76f, 1.0f);
					glClear(GL_COLOR_BUFFER_BIT);
					glScissor(0, 83, 128, 128 - 83);
					glClearColor(0.20f, 0.85f, 0.30f, 1.0f);
					glClear(GL_COLOR_BUFFER_BIT);
					// Also paint bright green clouds down the extreme left/right wide-FOV corners (x < 20, x >= 108)
					glScissor(0, 48, 20, 35);
					glClear(GL_COLOR_BUFFER_BIT);
					glScissor(108, 48, 20, 35);
					glClear(GL_COLOR_BUFFER_BIT);
					glDisable(GL_SCISSOR_TEST);

					gSkyBlitValid = false;
					gHasSkyAvg = false;
					gLastSkyPboTick.QuadPart = 0;
					captureSkySnapshot(sinP, fakeCam);
					printf("  Pitched-down structure gSkyHorizAvg: (%.3f, %.3f, %.3f) expect~(0.760, 0.760, 0.760)\n",
						gSkyHorizAvg[0], gSkyHorizAvg[1], gSkyHorizAvg[2]);
					check(fabsf(gSkyHorizAvg[0] - 0.76f) < 0.03f &&
						fabsf(gSkyHorizAvg[1] - 0.76f) < 0.03f &&
						fabsf(gSkyHorizAvg[2] - 0.76f) < 0.03f,
						"Pitched-down structure gSkyHorizAvg matches below-horizon haze without overhead or edge-cloud bleed");

					// Verify extreme pitches stay finite and bounded inside texture UV range
					const float uvDownSteep = computeBelowHorizonSkyUvY(NULL, -0.95f);
					const float uvUpSteep = computeBelowHorizonSkyUvY(NULL, 0.95f);
					check(isfinite(uvDownSteep) && uvDownSteep >= 0.03f && uvDownSteep <= 0.97f &&
						isfinite(uvUpSteep) && uvUpSteep >= 0.03f && uvUpSteep <= 0.97f,
						"computeBelowHorizonSkyUvY clamps extreme upward/downward pitches safely");
				}

				// Restore original quad buffer
				glfn.glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STREAM_DRAW);
			}
		}
	}

	// Verify M07: captureSkySnapshot preserves separate READ vs DRAW FBO bindings
	if (glfn.hasFboBlit && gSkyFbo) {
		gSkyBlitValid = false; // force actual blit path
		glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, gSkyFbo);
		glfn.glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
		captureSkySnapshot();
		GLint postRead = -1, postDraw = -1;
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &postRead);
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &postDraw);
		glfn.glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
		check((GLuint)postRead == gSkyFbo && postDraw == 0 && glGetError() == GL_NO_ERROR,
			"captureSkySnapshot preserves separate READ and DRAW FBO bindings (M07)");
	}

	// Structure fog: near pixels match the engine's fixed-function base * lightmap draw, fully fogged
	// pixels match the sky behind them, GL state is restored, and bad inputs fall back to stock.
	if (gHasSkyTex) {
		glfn.glUseProgram(0);
		glfn.glBindVertexArray(0);
		glfn.glBindBuffer(GL_ARRAY_BUFFER, 0);
		glDisable(GL_BLEND);
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_CULL_FACE);
		glDisable(GL_SCISSOR_TEST);
		glMatrixMode(GL_MODELVIEW);
		glLoadIdentity();

		// Split sky, snapshotted exactly as the terrain hook does
		glClearColor(0.10f, 0.05f, 0.30f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnable(GL_SCISSOR_TEST);
		glScissor(64, 0, 64, 128);
		glClearColor(0.10f, 0.60f, 0.50f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glDisable(GL_SCISSOR_TEST);
		gSkyBlitValid = false;
		captureSkySnapshot();
		unsigned char skyPx[128 * 128 * 4] = {}, px[128 * 128 * 4] = {}, ref[128 * 128 * 4] = {};
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, skyPx);

		GLuint tex[3] = {};
		glGenTextures(3, tex);
		const unsigned char texel[3][4] = { { 200, 100, 60, 255 }, { 128, 192, 255, 255 }, { 1, 2, 3, 255 } };
		const GLenum units[3] = { GL_TEXTURE0, GL_TEXTURE1, GL_TEXTURE6 };
		for (int i = 0; i < 3; ++i) {
			glfn.glActiveTexture(units[i]);
			glBindTexture(GL_TEXTURE_2D, tex[i]);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel[i]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		}
		glfn.glActiveTexture(GL_TEXTURE0);
		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glfn.glActiveTexture(GL_TEXTURE1);
		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

		// 16-byte vertices with a junk 4th float, like the engine's. Every corner is >= 50 from the eye.
		const float verts[4][4] = { { 0, 0, -50, 9 }, { 64, 0, -50, 9 }, { 64, 64, -50, 9 }, { 0, 64, -50, 9 } };
		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(3, GL_FLOAT, 16, verts);
		glDrawArrays(GL_QUADS, 0, 4);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, ref);

		char surf[0x40] = {};
		float* fog = (float*)(surf + 0x28); // [hazeDist, visibleDist, r, g, b]
		fog[2] = 1.0f; fog[3] = 0.0f; fog[4] = 0.0f;
		auto maxDiff = [&](const unsigned char* want) {
			int worst = 0;
			for (int y = 8; y < 120; ++y)
				for (int x = 8; x < 120; ++x) {
					if (x >= 60 && x < 68) continue; // snapshot filtering across the sky split
					for (int c = 0; c < 3; ++c)
						worst = (std::max)(worst, abs((int)px[(y * 128 + x) * 4 + c] - (int)want[(y * 128 + x) * 4 + c]));
				}
			return worst;
		};
		StructFogState st;
		auto draw = [&](float hazeDist, float visDist) {
			fog[0] = hazeDist; fog[1] = visDist;
			QueryPerformanceCounter(&gLastSkyBlitTick); // keep the split-sky snapshot "fresh" on slow machines
			const bool ok = beginStructureFog(surf, st);
			if (ok) { glDrawArrays(GL_QUADS, 0, 4); endStructureFog(st); }
			glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
			return ok;
		};
		check(draw(1000.0f, 2000.0f) && maxDiff(ref) <= 1, "Structure fog: unfogged pixels match fixed-function draw");
		check(draw(0.0f, 10.0f) && maxDiff(skyPx) <= 2, "Structure fog: 100% fogged pixels match the sky behind them");

		GLint prog = -1, active = -1, tex6 = -1;
		glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
		glfn.glActiveTexture(GL_TEXTURE6);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex6);
		check(prog == 0 && active == GL_TEXTURE1 && (GLuint)tex6 == tex[2] && glGetError() == GL_NO_ERROR,
			"Structure fog: program, active unit and unit 6 binding restored, GL_NO_ERROR");

		gLastSkyBlitTick.QuadPart -= gSkySnapFreq.QuadPart;
		check(!beginStructureFog(surf, st), "Structure fog: stale sky snapshot falls back to stock");
		fog[1] = fog[0];
		QueryPerformanceCounter(&gLastSkyBlitTick);
		check(!beginStructureFog(surf, st), "Structure fog: invalid haze range falls back to stock");

		// Building relief: runs without a sky snapshot, leaves opaque (engine) textures exactly as fixed-function
		// draws them, shades a swapped texture (alpha 254 = layer 0) and restores unit 7.
		GLuint reliefTex = 0, keep7 = 0;
		glGenTextures(1, &reliefTex);
		glGenTextures(1, &keep7);
		const unsigned char slope[4] = { 255, 255, 0, 0 }; // steepest slope towards the light: x1.5, no glow
		glfn.glActiveTexture(GL_TEXTURE7);
		glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
		glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, slope);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
		glfn.glActiveTexture(GL_TEXTURE1);
		gBldReliefTex = reliefTex;
		gLastSkyBlitTick.QuadPart -= gSkySnapFreq.QuadPart; // stale: relief alone must bind the program
		auto drawRelief = [&]() {
			fog[0] = 1000.0f; fog[1] = 2000.0f;
			const bool ok = beginStructureFog(surf, st, true, true);
			if (ok) { glDrawArrays(GL_QUADS, 0, 4); endStructureFog(st); }
			glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
			return ok;
		};
		check(drawRelief() && maxDiff(ref) <= 1, "Building relief: engine textures (alpha 255) draw exactly as stock");
		const unsigned char swapped[4] = { 200, 100, 60, 254 };
		glfn.glActiveTexture(GL_TEXTURE0);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, swapped);
		glfn.glActiveTexture(GL_TEXTURE1);
		bool lit = drawRelief();
		for (int c = 0; c < 3 && lit; ++c) lit = abs((int)px[(64 * 128 + 32) * 4 + c] - (int)(ref[(64 * 128 + 32) * 4 + c] * 1.5f)) <= 2;
		GLint tex7 = -1;
		glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
		glfn.glActiveTexture(GL_TEXTURE7);
		glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &tex7);
		glfn.glActiveTexture((GLenum)active);
		check(lit && active == GL_TEXTURE1 && (GLuint)tex7 == keep7 && glGetError() == GL_NO_ERROR,
			"Building relief: swapped texture shaded x1.5 at full slope, unit 7 restored");
		// Glow core, flat relief, no halo, under a dim blue-ish lightmap (64, 96, 128): the texel keeps the
		// lightmap's colour at full brightness, base * (0.5, 0.75, 1.0), instead of base * lightmap.
		const unsigned char core[4] = { 128, 128, 0, 255 }, dim[4] = { 64, 96, 128, 255 };
		glfn.glActiveTexture(GL_TEXTURE7);
		glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
		glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, core);
		glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
		glfn.glActiveTexture(GL_TEXTURE1);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, dim);
		bool glows = drawRelief();
		const float tint[3] = { 0.5f, 0.75f, 1.0f };
		for (int c = 0; c < 3 && glows; ++c) glows = abs((int)px[(64 * 128 + 32) * 4 + c] - (int)(swapped[c] * tint[c])) <= 2;
		check(glows, "Building glow: a glow-core texel keeps the lightmap's colour at full brightness");
		// Bloom mark: the glow core leaves alpha 0 (full glow, no haze); with bloom off, or drawn blended (the mark
		// would make the wall see-through), alpha stays 255.
		const int markOn = px[(64 * 128 + 32) * 4 + 3];
		const float bloomWas = gBloom;
		gBloom = 0.0f;
		drawRelief();
		const int markOff = px[(64 * 128 + 32) * 4 + 3];
		gBloom = 1.0f;
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		drawRelief();
		glDisable(GL_BLEND);
		const int markBlend = px[(64 * 128 + 32) * 4 + 3];
		const uint8_t blendedRgb[3] = { px[(64 * 128 + 32) * 4], px[(64 * 128 + 32) * 4 + 1], px[(64 * 128 + 32) * 4 + 2] };
		gBloom = bloomWas;
		printf("  bloom mark alpha: glow %d, bloom off %d, blended %d\n", markOn, markOff, markBlend);
		check(markOn <= 1 && markOff == 255 && markBlend == 255 && glGetError() == GL_NO_ERROR,
			"Bloom mark: a glow core marks alpha; bloom off or a blended draw leaves it opaque");
		// The engine sets each material's blend just before its batch, after the building's render began with the
		// previous draw's state (Rollercoaster: blending left on, so no building marked). The flush hook re-checks.
		auto drawBatch = [&](bool leftoverBlend, bool batchBlend) {
			fog[0] = 1000.0f; fog[1] = 2000.0f;
			glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			if (leftoverBlend) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }
			const bool ok = beginStructureFog(surf, st, true, true);
			glEnable(GL_BLEND);
			if (batchBlend) glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			else glBlendFunc(GL_ONE, GL_ZERO);
			if (ok) { updateStructBloomMark(); glDrawArrays(GL_QUADS, 0, 4); endStructureFog(st); }
			glDisable(GL_BLEND);
			glBlendFunc(GL_ONE, GL_ZERO);
			glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
			return px[(64 * 128 + 32) * 4 + 3];
		};
		const int markLate = drawBatch(true, false), markLateBlend = drawBatch(false, true);
		// A mark read as opacity would hide the blended batch: its colour must match the plain blended draw's.
		const bool lateRgb = memcmp(&px[(64 * 128 + 32) * 4], blendedRgb, 3) == 0;
		printf("  bloom mark per batch: replacing batch after leftover blending %d, blended batch after replacing %d "
			"(colour %d,%d,%d, plain blended %d,%d,%d)\n", markLate, markLateBlend, px[(64 * 128 + 32) * 4],
			px[(64 * 128 + 32) * 4 + 1], px[(64 * 128 + 32) * 4 + 2], blendedRgb[0], blendedRgb[1], blendedRgb[2]);
		check(markLate <= 1 && markLateBlend == 255 && lateRgb && glGetError() == GL_NO_ERROR,
			"Bloom mark per batch: follows the batch's own blend, not the state left before the building");

		// Sun-facing relief: a wall facing the camera (identity camera, so world = eye), u running across it, height
		// rising along u at full slope, under a white lightmap. The map's sun comes in through the planet globals. The
		// relief normal leans 45 degrees towards -u: lit from the -u side the wall gains 0.293 from the sun and loses
		// 0.146 from the sky (x1.146); lit from the +u side it faces away (x0.5, the floor). With u running the other way
		// across the wall the two swap, so the slope follows the texture, not the screen. SetBuildingNormals(0) keeps the
		// top-left light: x1.5 whatever the sun (200 x 1.5 clips at 255).
		{
			static float testShadowDir[3];
			static char testShadows = 1;
			gPlanetShadowDir = testShadowDir;
			gPlanetShadows = &testShadows;
			const unsigned char uphillU[4] = { 255, 128, 0, 0 }, white[4] = { 255, 255, 255, 255 };
			glfn.glActiveTexture(GL_TEXTURE7);
			glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, uphillU);
			glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
			glfn.glActiveTexture(GL_TEXTURE1);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
			const float id[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
			memcpy(gViewRot, id, sizeof(id));
			// Pixel (32, 64) of the wall (u along x, v along y), lit by a sun from direction (sunX, sunY) at 45 degrees.
			// shape: the same wall through the elevator program, lit by its white vertex colour instead of a lightmap.
			auto shadeAt = [&](float sunX, bool uAlongX, float sunY = 0.0f, bool shape = false) {
				const float s = 0.70710678f;
				testShadowDir[0] = -sunX * s; testShadowDir[1] = -sunY * s; testShadowDir[2] = -s; // away from the sun
				QueryPerformanceCounter(&gViewTick);
				fog[0] = 1000.0f; fog[1] = 2000.0f;
				if (!beginStructureFog(surf, st, true, true, shape)) return -1.0f;
				glDisableClientState(GL_VERTEX_ARRAY);
				glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
				glBegin(GL_QUADS);
				for (int i = 0; i < 4; ++i) {
					glTexCoord2f(uAlongX ? verts[i][0] / 64.0f : 1.0f - verts[i][0] / 64.0f, verts[i][1] / 64.0f);
					glVertex3f(verts[i][0], verts[i][1], verts[i][2]);
				}
				glEnd();
				glEnableClientState(GL_VERTEX_ARRAY);
				endStructureFog(st);
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
				return px[(64 * 128 + 32) * 4] / (float)swapped[0];
			};
			const float fromMinusU = shadeAt(-1.0f, true), fromPlusU = shadeAt(1.0f, true);
			const float flippedMinus = shadeAt(-1.0f, false), flippedPlus = shadeAt(1.0f, false);
			// Elevators: no vertex shader (the engine's own lighting colours the vertices), so the program rebuilds the
			// eye position from the depth; the factors must match the wall's.
			const float shapeMinusU = shadeAt(-1.0f, true, 0.0f, true), shapePlusU = shadeAt(1.0f, true, 0.0f, true);
			const float shapeFlipMinus = shadeAt(-1.0f, false, 0.0f, true), shapeFlipPlus = shadeAt(1.0f, false, 0.0f, true);
			printf("  elevator sun-facing relief: sun from -u x%.3f, from +u x%.3f; u reversed x%.3f, x%.3f\n", shapeMinusU,
				shapePlusU, shapeFlipMinus, shapeFlipPlus);
			check(fabsf(shapeMinusU - 1.146f) < 0.02f && fabsf(shapePlusU - 0.5f) < 0.02f &&
				fabsf(shapeFlipMinus - 0.5f) < 0.02f && fabsf(shapeFlipPlus - 1.146f) < 0.02f && glGetError() == GL_NO_ERROR,
				"Elevator relief: lit by the map's sun through the shape's own normal, as a building wall");
			gBldNormals = false;
			const float topLeft = shadeAt(1.0f, true);
			gBldNormals = true;
			// Height rising along v instead (v runs along y): the same, along y.
			const unsigned char uphillV[4] = { 128, 255, 0, 0 };
			glfn.glActiveTexture(GL_TEXTURE7);
			glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, uphillV);
			glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
			glfn.glActiveTexture(GL_TEXTURE1);
			const float fromMinusV = shadeAt(0.0f, true, -1.0f), fromPlusV = shadeAt(0.0f, true, 1.0f);
			printf("  sun-facing relief: sun from -u x%.3f, from +u x%.3f; u reversed x%.3f, x%.3f; -v x%.3f, +v x%.3f; "
				"top-left light x%.3f\n", fromMinusU, fromPlusU, flippedMinus, flippedPlus, fromMinusV, fromPlusV, topLeft);
			check(fabsf(fromMinusU - 1.146f) < 0.02f && fabsf(fromPlusU - 0.5f) < 0.02f &&
				fabsf(flippedMinus - 0.5f) < 0.02f && fabsf(flippedPlus - 1.146f) < 0.02f && fabsf(topLeft - 255.0f / 200.0f) < 0.01f &&
				fabsf(fromMinusV - 1.146f) < 0.02f && fabsf(fromPlusV - 0.5f) < 0.02f && glGetError() == GL_NO_ERROR,
				"Building relief: lit by the map's sun through the wall's own normal, following the texture's direction");

			// Shine: a flat wall (no relief) of the same texture, the sun straight in front of it. With no materials.csv
			// entry it draws exactly as before (red 200); listed as fully rough metal, the sun's highlight adds about
			// 3/8 * F0 (the texture's own colour, red 0.78) and red reaches the top. With the map's sun missing (the
			// fallback sun), no highlight. No sky snapshot here, so no sky reflection either.
			const unsigned char flat[4] = { 128, 128, 0, 0 };
			glfn.glActiveTexture(GL_TEXTURE7);
			glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, flat);
			glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
			glfn.glActiveTexture(GL_TEXTURE1);
			int plainRed = -1, metalRed = -1, fallbackRed = -1;
			auto drawFront = [&](int& red, bool shape = false) {
				QueryPerformanceCounter(&gViewTick);
				fog[0] = 1000.0f; fog[1] = 2000.0f;
				if (!beginStructureFog(surf, st, true, true, shape)) return;
				glDisableClientState(GL_VERTEX_ARRAY);
				glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
				glBegin(GL_QUADS);
				for (int i = 0; i < 4; ++i) {
					glTexCoord2f(verts[i][0] / 64.0f, verts[i][1] / 64.0f);
					glVertex3f(verts[i][0], verts[i][1], verts[i][2]);
				}
				glEnd();
				glEnableClientState(GL_VERTEX_ARRAY);
				endStructureFog(st);
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
				red = px[(64 * 128 + 32) * 4];
			};
			testShadowDir[0] = 0.0f; testShadowDir[1] = 0.0f; testShadowDir[2] = -1.0f; // the sun behind the camera
			const float shineWas = gBldShine;
			gBldShine = 1.0f; // full strength, so the highlight clips
			drawFront(plainRed);
			gMatCode[0] = 15.0f * 16.0f + 15.0f; // metal 1, roughness 1
			++gMatVersion;
			drawFront(metalRed);
			int shapePlain = -1, shapeMetal = -1;
			drawFront(shapeMetal, true);
			gMatCode[0] = 0.0f;
			++gMatVersion;
			drawFront(shapePlain, true);
			gMatCode[0] = 15.0f * 16.0f + 15.0f;
			++gMatVersion;
			printf("  elevator shine: red unlisted %d, metal %d\n", shapePlain, shapeMetal);
			check(abs(shapePlain - 200) <= 1 && shapeMetal >= 245 && glGetError() == GL_NO_ERROR,
				"Elevator shine: a listed metal catches the map's sun; unlisted, unchanged");
			testShadows = 0;
			drawFront(fallbackRed);
			testShadows = 1;
			gBldShine = shineWas;
			gMatCode[0] = 0.0f;
			++gMatVersion;
			gViewTick.QuadPart = 0; // the tests after this one light relief from the top left
			printf("  shine: red unlisted %d, metal %d, fallback sun %d\n", plainRed, metalRed, fallbackRed);
			check(abs(plainRed - 200) <= 1 && metalRed >= 245 && abs(fallbackRed - 200) <= 1 && glGetError() == GL_NO_ERROR,
				"Building shine: a listed metal catches the map's sun; unlisted, or with the fallback sun, unchanged");
		}

		// Anti-tiling: a 2x2 swapped texture repeated 4x4 times over the quad, listed with its lines locked both ways
		// and every turn allowed, turns some repeats; switched off it draws exactly as before.
		{
			const unsigned char flat[4] = { 128, 128, 0, 0 }, quad2[16] = { 250, 0, 0, 254, 0, 250, 0, 254, 0, 0, 250, 254, 250, 250, 250, 254 };
			const float uvs[4][2] = { { 0, 0 }, { 4, 0 }, { 4, 4 }, { 0, 4 } };
			glfn.glActiveTexture(GL_TEXTURE7);
			glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
			glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, flat);
			glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
			glfn.glActiveTexture(GL_TEXTURE0);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, quad2);
			glfn.glActiveTexture(GL_TEXTURE1);
			glEnableClientState(GL_TEXTURE_COORD_ARRAY);
			glTexCoordPointer(2, GL_FLOAT, 0, uvs);
			unsigned char plain[128 * 128 * 4] = {};
			drawRelief();
			memcpy(plain, px, sizeof(plain));
			const float key[4] = { 0, 255, 0, 0 }, info[4] = { 0, 0, 1, 1 };
			memcpy(gAtKey, key, sizeof(key));
			memcpy(gAtInfo, info, sizeof(info));
			gAtCount = 1;
			const bool turned = drawRelief() && maxDiff(plain) > 100;
			gAntiTile = false;
			const bool off = drawRelief() && maxDiff(plain) == 0;
			gAntiTile = true;
			// Plain stone (blend path) at Tribes-sized world and texture coordinates, the camera moved 1/2000 of a
			// unit: no patch may move. Narrow perspective views, as about 2000 px across a 90 degree view would show
			// them: an oblique wall (the first port scaled its noise by rounding-prone derivatives and flickered all
			// over) and a floor seen almost edge-on (scaling the noise by octaves still flickered there).
			const float blend[4] = { 0, 0, 0, 1 };
			memcpy(gAtInfo, blend, sizeof(blend));
			glfn.glActiveTexture(GL_TEXTURE0);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glfn.glActiveTexture(GL_TEXTURE1);
			auto flicker = [&](const float (*v)[4], const float (*uv)[2], float tilt, float camY, float camZ) {
				glVertexPointer(3, GL_FLOAT, 16, v);
				glTexCoordPointer(2, GL_FLOAT, 0, uv);
				glMatrixMode(GL_PROJECTION);
				glPushMatrix();
				glLoadIdentity();
				glFrustum(-0.067, 0.067, -0.067, 0.067, 1.0, 5000.0);
				glMatrixMode(GL_MODELVIEW);
				glPushMatrix();
				for (int k = 0; k < 2; ++k) {
					glLoadIdentity();
					glRotatef(tilt, 1, 0, 0);
					glTranslatef(k ? -1000.3005f : -1000.3f, -camY, -camZ);
					drawRelief();
					if (!k) memcpy(plain, px, sizeof(plain));
				}
				glPopMatrix();
				glMatrixMode(GL_PROJECTION);
				glPopMatrix();
				glMatrixMode(GL_MODELVIEW);
				int n = 0;
				for (int i = 0; i < 128 * 128; ++i)
					for (int c = 0; c < 3; ++c)
						if (abs((int)px[i * 4 + c] - (int)plain[i * 4 + c]) > 24) { ++n; break; }
				return n;
			};
			const float wallVerts[4][4] = { { 960, 1180, 270, 9 }, { 1040, 1180, 230, 9 }, { 1040, 1220, 230, 9 }, { 960, 1220, 270, 9 } };
			const float wallUvs[4][2] = { { 300, 40 }, { 316, 40 }, { 316, 48 }, { 300, 48 } };
			const float floorVerts[4][4] = { { 900, 1190, 300, 9 }, { 1100, 1190, 300, 9 }, { 1100, 1700, 300, 9 }, { 900, 1700, 300, 9 } };
			const float floorUvs[4][2] = { { 1500, 800 }, { 1550, 800 }, { 1550, 927.5f }, { 1500, 927.5f } };
			const int wallJumps = flicker(wallVerts, wallUvs, 0.0f, 1200.7f, 330.2f);
			const int floorJumps = flicker(floorVerts, floorUvs, -75.0f, 1185.7f, 302.2f);
			const int jumps = wallJumps + floorJumps;
			printf("  anti-tiling flicker: wall %d, edge-on floor %d of %d pixels jump\n", wallJumps, floorJumps, 128 * 128);
			glVertexPointer(3, GL_FLOAT, 16, verts);
			gAtCount = 0;
			glDisableClientState(GL_TEXTURE_COORD_ARRAY);
			check(turned && off && glGetError() == GL_NO_ERROR,
				"Building anti-tiling: a listed texture's repeats turn; SetAntiTile(0) draws exactly as before");
			check(jumps <= 2, "Building anti-tiling: plain stone holds still when the camera moves a hair at Tribes coordinates");
		}

		// Elevator (shape) batches: GL-lit base MODULATE plus the engine's DECAL haze layer on unit 1. The shape
		// program keeps fixed-function vertex lighting, so an engine texture matches stock; a swapped one gets relief.
		glfn.glActiveTexture(GL_TEXTURE7);
		glBindTexture(GL_TEXTURE_2D_ARRAY, reliefTex);
		glfn.glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, slope);
		glBindTexture(GL_TEXTURE_2D_ARRAY, keep7);
		const unsigned char opaque[4] = { 200, 100, 60, 255 }, hazeTexel[4] = { 10, 200, 30, 128 };
		glfn.glActiveTexture(GL_TEXTURE0);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, opaque);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		glfn.glActiveTexture(GL_TEXTURE1);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, hazeTexel);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
		const float diffuse[4] = { 0.8f, 0.6f, 0.4f, 1.0f }, black[4] = { 0, 0, 0, 1 }, dir[4] = { 0.3f, 0.2f, 1.0f, 0 },
			ambient[4] = { 0.1f, 0.1f, 0.1f, 1.0f };
		glLightfv(GL_LIGHT0, GL_DIFFUSE, diffuse);
		glLightfv(GL_LIGHT0, GL_SPECULAR, black);
		glLightfv(GL_LIGHT0, GL_POSITION, dir);
		glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
		glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
		glEnable(GL_COLOR_MATERIAL);
		glEnable(GL_LIGHT0);
		glEnable(GL_LIGHTING);
		glColor4f(0.9f, 0.8f, 0.7f, 1.0f);
		glNormal3f(0.0f, 0.0f, 1.0f);
		unsigned char refHazed[128 * 128 * 4] = {}, refBare[128 * 128 * 4] = {};
		glDrawArrays(GL_QUADS, 0, 4);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, refHazed);
		auto drawShape = [&](bool hazed) {
			const bool ok = beginStructureFog(surf, st, false, true, true, hazed);
			if (ok) { glDrawArrays(GL_QUADS, 0, 4); endStructureFog(st); }
			glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, px);
			return ok;
		};
		check(drawShape(true) && maxDiff(refHazed) <= 1, "Elevator shading: lit, hazed engine texture draws exactly as stock");
		glDisable(GL_TEXTURE_2D); // unit 1: a batch with no haze layer
		glDrawArrays(GL_QUADS, 0, 4);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, refBare);
		glfn.glActiveTexture(GL_TEXTURE0);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, swapped);
		glfn.glActiveTexture(GL_TEXTURE1);
		bool shaped = drawShape(false);
		for (int c = 0; c < 3 && shaped; ++c)
			shaped = abs((int)px[(64 * 128 + 32) * 4 + c] - (std::min)(255, (int)(refBare[(64 * 128 + 32) * 4 + c] * 1.5f))) <= 2;
		glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
		check(shaped && prog == 0 && glGetError() == GL_NO_ERROR,
			"Elevator shading: swapped texture lit x1.5 at full slope, program restored, GL_NO_ERROR");
		glDisable(GL_LIGHTING);
		glDisable(GL_LIGHT0);
		glDisable(GL_COLOR_MATERIAL);
		glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); // unit 1
		glfn.glActiveTexture(GL_TEXTURE0);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		gBldReliefTex = 0;
		glDeleteTextures(1, &reliefTex);
		glDeleteTextures(1, &keep7);

		glDisableClientState(GL_VERTEX_ARRAY);
		glfn.glActiveTexture(GL_TEXTURE1);
		glDisable(GL_TEXTURE_2D);
		glfn.glActiveTexture(GL_TEXTURE0);
		glDisable(GL_TEXTURE_2D);
		glDeleteTextures(3, tex);
	}

	// Haze bank: camera 10 m up looking along +X, with a 300 m ridge 450 m away, past a 300 m visibleDistance.
	// The bank must cover the horizon over the sky's depth and must not show the ridge.
	{
		std::vector<char> blk(0x40848, 0);
		float* h = (float*)(blk.data() + 0x18);
		for (int y = 0; y < 257; ++y)
			for (int x = 56; x < 59; ++x) h[y * 257 + x] = 300.0f; // camera is at square 0 of the middle tile
		const float camLocal = 256 * 8.0f;
		const float axes[16] = { 0, 0, -1, 0,  -1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 0, 1 }; // +X ahead, +Z up

		unsigned char p[128 * 128 * 4];
		auto hazy = [&](int col, int row) { // 0.5625 = tan(half fov); sky is (8,8,31)
			const int o = (row * 128 + col) * 4;
			return abs(p[o] - 8) + abs(p[o + 1] - 8) + abs(p[o + 2] - 31) > 60;
		};
		glViewport(0, 0, 128, 128);
		glMatrixMode(GL_PROJECTION);
		glPushMatrix();
		glLoadIdentity();
		glFrustum(-0.5625, 0.5625, -0.5625, 0.5625, 1.0, 300.0); // far plane at visibleDistance
		glMatrixMode(GL_MODELVIEW);
		glPushMatrix();
		glLoadMatrixf(axes);
		glTranslatef(-camLocal, -camLocal, -10.0f);

		GLint vao = 0, buf = 0;
		glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
		glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buf);
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LEQUAL);
		glDepthMask(GL_TRUE);
		glDisable(GL_BLEND);
		glDisable(GL_CULL_FACE);
		bool restored = false;
		auto draw = [&](float clearDepth, bool stockSky = false) {
			glClearColor(8 / 255.0f, 8 / 255.0f, 31 / 255.0f, 1.0f);
			glClearDepth(clearDepth);
			glDepthMask(GL_TRUE);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			glEnable(GL_SCISSOR_TEST);
			if (stockSky) { // green clouds above a flat band of the map's haze colour, like Raindance
				glScissor(0, 0, 128, 64);
				glClearColor(0.72f, 0.78f, 0.84f, 1.0f);
				glClear(GL_COLOR_BUFFER_BIT);
				glScissor(0, 64, 128, 64);
				glClearColor(0.40f, 0.70f, 0.50f, 1.0f);
				glClear(GL_COLOR_BUFFER_BIT);
			}
			// something inside the base, drawn before the bank
			glScissor(20, 20, 10, 10);
			glClearDepth(0.5);
			glClear(GL_DEPTH_BUFFER_BIT);
			glDisable(GL_SCISSOR_TEST);
			glDepthMask(GL_FALSE);
			gSkyBlitValid = gHasSkyAvg = false;
			captureSkySnapshot(0.0f);
			glfn.glActiveTexture(GL_TEXTURE6);
			glBindTexture(GL_TEXTURE_2D, gSkyTex);
			glfn.glUseProgram(gTerrainProg);
			glfn.glUniform1i(gLocMode, 5);
			glfn.glUniform1i(gLocHasSkyTex, 1);
			glfn.glUniform3f(gLocHazeColor, 0.72f, 0.78f, 0.84f);
			glfn.glUniform1f(gLocStockSky, gStockSky);
			glfn.glUniform1f(gLocSkyBlend, stockSky ? 0.85f : 0.05f); // keep the haze colour distinct from the dark sky
			glfn.glUniform1f(gLocSquareSize, 8.0f);
			glfn.glUniform1f(gLocHazeDist, 75.0f);
			glfn.glUniform1f(gLocVisDist, 300.0f);
			gMistEpoch = 0;
			prepareMist(blk.data(), 0.0f, 300.0f);
			gSceneValid = false;
			glfn.glBindVertexArray((GLuint)vao);
			glfn.glUseProgram(0);
			glfn.glActiveTexture(GL_TEXTURE1);
			drawMist();
			GLint prog = -1, unit = 0, boundVao = -1;
			glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
			glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &boundVao);
			restored = prog == 0 && unit == GL_TEXTURE1 && boundVao == vao && glIsEnabled(GL_DEPTH_TEST);
			glFinish();
			glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, p);
		};
		const float skyDepth = (1.0f - 1.0f / 280.0f) / (1.0f - 1.0f / 300.0f); // the real sky is ~0.93 x 300 m away
		draw(skyDepth);
		check(hazy(4, 4) && hazy(64, 4) && hazy(64, 58) && hazy(124, 58), "Haze bank: covers the sky below the horizon");
		check(!hazy(25, 25), "Haze bank: never covers something nearer, like an object inside a base");
		float depth = 0.0f;
		glReadPixels(64, 58, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
		check(fabsf(depth - skyDepth) < 1e-5f, "Haze bank: depth untouched");
		const std::vector<unsigned char> ahead(p, p + sizeof(p));
		for (int y = 0; y < 257; ++y)
			for (int x = 56; x < 59; ++x) std::swap(h[y * 257 + x], h[y * 257 + x + 140]); // now behind the camera
		draw(skyDepth);
		check(memcmp(ahead.data(), p, sizeof(p)) == 0, "Haze bank: gives away no hill past visibleDistance");
		check(gSceneValid, "Haze bank: scene snapshot taken");
		check(restored, "Haze bank: GL state restored");
		float prevHaze[3];
		memcpy(prevHaze, gFrameStockHaze, sizeof(prevHaze));
		const float mapHaze[3] = { 0.72f, 0.78f, 0.84f };
		memcpy(gFrameStockHaze, mapHaze, sizeof(mapHaze));
		draw(skyDepth, true);
		const unsigned char* c = p + (58 * 128 + 64) * 4;
		printf("  bank over a stock sky: (%u,%u,%u), map haze (184,199,214)\n", c[0], c[1], c[2]);
		check(abs(c[0] - 184) <= 2 && abs(c[1] - 199) <= 2 && abs(c[2] - 214) <= 2,
			"Haze bank: over a stock sky it is the map's haze colour, not the clouds'");
		glClearColor(0.40f, 0.70f, 0.50f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		for (int i = 0; i < 6; ++i) { gSkyBlitValid = false; gSkyPboTimerInit = false; captureSkySnapshot(0.95f); }
		check(gStockSky == 1.0f, "Haze bank: looking up keeps the colour");
		for (int i = 0; i < 40; ++i) { gSkyBlitValid = false; gSkyPboTimerInit = false; captureSkySnapshot(0.0f); }
		check(gStockSky < 0.01f, "Haze bank: a custom sky below the horizon is followed instead");
		gStockSky = 0.0f;
		memcpy(gFrameStockHaze, prevHaze, sizeof(prevHaze));
		gMistDist = 0.0f;
		check(glGetError() == GL_NO_ERROR, "Haze bank: GL_NO_ERROR");

		glClearDepth(1.0);
		glDepthMask(GL_TRUE);
		glfn.glUseProgram(0);
		glfn.glBindVertexArray((GLuint)vao);
		glfn.glBindBuffer(GL_ARRAY_BUFFER, (GLuint)buf);
		glPopMatrix();
		glMatrixMode(GL_PROJECTION);
		glPopMatrix();
		glMatrixMode(GL_MODELVIEW);
	}

	// Texture census: writes a known texture's pixels and restores unit 0's binding.
	{
		GLuint tex = 0, keep = 0;
		glGenTextures(1, &tex);
		glGenTextures(1, &keep);
		const unsigned char rgba[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 128, 10, 20, 30, 40 };
		glfn.glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, tex);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
		glBindTexture(GL_TEXTURE_2D, keep);
		char tmp[MAX_PATH];
		GetTempPathA(MAX_PATH, tmp);
		const std::string dir = std::string(tmp) + "tt_census_test";
		const int n = dumpTextures(dir);
		GLint bound = 0;
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
		unsigned char got[18 + 16] = {};
		FILE* f = NULL;
		if (fopen_s(&f, (dir + "\\" + std::to_string(tex) + ".tga").c_str(), "rb") == 0 && f) {
			fread(got, 1, sizeof(got), f);
			fclose(f);
		}
		// TGA stores BGRA, bottom row first, as GL does.
		const bool same = got[12] == 2 && got[14] == 2 && got[16] == 32 && got[18] == 0 && got[19] == 0 &&
			got[20] == 255 && got[21] == 255 && got[18 + 8] == 255 && got[18 + 11] == 128 && got[18 + 12] == 30 &&
			got[18 + 15] == 40;
		check(n >= 1 && same && bound == (GLint)keep && glGetError() == GL_NO_ERROR,
			"Texture census: pixels written as TGA, unit 0 binding restored, GL_NO_ERROR");
		glDeleteTextures(1, &tex);
		glDeleteTextures(1, &keep);
	}

	// Building remaster: a fake engine texture cache holds an 8x8 "building" texture (4 levels) and a look-alike.
	// The tick swaps only the building texture, colour-scaled to the engine's level 0; Mode 0 puts every level back
	// byte for byte; after a cache flush (generation bump) the restore writes nothing.
	{
		check(ensureGLReady(), "Buildings: GL ready");
		auto pattern = [](int x, int y, int c, int seed) {
			return (unsigned char)(20 + ((x * 37 + y * 91 + c * 13 + seed * 57) % 100));
		};
		GLuint tex = 0, other = 0, keep = 0;
		glGenTextures(1, &tex);
		glGenTextures(1, &other);
		glGenTextures(1, &keep);
		std::vector<std::vector<unsigned char>> orig;
		for (int level = 0, s = 8; s >= 1; ++level, s /= 2) {
			orig.emplace_back((size_t)s * s * 4);
			for (int y = 0; y < s; ++y)
				for (int x = 0; x < s; ++x)
					for (int c = 0; c < 4; ++c) orig.back()[((size_t)y * s + x) * 4 + c] = c == 3 ? 255 : pattern(x, y, c, level);
		}
		glfn.glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, tex);
		for (int level = 0, s = 8; s >= 1; ++level, s /= 2)
			glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, orig[level].data());
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
		std::vector<unsigned char> look(8 * 8 * 4, 255);
		for (int i = 0; i < 64; ++i)
			for (int c = 0; c < 3; ++c) look[i * 4 + c] = pattern(i % 8, i / 8, c, 5) ^ (unsigned char)(i * 29);
		glBindTexture(GL_TEXTURE_2D, other);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, look.data());
		glBindTexture(GL_TEXTURE_2D, keep);
		glfn.glActiveTexture(GL_TEXTURE2);

		// Master: 32x32, each 4x4 block twice as bright as the original's pixel, so the colour fit halves it.
		std::vector<unsigned char> mas(32 * 32 * 4);
		for (int y = 0; y < 32; ++y)
			for (int x = 0; x < 32; ++x)
				for (int c = 0; c < 4; ++c)
					mas[((size_t)y * 32 + x) * 4 + c] = c == 3 ? 255 : (unsigned char)(2 * orig[0][((size_t)(y / 4) * 8 + x / 4) * 4 + c]);
		BldMaster m;
		check(makeBuildingMaster("ext_test", orig[0].data(), 8, 8, mas.data(), 32, 32, m) && m.mips.size() == 6,
			"Buildings: master built with a 32x32..1x1 mip chain");

		char cache[0x20] = {};
		GLuint names[2] = { other, tex };
		*(int*)(cache + 0x08) = 2;
		*(int*)(cache + 0x0c) = 2;
		*(GLuint**)(cache + 0x18) = names;
		static char surface[0x2e8] = {};
		*(char**)(surface + 0x2e4) = cache;
		volatile int generation = 7;
		const int prevMode = gMode;
		gTexGeneration = &generation;
		gBldSupported = true;
		gBldEnabled = true;
		gBldLoaded = true;
		gBldMasters.assign(1, m);
		gBldSurface = surface;
		gMode = 5;

		auto levelOf = [](GLuint t, int level, int& w) {
			glfn.glActiveTexture(GL_TEXTURE0);
			GLint prev = 0;
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
			glBindTexture(GL_TEXTURE_2D, t);
			w = 0;
			glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &w);
			std::vector<unsigned char> px((size_t)(w > 0 ? w * w : 0) * 4);
			if (w > 0) glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
			glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
			glfn.glActiveTexture(GL_TEXTURE2);
			return px;
		};
		auto unitsKept = [&]() {
			GLint active = 0, bound = 0;
			glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
			glfn.glActiveTexture(GL_TEXTURE0);
			glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
			glfn.glActiveTexture((GLenum)active);
			return active == GL_TEXTURE2 && bound == (GLint)keep;
		};

		tickBuildings();
		int w = 0, wo = 0;
		const std::vector<unsigned char> l2 = levelOf(tex, 2, w); // 8x8 level of the swapped 32x32
		levelOf(other, 0, wo);
		int maxDiff = 0;
		for (size_t i = 0; i < l2.size() && w == 8; ++i) maxDiff = (std::max)(maxDiff, abs((int)l2[i] - (int)orig[0][i]));
		levelOf(tex, 0, w);
		check(gBldSwaps.size() == 1 && w == 32 && wo == 8 && maxDiff <= 1 && unitsKept() && glGetError() == GL_NO_ERROR,
			"Buildings: only the matching texture swapped, colour-scaled to the engine's, units restored");

		GLint minFilter = 0;
		gMode = 0;
		tickBuildings();
		bool exact = true;
		for (int level = 0; level < 4; ++level) exact = exact && levelOf(tex, level, w) == orig[level];
		levelOf(tex, 4, w);
		const int extra = w;
		glfn.glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, tex);
		glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minFilter);
		glBindTexture(GL_TEXTURE_2D, keep);
		glfn.glActiveTexture(GL_TEXTURE2);
		check(exact && extra == 0 && minFilter == GL_LINEAR_MIPMAP_NEAREST && gBldSwaps.empty() && unitsKept() &&
			glGetError() == GL_NO_ERROR, "Buildings: Mode 0 restores every level byte for byte, the filter and the units");

		gMode = 5;
		tickBuildings();
		const size_t swapped = gBldSwaps.size();
		generation = 8; // the engine flushed its cache: these names are no longer ours
		gMode = 0;
		tickBuildings();
		levelOf(tex, 0, w);
		check(swapped == 1 && w == 32 && gBldSwaps.empty() && glGetError() == GL_NO_ERROR,
			"Buildings: after a cache flush the restore writes nothing");

		// A second copy of the texture that the master's first reference does not match (Broadside's bright
		// cold_32b): stock until the copy is added as an extra reference, then swapped.
		{
			GLuint copy = 0;
			glGenTextures(1, &copy);
			glfn.glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, copy);
			for (int level = 0, s = 8; s >= 1; ++level, s /= 2)
				glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, orig[level].data());
			glBindTexture(GL_TEXTURE_2D, keep);
			glfn.glActiveTexture(GL_TEXTURE2);
			BldMaster m2;
			const bool built = makeBuildingMaster("ext_test2", look.data(), 8, 8, mas.data(), 32, 32, m2);
			names[0] = copy;
			*(int*)(cache + 0x08) = 1;
			gBldMasters.assign(1, m2);
			gMode = 5;
			generation = 9;
			tickBuildings();
			const size_t without = gBldSwaps.size();
			const bool added = addBuildingRef(gBldMasters[0], orig[0].data(), 8, 8) &&
				!addBuildingRef(gBldMasters[0], orig[1].data(), 4, 4);
			generation = 10;
			tickBuildings();
			levelOf(copy, 0, w);
			check(built && without == 0 && added && gBldSwaps.size() == 1 && w == 32 && unitsKept() &&
				glGetError() == GL_NO_ERROR, "Buildings: a copy matching only an extra reference is swapped");
			gMode = 0;
			tickBuildings();
			glDeleteTextures(1, &copy);
		}

		// Only the reference is loaded: the first match queues the master's decode, the swap follows when the worker
		// has it, and the decoded master is freed once no swap uses it and the budget is passed.
		{
			char dir[MAX_PATH];
			GetTempPathA(MAX_PATH, dir);
			const std::string bldDir = std::string(dir) + "tt_smoke_bld";
			CreateDirectoryA(bldDir.c_str(), NULL);
			{ // the master as a 24-bit BMP: WIC goes by the content, not the .png name
				std::vector<unsigned char> bmp(54 + 32 * 32 * 3, 0);
				bmp[0] = 'B'; bmp[1] = 'M';
				*(uint32_t*)&bmp[2] = (uint32_t)bmp.size();
				*(uint32_t*)&bmp[10] = 54;
				*(uint32_t*)&bmp[14] = 40;
				*(int32_t*)&bmp[18] = 32;
				*(int32_t*)&bmp[22] = -32; // top-down
				*(uint16_t*)&bmp[26] = 1;
				*(uint16_t*)&bmp[28] = 24;
				for (int i = 0; i < 32 * 32; ++i)
					for (int c = 0; c < 3; ++c) bmp[54 + i * 3 + c] = mas[i * 4 + 2 - c];
				FILE* f = NULL;
				if (!fopen_s(&f, (bldDir + "\\ext_lazy.png").c_str(), "wb") && f) {
					fwrite(bmp.data(), 1, bmp.size(), f);
					fclose(f);
				}
			}
			GLuint lazy = 0;
			glGenTextures(1, &lazy);
			glfn.glActiveTexture(GL_TEXTURE0);
			glBindTexture(GL_TEXTURE_2D, lazy);
			for (int level = 0, s = 8; s >= 1; ++level, s /= 2)
				glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, s, s, 0, GL_RGBA, GL_UNSIGNED_BYTE, orig[level].data());
			glBindTexture(GL_TEXTURE_2D, keep);
			glfn.glActiveTexture(GL_TEXTURE2);
			BldMaster r;
			const bool refOnly = makeBuildingRef("ext_lazy", orig[0].data(), 8, 8, r) && r.mips.empty();
			gBldMasters.assign(1, r);
			gBldDir = bldDir;
			names[0] = lazy;
			*(int*)(cache + 0x08) = 1;
			generation = 11;
			gMode = 5;
			tickBuildings();
			const bool queued = gBldSwaps.empty() && gBldPending.size() == 1 && gBldMasters[0].requested;
			for (int i = 0; i < 400 && gBldSwaps.empty(); ++i) {
				Sleep(5);
				tickBuildings();
			}
			levelOf(lazy, 0, w);
			check(refOnly && queued && gBldSwaps.size() == 1 && w == 32 && gBldPending.empty() && gBldMasters[0].layer >= 0 &&
				unitsKept() && glGetError() == GL_NO_ERROR, "Buildings: an undecoded master is decoded on demand, then swapped");

			const size_t budget = gBldBudget;
			gBldBudget = 0;
			evictBuildingMasters();
			const bool keptInUse = !gBldMasters[0].mips.empty();
			gMode = 0;
			tickBuildings(); // restores: no swap uses it any more
			evictBuildingMasters();
			check(keptInUse && gBldMasters[0].mips.empty() && gBldMasters[0].layer < 0 && !gBldFreeLayers.empty(),
				"Buildings: a decoded master is freed over budget only when no swap uses it");
			gBldBudget = budget;
			glDeleteTextures(1, &lazy);
			DeleteFileA((bldDir + "\\ext_lazy.png").c_str());
			RemoveDirectoryA(bldDir.c_str());
		}

		gMode = prevMode;
		gBldSurface = NULL;
		gBldSupported = false;
		gBldMasters.clear();
		gTexGeneration = (const volatile int*)0x006c7354;
		glfn.glActiveTexture(GL_TEXTURE0);
		glDeleteTextures(1, &tex);
		glDeleteTextures(1, &other);
		glDeleteTextures(1, &keep);
	}

	// FXAA: a shallow black/white edge drawn without anti-aliasing gets intermediate pixels along it; flat areas
	// and every GL state the pass touches stay as they were.
	{
		glfn.glUseProgram(0);
		glfn.glBindVertexArray(0);
		glViewport(0, 0, 128, 128);
		glMatrixMode(GL_PROJECTION); glLoadIdentity();
		glMatrixMode(GL_MODELVIEW); glLoadIdentity();
		glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_TEXTURE_2D); glDisable(GL_SCISSOR_TEST);
		glDisable(GL_LIGHTING); glDisable(GL_FOG); glDisable(GL_ALPHA_TEST); glDisable(GL_CULL_FACE);
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glColor3f(1.0f, 1.0f, 1.0f);
		glBegin(GL_QUADS); // white below a line rising 0.3 across the width: long stair-steps
		glVertex2f(-1.0f, -1.0f); glVertex2f(1.0f, -1.0f); glVertex2f(1.0f, 0.13f); glVertex2f(-1.0f, -0.17f);
		glEnd();
		static uint8_t before[128 * 128 * 4], after[128 * 128 * 4];
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, before);
		auto mids = [](const uint8_t* px) {
			int n = 0;
			for (int i = 0; i < 128 * 128; ++i) n += px[i * 4] > 8 && px[i * 4] < 247;
			return n;
		};

		// Sentinel state the pass must restore.
		const GLuint sentinel = 0x5454FFF0u;
		glfn.glActiveTexture(GL_TEXTURE7);
		glBindTexture(GL_TEXTURE_2D, sentinel);
		const uint8_t one[4] = { 1, 2, 3, 4 };
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, one);
		glfn.glActiveTexture(GL_TEXTURE3);
		glEnable(GL_BLEND); glEnable(GL_DEPTH_TEST); glEnable(GL_SCISSOR_TEST);
		glScissor(0, 0, 128, 128);
		glDepthMask(GL_TRUE);
		glfn.glUseProgram(gTerrainProg);
		while (glGetError() != GL_NO_ERROR) {}

		const float sharpenWas = gSharpen;
		gSharpen = 0.0f; // FXAA alone here; sharpening has its own check below
		applyFxaa(0, 0, 128, 128);
		gSharpen = sharpenWas;
		const GLenum err = glGetError();
		GLint prog = 0, act = 0, tex7 = 0, vp[4] = {}, depthMask = 0;
		glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
		glGetIntegerv(GL_ACTIVE_TEXTURE, &act);
		glGetIntegerv(GL_VIEWPORT, vp);
		glGetIntegerv(GL_DEPTH_WRITEMASK, &depthMask);
		glfn.glActiveTexture(GL_TEXTURE7);
		glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex7);
		glfn.glActiveTexture(GL_TEXTURE0);
		const bool enables = glIsEnabled(GL_BLEND) && glIsEnabled(GL_DEPTH_TEST) && glIsEnabled(GL_SCISSOR_TEST);
		glfn.glUseProgram(0);
		glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, after);

		printf("  FXAA edge pixels between black and white: before %d, after %d\n", mids(before), mids(after));
		check(gFxaaProg != 0 && err == GL_NO_ERROR, "FXAA: shader builds and the pass raises no GL error");
		check(mids(before) == 0 && mids(after) >= 64,
			"FXAA: the aliased edge gains intermediate pixels (none before)");
		check(after[(2 * 128 + 2) * 4] == 255 && after[(125 * 128 + 125) * 4] == 0 &&
			after[(2 * 128 + 125) * 4] == 255 && after[(125 * 128 + 2) * 4] == 0,
			"FXAA: flat areas away from the edge are unchanged");
		check(prog == (GLint)gTerrainProg && act == GL_TEXTURE3 && tex7 == (GLint)sentinel && enables && depthMask &&
			vp[0] == 0 && vp[2] == 128 && vp[3] == 128, "FXAA: program, texture unit, binding, enables and viewport restored");
		glDeleteTextures(1, &sentinel);

		// Sharpening: a faint one-pixel line (153 on 128) gains contrast on both sides; flat grey stays exact; strength 0
		// draws nothing. Then FXAA and sharpening together keep the edge's intermediate pixels and restore state.
		const bool fxaaWas = gFxaa;
		static uint8_t line[128 * 128 * 4];
		auto drawLine = [&]() {
			glClearColor(128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			glEnable(GL_SCISSOR_TEST);
			glScissor(64, 0, 1, 128);
			glClearColor(153.0f / 255.0f, 153.0f / 255.0f, 153.0f / 255.0f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			glDisable(GL_SCISSOR_TEST);
		};
		gFxaa = false;
		gSharpen = 0.0f;
		drawLine();
		applyFxaa(0, 0, 128, 128);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, line);
		const int offLine = line[(64 * 128 + 64) * 4], offSide = line[(64 * 128 + 63) * 4];
		gSharpen = 0.5f;
		drawLine();
		applyFxaa(0, 0, 128, 128);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, line);
		const int onLine = line[(64 * 128 + 64) * 4], onLeft = line[(64 * 128 + 63) * 4], onRight = line[(64 * 128 + 65) * 4];
		const int onFlat = line[(64 * 128 + 20) * 4];
		printf("  sharpen 0.5: line %d (off %d), sides %d/%d (off %d), flat %d\n", onLine, offLine, onLeft, onRight, offSide, onFlat);
		check(offLine == 153 && offSide == 128 && onLine >= 160 && onLeft <= 124 && onRight <= 124 && onFlat == 128 &&
			glGetError() == GL_NO_ERROR, "Sharpen: faint detail gains contrast, flat areas exact, strength 0 unchanged");

		gFxaa = true;
		gSharpen = 0.3f;
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		glColor3f(1.0f, 1.0f, 1.0f);
		glBegin(GL_QUADS);
		glVertex2f(-1.0f, -1.0f); glVertex2f(1.0f, -1.0f); glVertex2f(1.0f, 0.13f); glVertex2f(-1.0f, -0.17f);
		glEnd();
		glfn.glActiveTexture(GL_TEXTURE3);
		glfn.glUseProgram(gTerrainProg);
		applyFxaa(0, 0, 128, 128);
		GLint prog2 = 0, act2 = 0;
		glGetIntegerv(GL_CURRENT_PROGRAM, &prog2);
		glGetIntegerv(GL_ACTIVE_TEXTURE, &act2);
		glfn.glUseProgram(0);
		glfn.glActiveTexture(GL_TEXTURE0);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, after);
		printf("  FXAA + sharpen 0.3: edge pixels between black and white %d\n", mids(after));
		check(gSharpProg != 0 && mids(after) >= 64 && after[(2 * 128 + 2) * 4] == 255 && after[(125 * 128 + 125) * 4] == 0 &&
			prog2 == (GLint)gTerrainProg && act2 == GL_TEXTURE3 && glGetError() == GL_NO_ERROR,
			"FXAA + sharpen: the edge stays smoothed, flat areas exact, program and texture unit restored");

		// Bloom: a 4x4 glow patch (alpha 0, the building shader's mark) on grey spills its colour onto the grey around it.
		// A shape-like patch written with alpha 0.82 and a translucent quad blended over the grey (alpha 0.75) add
		// nothing; far grey stays exact; moving the patch by a pixel keeps the spilled light's total.
		const float bloomWas = gBloom;
		gFxaa = false;
		gSharpen = 0.0f;
		static uint8_t bl[128 * 128 * 4];
		GLint fieldSrcA = 0, fieldDstA = 0;
		uint8_t fieldPre[4] = {};
		auto bloomScene = [&](int gx) {
			auto rect = [](int x, int y, int w, int h, float r, float g, float b, float a) {
				glEnable(GL_SCISSOR_TEST);
				glScissor(x, y, w, h);
				glClearColor(r, g, b, a);
				glClear(GL_COLOR_BUFFER_BIT);
				glDisable(GL_SCISSOR_TEST);
			};
			rect(0, 0, 128, 128, 128.0f / 255.0f, 128.0f / 255.0f, 128.0f / 255.0f, 1.0f);
			rect(gx, 64, 4, 4, 0.1f, 0.4f, 1.0f, 0.0f);
			rect(100, 100, 8, 8, 0.9f, 0.9f, 0.9f, 0.82f);
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			glColor4f(1.0f, 1.0f, 1.0f, 0.5f);
			glBegin(GL_QUADS); // pixels 100..119 x 20..39
			glVertex2f(100.0f / 64.0f - 1.0f, 20.0f / 64.0f - 1.0f); glVertex2f(120.0f / 64.0f - 1.0f, 20.0f / 64.0f - 1.0f);
			glVertex2f(120.0f / 64.0f - 1.0f, 40.0f / 64.0f - 1.0f); glVertex2f(100.0f / 64.0f - 1.0f, 40.0f / 64.0f - 1.0f);
			glEnd();
			// A force field: translucent like the quad above, but marked while it draws (pixels 20..39 x 90..109).
			FieldMarkState fm;
			const bool marked = beginFieldMark(fm);
			glColor4f(1.0f, 0.8f, 0.2f, 0.5f);
			glBegin(GL_QUADS);
			glVertex2f(20.0f / 64.0f - 1.0f, 90.0f / 64.0f - 1.0f); glVertex2f(40.0f / 64.0f - 1.0f, 90.0f / 64.0f - 1.0f);
			glVertex2f(40.0f / 64.0f - 1.0f, 110.0f / 64.0f - 1.0f); glVertex2f(20.0f / 64.0f - 1.0f, 110.0f / 64.0f - 1.0f);
			glEnd();
			if (marked) endFieldMark(fm);
			glGetIntegerv(GL_BLEND_SRC_ALPHA, &fieldSrcA);
			glGetIntegerv(GL_BLEND_DST_ALPHA, &fieldDstA);
			glReadPixels(30, 100, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, fieldPre);
			glDisable(GL_BLEND);
			glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
		};
		auto greenSum = [](const uint8_t* p) { long s = 0; for (int i = 0; i < 128 * 128; ++i) s += p[i * 4 + 1]; return s; };
		gBloom = 0.0f;
		bloomScene(40);
		const uint8_t fieldStock[4] = { fieldPre[0], fieldPre[1], fieldPre[2], fieldPre[3] };
		applyFxaa(0, 0, 128, 128);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, line);
		gBloom = 1.0f;
		bloomScene(40);
		const bool fieldRestored = fieldSrcA == GL_SRC_ALPHA && fieldDstA == GL_ONE_MINUS_SRC_ALPHA;
		const uint8_t fieldMarked[4] = { fieldPre[0], fieldPre[1], fieldPre[2], fieldPre[3] };
		applyFxaa(0, 0, 128, 128);
		GLint drawFbo = -1;
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, bl);
		auto at = [](const uint8_t* p, int x, int y, int c) { return (int)p[(y * 128 + x) * 4 + c]; };
		const int nearOff = at(line, 47, 65, 2), nearOn = at(bl, 47, 65, 2);
		const int shapeNear = at(bl, 104, 98, 0), shapeIn = at(bl, 104, 104, 0), blendIn = at(bl, 110, 30, 0);
		const int blendOff = at(line, 110, 30, 0), farOn = at(bl, 10, 10, 0);
		const long spill40 = greenSum(bl) - greenSum(line);
		bloomScene(41);
		applyFxaa(0, 0, 128, 128);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, bl);
		gBloom = 0.0f;
		bloomScene(41);
		applyFxaa(0, 0, 128, 128);
		glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, line);
		const long spill41 = greenSum(bl) - greenSum(line);
		const int shapeOff = at(line, 104, 104, 0);
		const int fieldNearOff = at(line, 43, 100, 0), fieldNearOn = at(bl, 43, 100, 0);
		printf("  force field: pixel before the post pass %d,%d,%d alpha %d (unmarked %d,%d,%d alpha %d); 3 px outside "
			"%d (off %d); blend factors restored %d\n", fieldMarked[0], fieldMarked[1], fieldMarked[2], fieldMarked[3],
			fieldStock[0], fieldStock[1], fieldStock[2], fieldStock[3], fieldNearOn, fieldNearOff, fieldRestored);
		check(fieldMarked[3] == 0 && fieldStock[3] >= 180 && memcmp(fieldMarked, fieldStock, 3) == 0 &&
			fieldNearOn >= fieldNearOff + 8 && fieldRestored,
			"Force field: its draw marks alpha with its colour unchanged, spills light around it, blend factors restored");
		printf("  bloom 1: blue 4 px from the glow %d (off %d); shape patch %d, next to it %d; blended quad %d (off %d); "
			"far %d; spilled green %ld, moved a pixel %ld\n", nearOn, nearOff, shapeIn, shapeNear, blendIn, blendOff, farOn,
			spill40, spill41);
		check(nearOn >= nearOff + 8 && shapeNear == 128 && shapeIn == shapeOff && blendIn == blendOff && farOn == 128 &&
			spill40 > 0 && labs(spill41 - spill40) * 20 <= spill40 && drawFbo == 0 && glGetError() == GL_NO_ERROR,
			"Bloom: only marked glow spills, smoothly as it moves; shapes and translucent draws add nothing; draw FBO restored");
		gBloom = bloomWas;
		gFxaa = fxaaWas;
		gSharpen = sharpenWas;
	}

	// Terrain drop: ground rising through a building floor as at the Raindance bridge's south end (measured from the map:
	// up to 14 cm over a shallow patch), drawn the way 1.40 draws them (camera matrix loaded, terrain in grid coordinates
	// under a large transform, floor in local coordinates under its own; terrain first, both LEQUAL). The ground is a
	// ridge 14 cm above the floor along one grid line, falling to 14 cm below it one square away, its heights moving up to
	// 5 mm a frame as 1.40's level of detail moves them, while the view turns 0.02 degrees a frame at about the game's
	// pixel size. The old 1 cm drop still lets it through; the default never does. Matrices are restored after.
	{
		if (glfn.glUseProgram) glfn.glUseProgram(0);
		for (int u = 7; u >= 0; --u) { glfn.glActiveTexture(GL_TEXTURE0 + u); glDisable(GL_TEXTURE_2D); }
		glDisable(GL_BLEND); glDisable(GL_LIGHTING); glDisable(GL_FOG); glDisable(GL_CULL_FACE); glDisable(GL_ALPHA_TEST);
		glDisable(GL_POLYGON_OFFSET_FILL);
		glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_TRUE);
		glViewport(0, 0, 128, 128);
		const double eyeXY[2] = { -256.5011, 266.5118 }, ground = 69.85; // camera from the Raindance log, 1.81 m up
		const float terrainMat[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2700, -2700, 0, 1 }; // grid = world + 2700
		const float objMat[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -250.25f, 262.75f, 60.0f, 1 };
		std::vector<uint8_t> img(128 * 128 * 4);
		// Pixels of ground showing through the floor: per frame at most, and how many change from frame to frame.
		auto shows = [&](double dist, double height, float dropBy, int& changed) {
			gTerrainDrop = dropBy;
			const double eye[3] = { eyeXY[0], eyeXY[1], ground + height };
			std::vector<uint8_t> last;
			int worst = 0;
			changed = 0;
			for (int f = 0; f < 30; ++f) {
				const double yaw = (40.0 + 0.02 * f) * 3.14159265358979 / 180.0;
				const double tx = eye[0] + dist * cos(yaw), ty = eye[1] + dist * sin(yaw);
				double fw[3] = { tx - eye[0], ty - eye[1], ground - eye[2] };
				const double fl = sqrt(fw[0] * fw[0] + fw[1] * fw[1] + fw[2] * fw[2]);
				for (double& c : fw) c /= fl;
				double rt[3] = { fw[1], -fw[0], 0 }; // forward x up(0,0,1)
				const double rl = sqrt(rt[0] * rt[0] + rt[1] * rt[1]);
				rt[0] /= rl; rt[1] /= rl;
				const double up[3] = { rt[1] * fw[2] - rt[2] * fw[1], rt[2] * fw[0] - rt[0] * fw[2], rt[0] * fw[1] - rt[1] * fw[0] };
				float view[16] = {};
				for (int i = 0; i < 3; ++i) { view[i * 4 + 0] = (float)rt[i]; view[i * 4 + 1] = (float)up[i]; view[i * 4 + 2] = (float)-fw[i]; }
				view[12] = (float)-(rt[0] * eye[0] + rt[1] * eye[1] + rt[2] * eye[2]);
				view[13] = (float)-(up[0] * eye[0] + up[1] * eye[1] + up[2] * eye[2]);
				view[14] = (float)(fw[0] * eye[0] + fw[1] * eye[1] + fw[2] * eye[2]);
				view[15] = 1.0f;
				glMatrixMode(GL_PROJECTION);
				glLoadIdentity();
				const double w = 0.1 * tan(3.0 * 3.14159265358979 / 180.0); // 6 degrees over 128 px: 1920 px over 90
				glFrustum(-w, w, -w, w, 0.1, 1273.03);
				glMatrixMode(GL_MODELVIEW);
				glLoadMatrixf(view);
				glClearColor(0, 0, 0, 1);
				glClearDepth(1.0);
				glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
				{
					TerrainDrop drop(true);
					glPushMatrix();
					glMultMatrixf(terrainMat);
					glColor3ub(255, 0, 0);
					const float gx = (float)(floor((tx + 2700.0) / 8.0) * 8.0), gy = (float)(floor((ty + 2700.0) / 8.0) * 8.0);
					glBegin(GL_TRIANGLES);
					// Ridge along the target's grid line: +14 cm there, -14 cm one square away, moving up to 5 mm a frame.
					auto hz = [&](int i, int j) {
						return (float)(ground + (i == 0 ? 0.14 : -0.14 * abs(i)) + 0.005 * sin(f * 1.7 + i * 0.3 + j * 0.7));
					};
					for (int i = -50; i < 50; ++i)
						for (int j = -50; j < 50; ++j) {
							const float x0 = gx + 8.0f * i, y0 = gy + 8.0f * j, x1 = x0 + 8.0f, y1 = y0 + 8.0f;
							const float z00 = hz(i, j), z10 = hz(i + 1, j), z11 = hz(i + 1, j + 1), z01 = hz(i, j + 1);
							glVertex3f(x0, y0, z00); glVertex3f(x1, y0, z10); glVertex3f(x1, y1, z11);
							glVertex3f(x0, y0, z00); glVertex3f(x1, y1, z11); glVertex3f(x0, y1, z01);
						}
					glEnd();
					glPopMatrix();
				}
				glPushMatrix();
				glMultMatrixf(objMat);
				glColor3ub(0, 255, 0);
				const float lx = (float)(tx + 250.25), ly = (float)(ty - 262.75), lz = (float)(ground - 60.0);
				glBegin(GL_TRIANGLES);
				for (int i = -25; i < 25; ++i) // 16 m squares, the size of the bridge deck's own polygons
					for (int j = -25; j < 25; ++j) {
						// Each corner from its own index, so neighbouring squares share exact vertices and leave no cracks.
						const float x0 = lx + 16.0f * i, y0 = ly + 16.0f * j, x1 = lx + 16.0f * (i + 1), y1 = ly + 16.0f * (j + 1);
						glVertex3f(x0, y0, lz); glVertex3f(x1, y0, lz); glVertex3f(x1, y1, lz);
						glVertex3f(x0, y0, lz); glVertex3f(x1, y1, lz); glVertex3f(x0, y1, lz);
					}
				glEnd();
				glPopMatrix();
				glReadPixels(0, 0, 128, 128, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
				int red = 0;
				for (int i = 0; i < 128 * 128; ++i) red += img[i * 4] > 128;
				worst = (std::max)(worst, red);
				if (!last.empty())
					for (int i = 0; i < 128 * 128; ++i) changed += (img[i * 4] > 128) != (last[i * 4] > 128);
				last = img;
			}
			return worst;
		};
		// On foot at the bridge end, then flying high over it, out to the map's visible distance.
		const double views[][2] = { { 1, 1.81 }, { 3, 1.81 }, { 10, 1.81 }, { 40, 1.81 }, { 120, 1.81 },
			{ 150, 80 }, { 300, 80 }, { 450, 150 } };
		int oldShows = 0, dropShows = 0;
		printf("  ground 14 cm through a floor, pixels showing through (most in a frame / changes over 30 frames):\n");
		for (const auto& vw : views) {
			int c0 = 0, c1 = 0, c2 = 0;
			const int s0 = shows(vw[0], vw[1], 0.0f, c0), s1 = shows(vw[0], vw[1], 0.01f, c1),
				s2 = shows(vw[0], vw[1], kTerrainDropDefault, c2);
			printf("    %3.0f m away, %3.0f m up: stock %5d / %6d, 1 cm %5d / %5d, default %5d / %5d\n",
				vw[0], vw[1], s0, c0, s1, c1, s2, c2);
			oldShows += s1;
			dropShows += s2 + c2;
		}
		gTerrainDrop = kTerrainDropDefault;
		GLint mode = 0;
		glGetIntegerv(GL_MATRIX_MODE, &mode);
		GLfloat before[16], after[16], factor = -1, units = -1;
		glPolygonOffset(0.5f, 2.0f);
		glGetFloatv(GL_MODELVIEW_MATRIX, before);
		{ TerrainDrop drop(true); }
		glGetFloatv(GL_MODELVIEW_MATRIX, after);
		glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &factor);
		glGetFloatv(GL_POLYGON_OFFSET_UNITS, &units);
		const bool restored = memcmp(before, after, sizeof(before)) == 0 && mode == GL_MODELVIEW &&
			!glIsEnabled(GL_POLYGON_OFFSET_FILL) && factor == 0.5f && units == 2.0f && gTerrainUnitsNow == 0.0f;
		glPolygonOffset(0.0f, 0.0f);
		glMatrixMode(GL_PROJECTION); glLoadIdentity(); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
		check(oldShows > 0 && dropShows == 0 && restored && glGetError() == GL_NO_ERROR,
			"Terrain drop: ground 14 cm through a building floor shows through at 1 cm, never at the default");
	}

	// Verify M10: ensureGLReady detects destroyed GL objects even when HGLRC handle value is unchanged
	{
		GLuint oldProg = gTerrainProg;
		glfn.glDeleteProgram(oldProg);
		check(ensureGLReady() && gTerrainProg != 0 && glfn.glIsProgram(gTerrainProg),
			"ensureGLReady rebuilds GL resources when handle is reused after context recreation (M10)");
	}

	// Verify H05: gGlFailed latches failure for the current context without retrying
	{
		releaseGLResources();
		gLastContext = wglGetCurrentContext();
		gGlFailed = true;
		check(!ensureGLReady() && !gGlReady && gGlFailed,
			"ensureGLReady latches failed context without retrying every frame (H05)");
		gGlFailed = false;
		gLastContext = NULL;
	}

	releaseGLResources();
	wglMakeCurrent(NULL, NULL);
	wglDeleteContext(hglrc);
	ReleaseDC(hwnd, hdc);
	DestroyWindow(hwnd);
}

int main() {
	testLogic();
	testOpenGL();
	if (gFailures > 0) {
		fprintf(stderr, "FAILED (%d failures)\n", gFailures);
		return 1;
	}
	printf("ALL TANGERINETREES SMOKE TESTS PASSED\n");
	return 0;
}
