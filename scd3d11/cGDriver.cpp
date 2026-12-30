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

#include "cGDriver.h"
#include "D3D11Conversions.h"
#include "Diagnostics.h"
#include "GLSupport.h"
#include "Settings.h"
#include "ShadowRegistry.h"
#include "VertexFormatUtils.h"

#include <cmath>
#include <cstring>

cIGZGBufferRegionExtension::~cIGZGBufferRegionExtension() {
}

cIGZGDriverVertexBufferExtension::~cIGZGDriverVertexBufferExtension() {
}

/*static_assert(sizeof(sGDMode) == 56U).
static_assert(offsetof(sGDMode, fullscreen) == 0x20).
static_assert(offsetof(sGDMode, is3DAccelerated) == 0x22).
static_assert(offsetof(sGDMode, _unknownFuncPtr) == 0x34);*/

namespace nSCD3D11 {
	cGDriver::cGDriver() : refCount(0),
	                       lastError(DriverError::OK),
#ifndef NDEBUG
	                       dbgLastError(GL_NO_ERROR),
#endif
	                       initialized(false),
	                       videoModeCount(0),
	                       currentVideoMode(-1),
	                       driverInfo("Maxis 3D GDriver\nDirect3D 11\n11.0\n"),
	                       windowWidth(0),
	                       windowHeight(0),
	                       viewportX(0),
	                       viewportY(0),
	                       viewportWidth(0),
	                       viewportHeight(0),
	                       bufferRegionFlags(0),
	                       bufferRegions(),
	                       supportedExtensions(),
	                       windowHandle(nullptr),
	                       windowProcedure(nullptr),
	                       showDriverWindow(false),
	                       recoveringDevice(false),
	                       deviceLost(false),
	                       deviceRecoveryFailures(0),
	                       nextDeviceRecovery(0),
	                       presentationMode(PresentationMode::Windowed),
	                       preferFlipModel(Settings::Get().flipModel),
	                       swapChainFlags(0),
	                       depthStencilFormat(DXGI_FORMAT_D24_UNORM_S8_UINT),
	                       depthRegionScratchValid(false),
	                       constantBuffersBound(false),
	                       vertexBufferSegments{},
	                       indexBufferSegments{},
	                       activeVertexBufferSegment(0),
	                       activeIndexBufferSegment(0),
	                       vertexCacheSegments(static_cast<uint8_t>(Settings::Get().vertexCacheSegments)),
	                       vertexCacheSegmentBytes(Settings::Get().vertexCacheSizeMB * 1024u * 1024u),
	                       vertexCacheTrimmed(false),
	                       indexCacheTrimmed(false),
	                       dynamicVertexBufferOffset(0),
	                       dynamicIndexBufferOffset(0),
	                       appliedVertexBuffer(nullptr),
	                       appliedIndexBuffer(nullptr),
	                       appliedIndexFormat(DXGI_FORMAT_UNKNOWN),
	                       vertexBufferCacheHits(0),
	                       vertexBufferCacheMisses(0),
	                       indexBufferCacheHits(0),
	                       indexBufferCacheMisses(0),
	                       currentFrame(1),
	                       completedFrame(0),
	                       segmentRefills(0),
	                       segmentRefillDiscards(0),
	                       geometryPipelineBound(false),
	                       appliedPixelShader(nullptr),
	                       textureBindingsValid(false),
	                       appliedTopology(D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED),
	                       appliedTextureViews{},
	                       appliedSamplers{},
	                       interleavedFormat(UINT_MAX),
	                       interleavedStride(0),
	                       interleavedPositionOffset(0),
	                       interleavedPointer(nullptr),
	                       activeMatrixMode(0),
	                       matrices{},
	                       viewportCullActive(false),
	                       clipRowsDirty(true),
	                       clipRows{},
	                       viewportCullBounds{},
	                       normalMatrix{},
	                       normalMatrixDirty(true),
	                       constantsDirty(CONSTANTS_ALL),
	                       drawConstantsDirty(true),
	                       constantsFlagInputs(0),
	                       paintedDepthShift(0.0f),
	                       constantsDepthShift(0.0f),
	                       extensionVertexCursor(0),
	                       extensionVertexStart(0),
	                       extensionVerticesLocked(false),
	                       nextTextureId(1),
	                       boundTextures{},
	                       activeTextureStage(0),
	                       textureStageEnabled{},
	                       pixelStoreRowLength(0),
	                       blitUsesSourceAlpha(false),
	                       enabledCapabilities{},
	                       colorWriteEnabled(true),
	                       depthFunction(1),
	                       depthWriteEnabled(true),
	                       stencilFunction(7),
	                       stencilReference(0),
	                       stencilReadMask(0xff),
	                       stencilWriteMask(0xff),
	                       stencilFailOperation(1),
	                       stencilDepthFailOperation(1),
	                       stencilPassOperation(1),
	                       sourceBlend(1),
	                       destinationBlend(0),
	                       alphaFunction(7),
	                       alphaReference(0.0f),
	                       shadeModel(1),
	                       textureFactor{1.0f, 1.0f, 1.0f, 1.0f},
	                       fogMode(0),
	                       fogSource(4),
	                       fogColor{0.0f, 0.0f, 0.0f, 0.0f},
	                       fogDensity(1.0f),
	                       fogStart(0.0f),
	                       fogEnd(1.0f),
	                       ambientVertexColors(true),
	                       diffuseVertexColors(true),
	                       diffuseFromVertex(true),
	                       polygonOffset(0),
	                       scissorEnabled(false),
	                       lightingEnabled(false),
	                       lightsEnabled{},
	                       globalAmbient{0.0f, 0.0f, 0.0f, 1.0f},
	                       lightAmbient{},
	                       lightDiffuse{},
	                       lightSpecular{},
	                       lightPosition{},
	                       materialAmbient{0.0f, 0.0f, 0.0f, 1.0f},
	                       materialDiffuse{1.0f, 1.0f, 1.0f, 1.0f},
	                       materialSpecular{0.0f, 0.0f, 0.0f, 1.0f},
	                       materialEmission{0.0f, 0.0f, 0.0f, 1.0f},
	                       materialShininess(0.0f),
	                       appliedDepthStateKey(UINT64_MAX),
	                       appliedBlendStateKey(UINT64_MAX),
	                       appliedRasterizerStateKey(UINT64_MAX),
	                       appliedStencilReference(INT32_MIN),
	                       featureLevel(D3D_FEATURE_LEVEL_10_0),
	                       deviceGeneration(0),
	                       clearColor{0.0f, 0.0f, 0.0f, 0.0f},
	                       clearDepth(1.0f),
	                       clearStencil(0) {
		for (float *matrix: matrices) {
			matrix[0] = matrix[5] = matrix[10] = matrix[15] = 1.0f;
		}
		textureStageEnabled[0] = true;
		lightAmbient[0][3] = 1.0f;
		lightDiffuse[0][0] = lightDiffuse[0][1] = lightDiffuse[0][2] = lightDiffuse[0][3] = 1.0f;
		lightSpecular[0][0] = lightSpecular[0][1] = lightSpecular[0][2] = lightSpecular[0][3] = 1.0f;
		lightPosition[0][0] = lightPosition[0][1] = 1.0f;
		for (TextureStageState &stage: textureStages) {
			stage.matrix[0] = stage.matrix[5] = stage.matrix[10] = stage.matrix[15] = 1.0f;
		}
	}

