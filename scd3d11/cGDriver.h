/*
 *  SCD3D11 - a free Direct3D 11 driver for SimCity 4's SimGL interface
 *  Copyright (C) 2025  Nelson Gomez (nsgomez) <nelson@ngomez.me>
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation, under
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, see <https://www.gnu.org/licenses/>.
 */

#pragma once
#include <atomic>
#include <d3d11.h>
#include <dxgi.h>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>
#include <cRZUnknown.h>
#include "cIGZGDriver.h"
#include "BorderlessOutput.h"
#include "D3D11Conversions.h"
#include "FrameLimiter.h"
#include "GeometryCache.h"
#include "Settings.h"
#include "sGDMode.h"
#include "ViewportCull.h"
#include "ext/cIGZGAsyncSnapshotExtension.h"
#include "ext/cIGZGBufferRegionExtension.h"
#include "ext/cIGZGDriverLightingExtension.h"
#include "ext/cIGZGDriverVertexBufferExtension.h"
#include "ext/cIGZGSnapshotExtension.h"
#include <OptionsAPIScreen.h>

namespace nSCD3D11 {
	// Append-only vertex and index buffers for shadow casters whose geometry
	// does not change between passes: uploaded once, drawn from on every pass,
	// emptied and possibly grown when full. Counts are in vertices and indices.
	struct ShadowArena {
		Microsoft::WRL::ComPtr<ID3D11Buffer> vertices;
		Microsoft::WRL::ComPtr<ID3D11Buffer> indices;
		uint32_t vertexCapacity = 0;
		uint32_t indexCapacity = 0;
		uint32_t vertexCursor = 0;
		uint32_t indexCursor = 0;
		// Unique per rebuild and never 0 once built, so a placement taken from
		// an earlier arena - or before a device reset - is recognisably stale.
		uint64_t generation = 0;
	};

	// Why live shadows made SC4 redraw the whole static view. Bit i of a mask is cause i.
	enum LiveShadowRedrawCause : uint32_t {
		kRedrawUntrackedPartial, // a partial pass the world-space caster set could not follow
		kRedrawTerrainChanged,   // a partial pass saw a new terrain shadow map
		kRedrawCamera,           // zoom or rotation changed
		kRedrawTranslated,       // a scroll without ShadowRegistry
		kRedrawPaused,           // the LiveShadows cheat paused or resumed them
		kLiveShadowRedrawCauses
	};

	constexpr size_t MAX_BUFFER_REGIONS = sizeof(uint8_t) * 8U;
	constexpr size_t MAX_TEXTURE_UNITS = 2;
	// The most segments a geometry cache can have. VertexCacheSegments picks how many the vertex cache uses.
	constexpr size_t GEOMETRY_CACHE_SEGMENTS = 16;
	// Segment size of the terrain vertex stream, which has four. A terrain draw streams about 15 vertices.
	constexpr uint32_t TERRAIN_VERTEX_STREAM_BYTES = 2u * 1024u * 1024u;

	struct cGDriverTestAccess;

	// The shader's DriverConstants (b1), byte for byte.
	struct DriverConstants {
		float projection[16];
		uint32_t flags;
		uint32_t alphaFunction;
		float alphaReference;
		uint32_t enabledLights;
		float globalAmbient[4];
		float lightAmbient[8][4];
		float lightDiffuse[8][4];
		float lightSpecular[8][4];
		float lightPosition[8][4];
		float materialAmbient[4];
		float materialDiffuse[4];
		float materialSpecular[4];
		float materialEmission[4];
		float materialParameters[4];
		float textureMatrices[2][16];

		struct StageConstants {
			uint32_t modes[4];
			uint32_t parameters0[4];
			uint32_t parameters1[4];
		} stages[2];

		float fogColor[4];
		float fogParameters[4];
		float textureFactor[4];
	};

	// Setters mark the groups of DriverConstants they change, so a draw refreshes and compares only
	// those. Each group is one contiguous byte range of the struct, in order.
	enum ConstantGroup : uint32_t {
		CONSTANTS_PROJECTION = 1u << 0,
		// flags, alphaFunction, alphaReference and enabledLights.
		CONSTANTS_HEADER = 1u << 1,
		CONSTANTS_LIGHTS = 1u << 2,
		CONSTANTS_MATERIAL = 1u << 3,
		// Texture matrices and stage modes.
		CONSTANTS_STAGES = 1u << 4,
		CONSTANTS_FOG = 1u << 5,
		CONSTANTS_TEXTURE_FACTOR = 1u << 6,
	};
	constexpr uint32_t CONSTANT_GROUP_COUNT = 7;
	constexpr uint32_t CONSTANTS_ALL = (1u << CONSTANT_GROUP_COUNT) - 1;

	struct ConstantGroupRange {
		uint32_t offset;
		uint32_t size;
	};
	constexpr ConstantGroupRange ConstantGroupRanges[CONSTANT_GROUP_COUNT]{
		{offsetof(DriverConstants, projection), offsetof(DriverConstants, flags)},
		{offsetof(DriverConstants, flags), offsetof(DriverConstants, globalAmbient) - offsetof(DriverConstants, flags)},
		{offsetof(DriverConstants, globalAmbient),
		 offsetof(DriverConstants, materialAmbient) - offsetof(DriverConstants, globalAmbient)},
		{offsetof(DriverConstants, materialAmbient),
		 offsetof(DriverConstants, textureMatrices) - offsetof(DriverConstants, materialAmbient)},
		{offsetof(DriverConstants, textureMatrices),
		 offsetof(DriverConstants, fogColor) - offsetof(DriverConstants, textureMatrices)},
		{offsetof(DriverConstants, fogColor),
		 offsetof(DriverConstants, textureFactor) - offsetof(DriverConstants, fogColor)},
		{offsetof(DriverConstants, textureFactor), sizeof(DriverConstants) - offsetof(DriverConstants, textureFactor)},
	};
	static_assert(sizeof(DriverConstants) % 16 == 0, "constant buffers are whole float4 rows");

