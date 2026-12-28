#include "cGDriver.h"
#include "cGDCombiner.h"
#include "SCD3D11Service.h"
#include "VertexFormatUtils.h"

#include <cassert>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace nSCD3D11 {
	// Befriended by cGDriver so the checks can reach driver state and D3D11 resources directly.
	struct cGDriverTestAccess {
		cGDriver &d;

		// Returns a subresource's texels with rows packed tightly.
		std::vector<uint8_t> Read(ID3D11Texture2D *texture, UINT level, uint32_t bytesPerPixel) {
			D3D11_TEXTURE2D_DESC description{};
			texture->GetDesc(&description);
			UINT const width = D3D11MipDimension(description.Width, level);
			UINT const height = D3D11MipDimension(description.Height, level);
			description.Width = width;
			description.Height = height;
			description.MipLevels = 1;
			description.Usage = D3D11_USAGE_STAGING;
			description.BindFlags = 0;
			description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			description.MiscFlags = 0;
			ComPtr<ID3D11Texture2D> staging;
			assert(SUCCEEDED(d.d3dDevice->CreateTexture2D(&description, nullptr, &staging)));
			d.d3dContext->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, level, nullptr);
			D3D11_MAPPED_SUBRESOURCE mapping{};
			assert(SUCCEEDED(d.d3dContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapping)));
			std::vector<uint8_t> texels(static_cast<size_t>(width) * height * bytesPerPixel);
			for (UINT y = 0; y < height; ++y) {
				memcpy(texels.data() + static_cast<size_t>(y) * width * bytesPerPixel,
				       static_cast<uint8_t const *>(mapping.pData) + static_cast<size_t>(y) * mapping.RowPitch,
				       static_cast<size_t>(width) * bytesPerPixel);
			}
			d.d3dContext->Unmap(staging.Get(), 0);
			return texels;
		}

		// RGBA of the back buffer pixel at top-left coordinates.
		uint32_t Pixel(int x, int y) {
			std::vector<uint8_t> const pixels = Read(d.backBufferTexture.Get(), 0, 4);
			uint8_t const *p = pixels.data() + (static_cast<size_t>(y) * d.windowWidth + x) * 4;
			return static_cast<uint32_t>(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3];
		}

		struct ColorVertex {
			float position[3];
			uint8_t bgra[4];
		};

		// A clip-space triangle covering the whole viewport.
		void DrawFullscreen(uint8_t r, uint8_t g, uint8_t b) {
			ColorVertex const vertices[3]{
				{{-1.0f, -1.0f, 0.0f}, {b, g, r, 255}},
				{{3.0f, -1.0f, 0.0f}, {b, g, r, 255}},
				{{-1.0f, 3.0f, 0.0f}, {b, g, r, 255}},
			};
			d.SetTexture(0, 0);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			d.DrawArrays(0, 0, 3);
		}

		void DrawsGeometry() {
			d.ClearColor(0.0f, 0.0f, 1.0f, 1.0f);
			d.Clear(0x4000);
			assert(Pixel(1, 1) == 0x0000ffff);
			DrawFullscreen(255, 0, 0);
			assert(Pixel(1, 1) == 0xff0000ff);
		}

		// SimGLDX7 cleared the viewport only. With a partial viewport (a dirty rectangle or a scroll strip) the
		// colour and depth outside it must stay, since SC4 restored them from its backing store.
		void ClearsOnlyTheViewport() {
			for (uint32_t mode: {0u, 1u}) {
				d.MatrixMode(mode);
				d.LoadIdentity();
			}
			d.MatrixMode(0);
			d.SetViewport();
			d.ClearColor(0.0f, 0.0f, 1.0f, 1.0f);
			d.ClearDepth(1.0);
			d.Clear(0x4000 | 0x1000);

			// SimGL coordinates: x 2-5, rows 2-5 from the bottom.
			d.SetViewport(2, 2, 4, 4);
			d.ClearColor(1.0f, 0.0f, 0.0f, 1.0f);
			d.ClearDepth(0.0);
			d.Clear(0x4000 | 0x1000);
			d.SetViewport();
			int const bottom = d.windowHeight - 1;
			assert(Pixel(3, bottom - 3) == 0xff0000ff);
			assert(Pixel(1, bottom - 3) == 0x0000ffff);
			assert(Pixel(6, bottom - 3) == 0x0000ffff);
			assert(Pixel(3, bottom - 6) == 0x0000ffff);
			assert(Pixel(1, 1) == 0x0000ffff);

			// Depth: a draw that passes only in front of the far plane lands outside the cleared rectangle.
			d.Enable(kGDCapability_DepthTest);
			d.DepthFunc(1);
			DrawFullscreen(0, 255, 0);
			d.Disable(kGDCapability_DepthTest);
			d.ClearDepth(1.0);
			assert(Pixel(3, bottom - 3) == 0xff0000ff);
			assert(Pixel(1, bottom - 3) == 0x00ff00ff);
			assert(Pixel(1, 1) == 0x00ff00ff);
		}

		// Draws beyond one edge of a small scissored viewport are dropped. Everything else still draws.
		void ViewportCullsOutsideDraws() {
			for (uint32_t mode: {0u, 1u}) {
				d.MatrixMode(mode);
				d.LoadIdentity();
			}
			d.MatrixMode(0);
			d.SetTexture(0, 0);
			d.ClearColor(0.0f, 0.0f, 1.0f, 1.0f);
			d.Clear(0x4000);
			d.frameStats = {};
			ColorVertex const outside[4]{
				{{1.5f, -0.5f, 0.0f}, {0, 0, 255, 255}}, {{3.0f, -0.5f, 0.0f}, {0, 0, 255, 255}},
				{{2.0f, 0.5f, 0.0f}, {0, 0, 255, 255}}, {{1.5f, 0.5f, 0.0f}, {0, 0, 255, 255}},
			};
			uint16_t const indices[]{0, 1, 2};

			// Over 90 % of the window: not tested at all.
			d.SetViewport(0, 0, d.windowWidth, d.windowHeight - 1);
			assert(!d.viewportCullActive);
			d.SetViewport(0, 0, d.windowWidth / 4, d.windowHeight / 4);
			assert(d.viewportCullActive);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, outside);
			d.DrawArrays(0, 0, 3);
			d.DrawElements(0, 3, 3, indices);
			// Quads are converted to triangles and culled the same way.
			d.DrawArrays(6, 0, 4);
			assert(d.frameStats.culledDraws == 3);
			// Points and lines are never culled.
			d.DrawArrays(3, 0, 3);
			d.DrawArrays(4, 0, 2);
			assert(d.frameStats.culledDraws == 3);
			// A matrix change moves the same vertices into the viewport.
			float translate[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -2.0f, 0, 0, 1};
			d.LoadMatrix(translate);
			d.DrawArrays(0, 0, 3);
			assert(d.frameStats.culledDraws == 3);
			d.LoadIdentity();
			DrawFullscreen(255, 0, 0);
			assert(d.frameStats.culledDraws == 3);
			assert(Pixel(1, d.windowHeight - 2) == 0xff0000ff);

			d.SetViewport();
			assert(!d.viewportCullActive);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, outside);
			d.DrawArrays(0, 0, 3);
			assert(d.frameStats.culledDraws == 3 && d.frameStats.draws == 8);
			d.frameStats = {};
		}

		std::vector<uint8_t> ReadBuffer(ID3D11Buffer *buffer, uint32_t offset, uint32_t size) {
			D3D11_BUFFER_DESC description{};
			buffer->GetDesc(&description);
			description.Usage = D3D11_USAGE_STAGING;
			description.BindFlags = 0;
			description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			ComPtr<ID3D11Buffer> staging;
			assert(SUCCEEDED(d.d3dDevice->CreateBuffer(&description, nullptr, &staging)));
			d.d3dContext->CopyResource(staging.Get(), buffer);
			D3D11_MAPPED_SUBRESOURCE mapping{};
			assert(SUCCEEDED(d.d3dContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapping)));
			uint8_t const *bytes = static_cast<uint8_t const *>(mapping.pData) + offset;
			std::vector<uint8_t> result(bytes, bytes + size);
			d.d3dContext->Unmap(staging.Get(), 0);
			return result;
		}

		void ResetGeometryCache() {
			for (auto &segment: d.indexBufferSegments) segment = {};
			for (auto &segment: d.vertexBufferSegments) segment = {};
			d.indexBufferCache.clear();
			d.vertexBufferCache.clear();
			d.activeIndexBufferSegment = d.activeVertexBufferSegment = 0;
			d.indexBufferCacheHits = d.indexBufferCacheMisses = 0;
			d.vertexCacheTrimmed = d.indexCacheTrimmed = false;
			d.dynamicVertexBuffer = d.dynamicIndexBuffer = nullptr;
		}

		// The last upload's buffers are raw pointers into the segments, so releasing a segment's buffer
		// must forget them rather than leave them dangling.
		void ReleasedSegmentsClearTheUploadBuffers() {
			ResetGeometryCache();
			uint32_t const indices[]{0, 1, 2};
			DrawFullscreen(255, 0, 0);
			ColorVertex const vertices[3]{
				{{-1.0f, -1.0f, 0.0f}, {255, 0, 0, 255}},
				{{3.0f, -1.0f, 0.0f}, {255, 0, 0, 255}},
				{{-1.0f, 3.0f, 0.0f}, {255, 0, 0, 255}},
			};
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			d.DrawElements(0, 3, 5, indices);
			assert(d.dynamicVertexBuffer == d.vertexBufferSegments[d.activeVertexBufferSegment].buffer.Get());
			assert(d.dynamicIndexBuffer == d.indexBufferSegments[d.activeIndexBufferSegment].buffer.Get());
			d.ClearCacheSegment(d.vertexBufferSegments, d.vertexBufferCache, d.activeVertexBufferSegment, true);
			assert(d.dynamicVertexBuffer == nullptr && d.dynamicIndexBuffer != nullptr);
			d.ClearCacheSegment(d.indexBufferSegments, d.indexBufferCache, d.activeIndexBufferSegment, true);
			assert(d.dynamicIndexBuffer == nullptr);
			// The next draw uploads again and draws, over a green fill.
			DrawFullscreen(0, 255, 0);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			d.DrawElements(0, 3, 5, indices);
			assert(d.dynamicVertexBuffer != nullptr && d.dynamicIndexBuffer != nullptr);
			assert(Pixel(1, 1) == 0x0000ffff);
		}

		// Segments stay bound at offset 0 and draws start at their upload, so later uploads in a segment
		// draw through every path without rebinding the segment.
		void DrawsStartAtTheirUpload() {
			ResetGeometryCache();
			d.InvalidateD3D11StateCache();
			DrawFullscreen(255, 0, 0);
			ID3D11Buffer *const vertexSegment = d.appliedVertexBuffer;
			DrawFullscreen(0, 255, 0);
			assert(d.dynamicVertexBufferOffset != 0 && d.appliedVertexBuffer == vertexSegment);
			assert(Pixel(1, 1) == 0x00ff00ff);

			// A square as a native list and as a fan, so the fan's converted indices differ from the list's.
			ColorVertex square[4]{
				{{-1.0f, -1.0f, 0.0f}, {}}, {{1.0f, -1.0f, 0.0f}, {}},
				{{1.0f, 1.0f, 0.0f}, {}}, {{-1.0f, 1.0f, 0.0f}, {}},
			};
			auto const paint = [&](uint8_t r, uint8_t g, uint8_t b) {
				for (ColorVertex &vertex: square) {
					vertex.bgra[0] = b;
					vertex.bgra[1] = g;
					vertex.bgra[2] = r;
					vertex.bgra[3] = 255;
				}
				d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, square);
			};
			uint16_t const shortIndices[]{0, 1, 2, 0, 2, 3};
			uint32_t const longIndices[]{0, 1, 2, 0, 2, 3};
			uint32_t const fanIndices[]{0, 1, 2, 3};

			paint(0, 0, 255);
			d.DrawElements(0, 6, 3, shortIndices);
			assert(Pixel(1, 1) == 0x0000ffff);
			ID3D11Buffer *const indexSegment = d.appliedIndexBuffer;
			paint(255, 255, 0);
			d.DrawElements(0, 6, 5, longIndices);
			assert(Pixel(1, 1) == 0xffff00ff && d.dynamicIndexBufferOffset != 0);
			assert(d.appliedIndexBuffer == indexSegment && d.appliedIndexFormat == DXGI_FORMAT_R32_UINT);
			paint(255, 0, 255);
			d.DrawElements(2, 4, 5, fanIndices);
			assert(Pixel(1, 1) == 0xff00ffff);
			paint(0, 255, 255);
			uint64_t const indexMisses = d.indexBufferCacheMisses;
			d.DrawArrays(2, 0, 4);
			assert(Pixel(1, 1) == 0x00ffffff);
			assert(d.appliedVertexBuffer == vertexSegment && d.appliedIndexBuffer == indexSegment);
			// A converted fan's indices depend only on its vertex count: other vertices reuse them.
			paint(255, 128, 0);
			uint64_t const indexHits = d.indexBufferCacheHits;
			d.DrawArrays(2, 0, 4);
			assert(Pixel(1, 1) == 0xff8000ff);
			assert(d.indexBufferCacheMisses == indexMisses + 1 && d.indexBufferCacheHits == indexHits + 1);
			ResetGeometryCache();
		}

		// A native 32-bit line list [0, 1] once hashed exactly like a converted fan uploading [5, 0, 1].
		void IndexKeysDoNotAlias() {
			ColorVertex vertices[6]{};
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			uint32_t const lineIndices[]{0, 1};
			uint32_t const fanIndices[]{5, 0, 1};
			for (bool lineFirst: {true, false}) {
				ResetGeometryCache();
				for (int draw = 0; draw < 2; ++draw) {
					bool const line = (draw == 0) == lineFirst;
					if (line) d.DrawElements(4, 2, 5, lineIndices);
					else d.DrawElements(2, 3, 5, fanIndices);
					uint32_t const *expected = line ? lineIndices : fanIndices;
					uint32_t const bytes = (line ? 2u : 3u) * sizeof(uint32_t);
					assert(ReadBuffer(d.dynamicIndexBuffer, d.dynamicIndexBufferOffset, bytes) ==
						std::vector<uint8_t>(reinterpret_cast<uint8_t const *>(expected),
						                     reinterpret_cast<uint8_t const *>(expected) + bytes));
				}
				assert(d.indexBufferCacheMisses == 2 && d.indexBufferCacheHits == 0);
				assert(d.indexBufferCache.size() == 2);
			}
		}

		template <typename T>
		std::vector<uint8_t> Bytes(T const *values, size_t count) {
			return {reinterpret_cast<uint8_t const *>(values), reinterpret_cast<uint8_t const *>(values) + count * sizeof(T)};
		}

		std::vector<uint8_t> UploadedIndices(uint32_t bytes) {
			return ReadBuffer(d.dynamicIndexBuffer, d.dynamicIndexBufferOffset, bytes);
		}

		void IndexUploadsUseFinalContents() {
			std::vector<ColorVertex> vertices(400);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices.data());
			ResetGeometryCache();

			// 16-bit indices above 255, uploaded natively.
			uint16_t const wide16[]{300, 301, 302, 256, 399, 300};
			d.DrawElements(0, 6, 3, wide16);
			assert(UploadedIndices(sizeof(wide16)) == Bytes(wide16, 6));
			assert(d.indexBufferCache.count(IndexCacheKey(DXGI_FORMAT_R16_UINT, wide16, 6)) == 1);

			// The same values as 32-bit indices are a different upload.
			uint32_t const wide32[]{300, 301, 302, 256, 399, 300};
			d.DrawElements(0, 6, 5, wide32);
			assert(UploadedIndices(sizeof(wide32)) == Bytes(wide32, 6));
			assert(d.indexBufferCacheMisses == 2 && d.indexBufferCacheHits == 0);

			// A 16-bit fan converts to the 32-bit list [300, 301, 302, 300, 302, 256], hashed as uploaded.
			uint16_t const fan16[]{300, 301, 302, 256};
			uint32_t const fanList[]{300, 301, 302, 300, 302, 256};
			d.DrawElements(2, 4, 3, fan16);
			assert(UploadedIndices(sizeof(fanList)) == Bytes(fanList, 6));
			assert(d.indexBufferCache.count(IndexCacheKey(DXGI_FORMAT_R32_UINT, fanList, 6)) == 1);
			assert(d.indexBufferCacheMisses == 3);

			// A native list with those exact 32-bit contents reuses the converted upload, and vice versa.
			d.DrawElements(0, 6, 5, fanList);
			uint32_t const fan32[]{300, 301, 302, 256};
			d.DrawElements(2, 4, 5, fan32);
			assert(d.indexBufferCacheMisses == 3 && d.indexBufferCacheHits == 2);
			assert(UploadedIndices(sizeof(fanList)) == Bytes(fanList, 6));
		}

		bool Rejected() {
			bool const invalid = d.lastError == cGDriver::DriverError::INVALID_VALUE;
			d.lastError = cGDriver::DriverError::OK;
			return invalid;
		}

		// Every input below would fault if the driver read the source memory it points at.
		void OversizedInputsFailBeforeReading() {
			void *const noAccess = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_NOACCESS);
			void const *const nearTop = reinterpret_cast<void const *>(uintptr_t{0xFFFFF000u});
			assert(noAccess != nullptr);
			d.lastError = cGDriver::DriverError::OK;

			uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			d.LoadTextureLevel(texture, 0, INT32_MAX, 0, 2, 2, 3, 1, 0, noAccess);
			assert(Rejected());
			d.LoadTextureLevel(texture, 0, 0, INT32_MAX, 2, 2, 3, 1, 0, noAccess);
			assert(Rejected());
			// A row pitch that still fits 32 bits, but whose second row lies past the address space.
			d.LoadTextureLevel(texture, 0, 0, 0, 2, 2, 3, 1, 0x3FFFFFFF, nearTop);
			assert(Rejected());
			if (d.supportedExtensions.textureCompression) {
				uint32_t const compressed = static_cast<uint32_t>(d.CreateTexture(5, 8, 8, 1, 0));
				d.LoadTextureLevel(compressed, 0, 0, 0, 8, 8, 7, 0, 0x7FFFFFFC, nearTop);
				assert(Rejected());
				d.DeleteTextures(1, &compressed);
			}

			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0x40000000, noAccess);
			d.DrawArrays(0, 0, 5);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, nearTop);
			d.DrawArrays(0, 0, 1000);
			d.DrawArrays(0, INT32_MAX, 3);
			uint32_t const indices[]{0, 1, UINT32_MAX - 1};
			d.DrawElements(0, 3, 5, indices);

			int32_t before[4]{};
			d.GetViewport(before);
			d.SetViewport(INT32_MAX, 0, 10, 10);
			assert(Rejected());
			d.SetViewport(0, INT32_MAX - 5, 10, 10);
			assert(Rejected());
			int32_t after[4]{};
			d.GetViewport(after);
			assert(memcmp(before, after, sizeof(before)) == 0);
			d.SetViewport(INT32_MAX - 10, 0, 10, 10);
			assert(!Rejected());
			d.SetViewport();

			d.DeleteTextures(1, &texture);
			VirtualFree(noAccess, 0, MEM_RELEASE);
		}

		uint64_t VertexUploads() {
			return d.vertexBufferCacheHits + d.vertexBufferCacheMisses;
		}

		// Terrain draws that streamed their vertices.
		uint64_t TerrainUploads() {
			return d.frameStats.terrainDraws;
		}

		void TerrainDrawsStayInReservation() {
			uint32_t const stride = RZVertexFormatStride(kGDVertexFormat_V3F_C4UB_2T2F);
			uint32_t const capacity = d.MaxVertices(0);
			d.Reset();

			// Exact capacity, then continuations that would run or wrap past it.
			assert(d.GetVertices(0, capacity) != 0);
			assert(d.ContinueVertices(0, 1) == 0);
			d.ReleaseVertices(0);
			assert(d.GetVertices(0, 100) != 0);
			assert(d.ContinueVertices(0, UINT32_MAX) == 0);
			assert(d.ContinueVertices(0, UINT32_MAX - 98) == 0);
			assert(d.ContinueVertices(0, capacity - 100) != 0);
			assert(d.ContinueVertices(0, 1) == 0);
			d.ReleaseVertices(0);

			// A 100-vertex reservation in the middle of the backing store.
			d.Reset();
			assert(d.GetVertices(0, 50) != 0);
			d.ReleaseVertices(0);
			assert(d.GetVertices(0, 100) != 0);
			uint64_t uploads = TerrainUploads();
			d.DrawPrims(0, 0, nullptr, 3 * stride);
			assert(TerrainUploads() == uploads); // still locked
			d.ReleaseVertices(0);

			d.DrawPrims(0, 0, nullptr, 101 * stride);
			assert(TerrainUploads() == uploads);
			d.DrawPrims(0, 0, nullptr, 100 * stride);
			assert(TerrainUploads() == ++uploads);

			uint16_t outside[]{0, 1, 100};
			d.DrawPrimsIndexed(0, 0, 3, outside);
			assert(TerrainUploads() == uploads);
			outside[2] = 99;
			d.DrawPrimsIndexed(0, 0, 3, outside);
			assert(TerrainUploads() == ++uploads);

			d.Reset();
			d.DrawPrims(0, 0, nullptr, 3 * stride);
			d.DrawPrimsIndexed(0, 0, 3, outside);
			assert(TerrainUploads() == uploads);

			// SC4 reserves nearly the whole buffer and draws about 15 vertices from it. Only the vertices a
			// draw reads are streamed: uploading the reservation cost 1.4 MB per terrain draw. An indexed
			// draw streams its index range only, and terrain vertices never enter the geometry cache.
			ResetGeometryCache();
			d.Reset();
			assert(d.GetVertices(0, capacity) != 0);
			d.ReleaseVertices(0);
			auto const streamed = [&] {
				return d.terrainVertexStream.segments[d.terrainVertexStream.active].cursor;
			};
			uint32_t const before = streamed();
			uint16_t middle[]{4, 5, 6};
			d.DrawPrimsIndexed(0, 0, 3, middle);
			assert(streamed() == before + 3 * sizeof(D3D11Vertex));
			d.DrawPrims(0, 0, nullptr, 4 * stride);
			assert(streamed() == before + 7 * sizeof(D3D11Vertex));
			assert(d.vertexBufferCache.empty());
		}

		float UploadedX(uint32_t vertex) {
			std::vector<uint8_t> const bytes = ReadBuffer(
				d.dynamicVertexBuffer, d.dynamicVertexBufferOffset + vertex * sizeof(D3D11Vertex),
				sizeof(float));
			float x;
			memcpy(&x, bytes.data(), sizeof(x));
			return x;
		}

		// Cached uploads must never outlive the data they were made from.
		void CachedVerticesFollowTheirSource() {
			ResetGeometryCache();
			d.vertexBufferCacheHits = d.vertexBufferCacheMisses = 0;

			// Content keys: rewriting the same memory is a new upload, restoring it a hit.
			ColorVertex vertices[3]{};
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			d.DrawArrays(0, 0, 3);
			vertices[2].position[0] = 7.0f;
			d.DrawArrays(0, 0, 3);
			assert(d.vertexBufferCacheMisses == 2 && UploadedX(2) == 7.0f);
			vertices[2].position[0] = 0.0f;
			d.DrawArrays(0, 0, 3);
			assert(d.vertexBufferCacheMisses == 2 && d.vertexBufferCacheHits == 1 && UploadedX(2) == 0.0f);

			// Terrain streams every draw: a reservation that wraps back to the same offset is drawn with its
			// new contents, and never touches the cache.
			uint32_t const stride = RZVertexFormatStride(kGDVertexFormat_V3F_C4UB_2T2F);
			uint32_t const capacity = d.MaxVertices(0);
			auto writeX = [&](uint32_t address, float x) {
				memcpy(reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(address)), &x, sizeof(x));
			};
			d.Reset();
			uint32_t const first = d.GetVertices(0, 20);
			writeX(first, 1.0f);
			d.ReleaseVertices(0);
			d.DrawPrims(0, 0, nullptr, 20 * stride);
			assert(UploadedX(0) == 1.0f);
			assert(d.GetVertices(0, capacity - 20) != 0);
			d.ReleaseVertices(0);
			uint32_t const wrapped = d.GetVertices(0, 20);
			assert(wrapped == first);
			writeX(wrapped, 2.0f);
			d.ReleaseVertices(0);
			d.DrawPrims(0, 0, nullptr, 20 * stride);
			assert(UploadedX(0) == 2.0f);
			assert(d.vertexBufferCacheMisses == 2 && d.vertexBufferCacheHits == 1);

			// Device recreation drops every cached upload.
			assert(d.RecoverD3D11Device());
			assert(d.vertexBufferCache.empty() && d.indexBufferCache.empty());
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			d.DrawArrays(0, 0, 3);
			assert(d.vertexBufferCacheMisses == 3 && UploadedX(2) == 0.0f);
		}

		struct TerrainVertex {
			float position[3];
			uint8_t bgra[4];
			float texCoords[2][2];
		};

		// Reserves the whole terrain buffer as SC4 does, writes a clip-space rectangle at its vertices
		// [first, first + 4) and draws it as two indexed triangles.
		void DrawTerrainRect(float left, float right, uint8_t r, uint8_t g, uint8_t b, uint16_t first = 0) {
			uint32_t const address = d.GetVertices(0, d.MaxVertices(0));
			assert(address != 0);
			TerrainVertex *const vertices = reinterpret_cast<TerrainVertex *>(static_cast<uintptr_t>(address)) + first;
			float const corners[4][2]{{left, -1.0f}, {right, -1.0f}, {right, 1.0f}, {left, 1.0f}};
			for (int i = 0; i < 4; ++i) {
				vertices[i] = {{corners[i][0], corners[i][1], 0.0f}, {b, g, r, 255}, {}};
			}
			d.ReleaseVertices(0);
			uint16_t indices[6]{first, static_cast<uint16_t>(first + 1), static_cast<uint16_t>(first + 2), first,
			                    static_cast<uint16_t>(first + 2), static_cast<uint16_t>(first + 3)};
			d.DrawPrimsIndexed(0, 0, 6, indices);
		}

		// Terrain draws stream only their index range and draw it with SC4's own indices, offset back to the
		// range's first vertex, between and under ordinary draws.
		void TerrainDrawsReadTheirIndexRange() {
			assert(RZVertexFormatStride(kGDVertexFormat_V3F_C4UB_2T2F) == sizeof(TerrainVertex));
			for (uint32_t mode: {0u, 1u}) {
				d.MatrixMode(mode);
				d.LoadIdentity();
			}
			d.MatrixMode(0);
			d.SetViewport();
			d.SetTexture(0, 0);
			d.ClearColor(0.0f, 0.0f, 1.0f, 1.0f);
			d.Clear(0x4000);
			d.Reset();
			ResetGeometryCache();
			d.frameStats = {};

			// The second starts at reservation vertex 5: only vertices 5-8 are streamed, and its indices 5-8
			// must still reach them. The same indices then hit the index cache from another start.
			DrawTerrainRect(-1.0f, 0.0f, 255, 0, 0);
			DrawTerrainRect(0.0f, 1.0f, 0, 255, 0, 5);
			assert(Pixel(1, 1) == 0xff0000ff && Pixel(d.windowWidth - 2, 1) == 0x00ff00ff);
			uint64_t const indexHits = d.indexBufferCacheHits;
			DrawTerrainRect(0.0f, 1.0f, 255, 255, 0, 5);
			assert(Pixel(d.windowWidth - 2, 1) == 0xffff00ff && d.indexBufferCacheHits == indexHits + 1);
			assert(d.frameStats.terrainDraws == 3 && d.vertexBufferCache.empty());

			// Terrain and model draws keep their order.
			DrawTerrainRect(-1.0f, 1.0f, 255, 0, 0);
			DrawFullscreen(0, 0, 255);
			assert(Pixel(1, 1) == 0x0000ffff);
			DrawTerrainRect(-1.0f, 1.0f, 255, 0, 255);
			assert(Pixel(1, 1) == 0xff00ffff);
			d.frameStats = {};
		}

		// Leaves the immediate context in a state that would break the next draw if not cleaned up.
		static void __stdcall ClobberingCallback(SCD3D11FrameContext const *frame, void *) {
			if (frame->event != SCD3D11_EVENT_RENDER) return;
			ID3D11DeviceContext *const context = frame->context;
			D3D11_VIEWPORT const tiny{0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
			context->RSSetViewports(1, &tiny);
			context->OMSetRenderTargets(0, nullptr, nullptr);
			context->PSSetShader(nullptr, nullptr, 0);
			context->IASetInputLayout(nullptr);
		}

		void FrameCallbackCleanupOnlyWhenNeeded() {
			d.SetViewport();
			DrawFullscreen(0, 0, 255);
			d.Flush();
			// No callback: the cached pipeline bindings survive the frame.
			assert(d.geometryPipelineBound && d.appliedPixelShader != nullptr);
			DrawFullscreen(0, 255, 0);
			assert(Pixel(1, 1) == 0x00ff00ff && Pixel(d.windowWidth - 2, d.windowHeight - 2) == 0x00ff00ff);

			assert(SCD3D11RegisterFrameCallback(ClobberingCallback, this));
			d.Flush();
			assert(!d.geometryPipelineBound && d.appliedPixelShader == nullptr);
			DrawFullscreen(255, 255, 0);
			assert(Pixel(1, 1) == 0xffff00ff && Pixel(d.windowWidth - 2, d.windowHeight - 2) == 0xffff00ff);
			assert(SCD3D11UnregisterFrameCallback(ClobberingCallback, this));
		}

		// A plugin that hooks IDXGISwapChain::Present the way old dgVoodoo-era overlays do: it draws inside the
		// call and leaves its own render target bound, with no depth view. Every later frame must still reach
		// SCD3D11's back buffer.
		using PresentFunction = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain *, UINT, UINT);
		static inline PresentFunction originalPresent = nullptr;
		static inline ID3D11RenderTargetView *foreignTarget = nullptr;

		static HRESULT STDMETHODCALLTYPE StealingPresent(IDXGISwapChain *swapChain, UINT interval, UINT flags) {
			ComPtr<ID3D11Device> device;
			ComPtr<ID3D11DeviceContext> context;
			if (SUCCEEDED(swapChain->GetDevice(IID_PPV_ARGS(&device)))) device->GetImmediateContext(&context);
			if (context) context->OMSetRenderTargets(1, &foreignTarget, nullptr);
			return originalPresent(swapChain, interval, flags);
		}

		void PresentHookCannotStealTheRenderTarget() {
			D3D11_TEXTURE2D_DESC description{};
			description.Width = description.Height = 4;
			description.MipLevels = description.ArraySize = 1;
			description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			description.SampleDesc.Count = 1;
			description.BindFlags = D3D11_BIND_RENDER_TARGET;
			ComPtr<ID3D11Texture2D> texture;
			assert(SUCCEEDED(d.d3dDevice->CreateTexture2D(&description, nullptr, &texture)));
			ComPtr<ID3D11RenderTargetView> target;
			assert(SUCCEEDED(d.d3dDevice->CreateRenderTargetView(texture.Get(), nullptr, &target)));
			foreignTarget = target.Get();

			// IDXGISwapChain::Present is slot 8 of the vtable every swap chain of this kind shares.
			void **const vtable = *reinterpret_cast<void ***>(d.swapChain.Get());
			DWORD protection = 0;
			assert(VirtualProtect(&vtable[8], sizeof(void *), PAGE_READWRITE, &protection));
			originalPresent = reinterpret_cast<PresentFunction>(vtable[8]);
			vtable[8] = reinterpret_cast<void *>(&StealingPresent);

			d.SetViewport();
			DrawFullscreen(0, 0, 255);
			d.Flush();
			DrawFullscreen(255, 0, 0);
			bool const drawnToBackBuffer = Pixel(1, 1) == 0xff0000ff;

			vtable[8] = reinterpret_cast<void *>(originalPresent);
			DWORD ignored = 0;
			VirtualProtect(&vtable[8], sizeof(void *), protection, &ignored);
			foreignTarget = nullptr;
			assert(drawnToBackBuffer);

			// Without a hook, the cached bindings still survive the frame.
			d.Flush();
			assert(d.geometryPipelineBound);
		}

		// Uploads a width x height rectangle whose source rows are rowLength texels wide (0 = width),
		// then checks the whole level against a CPU model of the texture.
		void UploadAndCompare(uint32_t texture, std::vector<uint8_t> &model, uint32_t textureWidth,
		                      uint32_t texelBytes, int32_t x, int32_t y, int32_t width, int32_t height,
		                      uint32_t rowLength, uint32_t format, uint32_t type, uint32_t sourceTexelBytes,
		                      uint8_t seed) {
			uint32_t const sourceWidth = rowLength ? rowLength : static_cast<uint32_t>(width);
			std::vector<uint8_t> source(static_cast<size_t>(sourceWidth) * height * sourceTexelBytes, 0xEE);
			for (int32_t row = 0; row < height; ++row) {
				for (int32_t column = 0; column < width; ++column) {
					uint8_t *texel = source.data() + (static_cast<size_t>(row) * sourceWidth + column) * sourceTexelBytes;
					for (uint32_t byte = 0; byte < sourceTexelBytes; ++byte) {
						texel[byte] = static_cast<uint8_t>(seed + row * 16 + column * 4 + byte);
					}
					// The texture's own layout: BGRA8 and B4G4R4A4 copy through, RGBA8 swaps red and blue.
					uint8_t *destination = model.data() + (static_cast<size_t>(y + row) * textureWidth + x + column) * texelBytes;
					memcpy(destination, texel, texelBytes);
					if (format == 1) std::swap(destination[0], destination[2]);
				}
			}
			d.LoadTextureLevel(texture, 0, x, y, width, height, format, type, rowLength, source.data());
			assert(Read(d.textures[texture].texture.Get(), 0, texelBytes) == model);
		}

		void TextureUploadsHonorRowPitch() {
			std::vector<uint8_t>().swap(d.textureUploadScratch);
			for (uint32_t internalFormat: {1u, 2u}) {
				bool const bgra8 = internalFormat == 1;
				uint32_t const texelBytes = bgra8 ? 4 : 2;
				uint32_t const type = bgra8 ? 1 : 13;
				uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(internalFormat, 8, 6, 1, 0));
				assert(texture != 0);
				std::vector<uint8_t> model(8 * 6 * texelBytes);
				UploadAndCompare(texture, model, 8, texelBytes, 0, 0, 8, 6, 0, 3, type, texelBytes, 1);
				UploadAndCompare(texture, model, 8, texelBytes, 0, 0, 8, 6, 11, 3, type, texelBytes, 2);
				UploadAndCompare(texture, model, 8, texelBytes, 2, 1, 3, 4, 0, 3, type, texelBytes, 3);
				UploadAndCompare(texture, model, 8, texelBytes, 5, 2, 3, 4, 7, 3, type, texelBytes, 4);
				// Matching layouts never touch the conversion scratch.
				assert(d.textureUploadScratch.capacity() == 0);
				if (bgra8) {
					// RGBA still converts, padded or not.
					UploadAndCompare(texture, model, 8, 4, 1, 1, 4, 3, 6, 1, 1, 4, 5);
					UploadAndCompare(texture, model, 8, 4, 0, 3, 8, 3, 0, 1, 1, 4, 6);
					assert(d.textureUploadScratch.capacity() != 0);
					std::vector<uint8_t>().swap(d.textureUploadScratch);
				}
				d.DeleteTextures(1, &texture);
			}
		}

		struct LitVertex {
			float position[3];
			float normal[3];
			uint8_t bgra[4];
		};

		// Directional light along +z onto a +z-facing triangle: white, or black once the model-view
		// turns the normal away.
		void DrawLit() {
			LitVertex const vertices[3]{
				{{-1.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0, 0, 0, 255}},
				{{3.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0, 0, 0, 255}},
				{{-1.0f, 3.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0, 0, 0, 255}},
			};
			d.SetTexture(0, 0);
			d.InterleavedArrays(kGDVertexFormat_V3F_N3F_C4UB, 0, vertices);
			d.DrawArrays(0, 0, 3);
		}

		void NormalMatrixFollowsModelView() {
			float const towardViewer[3]{0.0f, 0.0f, 1.0f};
			float const turned[16]{-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1}; // 180 degrees about y
			d.EnableLighting(true);
			d.EnableLight(0, true);
			d.EnableVertexColors(false, false);
			d.LightDirection(0, towardViewer);
			d.MatrixMode(0);
			d.LoadIdentity();
			DrawLit();
			assert(Pixel(1, 1) == 0xffffffff && !d.normalMatrixDirty);
			DrawLit();
			assert(Pixel(1, 1) == 0xffffffff && !d.normalMatrixDirty);

			d.LoadMatrix(turned);
			assert(d.normalMatrixDirty);
			DrawLit();
			assert(Pixel(1, 1) == 0x000000ff && !d.normalMatrixDirty);

			// The projection matrix does not feed the normal matrix.
			d.MatrixMode(1);
			d.LoadIdentity();
			assert(!d.normalMatrixDirty);
			d.MatrixMode(0);
			d.LoadIdentity();
			DrawLit();
			assert(Pixel(1, 1) == 0xffffffff);
			d.EnableLighting(false);
		}

		// SimGLDX7 semantics: ColorMultiplier is the clamped D3D ambient, AlphaMultiplier replaces the vertex
		// alpha, and the TexEnv color is one texture factor whichever stage is active when it is set.
		void MatchesDirect3D7Lighting() {
			d.EnableVertexColors(true, true);
			d.ColorMultiplier(2.0f, 0.25f, -1.0f);
			DrawFullscreen(255, 255, 255);
			assert(Pixel(1, 1) == 0xff4000ff);
			d.AlphaMultiplier(0.25f);
			DrawFullscreen(255, 255, 255);
			assert(Pixel(1, 1) == 0xff400040);
			d.AlphaMultiplier(1.0f);
			DrawFullscreen(255, 255, 255);
			assert(Pixel(1, 1) == 0xff4000ff);
			d.EnableLighting(false);

			uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			cGDCombiner constant{};
			constant.RGBParams[0].SourceType = 2;
			constant.AlphaParams[0].SourceType = 2;
			d.SetCombiner(constant, 0);
			float const shadow[4]{0.0f, 0.25f, 1.0f, 1.0f};
			d.TexStage(1);
			d.TexEnv(0, 1, shadow);
			d.TexStage(0);
			ColorVertex const vertices[3]{
				{{-1.0f, -1.0f, 0.0f}, {0, 0, 0, 255}},
				{{3.0f, -1.0f, 0.0f}, {0, 0, 0, 255}},
				{{-1.0f, 3.0f, 0.0f}, {0, 0, 0, 255}},
			};
			d.SetTexture(texture, 0);
			d.Enable(kGDCapability_Texture2D);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, vertices);
			d.DrawArrays(0, 0, 3);
			assert(Pixel(1, 1) == 0x0040ffff);

			float const white[4]{1.0f, 1.0f, 1.0f, 1.0f};
			d.TexEnv(0, 1, white);
			d.TexEnv(0, 0, 1);
			d.DeleteTextures(1, &texture);
		}

		struct FullVertex {
			float position[3];
			float normal[3];
			uint8_t bgra[4];
			float texCoord[2][2];
		};

		FullVertex fullVertices[3]{
			{{-1.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {10, 20, 30, 255}, {{0.0f, 0.0f}, {0.0f, 0.0f}}},
			{{3.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {10, 20, 30, 255}, {{2.0f, 0.0f}, {2.0f, 0.0f}}},
			{{-1.0f, 3.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {10, 20, 30, 255}, {{0.0f, 2.0f}, {0.0f, 2.0f}}},
		};
		bool drawNormals = true;

		void DrawFull() {
			if (drawNormals) d.InterleavedArrays(kGDVertexFormat_V3F_N3F_C4UB_2T2F, 0, fullVertices);
			else d.InterleavedArrays(kGDVertexFormat_V3F_C4UB_2T2F, 0, fullVertices); // only the flags matter here
			d.DrawArrays(0, 0, 3);
		}

		std::vector<uint8_t> ReadWholeBuffer(ID3D11Buffer *buffer) {
			D3D11_BUFFER_DESC description{};
			buffer->GetDesc(&description);
			return ReadBuffer(buffer, 0, description.ByteWidth);
		}

		// Both constant buffers as the GPU sees them, per-draw then per-state.
		std::vector<uint8_t> UploadedConstants() {
			std::vector<uint8_t> constants = ReadWholeBuffer(d.drawConstantBuffer.Get());
			std::vector<uint8_t> const state = ReadWholeBuffer(d.stateConstantBuffer.Get());
			constants.insert(constants.end(), state.begin(), state.end());
			return constants;
		}

		// The constants a setter leaves behind must equal a from-scratch rebuild, on the CPU and the GPU.
		template <typename Setter>
		void CheckConstants(char const *name, Setter const &setter) {
			DrawFull();
			std::vector<uint8_t> const before = UploadedConstants();
			setter();
			DrawFull();
			std::vector<uint8_t> const incremental = UploadedConstants();
			bool const cached = ReadWholeBuffer(d.stateConstantBuffer.Get()) == d.constantBufferCache;
			d.constantsDirty = d.drawConstantsDirty = true;
			d.constantBufferCache.clear();
			DrawFull();
			bool const fresh = UploadedConstants() == incremental;
			if (!cached || incremental == before || !fresh) {
				std::fprintf(stderr, "constants wrong after %s (cached %d, changed %d, fresh %d)\n", name,
				             cached, incremental != before, fresh);
				assert(false);
			}
		}

		void ConstantsFollowEverySetter() {
			uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			d.SetTexture(texture, 0);
			d.TexStage(0);
			d.Enable(kGDCapability_Texture2D);
			float const color[4]{0.1f, 0.2f, 0.3f, 0.4f};
			float const other[4]{0.5f, 0.6f, 0.7f, 0.8f};
			float const scaled[16]{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
			float const value = 0.5f, start = 2.0f, end = 3.0f, shininess = 8.0f;

			CheckConstants("AlphaFunc", [&] { d.AlphaFunc(4, 0.5f); });
			CheckConstants("Enable(AlphaTest)", [&] { d.Enable(kGDCapability_AlphaTest); });
			CheckConstants("Disable(AlphaTest)", [&] { d.Disable(kGDCapability_AlphaTest); });
			CheckConstants("Enable(Fog)", [&] { d.Enable(kGDCapability_Fog); });
			CheckConstants("Fog(mode)", [&] { d.Fog(0, 2u); });
			CheckConstants("Fog(color)", [&] { d.Fog(1, color); });
			CheckConstants("Fog(density)", [&] { d.Fog(2, &value); });
			CheckConstants("Fog(start)", [&] { d.Fog(3, &start); });
			CheckConstants("Fog(end)", [&] { d.Fog(4, &end); });
			CheckConstants("ColorMultiplier", [&] { d.ColorMultiplier(0.5f, 0.25f, 0.125f); });
			CheckConstants("AlphaMultiplier", [&] { d.AlphaMultiplier(0.25f); });
			CheckConstants("EnableVertexColors", [&] { d.EnableVertexColors(false, true); });
			CheckConstants("LoadMatrix(model-view)", [&] { d.MatrixMode(0); d.LoadMatrix(scaled); });
			CheckConstants("LoadIdentity(model-view)", [&] { d.LoadIdentity(); });
			CheckConstants("LoadMatrix(projection)", [&] { d.MatrixMode(1); d.LoadMatrix(scaled); d.MatrixMode(0); });
			CheckConstants("LoadIdentity(projection)", [&] { d.MatrixMode(1); d.LoadIdentity(); d.MatrixMode(0); });
			CheckConstants("EnableLight", [&] { d.EnableLight(1, true); });
			CheckConstants("LightModelAmbient", [&] { d.LightModelAmbient(0.1f, 0.2f, 0.3f, 1.0f); });
			CheckConstants("LightColor(parameter)", [&] { d.LightColor(0, 1, color); });
			CheckConstants("LightColor(all)", [&] { d.LightColor(1, other, color, other); });
			CheckConstants("LightPosition", [&] { d.LightPosition(2, other); });
			CheckConstants("LightDirection", [&] { d.LightDirection(0, color); });
			CheckConstants("MaterialColor(parameter)", [&] { d.MaterialColor(3, color); });
			CheckConstants("MaterialColor(shininess)", [&] { d.MaterialColor(4, &shininess); });
			CheckConstants("MaterialColor(all)", [&] { d.MaterialColor(other, color, other, other, 16.0f); });
			CheckConstants("EnableLighting(false)", [&] { d.EnableLighting(false); });
			CheckConstants("EnableLighting(true)", [&] { d.EnableLighting(true); });
			CheckConstants("TexEnv(mode)", [&] { d.TexEnv(0, 0, 2); });
			CheckConstants("TexEnv(color)", [&] { d.TexEnv(0, 1, color); });
			CheckConstants("TexStageCoord", [&] { d.TexStageCoord(1); });
			CheckConstants("TexStageMatrix", [&] { d.TexStageMatrix(scaled, 4, 4, 0); });
			CheckConstants("TexStageCombine(mode)", [&] {
				d.TexStageCombine(static_cast<eGDTextureStageCombineParamType>(1),
				                  static_cast<eGDTextureStageCombineModeParam>(3));
			});
			CheckConstants("TexStageCombine(source)", [&] {
				d.TexStageCombine(static_cast<eGDTextureStageCombineSourceParamType>(1),
				                  static_cast<eGDTextureStageCombineSourceParam>(3));
			});
			CheckConstants("TexStageCombine(operand)", [&] {
				d.TexStageCombine(static_cast<eGDTextureStageCombineOperandType>(4), static_cast<eGDBlend>(3));
			});
			CheckConstants("TexStageCombine(scale)", [&] {
				d.TexStageCombine(static_cast<eGDTextureStageCombineScaleParamType>(0),
				                  static_cast<eGDTextureStageCombineScaleParam>(2));
			});
			CheckConstants("SetCombiner", [&] {
				cGDCombiner combiner{};
				combiner.RGBCombineMode = 4;
				combiner.RGBParams[2].SourceType = 2;
				d.SetCombiner(combiner, 1);
			});
			CheckConstants("TexStage(1) setters", [&] { d.TexStage(1); d.TexEnv(0, 0, 3); d.TexStage(0); });
			CheckConstants("SetTexture(none)", [&] { d.SetTexture(0, 0); });
			CheckConstants("SetTexture", [&] { d.SetTexture(texture, 0); });
			CheckConstants("Disable(Texture2D)", [&] { d.Disable(kGDCapability_Texture2D); });
			CheckConstants("Enable(Texture2D)", [&] { d.Enable(kGDCapability_Texture2D); });
			CheckConstants("vertex format without normals", [&] { drawNormals = false; });
			CheckConstants("vertex format with normals", [&] { drawNormals = true; });

			// Identical draws rebuild and upload nothing. Losing the bindings does not force an upload either:
			// a rebuild would put back the byte flipped in the cache.
			DrawFull();
			std::vector<uint8_t> const drawConstants = ReadWholeBuffer(d.drawConstantBuffer.Get());
			d.constantBufferCache[0] ^= 1;
			DrawFull();
			assert(!d.constantsDirty && !d.drawConstantsDirty && !d.normalMatrixDirty);
			d.InvalidateD3D11StateCache();
			DrawFull();
			assert(d.constantBuffersBound);
			d.constantBufferCache[0] ^= 1;
			assert(ReadWholeBuffer(d.stateConstantBuffer.Get()) == d.constantBufferCache);
			assert(ReadWholeBuffer(d.drawConstantBuffer.Get()) == drawConstants);

			d.DeleteTextures(1, &texture);
			d.Disable(kGDCapability_Fog);
			d.EnableLighting(false);
		}

		// SC4 repeats most state calls around every draw. Repeating the current value must not mark the
		// constants for a rebuild, and repeating a sampler parameter must keep the sampler.
		void UnchangedSettersStayClean() {
			uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			d.SetTexture(texture, 0);
			d.TexStage(0);
			d.Enable(kGDCapability_Texture2D);
			float const scaled[16]{2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
			float const texture42[8]{0.5f, 0, 0.25f, 0.5f, 0, 0.5f, 0.75f, 0.25f};
			d.MatrixMode(0);
			d.LoadMatrix(scaled);
			d.AlphaFunc(4, 0.5f);
			d.Enable(kGDCapability_AlphaTest);
			d.TexEnv(0, 0, 2);
			d.TexStageCoord(0);
			d.TexStageMatrix(texture42, 4, 2, 1);
			d.TexParameter(0, 2, 2);
			DrawFull();
			assert(!d.constantsDirty && !d.drawConstantsDirty);
			ID3D11SamplerState *const sampler = d.textureStages[0].sampler;
			assert(sampler != nullptr);
			// Only the cull test consumes the clip rows, and nothing here draws into a partial viewport.
			d.clipRowsDirty = false;

			d.LoadMatrix(scaled);
			d.AlphaFunc(4, 0.5f);
			d.Enable(kGDCapability_AlphaTest);
			d.Enable(kGDCapability_Texture2D);
			d.Disable(kGDCapability_Fog);
			d.TexEnv(0, 0, 2);
			d.TexStageCoord(0);
			d.TexStageMatrix(texture42, 4, 2, 1);
			d.TexParameter(0, 2, 2);
			assert(!d.constantsDirty && !d.drawConstantsDirty && !d.normalMatrixDirty && !d.clipRowsDirty);
			assert(d.textureStages[0].sampler == sampler);

			// The same for every other setter feeding the constants, one at a time since some overwrite what
			// others set: set it, draw, then repeat it.
			float const color[4]{0.1f, 0.2f, 0.3f, 0.4f};
			float const density = 0.5f, start = 2.0f, end = 3.0f, shininess = 8.0f;
			cGDCombiner combiner{};
			combiner.RGBCombineMode = 4;
			combiner.RGBParams[2].SourceType = 2;
			std::pair<char const *, std::function<void()>> const setters[]{
				{"Fog(mode)", [&] { d.Fog(0, 2u); }},
				{"Fog(source)", [&] { d.Fog(5, 4u); }},
				{"Fog(color)", [&] { d.Fog(1, color); }},
				{"Fog(density)", [&] { d.Fog(2, &density); }},
				{"Fog(start)", [&] { d.Fog(3, &start); }},
				{"Fog(end)", [&] { d.Fog(4, &end); }},
				{"ColorMultiplier", [&] { d.ColorMultiplier(0.5f, 0.25f, 0.125f); }},
				{"AlphaMultiplier", [&] { d.AlphaMultiplier(0.75f); }},
				{"EnableVertexColors", [&] { d.EnableVertexColors(false, true); }},
				{"EnableLighting", [&] { d.EnableLighting(true); }},
				{"EnableLight", [&] { d.EnableLight(1, true); }},
				{"LightModelAmbient", [&] { d.LightModelAmbient(0.1f, 0.2f, 0.3f, 1.0f); }},
				{"LightColor(parameter)", [&] { d.LightColor(0, 1, color); }},
				{"LightColor(all)", [&] { d.LightColor(1, color, color, color); }},
				{"LightPosition", [&] { d.LightPosition(2, color); }},
				{"LightDirection", [&] { d.LightDirection(3, color); }},
				{"MaterialColor(parameter)", [&] { d.MaterialColor(3, color); }},
				{"MaterialColor(shininess)", [&] { d.MaterialColor(4, &shininess); }},
				{"MaterialColor(all)", [&] { d.MaterialColor(color, color, color, color, 16.0f); }},
				{"TexEnv(color)", [&] { d.TexEnv(0, 1, color); }},
				{"TexStageCombine(mode)", [&] {
					d.TexStageCombine(static_cast<eGDTextureStageCombineParamType>(1),
					                  static_cast<eGDTextureStageCombineModeParam>(3));
				}},
				{"TexStageCombine(source)", [&] {
					d.TexStageCombine(static_cast<eGDTextureStageCombineSourceParamType>(1),
					                  static_cast<eGDTextureStageCombineSourceParam>(3));
				}},
				{"TexStageCombine(operand)", [&] {
					d.TexStageCombine(static_cast<eGDTextureStageCombineOperandType>(4), static_cast<eGDBlend>(3));
				}},
				{"TexStageCombine(scale)", [&] {
					d.TexStageCombine(static_cast<eGDTextureStageCombineScaleParamType>(0),
					                  static_cast<eGDTextureStageCombineScaleParam>(2));
				}},
				{"SetCombiner", [&] { d.SetCombiner(combiner, 1); }},
			};
			for (auto const &[name, setter]: setters) {
				setter();
				DrawFull();
				setter();
				if (d.constantsDirty) {
					std::fprintf(stderr, "repeating %s marked the constants dirty\n", name);
					assert(false);
				}
			}
			// Capabilities that are render states, not constants, never mark them.
			for (uint32_t capability: {kGDCapability_DepthTest, kGDCapability_StencilTest, kGDCapability_CullFace,
			                           kGDCapability_Blend}) {
				bool const enabled = d.IsEnabled(capability);
				d.SetCapability(capability, !enabled);
				assert(!d.constantsDirty);
				d.SetCapability(capability, enabled);
			}
			d.EnableLighting(false);
			DrawFull();

			// A value changed and changed back before the next draw marks its group but uploads nothing,
			// and a change in one group uploads the whole buffer with the others as they were.
			uint32_t const uploads = d.frameStats.stateUploads;
			float const fogEnd = 5.0f, otherEnd = 6.0f;
			d.Fog(4, &otherEnd);
			d.Fog(4, &fogEnd);
			d.Fog(4, &otherEnd);
			d.Fog(4, &end);
			assert(d.constantsDirty == CONSTANTS_FOG);
			DrawFull();
			assert(d.frameStats.stateUploads == uploads && !d.constantsDirty);
			std::vector<uint8_t> const beforeFactor = ReadWholeBuffer(d.stateConstantBuffer.Get());
			float const factor[4]{0.25f, 0.5f, 0.75f, 1.0f};
			d.TexEnv(0, 1, factor);
			assert(d.constantsDirty == CONSTANTS_TEXTURE_FACTOR);
			DrawFull();
			assert(d.frameStats.stateUploads == uploads + 1 &&
			       d.frameStats.constantGroupChanges[6] != 0);
			std::vector<uint8_t> const afterFactor = ReadWholeBuffer(d.stateConstantBuffer.Get());
			size_t const factorOffset = offsetof(DriverConstants, textureFactor);
			assert(std::equal(beforeFactor.begin(), beforeFactor.begin() + factorOffset, afterFactor.begin()));
			assert(memcmp(afterFactor.data() + factorOffset, factor, sizeof(factor)) == 0);

			// Each real change still marks them.
			d.TexStageMatrix(nullptr, 0, 0, 0);
			assert(d.constantsDirty);
			DrawFull();
			d.LoadIdentity();
			assert(!d.constantsDirty && d.drawConstantsDirty && d.normalMatrixDirty && d.clipRowsDirty);
			DrawFull();
			d.LoadIdentity();
			assert(!d.constantsDirty && !d.drawConstantsDirty);
			d.TexParameter(0, 2, 1);
			assert(d.textureStages[0].sampler == nullptr);

			d.Disable(kGDCapability_AlphaTest);
			d.DeleteTextures(1, &texture);
		}

		// Min filters 0 and 1 (GL_NEAREST, GL_LINEAR) sample only the base level, like the stock
		// driver. Some automata FSHes carry mips of a different vehicle, which must never show.
		void NonMipmapMinFiltersSampleOnlyTheBaseLevel() {
			d.TexStage(0);
			float const expected[8] = {0, 0, FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX};
			for (int32_t filter = 0; filter < 8; ++filter) {
				if (filter == 2 || filter == 3) continue; // clamp and repeat aren't filters
				d.TexParameter(0, 1, filter);
				assert(SUCCEEDED(d.EnsureSampler(d.textureStages[0])));
				D3D11_SAMPLER_DESC description{};
				d.textureStages[0].sampler->GetDesc(&description);
				assert(description.MaxLOD == expected[filter]);
			}
			d.TexParameter(0, 1, 6);
		}

		// Draws reuse the view each stage's texture resolved to, so deleting or recreating a texture must
		// be seen by the next draw.
		void BoundTextureViewsFollowTextureChanges() {
			d.MatrixMode(0);
			d.LoadIdentity();
			d.TexStage(0);
			d.Enable(kGDCapability_Texture2D);
			uint32_t const first = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			d.SetTexture(first, 0);
			DrawFull();
			ID3D11ShaderResourceView *const firstView = d.textures.at(first).view.Get();
			assert(d.appliedTextureViews[0] == firstView);

			d.DeleteTextures(1, &first);
			DrawFull();
			assert(d.appliedTextureViews[0] == nullptr);

			uint32_t const second = static_cast<uint32_t>(d.CreateTexture(1, 8, 8, 1, 0));
			d.SetTexture(second, 0);
			DrawFull();
			assert(d.appliedTextureViews[0] == d.textures.at(second).view.Get());

			// Re-specifying the bound texture at a new size replaces its view.
			ID3D11ShaderResourceView *const before = d.textures.at(second).view.Get();
			uint32_t const pixels[16 * 16]{};
			d.TexImage2D(0, 0, 1, 16, 16, 0, 0, 0, pixels);
			DrawFull();
			ID3D11ShaderResourceView *const after = d.textures.at(second).view.Get();
			assert(after != nullptr && after != before && d.appliedTextureViews[0] == after);

			d.DeleteTextures(1, &second);
			d.Disable(kGDCapability_Texture2D);
		}

		// With LiveShadows, a draw that writes depth sets the stencil's painted bit when its texture
		// filters nearest without mipmaps, as prerendered models do, and clears it otherwise.
		void MarksPaintedPixels() {
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
			view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			view.Texture2D.MipLevels = 1;
			if (d.depthStencilFormat != DXGI_FORMAT_D24_UNORM_S8_UINT) return;
			assert(SUCCEEDED(d.d3dDevice->CreateShaderResourceView(d.depthStencilTexture.Get(), &view, &d.stencilShaderView)));
			auto const painted = [&] {
				std::vector<uint8_t> const texels = Read(d.depthStencilTexture.Get(), 0, 4);
				return (texels[(static_cast<size_t>(d.windowWidth) + 1) * 4 + 3] & cGDriver::kPaintedStencilBit) != 0;
			};
			auto const filter = [&](int32_t mode) {
				d.TexParameter(0, 0, mode);
				d.TexParameter(0, 1, mode);
			};
			for (uint32_t mode: {0u, 1u}) {
				d.MatrixMode(mode);
				d.LoadIdentity();
			}
			d.MatrixMode(0);
			d.SetViewport();
			d.Clear(0x1000 | 0x2000);
			d.Enable(kGDCapability_DepthTest);
			d.DepthFunc(7);
			d.DepthMask(true);
			d.TexStage(0);
			d.Enable(kGDCapability_Texture2D);
			uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			d.SetTexture(texture, 0);

			filter(0);
			DrawFull();
			assert(painted());
			filter(1);
			DrawFull();
			assert(!painted());
			// Without a depth write the mark stays with the surface already in the depth buffer.
			filter(0);
			d.DepthMask(false);
			DrawFull();
			assert(!painted());

			d.DepthMask(true);
			d.Disable(kGDCapability_DepthTest);
			d.DeleteTextures(1, &texture);
			d.Disable(kGDCapability_Texture2D);
			d.TexParameter(0, 0, 1);
			d.TexParameter(0, 1, 6);
			d.stencilShaderView.Reset();
		}

		// BATDepthShift moves draws of prerendered models toward the camera by a distance in metres, and no
		// others.
		void BATDepthShiftMovesPaintedDepth() {
			if (d.depthStencilFormat != DXGI_FORMAT_D24_UNORM_S8_UINT) return;
			auto const depth = [&] {
				std::vector<uint8_t> const texels = Read(d.depthStencilTexture.Get(), 0, 4);
				uint8_t const *texel = texels.data() + (static_cast<size_t>(d.windowWidth) + 1) * 4;
				return static_cast<double>(texel[0] | texel[1] << 8 | texel[2] << 16) / 0xffffff;
			};
			auto const filter = [&](int32_t mode) {
				d.TexParameter(0, 0, mode);
				d.TexParameter(0, 1, mode);
			};
			// 100 m of depth. The camera looks at a ground whose up axis (column 1) leans toward it.
			float const projection[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -0.02f, 0, 0, 0, 0, 1};
			float const modelView[16]{1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1};
			d.MatrixMode(1);
			d.LoadMatrix(projection);
			d.MatrixMode(0);
			d.LoadMatrix(modelView);
			d.SetViewport();
			d.Enable(kGDCapability_DepthTest);
			d.DepthFunc(7);
			d.DepthMask(true);
			d.TexStage(0);
			d.Enable(kGDCapability_Texture2D);
			uint32_t const texture = static_cast<uint32_t>(d.CreateTexture(1, 4, 4, 1, 0));
			d.SetTexture(texture, 0);

			filter(0);
			DrawFull();
			double const unshifted = depth();
			std::vector<uint8_t> const constants = UploadedConstants();
			d.SetPaintedDepthShift(10.0f);
			DrawFull();
			// Within Depth16's steps.
			assert(std::fabs(unshifted - depth() - 0.1) < 0.0001);
			filter(1);
			DrawFull();
			assert(depth() == unshifted);
			filter(0);
			d.SetPaintedDepthShift(0.0f);
			DrawFull();
			assert(depth() == unshifted);
			assert(UploadedConstants() == constants);

			// SC4's 2D camera looks straight on.
			d.LoadIdentity();
			DrawFull();
			double const flat = depth();
			d.SetPaintedDepthShift(10.0f);
			DrawFull();
			assert(depth() == flat);

			d.SetPaintedDepthShift(0.0f);
			d.MatrixMode(1);
			d.LoadIdentity();
			d.MatrixMode(0);
			d.Disable(kGDCapability_DepthTest);
			d.DeleteTextures(1, &texture);
			d.Disable(kGDCapability_Texture2D);
			filter(1);
			d.TexParameter(0, 1, 6);
		}

		struct DeviceEvents {
			cGDriver *driver;
			int destroys = 0;
			uint32_t destroyedGeneration = 0;
		};

		static void __stdcall DeviceEventCallback(SCD3D11FrameContext const *frame, void *userData) {
			DeviceEvents *const events = static_cast<DeviceEvents *>(userData);
			if (frame->event != SCD3D11_EVENT_BEFORE_DEVICE_DESTROY) return;
			++events->destroys;
			events->destroyedGeneration = frame->deviceGeneration;
			// Re-entering the driver mid-recovery must not start another recovery.
			events->driver->Flush();
		}

		template <typename Trigger>
		void RecoversFromLossAt(cGDriver::FaultPoint point, Trigger const &trigger) {
			DeviceEvents events{&d};
			assert(SCD3D11RegisterFrameCallback(DeviceEventCallback, &events));
			ComPtr<ID3D11Device> const oldDevice = d.d3dDevice; // held, so its address cannot be reused
			uint32_t const oldGeneration = d.deviceGeneration;
			void *const oldWindow = d.windowHandle;
			d.injectedFaults[point] = {DXGI_ERROR_DEVICE_REMOVED, 1};
			trigger();
			assert(d.injectedFaults[point].remaining == 0);
			if (d.deviceLost) {
				// Nothing is torn down before the frame boundary, and nothing more is drawn.
				assert(events.destroys == 0 && d.d3dDevice == oldDevice);
				uint64_t const uploads = VertexUploads();
				DrawFullscreen(1, 2, 3);
				assert(VertexUploads() == uploads);
				d.Flush();
			}
			assert(!d.deviceLost && d.IsDeviceReady());
			assert(events.destroys == 1 && events.destroyedGeneration == oldGeneration);
			assert(d.deviceGeneration != oldGeneration && d.d3dDevice != oldDevice);
			// SC4 holds the window handle, so recovery must not replace the window.
			assert(d.windowHandle == oldWindow);
			assert(SCD3D11UnregisterFrameCallback(DeviceEventCallback, &events));
			DrawFullscreen(0, 255, 255);
			assert(Pixel(1, 1) == 0x00ffffff);
		}

		void RecoversFromDeviceLoss() {
			RecoversFromLossAt(cGDriver::FAULT_MAP, [&] { DrawFullscreen(17, 34, 51); });
			RecoversFromLossAt(cGDriver::FAULT_PRESENT, [&] { d.Flush(); });
			RecoversFromLossAt(cGDriver::FAULT_RESIZE, [&] {
				RECT window{};
				GetWindowRect(static_cast<HWND>(d.windowHandle), &window);
				SetWindowPos(static_cast<HWND>(d.windowHandle), nullptr, 0, 0, (window.right - window.left) / 2,
				             (window.bottom - window.top) / 2, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
				d.Flush();
			});

			// A failed recovery backs off instead of retrying every frame.
			int const modes = d.videoModeCount;
			d.videoModeCount = 0; // recreation now fails
			d.injectedFaults[cGDriver::FAULT_PRESENT] = {DXGI_ERROR_DEVICE_RESET, 1};
			d.Flush();
			assert(d.deviceLost && d.deviceRecoveryFailures == 1 && d.nextDeviceRecovery > GetTickCount64());
			d.Flush();
			assert(d.deviceRecoveryFailures == 1);
			d.videoModeCount = modes;
			d.nextDeviceRecovery = 0;
			d.Flush();
			assert(!d.deviceLost && d.deviceRecoveryFailures == 0 && d.IsDeviceReady());
			DrawFullscreen(255, 0, 255);
			assert(Pixel(1, 1) == 0xff00ffff);
		}

		// Every entry points at live data in its segment, every segment key has its entry, and the
		// allocated capacity stays within budget.
		uint64_t CheckVertexCache() {
			uint64_t total = 0;
			size_t keys = 0;
			for (uint8_t index = 0; index < GEOMETRY_CACHE_SEGMENTS; ++index) {
				cGDriver::GeometryCacheSegment const &segment = d.vertexBufferSegments[index];
				total += segment.capacity;
				assert(!segment.buffer == (segment.capacity == 0));
				assert(segment.buffer || (segment.cursor == 0 && segment.keys.empty() && segment.lastUseFrame == 0));
				assert(segment.lastUseFrame <= d.currentFrame);
				assert(segment.keys.size() <= 32768);
				for (GeometryCacheKey const &key: segment.keys) {
					auto const entry = d.vertexBufferCache.find(key);
					assert(entry != d.vertexBufferCache.end() && entry->second.segment == index);
					assert(entry->second.offset < segment.cursor);
				}
				keys += segment.keys.size();
			}
			assert(d.vertexBufferCache.size() == keys);
			assert(total <= 8ull * 16 * 1024 * 1024);
			return total;
		}

		// Low address space trims the ring to two segments and frees the rest. Room for the whole cache
		// twice over lets it grow back.
		void GeometryCacheTrimsWhenAddressSpaceRunsLow() {
			uint64_t const segmentBytes = 16u * 1024 * 1024;
			ResetGeometryCache();
			std::vector<ColorVertex> large(360000);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, large.data());
			float x = 0.0f;
			auto const draw = [&] {
				large[0].position[0] = ++x;
				d.DrawArrays(0, 0, 360000);
				CheckVertexCache();
			};
			for (int index = 0; index < 8; ++index) draw();
			assert(CheckVertexCache() == 8 * segmentBytes);

			d.injectedAvailableAddressSpace = 512ull * 1024 * 1024;
			draw();
			assert(d.vertexCacheTrimmed && CheckVertexCache() == 2 * segmentBytes);
			for (int index = 0; index < 6; ++index) {
				draw();
				assert(d.activeVertexBufferSegment < 2 && CheckVertexCache() == 2 * segmentBytes);
			}
			// Still short of 768 + 2 * 128 MB: stays trimmed.
			d.injectedAvailableAddressSpace = 1000ull * 1024 * 1024;
			draw();
			assert(d.vertexCacheTrimmed);

			d.injectedAvailableAddressSpace = 1024ull * 1024 * 1024;
			draw();
			assert(!d.vertexCacheTrimmed);
			for (int index = 0; index < 8; ++index) draw();
			assert(CheckVertexCache() == 8 * segmentBytes);

			// A view that only hits the cache fills no segment, so Flush checks too, at most once a second.
			d.injectedAvailableAddressSpace = 512ull * 1024 * 1024;
			d.nextAddressSpaceCheck = 0;
			d.Flush();
			assert(d.vertexCacheTrimmed && d.indexCacheTrimmed && CheckVertexCache() == 2 * segmentBytes);
			assert(d.activeVertexBufferSegment < 2 && d.activeIndexBufferSegment < 2);
			draw();
			assert(UploadedX(0) == x);
			assert(d.nextAddressSpaceCheck != 0);
			d.vertexCacheTrimmed = false;
			d.nextAddressSpaceCheck = GetTickCount64() + 60000;
			d.Flush();
			assert(!d.vertexCacheTrimmed);
			d.vertexCacheTrimmed = true;
			d.injectedAvailableAddressSpace = 0;

			// VertexCacheSegments=3 and VertexCacheSize=4 bound the ring and each segment.
			ResetGeometryCache();
			d.vertexCacheSegments = 3;
			d.vertexCacheSegmentBytes = 4u * 1024 * 1024;
			std::vector<ColorVertex> medium(90000);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, medium.data());
			for (int index = 0; index < 7; ++index) {
				medium[0].position[0] = static_cast<float>(index);
				d.DrawArrays(0, 0, 90000);
				assert(d.activeVertexBufferSegment < 3 && CheckVertexCache() <= 3ull * 4 * 1024 * 1024);
			}
			assert(CheckVertexCache() == 3ull * 4 * 1024 * 1024);
			d.vertexCacheSegments = 8;
			d.vertexCacheSegmentBytes = static_cast<uint32_t>(segmentBytes);
			ResetGeometryCache();
		}

		void GeometryCacheStaysBounded() {
			uint32_t const segmentBytes = 16u * 1024 * 1024;
			ResetGeometryCache();
			d.vertexBufferCacheHits = d.vertexBufferCacheMisses = 0;

			// 360,000 vertices convert to 15,840,000 bytes: one nearly full segment each.
			std::vector<ColorVertex> large(360000);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, large.data());
			for (int draw = 0; draw < 8; ++draw) {
				large[0].position[0] = static_cast<float>(draw);
				d.DrawArrays(0, 0, 360000);
			}
			assert(d.vertexBufferCacheMisses == 8 && CheckVertexCache() == 8ull * segmentBytes);

			// 19.8 MB does not fit a segment, and a larger segment must evict another to stay in budget.
			std::vector<ColorVertex> oversized(450000);
			oversized.back().position[0] = 5.0f;
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, oversized.data());
			d.DrawArrays(0, 0, 450000);
			assert(d.vertexBufferSegments[d.activeVertexBufferSegment].capacity == 450000 * sizeof(D3D11Vertex));
			assert(UploadedX(449999) == 5.0f);
			CheckVertexCache();

			// Going round the ring again reuses the oversized segment at normal size.
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, large.data());
			for (int draw = 0; draw < 9; ++draw) {
				large[0].position[0] = static_cast<float>(100 + draw);
				d.DrawArrays(0, 0, 360000);
				CheckVertexCache();
			}
			for (auto const &segment: d.vertexBufferSegments) assert(segment.capacity <= segmentBytes);
			assert(!d.deviceLost);

			// One failed allocation: evict and retry once with a buffer just big enough for this upload.
			ResetGeometryCache();
			ColorVertex triangle[3]{{{1.0f, 0.0f, 0.0f}}, {{2.0f, 0.0f, 0.0f}}, {{3.0f, 0.0f, 0.0f}}};
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, triangle);
			d.injectedFaults[cGDriver::FAULT_ALLOCATE] = {E_OUTOFMEMORY, 1};
			d.DrawArrays(0, 0, 3);
			assert(d.injectedFaults[cGDriver::FAULT_ALLOCATE].remaining == 0);
			assert(d.vertexBufferSegments[0].capacity == 3 * sizeof(D3D11Vertex) && UploadedX(2) == 3.0f);
			CheckVertexCache();
			// Later draws go back to normal segments.
			triangle[2].position[0] = 4.0f;
			d.DrawArrays(0, 0, 3);
			assert(d.vertexBufferSegments[d.activeVertexBufferSegment].capacity == segmentBytes && UploadedX(2) == 4.0f);
			CheckVertexCache();

			// Both attempts failing drops the draw and leaves nothing half-updated.
			ResetGeometryCache();
			d.vertexBufferCacheMisses = 0;
			d.injectedFaults[cGDriver::FAULT_ALLOCATE] = {E_OUTOFMEMORY, 2};
			triangle[2].position[0] = 6.0f;
			d.DrawArrays(0, 0, 3);
			assert(d.vertexBufferCache.empty() && !d.vertexBufferSegments[0].buffer && CheckVertexCache() == 0);
			assert(!d.deviceLost);
			d.DrawArrays(0, 0, 3);
			assert(d.vertexBufferCacheMisses == 2 && d.vertexBufferCache.size() == 1 && UploadedX(2) == 6.0f);
			CheckVertexCache();
		}

		// The driver never waits for a frame; the test does, so the in-place path is reached deterministically.
		void WaitForFrame(uint64_t frame) {
			for (int attempt = 0; attempt < 5000 && !d.FrameCompleted(frame); ++attempt) {
				d.d3dContext->Flush();
				Sleep(1);
			}
			assert(d.FrameCompleted(frame));
		}

		// A full segment is refilled in place (WRITE_NO_OVERWRITE) once the GPU has finished its last frame,
		// and renamed (WRITE_DISCARD) only while that frame may still be read. Hits count as uses.
		void GeometryCacheRefillsWithoutRenaming() {
			ResetGeometryCache();
			d.vertexCacheSegments = 2;
			d.vertexCacheSegmentBytes = 4u * 1024 * 1024;
			d.segmentRefills = d.segmentRefillDiscards = 0;
			// 90,000 vertices convert to 3,960,000 bytes: one nearly full 4 MB segment each.
			std::vector<ColorVertex> medium(90000);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, medium.data());
			float x = 0.0f;
			auto const draw = [&] {
				medium.back().position[0] = ++x;
				d.DrawArrays(0, 0, 90000);
				assert(UploadedX(89999) == x);
				CheckVertexCache();
			};
			auto const refills = [&](uint64_t total, uint64_t discards) {
				return d.segmentRefills == total && d.segmentRefillDiscards == discards;
			};

			// New buffers are written in place straight away.
			draw();
			draw();
			assert(refills(0, 0) && d.vertexBufferSegments[1].lastUseFrame == d.currentFrame);

			// Segment 0 was drawn from this frame, so its refill renames it.
			draw();
			assert(d.activeVertexBufferSegment == 0 && refills(1, 1));

			// Segment 1's last frame is done: written in place.
			uint64_t const first = d.currentFrame;
			d.Flush();
			assert(d.currentFrame == first + 1);
			WaitForFrame(first);
			draw();
			assert(d.activeVertexBufferSegment == 1 && refills(2, 1));

			// A cache hit in the next frame keeps segment 1 busy, while segment 0 is free again.
			uint64_t const second = d.currentFrame;
			d.Flush();
			uint64_t const hits = d.vertexBufferCacheHits;
			d.DrawArrays(0, 0, 90000);
			assert(d.vertexBufferCacheHits == hits + 1 && d.vertexBufferSegments[1].lastUseFrame == second + 1);
			WaitForFrame(second);
			draw();
			assert(d.activeVertexBufferSegment == 0 && refills(3, 1));
			draw();
			assert(d.activeVertexBufferSegment == 1 && refills(4, 2));

			// A failed refill map draws nothing and leaves the segment empty. The next draw refills it.
			d.Flush();
			WaitForFrame(d.currentFrame - 1);
			d.injectedFaults[cGDriver::FAULT_MAP] = {E_OUTOFMEMORY, 1};
			uint64_t const misses = d.vertexBufferCacheMisses;
			medium.back().position[0] = ++x;
			d.DrawArrays(0, 0, 90000);
			assert(d.injectedFaults[cGDriver::FAULT_MAP].remaining == 0 && !d.deviceLost);
			assert(d.vertexBufferCacheMisses == misses + 1 && refills(4, 2));
			assert(d.activeVertexBufferSegment == 0 && d.vertexBufferSegments[0].cursor == 0);
			CheckVertexCache();
			d.DrawArrays(0, 0, 90000);
			assert(UploadedX(89999) == x && refills(5, 2));

			// A new device starts the frame count and the fences over, with every segment new.
			d.Flush();
			assert(d.frameFences[(d.currentFrame - 1) % std::size(d.frameFences)].query);
			assert(d.RecoverD3D11Device());
			assert(d.currentFrame == 1 && d.completedFrame == 0);
			for (auto const &fence: d.frameFences) assert(!fence.query && fence.frame == 0);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, medium.data());
			draw();
			draw();
			assert(refills(5, 2));

			d.vertexCacheSegments = 8;
			d.vertexCacheSegmentBytes = 16u * 1024 * 1024;
			ResetGeometryCache();
		}

		DXGI_SWAP_EFFECT SwapEffect() {
			DXGI_SWAP_CHAIN_DESC description{};
			assert(SUCCEEDED(d.swapChain->GetDesc(&description)));
			return description.SwapEffect;
		}

		// Draws, presents twice without redrawing (a UI-only frame), resizes, and draws again.
		void PresentsAndResizes() {
			DrawFullscreen(255, 128, 0);
			d.Flush();
			d.Flush();
			assert(!d.deviceLost && Pixel(1, 1) == 0xff8000ff);

			HWND const window = static_cast<HWND>(d.windowHandle);
			RECT before{};
			GetClientRect(window, &before);
			RECT frame{};
			GetWindowRect(window, &frame);
			SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left - 100, frame.bottom - frame.top - 60,
			             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			d.Flush();
			assert(!d.deviceLost && d.windowWidth == before.right - 100 && d.windowHeight == before.bottom - 60);
			DXGI_SWAP_CHAIN_DESC description{};
			d.swapChain->GetDesc(&description);
			assert(description.BufferDesc.Width == static_cast<UINT>(d.windowWidth));
			DrawFullscreen(0, 128, 255);
			d.Flush();
			assert(!d.deviceLost && Pixel(d.windowWidth - 1, d.windowHeight - 1) == 0x0080ffff);

			// Device recovery keeps the window, so put it back for the next check.
			SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
			             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			d.Flush();
		}

		void FlipModelWithLegacyFallback() {
			assert(SwapEffect() == DXGI_SWAP_EFFECT_FLIP_DISCARD);
			PresentsAndResizes();

			d.preferFlipModel = false;
			assert(d.RecoverD3D11Device());
			assert(SwapEffect() == DXGI_SWAP_EFFECT_DISCARD);
			PresentsAndResizes();

			d.preferFlipModel = true;
			assert(d.RecoverD3D11Device());
			assert(SwapEffect() == DXGI_SWAP_EFFECT_FLIP_DISCARD);
		}

		// BeginCopy queues a copy behind the draws before it, so later draws do not change what EndCopy
		// returns: RGBA rows, top row first, alpha 255.
		void AsyncSnapshotsReadQueuedCopies() {
			cIGZGAsyncSnapshotExtension *snapshots = nullptr;
			assert(d.QueryInterface(GZIID_cIGZGAsyncSnapshotExtension, reinterpret_cast<void **>(&snapshots)));
			assert(snapshots == static_cast<cIGZGAsyncSnapshotExtension *>(&d));
			assert(snapshots->GetAsyncSnapshotVersion() == 1);

			// Alpha 0, to see EndCopy make it 255. Red without blue tells RGBA from BGRA.
			d.ClearColor(1.0f, 1.0f, 0.0f, 0.0f);
			d.Clear(0x4000);
			assert(Pixel(1, 1) == 0xffff0000);
			uint32_t const cleared = snapshots->BeginCopy(1, 2, 3, 2);
			assert(cleared != 0);

			// A gradient, so a wrong origin or row order shows.
			ColorVertex const gradient[3]{
				{{-1.0f, -1.0f, 0.0f}, {0, 0, 255, 255}},
				{{3.0f, -1.0f, 0.0f}, {0, 255, 0, 255}},
				{{-1.0f, 3.0f, 0.0f}, {255, 0, 0, 255}},
			};
			d.SetTexture(0, 0);
			d.InterleavedArrays(kGDVertexFormat_V3F_C4UB, 0, gradient);
			d.DrawArrays(0, 0, 3);
			std::vector<uint8_t> const drawn = Read(d.backBufferTexture.Get(), 0, 4);
			int32_t const x = d.windowWidth / 3, y = d.windowHeight / 4, width = 17, height = 9;
			uint32_t const shaded = snapshots->BeginCopy(x, y, width, height);
			assert(shaded != 0 && shaded != cleared);

			DrawFullscreen(0, 0, 255);
			assert(Pixel(1, 1) == 0x0000ffff);

			std::vector<uint8_t> pixels(3 * 2 * 4);
			assert(snapshots->EndCopy(cleared, pixels.data(), static_cast<uint32_t>(pixels.size()), 2000));
			for (size_t i = 0; i < pixels.size(); i += 4) {
				assert(pixels[i] == 255 && pixels[i + 1] == 255 && pixels[i + 2] == 0 && pixels[i + 3] == 255);
			}
			// Released by the read.
			assert(!snapshots->EndCopy(cleared, pixels.data(), static_cast<uint32_t>(pixels.size()), 2000));

			pixels.assign(static_cast<size_t>(width) * height * 4, 0);
			assert(snapshots->EndCopy(shaded, pixels.data(), static_cast<uint32_t>(pixels.size()), 2000));
			for (int32_t row = 0; row < height; ++row) {
				for (int32_t column = 0; column < width; ++column) {
					uint8_t const *expected = drawn.data() + (static_cast<size_t>(y + row) * d.windowWidth + x + column) * 4;
					uint8_t const *actual = pixels.data() + (static_cast<size_t>(row) * width + column) * 4;
					assert(memcmp(expected, actual, 3) == 0 && actual[3] == 255);
				}
			}

			// Rectangles that do not fit the back buffer fail instead of being clamped.
			assert(snapshots->BeginCopy(-1, 0, 2, 2) == 0);
			assert(snapshots->BeginCopy(0, -1, 2, 2) == 0);
			assert(snapshots->BeginCopy(0, 0, 0, 1) == 0);
			assert(snapshots->BeginCopy(0, 0, 1, 0) == 0);
			assert(snapshots->BeginCopy(d.windowWidth - 1, 0, 2, 1) == 0);
			assert(snapshots->BeginCopy(0, d.windowHeight - 1, 1, 2) == 0);
			uint32_t const whole = snapshots->BeginCopy(0, 0, d.windowWidth, d.windowHeight);
			assert(whole != 0);
			snapshots->CancelCopy(whole);

			// Four in flight at most. CancelCopy frees a slot and ignores tickets it does not know.
			uint32_t tickets[4]{};
			for (uint32_t &ticket: tickets) assert((ticket = snapshots->BeginCopy(0, 0, 4, 4)) != 0);
			assert(snapshots->BeginCopy(0, 0, 4, 4) == 0);
			snapshots->CancelCopy(0);
			snapshots->CancelCopy(cleared);
			assert(snapshots->BeginCopy(0, 0, 4, 4) == 0);
			snapshots->CancelCopy(tickets[1]);
			assert(!snapshots->EndCopy(tickets[1], pixels.data(), static_cast<uint32_t>(pixels.size()), 2000));
			tickets[1] = snapshots->BeginCopy(0, 0, 4, 4);
			assert(tickets[1] != 0);

			// Too small a buffer fails and still releases the ticket.
			assert(!snapshots->EndCopy(tickets[0], pixels.data(), 4 * 4 * 4 - 1, 2000));
			assert(!snapshots->EndCopy(tickets[0], pixels.data(), static_cast<uint32_t>(pixels.size()), 2000));
			assert(!snapshots->EndCopy(tickets[2], nullptr, 4 * 4 * 4, 2000));
			assert(snapshots->EndCopy(tickets[3], pixels.data(), 4 * 4 * 4, 2000));
			assert(pixels[0] == 0 && pixels[1] == 0 && pixels[2] == 255 && pixels[3] == 255);

			// A new device forgets the copies of the old one.
			assert(d.RecoverD3D11Device());
			assert(!snapshots->EndCopy(tickets[1], pixels.data(), static_cast<uint32_t>(pixels.size()), 2000));
			for (uint32_t &ticket: tickets) assert((ticket = snapshots->BeginCopy(0, 0, 4, 4)) != 0);
			for (uint32_t ticket: tickets) snapshots->CancelCopy(ticket);

			snapshots->Release();
		}

		int Run() {
			DrawsGeometry();
			DrawsStartAtTheirUpload();
			ReleasedSegmentsClearTheUploadBuffers();
			ViewportCullsOutsideDraws();
			ClearsOnlyTheViewport();
			IndexKeysDoNotAlias();
			IndexUploadsUseFinalContents();
			OversizedInputsFailBeforeReading();
			TerrainDrawsStayInReservation();
			CachedVerticesFollowTheirSource();
			TerrainDrawsReadTheirIndexRange();
			FrameCallbackCleanupOnlyWhenNeeded();
			PresentHookCannotStealTheRenderTarget();
			TextureUploadsHonorRowPitch();
			NormalMatrixFollowsModelView();
			MatchesDirect3D7Lighting();
			ConstantsFollowEverySetter();
			UnchangedSettersStayClean();
			NonMipmapMinFiltersSampleOnlyTheBaseLevel();
			BoundTextureViewsFollowTextureChanges();
			MarksPaintedPixels();
			BATDepthShiftMovesPaintedDepth();
			RecoversFromDeviceLoss();
			GeometryCacheStaysBounded();
			GeometryCacheTrimsWhenAddressSpaceRunsLow();
			GeometryCacheRefillsWithoutRenaming();
			FlipModelWithLegacyFallback();
			AsyncSnapshotsReadQueuedCopies();
			return 0;
		}
	};
}

int main() {
	using nSCD3D11::cGDriver;
	cGDriver *const driver = new cGDriver();
	driver->AddRef();
	int32_t mode = -1;
	if (driver->Init()) {
		sGDMode info{};
		for (uint32_t index = 0; index < driver->CountVideoModes(); ++index) {
			driver->GetVideoModeInfo(index, info);
			if (!info.isFullscreen) {
				mode = static_cast<int32_t>(index);
				break;
			}
		}
	}
	if (mode >= 0) driver->SetVideoMode(mode, nullptr, false, false);
	if (!driver->IsDeviceReady()) {
		std::puts("no D3D11 device; skipping");
		driver->Release();
		return 77;
	}
	int const result = nSCD3D11::cGDriverTestAccess{*driver}.Run();
	driver->Shutdown();
	driver->Release();
	return result;
}