	cGDriver::~cGDriver() {
		Shutdown();
		UninstallReShadeAddon();
	}

	uint32_t cGDriver::MakeVertexFormat(uint32_t, intptr_t gdElementTypePtr) {
		Log(LogCategory::Unsupported, "custom vertex-format construction requested (element pointer %p)",
		    reinterpret_cast<void *>(gdElementTypePtr));
		return UINT_MAX;
	}

	uint32_t cGDriver::MakeVertexFormat(uint32_t gdVertexFormat) {
		return RZMakeVertexFormat(gdVertexFormat);
	}

	uint32_t cGDriver::VertexFormatStride(uint32_t gdVertexFormat) {
		return RZVertexFormatStride(gdVertexFormat);
	}

	uint32_t cGDriver::VertexFormatElementOffset(uint32_t gdVertexFormat, uint32_t gdElementType, uint32_t count) {
		return RZVertexFormatElementOffset(gdVertexFormat, gdElementType, count);
	}

	uint32_t cGDriver::VertexFormatNumElements(uint32_t gdVertexFormat, uint32_t gdElementType) {
		return RZVertexFormatNumElements(gdVertexFormat, gdElementType);
	}

	void cGDriver::Clear(GLbitfield mask) {
		if (!d3dContext) {
			return;
		}

		bool const color = ClearsColor(mask) && renderTargetView;
		UINT const depthStencilFlags = depthStencilView ? D3D11DepthStencilClearFlags(mask) : 0;
		if (color) {
			++frameStats.colorClears;
			if (!viewportCullActive) ++frameStats.fullClears;
		}
		if (depthStencilFlags != 0) depthRegionScratchValid = false;

		// Like SimGLDX7, only the viewport is cleared (ClearViewport).
		bool const partial = scissorEnabled && (viewportX > 0 || viewportY > 0 ||
		                                        static_cast<int64_t>(viewportX) + viewportWidth < windowWidth ||
		                                        static_cast<int64_t>(viewportY) + viewportHeight < windowHeight);
		if (partial) {
			if (color || depthStencilFlags != 0) ClearViewport(color, depthStencilFlags);
			return;
		}

		if (color) {
			d3dContext->ClearRenderTargetView(renderTargetView.Get(), clearColor);
			reshadeEffectsInBackBuffer = false;
		}
		if (depthStencilFlags != 0) {
			d3dContext->ClearDepthStencilView(depthStencilView.Get(), depthStencilFlags, clearDepth, clearStencil);
		}
	}