	class cGDriver final :
			public cIGZGDriver,
			public cIGZGBufferRegionExtension,
			public cIGZGDriverLightingExtension,
			public cIGZGDriverVertexBufferExtension,
			public cIGZGSnapshotExtension,
			public cIGZGAsyncSnapshotExtension,
			public cIOptionsAPIScreenDriver,
			public cRZUnknown {
		friend struct cGDriverTestAccess;

	private:
		enum class DriverError {
			OK = 0,
			OUT_OF_RANGE = 2,
			NOT_SUPPORTED = 3,
			CREATE_CONTEXT_FAIL = 6,
			INVALID_ENUM = 0x500,
			INVALID_VALUE = 0x501,

			FORCE_DWORD = 0x7FFFFFFF
		};

		enum SGLMatrixMode {
			MODEL_VIEW = 0,
			PROJECTION,
			TEXTURE,
			COLOR,

			NUM_MATRIX_MODES = COLOR + 1,
		};

		enum class PresentationMode : uint8_t {
			Windowed,
			ExclusiveFullscreen,
			BorderlessFullscreen,
		};

	private:
		struct BufferRegionResource {
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			int32_t type = 0;
		};

		unsigned int refCount;
		DriverError lastError;

#ifndef NDEBUG
		uint32_t dbgLastError;
#endif

		std::vector<sGDMode> videoModes;
		bool initialized;
		int videoModeCount;
		int currentVideoMode;
		std::string driverInfo;

		int windowWidth, windowHeight;
		int viewportX, viewportY, viewportWidth, viewportHeight;

		// We're not expecting to use a lot of buffer regions simultaneously, so we'll use an
		// 8-bit mask to indicate which regions are allocated and free.
		uint8_t bufferRegionFlags;
		BufferRegionResource bufferRegions[MAX_BUFFER_REGIONS];

	private:
		struct {
			// OpenGL
			bool bgraColor;
			bool stencilBuffer;
			bool multitexture;
			bool textureEnvCombine;
			bool fogCoord;
			bool textureCompression;
			bool nvTextureEnvCombine4;
			bool debugOutput;
			bool noError;

			// WGL
			bool bufferRegion;
			bool createContext;
			bool createContextNoError;
			bool createContextProfile;
			bool multisample;
			bool pixelFormat;
			bool swapControl;
		} supportedExtensions;

	private:
		struct TextureResource {
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
			DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
			uint32_t width = 0;
			uint32_t height = 0;
			uint32_t levels = 0;
			uint32_t uploadedMipLevels = 0;
			uint32_t internalFormat = 0;
		};

		struct TextureStageState {
			// Owned by samplerStates. Raw, so binding it on every draw never touches a reference count.
			ID3D11SamplerState *sampler = nullptr;
			uint8_t magFilter = 1;
			uint8_t minFilter = 6;
			uint8_t wrapU = 3;
			uint8_t wrapV = 3;
			uint8_t environmentMode = 1;
			uint8_t rgbMode = 1;
			uint8_t alphaMode = 1;
			uint8_t rgbScale = 0;
			uint8_t alphaScale = 0;
			uint8_t rgbParameters[3]{0x00, 0x01, 0x02};
			uint8_t alphaParameters[3]{0x00, 0x01, 0x02};
			uint32_t coordinateSource = 0;
			float matrix[16]{};
		};

		struct GeometryCacheEntry {
			uint8_t segment;
			uint32_t offset;
		};

		using GeometryCache = FlatGeometryCache<GeometryCacheEntry>;
		static_assert(sizeof(GeometryCache::Slot) == 32);

		struct GeometryCacheSegment {
			Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
			uint32_t capacity = 0;
			uint32_t cursor = 0;
			// The last frame that uploaded to or drew from it. 0 for a buffer nothing has used yet.
			uint64_t lastUseFrame = 0;
			std::vector<GeometryCacheKey> keys;
		};

		// One D3D11_QUERY_EVENT per recent frame, ended by Flush.
		struct FrameFence {
			Microsoft::WRL::ComPtr<ID3D11Query> query;
			uint64_t frame = 0;
		};

		// Terrain vertices are drawn once and never again, so they stream through a ring of their own. In
		// the geometry cache they would only evict models that are drawn again.
		struct StreamSegment {
			Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
			uint32_t cursor = 0;
			// The last frame that appended to it. 0 for a buffer nothing has used yet.
			uint64_t lastUseFrame = 0;
		};

		struct StreamRing {
			StreamSegment segments[4];
			uint8_t active = 0;
		};

		void *windowHandle;
		void *windowProcedure;
		bool showDriverWindow;
		bool recoveringDevice;
		bool deviceLost;
		uint32_t deviceRecoveryFailures;
		ULONGLONG nextDeviceRecovery;
		// Last observed swap chain state, so only changes are logged.
		HRESULT lastPresentResult = S_OK;
		BOOL lastFullscreenState = FALSE;
		// Exclusive fullscreen was refused at startup because another window was in front. Flush tries
		// again, no more than once a second, while the game is the foreground window.
		bool exclusiveFullscreenPending = false;
		ULONGLONG nextFullscreenAttempt = 0;
		bool presentationPaused = false;
		// ApplyScreen is restyling the window and the swap chain. Flush skips its frame until it is done.
		bool changingScreen = false;
		// Borderless: raise the window after the first frame it presents, so the taskbar drops behind it.
		bool raiseWindowAfterPresent = false;
		Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice;
		Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3dContext;
		Microsoft::WRL::ComPtr<IDXGISwapChain> swapChain;
		PresentationMode presentationMode;
		BorderlessOutput borderlessOutput;
		// Off with FlipModel=off.
		bool preferFlipModel;
		UINT swapChainFlags;
		// Tearing=on: the swap chain can show a frame at once with VSync=off, which a flip-model swap chain
		// only does with DXGI's tearing flags. Not in exclusive fullscreen, which needs no flag.
		bool allowTearing = false;
		FrameLimiter frameLimiter;
		// The refresh rate of the monitor the window is on, read again once a second. 0 when unknown.
		uint32_t screenRefreshHz = 0;
		ULONGLONG nextRefreshCheck = 0;
		// SC4 redraws only dirty rectangles and expects the back buffer to survive Present. DISCARD
		// swap chains give no such guarantee (exclusive fullscreen really flips), so the game renders
		// into this persistent texture, which is copied to swapChainBuffer right before each Present.
		Microsoft::WRL::ComPtr<ID3D11Texture2D> backBufferTexture;
		// CopyColorBuffer's staging texture, kept between reads. It only grows: a read uses its top-left corner.
		Microsoft::WRL::ComPtr<ID3D11Texture2D> snapshotStaging;
		UINT snapshotStagingWidth = 0, snapshotStagingHeight = 0;
		// One copy BeginCopy queued and EndCopy has not collected. Ticket 0 marks a free slot. The staging
		// texture stays with the slot and only grows, like snapshotStaging.
		struct AsyncSnapshot {
			Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
			UINT stagingWidth = 0, stagingHeight = 0;
			uint32_t ticket = 0;
			int32_t width = 0, height = 0;
		};
		AsyncSnapshot asyncSnapshots[4];
		uint32_t lastAsyncSnapshotTicket = 0;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> swapChainBuffer;
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> renderTargetView;
		// sRGB view of backBufferTexture, for ReShade techniques that write with SRGBWriteEnable.
		Microsoft::WRL::ComPtr<ID3D11RenderTargetView> renderTargetViewSrgb;
		Microsoft::WRL::ComPtr<ID3D11Texture2D> depthStencilTexture;
		Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depthStencilView;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> depthShaderView;
		// The stencil plane, created only with LiveShadows. While it exists, draws mark the pixels of
		// prerendered models in kPaintedStencilBit (see ApplyRenderStates).
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> stencilShaderView;
		static constexpr uint8_t kPaintedStencilBit = 0x80;
		DXGI_FORMAT depthStencilFormat;
		// Scene depth re-encoded for ReShade's DEPTH semantic (see cGDriver_ReShade.cpp).
		struct SceneDepthPipeline {
			Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
			Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			Microsoft::WRL::ComPtr<ID3D11RenderTargetView> target;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
			float encodedFarPlane = 0.0f;
		} sceneDepth;
		struct LiveShadowDraw {
			std::vector<D3D11Vertex> vertices;
			std::vector<uint32_t> indices;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> texture;
			Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
			float modelView[16]{};
			float projection[16]{};
			float textureMatrix[16]{};
			uint32_t alphaFunction = 7;
			float alphaReference = 0.0f;
			bool alphaTest = false;
			// True when captured inside the bracketed prebuilt-network Draw, as
			// opposed to a signature-matched prop draw. Ground-hugging network
			// pieces are dropped before they cast.
			bool network = false;
			D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
			// With the registry these are kept across passes in world space: the
			// model-to-world transform the capture's pass implied, the world box
			// of the geometry, the box its shadow can reach, a coarse identity and
			// the pass that last drew it.
			float modelToWorld[16]{};
			float worldLow[3]{};
			float worldHigh[3]{};
			float shadowLow[3]{};
			float shadowHigh[3]{};
			uint64_t shape = 0;
			uint64_t seenPass = 0;
			// Where this capture's geometry sits in the caster arena, valid
			// while arenaGeneration matches the arena's.
			uint64_t arenaGeneration = 0;
			uint32_t arenaFirstVertex = 0;
			uint32_t arenaFirstIndex = 0;
		};
		struct LiveShadowPipeline {
			Microsoft::WRL::ComPtr<ID3D11VertexShader> casterVS;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> casterPS;
			Microsoft::WRL::ComPtr<ID3D11VertexShader> compositeVS;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> compositePS;
			Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
			Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
			Microsoft::WRL::ComPtr<ID3D11Texture2D> map;
			Microsoft::WRL::ComPtr<ID3D11DepthStencilView> mapDepth;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> mapView;
			Microsoft::WRL::ComPtr<ID3D11SamplerState> mapSampler;
			Microsoft::WRL::ComPtr<ID3D11DepthStencilState> casterDepth;
			Microsoft::WRL::ComPtr<ID3D11DepthStencilState> compositeDepth;
			Microsoft::WRL::ComPtr<ID3D11BlendState> shadowBlend;
			Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
			// Per-draw casters persist across passes with the registry, so they
			// are uploaded once too.
			ShadowArena casterArena;
			// ShadowRegistry casters: world positions only, alpha-tested through
			// SC4's own projector and prerendered texture.
			Microsoft::WRL::ComPtr<ID3D11VertexShader> registryVS;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> registryPS;
			Microsoft::WRL::ComPtr<ID3D11InputLayout> registryLayout;
			Microsoft::WRL::ComPtr<ID3D11Buffer> registryVertices;
			Microsoft::WRL::ComPtr<ID3D11Buffer> registryIndices;
			Microsoft::WRL::ComPtr<ID3D11SamplerState> clampSampler;
			Microsoft::WRL::ComPtr<ID3D11SamplerState> wrapSampler;
			// Beside the map: the occupant number of each texel's caster, and
			// each numbered occupant's world box, so a prerendered model never
			// shadows itself.
			Microsoft::WRL::ComPtr<ID3D11Texture2D> occupantMap;
			Microsoft::WRL::ComPtr<ID3D11RenderTargetView> occupantTarget;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> occupantView;
			Microsoft::WRL::ComPtr<ID3D11Buffer> occupantBoxes;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> occupantBoxesView;
			uint32_t occupantBoxCapacity = 0;
				uint32_t registryVertexCapacity = 0;
			uint32_t registryIndexCapacity = 0;
			// TerrainShadows' ceiling map, uploaded whenever its generation moves.
			Microsoft::WRL::ComPtr<ID3D11Texture2D> terrainMap;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> terrainMapView;
			uint32_t terrainMapWidth = 0;
			uint32_t terrainMapHeight = 0;
			uint64_t terrainMapGeneration = 0;
			// The height field it was built from, one texel per vertex: altitude,
			// normal x and z, cell flipped. The composite rebuilds the drawn
			// triangles and SC4's lighting normals from it.
			Microsoft::WRL::ComPtr<ID3D11Texture2D> terrainAltitude;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> terrainAltitudeView;
			uint32_t terrainAltitudeWidth = 0;
			uint32_t terrainAltitudeHeight = 0;
			// DrawStats GPU timing: shadow map start, composite start, end.
			struct GpuTimer {
				Microsoft::WRL::ComPtr<ID3D11Query> disjoint;
				Microsoft::WRL::ComPtr<ID3D11Query> stamps[3];
				bool pending = false;
			} gpuTimers[8];
			uint32_t nextGpuTimer = 0;
		} liveShadows;
		std::vector<LiveShadowDraw> liveShadowDraws;
		// With the registry: every per-draw caster seen since the last full
		// static pass, in world space, so a partial pass also knows the ones it
		// did not redraw. Valid once a full pass with a known view built it.
		std::vector<LiveShadowDraw> liveShadowWorldCasters;
		bool liveShadowWorldCastersValid = false;
		uint64_t liveShadowPassSerial = 0;
		// The model-view of the first terrain draw of a static pass. Terrain
		// vertices are world coordinates, so it is the pass's view once its
		// first vertex is seen to lie on the city's height field.
		float liveShadowTerrainView[16]{};
		// The projection of that same terrain draw.
		float liveShadowTerrainProjection[16]{};
		// The map texel size of the last full static pass, which partial and dynamic passes keep.
		float liveShadowFullPassTexel = 0.0f;
		// The terrain's lowest and highest altitude, for the terrain generation it was read at.
		float liveShadowTerrainLow = 0.0f;
		float liveShadowTerrainHigh = 0.0f;
		uint64_t liveShadowTerrainRangeGeneration = UINT64_MAX;
		float liveShadowTerrainVertex[3]{};
		bool liveShadowTerrainViewValid = false;
		// SC4's sun, in world space as of the last static pass and in view
		// space as of the last pass with a view. It only changes with the
		// camera's rotation, which rebuilds the view anyway.
		float liveShadowSunWorld[3]{};
		bool liveShadowSunWorldValid = false;
		float liveShadowSunView[3]{};
		bool liveShadowSunViewValid = false;
		void NoteLiveShadowTerrainView(void);
		// Set when a scissored (partial) static pass ran while shadows were live,
		// so the next cSC43DRender::Draw can rebuild the backing store cleanly.
		// A LiveShadowRedrawCause bit mask.
		uint32_t liveShadowCleanRedrawPending = 0;
		// Without the registry a partial pass only ever sees the casters drawn
		// inside its own rectangle, so once a caster has cast a shadow the
		// partial path can no longer be trusted.
		bool liveShadowEverCaptured = false;
		// The terrain map generation the backing store was last shaded with. A
		// partial pass that sees another one cannot repaint the rest.
		uint64_t liveShadowTerrainGeneration = 0;
		// The last orthographic projection a draw used, for passes that have
		// only registry casters or terrain shadows and so no captured draw to
		// take it from.
		float liveShadowSceneProjection[16]{};
		bool liveShadowSceneProjectionValid = false;
		// Colour and strength of the last pass that had SC4's shadow parameters.
		float liveShadowColour[3]{};
		float liveShadowStrength = 0.0f;
		bool liveShadowToneValid = false;
		// Effects rendered into the persistent back buffer and not yet overwritten by a full clear.
		bool reshadeEffectsInBackBuffer = false;
		bool reshadeEffectsThisFrame = false;
		// Handed to ReShade effects as the sc4_* uniforms, so a screen-space shadow effect works at
		// every zoom level. Taken from the last projection a city draw used.
		struct ShadowUniforms {
			// Multiplier turning linear buffer depth into world units, so effect thresholds are
			// expressed in metres and stay valid at every zoom level.
			float depthScale = 1.0f;
			// World units spanned by the viewport's height, which is what makes a ray march
			// expressed as a slope independent of zoom.
			float worldPerScreenHeight = 1.0f;
			bool valid = false;
		} shadowUniforms;
		// Plain (non-depth-stencil-bound) copy of the depth buffer. Partial CopySubresourceRegion
		// is illegal on D3D11_BIND_DEPTH_STENCIL resources, so depth region blits bounce through this.
		Microsoft::WRL::ComPtr<ID3D11Texture2D> depthRegionScratch;
		bool depthRegionScratchValid;
		Microsoft::WRL::ComPtr<ID3D11SamplerState> defaultSampler;
		Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
		Microsoft::WRL::ComPtr<ID3D11PixelShader> flatPixelShader;
		ID3D11PixelShader *appliedPixelShader;
		Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
		// The model-view and normal matrix (b0) change with nearly every object, so they are uploaded
		// apart from the rest of the constants (b1). One buffer each: WRITE_DISCARD already renames them,
		// so the bindings never change.
		Microsoft::WRL::ComPtr<ID3D11Buffer> drawConstantBuffer;
		Microsoft::WRL::ComPtr<ID3D11Buffer> stateConstantBuffer;
		bool constantBuffersBound;
		// The buffers the last upload went to, owned by a cache segment or the terrain stream. Raw, so
		// switching segments between draws never touches a reference count. Releasing a segment buffer
		// clears them (ReleaseSegmentBuffer).
		ID3D11Buffer *dynamicVertexBuffer = nullptr;
		ID3D11Buffer *dynamicIndexBuffer = nullptr;
		GeometryCacheSegment vertexBufferSegments[GEOMETRY_CACHE_SEGMENTS];
		GeometryCacheSegment indexBufferSegments[GEOMETRY_CACHE_SEGMENTS];
		uint8_t activeVertexBufferSegment;
		uint8_t activeIndexBufferSegment;
		// VertexCacheSegments and VertexCacheSize, read when the driver is created.
		uint8_t vertexCacheSegments;
		uint32_t vertexCacheSegmentBytes;
		// Set while low address space keeps a cache's ring trimmed.
		bool vertexCacheTrimmed;
		bool indexCacheTrimmed;
		ULONGLONG nextAddressSpaceCheck = 0;
		uint32_t dynamicVertexBufferOffset;
		uint32_t dynamicIndexBufferOffset;
		ID3D11Buffer *appliedVertexBuffer;
		ID3D11Buffer *appliedIndexBuffer;
		DXGI_FORMAT appliedIndexFormat;
		GeometryCache vertexBufferCache;
		GeometryCache indexBufferCache;
		uint64_t vertexBufferCacheHits;
		uint64_t vertexBufferCacheMisses;
		uint64_t indexBufferCacheHits;
		uint64_t indexBufferCacheMisses;
		// A full segment is refilled with WRITE_NO_OVERWRITE once the GPU has finished its last frame.
		// WRITE_DISCARD renames the buffer, and some drivers (VirtIO) keep every renamed copy's address
		// space until the buffer itself is released. Frames count from 1, and every frame up to
		// completedFrame is known to be done.
		FrameFence frameFences[8];
		uint64_t currentFrame;
		uint64_t completedFrame;
		uint64_t segmentRefills;
		uint64_t segmentRefillDiscards;
		StreamRing terrainVertexStream;
		bool geometryPipelineBound;
		bool textureBindingsValid;
		D3D11_PRIMITIVE_TOPOLOGY appliedTopology;
		ID3D11ShaderResourceView *appliedTextureViews[2];
		ID3D11SamplerState *appliedSamplers[2];
		uint32_t interleavedFormat;
		uint32_t interleavedStride;
		uint32_t interleavedPositionOffset;
		uint8_t const *interleavedPointer;
		uint8_t activeMatrixMode;
		float matrices[2][16];
		// Viewport cull (ViewportCull.h). Only active while a scissored viewport covers under 90% of the
		// window, so ordinary draws pay a single branch. The clip rows follow LoadMatrix lazily.
		bool viewportCullActive;
		bool clipRowsDirty;
		ClipRows clipRows;
		ClipBounds viewportCullBounds;
		// Cheap per-frame counters, reported with DrawStats (see ReportFrameStats).
		struct FrameStats {
			uint32_t draws = 0;
			uint32_t culledDraws = 0;
			uint32_t colorClears = 0;
			// Colour clears while no partial viewport was set: the start of a full redraw.
			uint32_t fullClears = 0;
			uint32_t regionReads = 0;
			uint32_t regionDraws = 0;
			// Region reads and draws whose source and destination differ: the scroll shift.
			uint32_t offsetCopies = 0;
			int32_t offsetX = 0;
			int32_t offsetY = 0;
			uint32_t viewports = 0;
			int32_t viewport[4]{};
			uint64_t viewportPixels = 0;
			uint32_t textureCreates = 0;
			uint32_t textureDeletes = 0;
			// Geometry uploads: terrain draws and the bytes streamed for them, and what the geometry cache
			// uploaded and how often it refilled a segment.
			uint32_t terrainDraws = 0;
			uint64_t terrainStreamBytes = 0;
			uint32_t terrainStreamRenames = 0;
			uint64_t cacheUploadBytes = 0;
			uint32_t cacheRefills = 0;
			uint32_t vertexCacheHits = 0;
			uint32_t vertexCacheMisses = 0;
			uint32_t indexCacheHits = 0;
			uint32_t indexCacheMisses = 0;
			// Draw-path cost. drawTicks are time-stamp counter ticks spent inside the draw entry points,
			// counted with DrawStats only. The rest are counted always.
			uint64_t drawTicks = 0;
			// DriverConstants rebuilt from state, and the rebuilds that differed from the last upload.
			uint32_t stateRebuilds = 0;
			uint32_t stateUploads = 0;
			uint32_t drawConstantUploads = 0;
			// Content keys hashed, and the bytes they read. Strided vertices are hashed one at a time.
			uint32_t vertexHashes = 0;
			uint32_t stridedVertexHashes = 0;
			uint64_t vertexHashBytes = 0;
			uint32_t indexHashes = 0;
			uint64_t indexHashBytes = 0;
			// Indexed draws whose primitive (quads, fans) is converted to a triangle list on the CPU.
			uint32_t convertedDraws = 0;
			// State uploads in which each ConstantGroup had changed.
			uint32_t constantGroupChanges[CONSTANT_GROUP_COUNT]{};
			// Live shadows. Static passes run at DrawPostStaticView, full window or one dirty rectangle.
			uint32_t shadowFullPasses = 0;
			uint32_t shadowPartialPasses = 0;
			// Partial passes the world-space caster set could not follow.
			uint32_t shadowUntrackedPasses = 0;
			// Backing-store invalidations by DrawHook, and why (one redraw can have several causes).
			uint32_t shadowForcedRedraws = 0;
			uint32_t shadowForcedBy[kLiveShadowRedrawCauses]{};
			// RedisplayWorldRect requests from caster tracking. Each becomes a later partial pass.
			uint32_t shadowRedisplays = 0;
			uint32_t shadowMapRenders = 0;
			uint32_t shadowCasters = 0;
			uint32_t shadowRegistryCasters = 0;
			uint32_t shadowPassCasters = 0;
			uint32_t shadowWorldCasters = 0;
			uint32_t shadowArenaRebuilds = 0;
			uint32_t shadowComposites = 0;
			uint64_t shadowCompositePixels = 0;
			uint32_t shadowCaptures = 0;
			uint32_t shadowHashedDraws = 0;
			uint64_t shadowHashedVertices = 0;
			// CPU milliseconds. The hash and capture timers only run with DrawStats.
			double shadowStaticMs = 0.0;
			double shadowStaticMaxMs = 0.0;
			double shadowDynamicMs = 0.0;
			double shadowTrackMs = 0.0;
			double shadowTerrainMs = 0.0;
			double shadowCaptureMs = 0.0;
			double shadowHashMs = 0.0;
			// The registry part of a static pass: culling SC4's pass list, uploading new meshes, drawing.
			double shadowCullMs = 0.0;
			double shadowUploadMs = 0.0;
			double shadowSubmitMs = 0.0;
			uint32_t shadowMeshUploads = 0;
			uint64_t shadowUploadBytes = 0;
			// GPU milliseconds, from timestamp queries read back a few frames late.
			double shadowGpuMapMs = 0.0;
			double shadowGpuCompositeMs = 0.0;
			uint32_t shadowGpuSamples = 0;
			// Static passes whose gather culled under another projection than the pass composited with.
			uint32_t shadowProjectionMismatches = 0;
		} frameStats;
		LARGE_INTEGER lastFrameTime{};
		uint64_t lastFrameTicks = 0;
		// Times the outermost draw entry point into frameStats.drawTicks while DrawStats is on.
		uint32_t drawTimerDepth = 0;
		struct DrawTimer {
			explicit DrawTimer(cGDriver &driver);
			~DrawTimer();
			DrawTimer(DrawTimer const &) = delete;
			DrawTimer &operator=(DrawTimer const &) = delete;
			cGDriver &driver;
			uint64_t start;
		};
		// Sizes of the spans content keys hash, by power of two ([0] vertices, [1] indices), logged at
		// shutdown. Bucket b holds sizes in (2^(b-1), 2^b]; the last one everything larger.
		static constexpr uint32_t HASH_SIZE_BUCKETS = 20;
		uint64_t hashSizeHistogram[2][HASH_SIZE_BUCKETS]{};
		void NoteHash(bool vertices, uint64_t bytes);
		// Inverse transpose of matrices[MODEL_VIEW], recomputed on the first draw after it changes.
		float normalMatrix[16];
		bool normalMatrixDirty;
		std::vector<D3D11Vertex> vertexScratch;
		std::vector<uint32_t> sourceIndexScratch;
		std::vector<uint32_t> drawIndexScratch;
		std::vector<uint8_t> textureUploadScratch;
		// The constants last uploaded to stateConstantBuffer. Losing the binding (ClearState) keeps them
		// valid. Only destroying the buffer clears this, and then the next draw refreshes every group.
		std::vector<uint8_t> constantBufferCache;
		// The constants as the dirty groups were last refreshed. Groups not marked dirty are current.
		DriverConstants driverConstants{};
		// ConstantGroup bits, set by every setter feeding the shader constants, except the model-view
		// (drawConstantsDirty), and only when the value really changes: SC4 repeats most state calls
		// around every draw.
		uint32_t constantsDirty;
		// Stores state the shader constants read, marking its group dirty only if its bytes change. Bytes,
		// not values, because the constant buffer holds the bytes (-0.0 and 0.0 differ there).
		void SetConstantBytes(uint32_t group, void *target, void const *value, size_t size) {
			if (memcmp(target, value, size) == 0) return;
			memcpy(target, value, size);
			constantsDirty |= group;
		}
		template <typename T>
		void SetConstant(uint32_t group, T &target, T const &value) {
			SetConstantBytes(group, &target, &value, sizeof(T));
		}
		bool drawConstantsDirty;
		// Texture and lighting flag inputs the cached constants were built with.
		uint32_t constantsFlagInputs;
		// BATDepthShift: how far prerendered models move toward the camera in the depth test, in metres. Set
		// while the city view draws. The live shadow composite takes it back out of the pixels it marked.
		float paintedDepthShift;
		// The shift in the cached constants' projection.
		float constantsDepthShift;
		std::vector<uint8_t> extensionVertexData;
		uint32_t extensionVertexCursor;
		uint32_t extensionVertexStart;
		bool extensionVerticesLocked;
		std::unordered_map<uint32_t, TextureResource> textures;
		// Indexed by SamplerKey: three bits each of mag filter, min filter, wrap U and wrap V, which
		// TexParameter keeps below 8.
		static constexpr uint32_t SAMPLER_STATE_COUNT = 4096;
		static uint32_t SamplerKey(TextureStageState const &stage) {
			return stage.magFilter | (static_cast<uint32_t>(stage.minFilter) << 3) |
			       (static_cast<uint32_t>(stage.wrapU) << 6) | (static_cast<uint32_t>(stage.wrapV) << 9);
		}
		Microsoft::WRL::ComPtr<ID3D11SamplerState> samplerStates[SAMPLER_STATE_COUNT];
		// Drops every sampler, and the stages' pointers to them.
		void ReleaseSamplerStates();
		uint32_t nextTextureId;
		uint32_t boundTextures[2];
		// The view each stage's bound texture resolved to, so draws skip the texture map lookup. Every
		// change to the map or to a texture's view bumps the generation, which invalidates all of them.
		struct BoundTextureViewCache {
			uint32_t name = 0;
			uint32_t generation = 0;
			ID3D11ShaderResourceView *view = nullptr;
		};
		BoundTextureViewCache boundTextureViewCache[2]{};
		uint32_t textureViewsGeneration = 1;
		uint8_t activeTextureStage;
		bool textureStageEnabled[2];
		TextureStageState textureStages[2];
		uint32_t pixelStoreRowLength;
		struct BlitPipeline {
			Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
			Microsoft::WRL::ComPtr<ID3D11InputLayout> inputLayout;
			Microsoft::WRL::ComPtr<ID3D11Buffer> vertexBuffer;
			Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
			Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler;
			Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthState;
			Microsoft::WRL::ComPtr<ID3D11BlendState> opaqueBlend;
			Microsoft::WRL::ComPtr<ID3D11BlendState> alphaBlend;
			Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
			Microsoft::WRL::ComPtr<ID3D11RasterizerState> scissorRasterizer;
			Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
			Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> textureView;
			uint32_t textureWidth = 0;
			uint32_t textureHeight = 0;
			std::vector<uint8_t> scratch;
		} blit;
		// Clear inside a partial viewport. ClearRenderTargetView and ClearDepthStencilView always clear the
		// whole view, so this draws one triangle under the scissor instead.
		struct ViewportClearPipeline {
			Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
			Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
			Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer;
			Microsoft::WRL::ComPtr<ID3D11BlendState> blend[2];         // [writes colour]
			Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth[4];  // [writes depth | writes stencil << 1]
		} viewportClear;
		HRESULT CreateViewportClearPipeline();
		void ClearViewport(bool color, UINT depthStencilFlags);
		// Toggled by Punt(0x6C4236E7): SC4 brackets a plain StretchBlt with it when the source
		// carries per-pixel alpha that should blend.
		bool blitUsesSourceAlpha;
		bool enabledCapabilities[kGDNumCapabilities];
		bool colorWriteEnabled;
		uint8_t depthFunction;
		bool depthWriteEnabled;
		uint8_t stencilFunction;
		int32_t stencilReference;
		uint8_t stencilReadMask;
		uint8_t stencilWriteMask;
		uint8_t stencilFailOperation;
		uint8_t stencilDepthFailOperation;
		uint8_t stencilPassOperation;
		uint8_t sourceBlend;
		uint8_t destinationBlend;
		uint8_t alphaFunction;
		float alphaReference;
		uint8_t shadeModel;
		// TexEnv color. SimGLDX7 stored it in D3DRS_TEXTUREFACTOR, shared by both stages.
		float textureFactor[4];
		uint8_t fogMode;
		uint8_t fogSource;
		float fogColor[4];
		float fogDensity;
		float fogStart;
		float fogEnd;
		bool ambientVertexColors;
		bool diffuseVertexColors;
		// D3DRS_DIFFUSEMATERIALSOURCE: AlphaMultiplier below 1 overrides diffuseVertexColors until reset.
		bool diffuseFromVertex;
		int32_t polygonOffset;
		bool scissorEnabled;
		bool lightingEnabled;
		bool lightsEnabled[8];
		float globalAmbient[4];
		float lightAmbient[8][4];
		float lightDiffuse[8][4];
		float lightSpecular[8][4];
		float lightPosition[8][4];
		float materialAmbient[4];
		float materialDiffuse[4];
		float materialSpecular[4];
		float materialEmission[4];
		float materialShininess;
		std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D11DepthStencilState> > depthStencilStates;
		std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D11BlendState> > blendStates;
		std::unordered_map<uint64_t, Microsoft::WRL::ComPtr<ID3D11RasterizerState> > rasterizerStates;
		uint64_t appliedDepthStateKey;
		uint64_t appliedBlendStateKey;
		uint64_t appliedRasterizerStateKey;
		int32_t appliedStencilReference;
		D3D_FEATURE_LEVEL featureLevel;
		uint32_t deviceGeneration;
		float clearColor[4];
		float clearDepth;
		uint8_t clearStencil;

	private:
		void SetLastError(DriverError err);

		static LRESULT CALLBACK DriverWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

		static Microsoft::WRL::ComPtr<IDXGIAdapter> SelectAdapter(void);

		void DestroyD3D11Context(bool preserveResources = false);

		HRESULT CreateBackBufferTargets(uint32_t width, uint32_t height);

		HRESULT ResizeBackBufferIfNeeded();
		// Releases everything sized like the back buffer, before the swap chain resizes or goes.
		void ReleaseBackBufferTargets();
		void FlushFrame();

		// The listed mode of a size, full screen or windowed. -1 when it is not listed.
		int32_t FindVideoMode(uint32_t width, uint32_t height, bool fullscreen) const;
		// Restyles and moves the window for a presentation mode and gives the swap chain buffers of a size,
		// for ApplyScreen. Returns whether everything went through.
		bool ChangeScreen(PresentationMode mode, uint32_t width, uint32_t height);

		bool RecoverD3D11Device();

		// Records a failed D3D11 result. Returns whether it means the device is gone. Recovery then
		// waits for the next frame boundary (Flush), with backoff between failed attempts.
		bool NoteDeviceLoss(HRESULT result);

		void RecoverFromDeviceLoss();

		enum FaultPoint { FAULT_RESIZE, FAULT_MAP, FAULT_PRESENT, FAULT_ALLOCATE, FAULT_POINT_COUNT };
#ifdef SCD3D11_TESTING
		struct InjectedFault {
			HRESULT result = S_OK;
			uint32_t remaining = 0;
		} injectedFaults[FAULT_POINT_COUNT];

		HRESULT TakeInjectedFault(FaultPoint point) {
			InjectedFault &fault = injectedFaults[point];
			if (fault.remaining == 0) return S_OK;
			--fault.remaining;
			return fault.result;
		}

		// Non-zero: the free address space the geometry cache sees instead of the real one.
		uint64_t injectedAvailableAddressSpace = 0;
#else
		// The tests make D3D11 calls at these boundaries fail. The DLL never does.
		static HRESULT TakeInjectedFault(FaultPoint) { return S_OK; }
#endif

		// Free 32-bit address space, or UINT64_MAX when Windows cannot say.
		uint64_t AvailableAddressSpace() const;

		HRESULT CreateGeometryPipeline();

		bool UseCachedBuffer(
			GeometryCacheSegment *segments,
			GeometryCache &cache,
			GeometryCacheKey const &key,
			ID3D11Buffer *&buffer,
			uint32_t &offset,
			uint32_t bindFlags);

		bool UploadCachedBuffer(
			GeometryCacheSegment *segments,
			uint8_t &activeSegment,
			GeometryCache &cache,
			GeometryCacheKey const &key,
			uint32_t requiredSize,
			uint32_t bindFlags,
			void const *data,
			ID3D11Buffer *&buffer,
			uint32_t &offset);

		// Ends the current frame with an event query from frameFences.
		void EndFrameFence();

		// Whether the GPU has finished every command of a frame. Never waits or flushes.
		bool FrameCompleted(uint64_t frame);

		// Shrinks a cache to TRIMMED_CACHE_SEGMENTS for low address space and returns its new ring size.
		uint8_t TrimCache(GeometryCacheSegment *segments, GeometryCache &cache, bool vertices, uint64_t available);

		// Uploads check for low address space only when a segment fills, which a view that only hits the
		// cache never does. Flush checks here as well, at most once a second.
		void TrimGeometryCachesIfLow();

		// Forgets a segment's cache entries. Release also frees its buffer and bookkeeping.
		void ClearCacheSegment(GeometryCacheSegment *segments, GeometryCache &cache, uint8_t index, bool release);
		// Releases a segment's buffer and forgets it as the last upload's buffer.
		void ReleaseSegmentBuffer(GeometryCacheSegment &segment);

		bool UploadVertices(uint32_t first, uint32_t count);

		bool UploadIndices(std::vector<uint32_t> const &indices);

		bool BindGeometryPipeline(uint32_t primitive);

		// The first vertex of the current vertex upload in its segment, which stays bound at offset 0.
		UINT FirstVertex() const;

		// Binds the current index segment at offset 0, unless it already is with this format, and returns
		// the first index of the current upload.
		UINT BindIndexBuffer(DXGI_FORMAT format);
		ID3D11ShaderResourceView *BoundTextureView(uint32_t stage);

		// Appends bytes to a stream ring and returns the buffer and byte offset they landed at.
		bool StreamUpload(StreamRing &ring, uint32_t segmentBytes, uint32_t bindFlags, void const *data,
		                  uint32_t bytes, ID3D11Buffer *&buffer, uint32_t &offset);

		// Streams reservation vertices [first, first + count) and makes them the current vertex upload.
		bool UploadExtensionVertices(uint32_t first, uint32_t count);

		// Whether [extensionVertexStart, +byteSize) is a drawable part of the current reservation.
		bool ExtensionReservationHolds(uint32_t byteSize) const;

		void UpdateViewportCull(void);

		// Enable and Disable. Marks the constants dirty only when the capability actually changes.
		void SetCapability(uint32_t gdCap, bool enabled);

		// True when a triangle draw lies entirely outside the active partial viewport. Positions are three
		// floats at the start of each stride and must already be known to be readable.
		bool DrawOutsideViewport(uint32_t primitive, uint8_t const *positions, uint32_t stride, uint32_t count);

		// DrawOutsideViewport for vertices [first, first + count) of the InterleavedArrays source.
		bool InterleavedDrawOutsideViewport(uint32_t primitive, uint32_t first, uint32_t count);

		void ReportFrameStats(void);

		bool ApplyRenderStates();

		void InvalidateD3D11StateCache();

		// Clears every binding of the immediate context and restores the output state SCD3D11 owns: its render
		// target, depth view and viewport. For code that shares the context: the frame callback, and overlays
		// and plugins that hook Present.
		void RestoreOwnedContextState();
		// The FrameRate cheat's counter, drawn last before Present while it is on.
		struct FrameRatePipeline {
			Microsoft::WRL::ComPtr<ID3D11VertexShader> vertexShader;
			Microsoft::WRL::ComPtr<ID3D11PixelShader> pixelShader;
			Microsoft::WRL::ComPtr<ID3D11Buffer> constants;
			Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
			LARGE_INTEGER windowStart{};
			uint32_t frames = 0;
			uint32_t shown = 0;
		} frameRate;
		static std::atomic<bool> frameRateVisible;
		void DrawFrameRate();
		// What something else changed on the immediate context that SCD3D11's cached bindings rely on, or null
		// when it is still as SCD3D11 left it: the output targets, the viewport, and the geometry pipeline
		// while it counts as bound.
		char const *ForeignContextState();

		enum class BlitAlpha { Opaque, Source, Constant, SourceModulated };

		// Shared body of the BitBlt/StretchBlt family: SC4 hands over a CPU pixel rectangle that is
		// converted, uploaded and drawn as a screen-space quad (top-left origin, window pixels).
		void DrawBlit(int32_t destX, int32_t destY, int32_t destWidth, int32_t destHeight,
		              int32_t sourceWidth, int32_t sourceHeight, uint32_t format, uint32_t type,
		              void const *pixels, bool colorKeyed, void const *colorKey, BlitAlpha alpha, uint32_t alphaValue);

		HRESULT CreateBlitPipeline();

		HRESULT CreateTextureResource(
			TextureResource &resource,
			uint32_t internalFormat,
			uint32_t width,
			uint32_t height,
			uint32_t levels);

		HRESULT RecreateTextureResources();

		HRESULT EnsureSampler(TextureStageState &stage);

		HRESULT EnsureDepthRegionScratch(void);

		int FindFreeBufferRegionIndex(void);

		HRESULT CreateBufferRegionResource(uint32_t index, int32_t type);

		HRESULT RecreateBufferRegions();

		int InitializeVideoModeVector(void);

		// Adds the size SC4 is about to ask for, as a window and full screen.
		void AppendRequestedVideoModes(void);

		void InstallReShadeAddon(void);

		void UninstallReShadeAddon(void);

		HRESULT UpdateSceneDepth(void);

		void CaptureShadowUniforms(void);
		// Whether the next draw's texture and state are those of a prerendered model.
		bool DrawsPaintedModel() const;
		bool MatchesLiveShadowMesh(uint32_t firstVertex, uint32_t vertexCount);
		void CaptureLiveShadowDraw(
			uint32_t firstVertex, uint32_t vertexCount, std::vector<uint32_t> const &indices,
			D3D11_PRIMITIVE_TOPOLOGY topology);
		// Shared tail of every capture path: snapshots the texture (which may be
		// null for untextured casters), sampler, matrices and alpha state.
		void AppendLiveShadowDraw(
			std::vector<D3D11Vertex> vertices, std::vector<uint32_t> indices,
			D3D11_PRIMITIVE_TOPOLOGY topology, bool networkCaster);
		// Folds this static pass's per-draw captures into liveShadowWorldCasters.
		// False when a partial pass has no valid set to fold them into.
		bool TrackLiveShadowWorldCasters(
			float const *eyeToWorld, float const *worldToView, float const *projection, float const sun[3],
			bool sunKnown, bool partialPass);
		// RenderLivePropShadows' body. The wrapper times it for DrawStats.
		void DrawLivePropShadows(bool staticPass);

		void FinishReShadeFrame(void);

	public:
		// Called at the end of cSC43DRender::Draw: the city view is complete and no UI is drawn yet.
		void RenderSceneEffects(void);
		// Called immediately after SC4's static-view pass (staticPass) so the shadow
		// becomes part of the backing store, and again at scene end for any dynamic
		// casters.
		void RenderLivePropShadows(bool staticPass);
		// Non-zero once, for each partial static pass that ran while shadows were
		// live: the LiveShadowRedrawCause bits. The caller invalidates SC4's
		// backing store so the next draw is a clean full redraw.
		uint32_t ConsumeLiveShadowCleanRedraw(void);
		// Set by DrawHook around the city view's draws. Live shadows can only take the shift back out of
		// pixels they can tell apart, which needs the stencil.
		void SetPaintedDepthShift(float metres) {
			paintedDepthShift = Settings::Get().liveShadows && !stencilShaderView ? 0.0f : metres;
		}

		// DrawStats: DrawHook invalidated the backing store for these causes.
		void CountForcedStaticRedraw(uint32_t causes);

		cGDriver();

		virtual ~cGDriver() override;

		// Override SC4's native DirectX driver by presenting its GZCLSID with a
		// higher version number to GZCOM.
		static const uint32_t kSCD3D11GDriverGZCLSID = 0x0badb6906;

		// Shows or hides the frame rate counter, for the FrameRate cheat.
		static void ToggleFrameRate();

		static bool FactoryFunctionPtr2(uint32_t riid, void **ppvObj) {
			cGDriver *pDriver = new cGDriver();
			bool bSucceeded = pDriver->QueryInterface(riid, ppvObj);

			if (!bSucceeded || *ppvObj == NULL) {
				bSucceeded = false;

				delete pDriver;
				pDriver = NULL;
			}

			return bSucceeded;
		}

	public:
		virtual bool QueryInterface(uint32_t riid, void **ppvObj) override;

		virtual uint32_t AddRef(void) override;

		virtual uint32_t Release(void) override;

		virtual bool FinalRelease(void) override;

	public:
		virtual void DrawArrays(uint32_t gdPrimType, int32_t, int32_t) override;

		virtual void DrawElements(uint32_t gdPrimType, int32_t count, uint32_t gdType, void const *indices) override;

		virtual void InterleavedArrays(uint32_t gdVertexFormat, int32_t, void const *) override;

		virtual uint32_t MakeVertexFormat(uint32_t, intptr_t gdElementTypePtr) override;

		virtual uint32_t MakeVertexFormat(uint32_t gdVertexFormat) override;

		virtual uint32_t VertexFormatStride(uint32_t gdVertexFormat) override;

		virtual uint32_t VertexFormatElementOffset(uint32_t gdVertexFormat, uint32_t gdElementType, uint32_t) override;

		virtual uint32_t VertexFormatNumElements(uint32_t gdVertexFormat, uint32_t gdElementType) override;

		virtual void Clear(uint32_t) override;

		virtual void ClearColor(float, float, float, float) override;

		virtual void ClearDepth(double) override;

		virtual void ClearStencil(int32_t) override;

		virtual void ColorMask(bool) override;

		virtual void DepthFunc(uint32_t gdTestFunc) override;

		virtual void DepthMask(bool) override;

		virtual void StencilFunc(uint32_t gdTestFunc, int32_t, uint32_t) override;

		virtual void StencilMask(uint32_t) override;

		virtual void StencilOp(uint32_t gdStencilOp, uint32_t gdStencilOp2, uint32_t gdStencilOp3) override;

		virtual void BlendFunc(uint32_t gdBlendFunc, uint32_t gdBlend) override;

		virtual void AlphaFunc(uint32_t gdTestFunc, float) override;

		virtual void ShadeModel(uint32_t gdShade) override;

		virtual void BindTexture(uint32_t gdTextureTarget, uint32_t) override;

		virtual void TexImage2D(uint32_t gdTextureTarget, int32_t, int32_t gdInternalTexFormat, int32_t, int32_t,
		                        int32_t, uint32_t gdTexFormat, uint32_t gdType, void const *) override;

		virtual void PixelStore(uint32_t gdParameter, int32_t) override;

		virtual void TexEnv(uint32_t gdTextureEnvTarget, uint32_t gdTextureEnvParamType,
		                    int32_t gdTextureEnvModeParam) override;

		virtual void TexEnv(uint32_t gdTextureEnvTarget, uint32_t gdTextureEnvParamType, float const *) override;

		virtual void TexParameter(uint32_t gdTextureTarget, uint32_t gdTextureParamType,
		                          int32_t gdTextureParam) override;

		virtual void Fog(uint32_t gdFogParamType, uint32_t gdFogParam) override;

		virtual void Fog(uint32_t gdFogParamType, float const *) override;

		virtual void ColorMultiplier(float r, float g, float b) override;

		virtual void AlphaMultiplier(float a) override;

		virtual void EnableVertexColors(bool, bool) override;

		virtual void GenTextures(int32_t, uint32_t *) override;

		virtual void DeleteTextures(int32_t, uint32_t const *) override;

		virtual bool IsTexture(uint32_t) override;

		virtual void PrioritizeTextures(int32_t, uint32_t const *, float const *) override;

		virtual bool AreTexturesResident(int32_t, uint32_t const *, bool *) override;

		virtual void MatrixMode(uint32_t gdMatrixTarget) override;

		virtual void LoadMatrix(float const *) override;

		virtual void LoadIdentity(void) override;

		virtual void Flush(void) override;

		virtual void Enable(uint32_t gdDriverState) override;

		virtual void Disable(uint32_t gdDriverState) override;

		virtual bool IsEnabled(uint32_t gdDriverState) override;

		virtual void GetBoolean(uint32_t gdParameter, bool *) override;

		virtual void GetInteger(uint32_t gdParameter, int32_t *) override;

		virtual void GetFloat(uint32_t gdParameter, float *) override;

		virtual uint32_t GetError(void) override;

		virtual void TexStage(uint32_t) override;

		virtual void TexStageCoord(uint32_t gdTexCoordSource) override;

		virtual void TexStageMatrix(float const *, uint32_t, uint32_t, uint32_t gdTexMatFlags) override;

		virtual void TexStageCombine(eGDTextureStageCombineScaleParamType gdParamType,
		                             eGDTextureStageCombineScaleParam gdParam) override;

		virtual void TexStageCombine(eGDTextureStageCombineOperandType gdParamType, eGDBlend gdBlend) override;

		virtual void TexStageCombine(eGDTextureStageCombineSourceParamType gdParamType,
		                             eGDTextureStageCombineSourceParam gdParam) override;

		virtual void TexStageCombine(eGDTextureStageCombineParamType gdParamType,
		                             eGDTextureStageCombineModeParam gdParam) override;

		virtual void SetTexture(uint32_t, uint32_t) override;

		virtual intptr_t GetTexture(uint32_t) override;

		virtual intptr_t CreateTexture(uint32_t gdInternalTexFormat, uint32_t, uint32_t, uint32_t,
		                               uint32_t gdTexHintFlags) override;

		virtual void LoadTextureLevel(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat,
		                              uint32_t gdType, uint32_t, void const *) override;

		virtual void SetCombiner(cGDCombiner const &combiner, uint32_t) override;

		virtual uint32_t CountVideoModes(void) const override;

		virtual void GetVideoModeInfo(uint32_t dwIndex, sGDMode &gdMode) override;

		virtual void GetVideoModeInfo(sGDMode &gdMode) override;

		virtual void SetVideoMode(int32_t newModeIndex, void *, bool, bool) override;

		virtual void PolygonOffset(int32_t) override;

		virtual void BitBlt(int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat, uint32_t gdType, void const *,
		                    bool, void const *) override;

		virtual void StretchBlt(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat,
		                        uint32_t gdType, void const *, bool, void const *) override;

		virtual void BitBltAlpha(int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat, uint32_t gdType,
		                         void const *, bool, void const *, uint32_t) override;

		virtual void StretchBltAlpha(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat,
		                             uint32_t gdType, void const *, bool, void const *, uint32_t) override;

		virtual void BitBltAlphaModulate(int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat, uint32_t gdType, void const *,
		                                 bool, void const *, uint32_t) override;

		virtual void StretchBltAlphaModulate(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t gdTexFormat,
		                                     uint32_t gdType, void const *, bool, void const *, uint32_t) override;

		virtual void SetViewport(int32_t x, int32_t y, int32_t width, int32_t height) override;

		virtual void SetViewport(void) override;

		virtual void GetViewport(int32_t dimensions[4]) override;

		virtual char const *GetDriverInfo(void) const override;

		virtual uint32_t GetGZCLSID(void) const override;

		virtual bool Init(void) override;

		virtual bool Shutdown(void) override;

		virtual bool IsDeviceReady(void) override;

		virtual bool Punt(uint32_t, void *) override;

	public:
		virtual char const *GetVertexBufferName(uint32_t gdVertexFormat) override;

		virtual uint32_t VertexBufferType(uint32_t) override;

		virtual uint32_t MaxVertices(uint32_t) override;

		virtual uint32_t GetVertices(int32_t, uint32_t) override;

		virtual uint32_t ContinueVertices(uint32_t, uint32_t) override;

		virtual void ReleaseVertices(uint32_t) override;

		virtual void DrawPrims(uint32_t, uint32_t gdPrimType, void *, uint32_t) override;

		virtual void DrawPrimsIndexed(uint32_t, uint32_t gdPrimType, uint32_t, uint16_t *) override;

		virtual void Reset(void) override;

	public:
		virtual bool BufferRegionEnabled(void) override;

		virtual uint32_t NewBufferRegion(int32_t gdBufferRegionType) override;

		virtual bool DeleteBufferRegion(int32_t bufferRegion) override;

		virtual bool ReadBufferRegion(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t) override;

		virtual bool DrawBufferRegion(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t) override;

		virtual bool IsBufferRegion(uint32_t bufferRegion) override;

		virtual bool CanDoPartialRegionWrites(void) override;

		virtual bool CanDoOffsetReads(void) override;

		virtual bool DeleteAllBufferRegions(void) override;

		virtual cIGZBuffer *CopyColorBuffer(int32_t, int32_t, int32_t, int32_t, cIGZBuffer *) override;

	public:
		virtual uint32_t GetAsyncSnapshotVersion() override;

		virtual uint32_t BeginCopy(int32_t x, int32_t y, int32_t width, int32_t height) override;

		virtual bool EndCopy(uint32_t ticket, uint8_t *pixels, uint32_t capacity, uint32_t timeoutMs) override;

		virtual void CancelCopy(uint32_t ticket) override;

	public:
		// cIOptionsAPIScreenDriver: SC4 Options API changes the screen size and window mode through it while
		// the game runs. In cGDriver_Viewport.cpp.
		virtual uint32_t GetVersion() override;

		virtual bool ApplyScreen(uint32_t width, uint32_t height, OptionsAPIWindowMode mode) override;

	public:
		virtual void EnableLighting(bool) override;

		virtual void EnableLight(uint32_t, bool) override;

		virtual void LightModelAmbient(float, float, float, float) override;

		virtual void LightColor(uint32_t, uint32_t, float const *) override;

		virtual void LightColor(uint32_t, float const *, float const *, float const *) override;

		virtual void LightPosition(uint32_t, float const *) override;

		virtual void LightDirection(uint32_t, float const *) override;

		virtual void MaterialColor(uint32_t, float const *) override;

		virtual void MaterialColor(float const *, float const *, float const *, float const *, float) override;
	};
}