	void cGDriver::ClearColor(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha) {
		clearColor[0] = red;
		clearColor[1] = green;
		clearColor[2] = blue;
		clearColor[3] = alpha;
	}

	void cGDriver::ClearDepth(GLclampd depth) {
		clearDepth = static_cast<float>(depth < 0.0 ? 0.0 : (depth > 1.0 ? 1.0 : depth));
		// On Depth16's grid too, rounded the same way as the pixel shader, so a draw at the clear depth ties.
		if (Settings::Get().depth16) clearDepth = std::ceil(clearDepth * 65536.0f) / 65536.0f;
	}

	void cGDriver::ClearStencil(GLint s) {
		clearStencil = static_cast<uint8_t>(s);
	}

	void cGDriver::ColorMask(bool flag) {
		colorWriteEnabled = flag;
	}

	void cGDriver::DepthFunc(GLenum gdFunc) {
		if (D3D11Comparison(gdFunc) == 0) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		depthFunction = static_cast<uint8_t>(gdFunc);
	}

	void cGDriver::DepthMask(bool flag) {
		depthWriteEnabled = flag;
	}

	void cGDriver::StencilFunc(GLenum gdFunc, GLint ref, GLuint mask) {
		if (D3D11Comparison(gdFunc) == 0) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		stencilFunction = static_cast<uint8_t>(gdFunc);
		stencilReference = ref;
		stencilReadMask = static_cast<uint8_t>(mask);
	}

	void cGDriver::StencilMask(GLuint mask) {
		stencilWriteMask = static_cast<uint8_t>(mask);
	}

	void cGDriver::StencilOp(GLenum fail, GLenum zfail, GLenum zpass) {
		if (D3D11StencilOperation(fail) == 0 || D3D11StencilOperation(zfail) == 0 ||
		    D3D11StencilOperation(zpass) == 0) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		stencilFailOperation = static_cast<uint8_t>(fail);
		stencilDepthFailOperation = static_cast<uint8_t>(zfail);
		stencilPassOperation = static_cast<uint8_t>(zpass);
	}

	void cGDriver::BlendFunc(GLenum sfactor, GLenum dfactor) {
		if (!IsValidBlendFunction(sfactor, dfactor)) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		sourceBlend = static_cast<uint8_t>(sfactor);
		destinationBlend = static_cast<uint8_t>(dfactor);
	}

	void cGDriver::AlphaFunc(GLenum func, GLclampf ref) {
		if (D3D11Comparison(func) == 0) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		if (alphaFunction == func && memcmp(&alphaReference, &ref, sizeof(ref)) == 0) return;
		constantsDirty |= CONSTANTS_HEADER;
		alphaFunction = static_cast<uint8_t>(func);
		alphaReference = ref;
	}

	void cGDriver::ShadeModel(GLenum mode) {
		if (mode > 1) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		shadeModel = static_cast<uint8_t>(mode);
	}

	void cGDriver::Fog(uint32_t gdFogParamType, uint32_t gdFogParam) {
		if (gdFogParamType == 0 && gdFogParam <= 2) {
			SetConstant(CONSTANTS_FOG, fogMode, static_cast<uint8_t>(gdFogParam));
			return;
		}
		if (gdFogParamType == 5 && (gdFogParam == 3 || gdFogParam == 4)) {
			// Not a shader constant: fog always uses eye-space depth.
			fogSource = static_cast<uint8_t>(gdFogParam);
			if (gdFogParam == 3)
				Log(LogCategory::Unsupported,
				    "explicit vertex fog coordinates are not implemented; using eye-space depth");
			return;
		}
		SetLastError(DriverError::INVALID_ENUM);
	}

	void cGDriver::Fog(uint32_t gdFogParamType, GLfloat const *params) {
		if (params == nullptr) {
			SetLastError(DriverError::INVALID_VALUE);
			return;
		}
		switch (gdFogParamType) {
			case 1:
				SetConstantBytes(CONSTANTS_FOG, fogColor, params, sizeof(fogColor));
				break;
			case 2:
				if (*params < 0.0f) {
					SetLastError(DriverError::INVALID_VALUE);
					return;
				}
				SetConstant(CONSTANTS_FOG, fogDensity, *params);
				break;
			case 3:
				SetConstant(CONSTANTS_FOG, fogStart, *params);
				break;
			case 4:
				SetConstant(CONSTANTS_FOG, fogEnd, *params);
				break;
			default:
				SetLastError(DriverError::INVALID_ENUM);
				break;
		}
	}

	// SimGLDX7 had no color multiplier: it switched on D3D lighting, set the material ambient to white
	// and the multiplier became D3DRS_AMBIENT, the same state LightModelAmbient writes. Mirror that so
	// the result clamps and follows the ambient material source the same way.
	void cGDriver::ColorMultiplier(float r, float g, float b) {
		SetConstant(CONSTANTS_HEADER, lightingEnabled, true);
		float const white[3]{1.0f, 1.0f, 1.0f};
		SetConstantBytes(CONSTANTS_MATERIAL, materialAmbient, white, sizeof(white));
		LightModelAmbient(r, g, b, 1.0f);
	}

	// Material diffuse alpha. Below 1 it also replaces the vertex alpha, as in SimGLDX7.
	void cGDriver::AlphaMultiplier(float a) {
		SetConstant(CONSTANTS_HEADER, lightingEnabled, true);
		SetConstant(CONSTANTS_MATERIAL, materialDiffuse[3], a);
		if (a < 1.0f) SetConstant(CONSTANTS_HEADER, diffuseFromVertex, false);
		else if (diffuseVertexColors) SetConstant(CONSTANTS_HEADER, diffuseFromVertex, true);
	}

	void cGDriver::EnableVertexColors(bool ambient, bool diffuse) {
		SetConstant(CONSTANTS_HEADER, ambientVertexColors, ambient);
		// Not a shader constant itself: AlphaMultiplier reads it.
		diffuseVertexColors = diffuse;
		SetConstant(CONSTANTS_HEADER, diffuseFromVertex, diffuse);
	}

	void cGDriver::MatrixMode(GLenum mode) {
		if (mode < 2) {
			activeMatrixMode = static_cast<uint8_t>(mode);
		} else {
			SetLastError(DriverError::INVALID_ENUM);
		}
	}

	// SC4 reloads the same matrix around many draws. The constants are rebuilt from every piece of state
	// whenever anything marks them dirty, so a load that changes nothing must not mark them.
	void cGDriver::LoadMatrix(GLfloat const *m) {
		if (m == nullptr || memcmp(matrices[activeMatrixMode], m, sizeof(matrices[activeMatrixMode])) == 0) return;
		memcpy(matrices[activeMatrixMode], m, sizeof(matrices[activeMatrixMode]));
		if (activeMatrixMode == MODEL_VIEW) {
			drawConstantsDirty = true;
			normalMatrixDirty = true;
		} else {
			constantsDirty |= CONSTANTS_PROJECTION;
			ShadowRegistry::NoteProjection(m);
		}
		clipRowsDirty = true;
	}

	void cGDriver::LoadIdentity(void) {
		float identity[16]{};
		identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
		cGDriver::LoadMatrix(identity);
	}

	void cGDriver::Enable(GLenum gdCap) {
		SetCapability(gdCap, true);
	}

	void cGDriver::Disable(GLenum gdCap) {
		SetCapability(gdCap, false);
	}

	void cGDriver::SetCapability(uint32_t gdCap, bool enabled) {
		if (gdCap >= kGDNumCapabilities || gdCap == kGDCapability_Unused0) {
			SetLastError(DriverError::INVALID_ENUM);
			return;
		}
		bool &state = gdCap == kGDCapability_Texture2D ? textureStageEnabled[activeTextureStage]
		                                               : enabledCapabilities[gdCap];
		if (state == enabled) return;
		state = enabled;
		// Only these two are constants. Texture2D reaches them through the flag inputs BindGeometryPipeline
		// compares, and ApplyRenderStates reads the rest straight from enabledCapabilities.
		if (gdCap == kGDCapability_AlphaTest || gdCap == kGDCapability_Fog) constantsDirty |= CONSTANTS_HEADER;
	}

	bool cGDriver::IsEnabled(GLenum gdCap) {
		if (gdCap >= kGDNumCapabilities || gdCap == kGDCapability_Unused0) {
			SetLastError(DriverError::INVALID_ENUM);
			return false;
		}
		return gdCap == kGDCapability_Texture2D
			       ? textureStageEnabled[activeTextureStage]
			       : enabledCapabilities[gdCap];
	}

	void cGDriver::GetBoolean(GLenum pname, bool *params) {
		if (pname != 0 || params == nullptr) {
			SetLastError(DriverError::INVALID_VALUE);
			return;
		}
		*params = pixelStoreRowLength != 0;
	}

	void cGDriver::GetInteger(GLenum pname, GLint *params) {
		if (pname != 0 || params == nullptr) {
			SetLastError(DriverError::INVALID_VALUE);
			return;
		}
		*params = static_cast<int32_t>(pixelStoreRowLength);
	}

	void cGDriver::GetFloat(GLenum pname, GLfloat *params) {
		if (pname != 0 || params == nullptr) {
			SetLastError(DriverError::INVALID_VALUE);
			return;
		}
		*params = static_cast<float>(pixelStoreRowLength);
	}

	void cGDriver::PolygonOffset(int32_t offset) {
		polygonOffset = offset;

		// Which offsets SC4 uses, to check D3D11DepthBias against them. Each value is logged once.
		static int32_t logged[8];
		static size_t loggedCount = 0;
		for (size_t i = 0; i < loggedCount; ++i) {
			if (logged[i] == offset) return;
		}
		if (loggedCount == std::size(logged)) return;
		logged[loggedCount++] = offset;
		DepthBias const bias = D3D11DepthBias(offset);
		Log(LogCategory::Capabilities, "polygon offset %d: depth bias %d, slope scale %.0f", offset, bias.units,
		    bias.slopeScale);
	}
}
