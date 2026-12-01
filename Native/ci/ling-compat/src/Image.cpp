#include "pch.h"
#include <algorithm>
#include <cmath>
#include <vector>
#include <wincodec.h>
#include "../include/Image.h"
#include "../include/WinBase.h"
#include "../include/D2D.h"

namespace Ling {

	Image::Image(WinBase* win) :Node(win)
	{
		YGNodeSetContext(this->node, this);
		YGNodeSetMeasureFunc(this->node, &Image::nodeMeasureCB);
	}

	Image::~Image()
	{
	}

	void Image::loadImg(const std::wstring& imgPath, float maxW, float maxH)
	{
		if (imgPath.empty()) return;

		// 同步把整个文件读进内存后立即关闭句柄，调用方在 loadImg 返回后即可安全删除临时文件。
		HANDLE hFile = CreateFileW(imgPath.c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (hFile == INVALID_HANDLE_VALUE) {
			return;
		}
		LARGE_INTEGER fileSize{};
		if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0 || fileSize.QuadPart > 0x7FFFFFFFLL) {
			CloseHandle(hFile);
			return;
		}
		std::vector<BYTE> buf(static_cast<size_t>(fileSize.QuadPart));
		const DWORD toRead = static_cast<DWORD>(fileSize.QuadPart);
		DWORD totalRead = 0;
		while (totalRead < toRead) {
			DWORD chunk = 0;
			if (!ReadFile(hFile, buf.data() + totalRead, toRead - totalRead, &chunk, nullptr) || chunk == 0) {
				CloseHandle(hFile);
				return;
			}
			totalRead += chunk;
		}
		CloseHandle(hFile);

		auto d2d = D2D::get();
		if (!d2d || !d2d->deviceContext) return;

		ComPtr<IWICImagingFactory> wicFactory;
		auto hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory));
		if (FAILED(hr)) {
			return;
		}
		ComPtr<IWICStream> stream;
		hr = wicFactory->CreateStream(&stream);
		if (FAILED(hr)) {
			return;
		}
		hr = stream->InitializeFromMemory(buf.data(), static_cast<DWORD>(buf.size()));
		if (FAILED(hr)) {
			return;
		}
		ComPtr<IWICBitmapDecoder> decoder;
		// 不指定特定解码器，让 WIC 自动匹配
		hr = wicFactory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
		if (FAILED(hr)) {
			return;
		}
		ComPtr<IWICBitmapFrameDecode> frame;
		hr = decoder->GetFrame(0, &frame);
		if (FAILED(hr)) {
			return;
		}

		ComPtr<IWICBitmapSource> source = frame;
		if (maxW > 0.f && maxH > 0.f) {
			UINT srcW = 0, srcH = 0;
			if (SUCCEEDED(frame->GetSize(&srcW, &srcH)) && srcW > 0 && srcH > 0) {
				const float scale = (std::min)(1.f,
					(std::min)(maxW / static_cast<float>(srcW), maxH / static_cast<float>(srcH)));
				if (scale < 1.f) {
					const UINT dstW = (std::max)(1u, static_cast<UINT>(static_cast<float>(srcW) * scale + 0.5f));
					const UINT dstH = (std::max)(1u, static_cast<UINT>(static_cast<float>(srcH) * scale + 0.5f));
					ComPtr<IWICBitmapScaler> scaler;
					if (SUCCEEDED(wicFactory->CreateBitmapScaler(&scaler)) &&
						SUCCEEDED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeFant))) {
						source = scaler;
					}
				}
			}
		}

		ComPtr<IWICFormatConverter> converter;
		hr = wicFactory->CreateFormatConverter(&converter);
		if (FAILED(hr)) {
			return;
		}
		hr = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
			WICBitmapDitherTypeNone, nullptr, 0.f, WICBitmapPaletteTypeMedianCut);
		if (FAILED(hr)) {
			return;
		}
		hr = d2d->deviceContext->CreateBitmapFromWicBitmap(converter.Get(), nullptr, bitmap.ReleaseAndGetAddressOf());
		if (FAILED(hr)) {
			return;
		}
		YGNodeMarkDirty(node);
		if (win) win->refresh();
	}


	YGSize Image::nodeMeasureCB(YGNodeConstRef node, float width, YGMeasureMode widthMode, float height, YGMeasureMode heightMode)
	{
		//如果你在 YGNodeStyleSetWidth(node, 100) / YGNodeStyleSetHeight(node, 50) 里已经指定了固定大小，Yoga 就直接用这个值，不会去调用 measureFunc。
		//如果父容器已经约束住了大小，比如 flex : 1 填充满了，Yoga 也不会再问 measureFunc。
		auto self = static_cast<Image*>(YGNodeGetContext(node));
		if (!self->bitmap) return { 0.f, 0.f };
		auto size = self->bitmap->GetSize();
		float natW = size.width;
		float natH = size.height;
		// 父约束下的可用空间：AtMost = 上限；Exactly = 强制值；Undefined = 无限。
		// 默认给到原生尺寸，任一维度被约束住且更小时，取比例较小的那个缩放系数，保证长宽都塞得进去。
		float availW = (widthMode  == YGMeasureModeUndefined) ? natW : width;
		float availH = (heightMode == YGMeasureModeUndefined) ? natH : height;
		float scale = 1.f;
		if (natW > availW) scale = (std::min)(scale, availW / natW);
		if (natH > availH) scale = (std::min)(scale, availH / natH);
		return { std::ceil(natW * scale), std::ceil(natH * scale) };
	}

	void Image::paint()
	{
		// visual 尺寸(w/h) 由 measure 决定：未超出父约束时 = 原生像素，超出时 = 等比缩后的尺寸。
		// paint 无需自己判断，直接照 yoga 给的框画即可。
		const int pxW = static_cast<int>(w);
		const int pxH = static_cast<int>(h);
		if (pxW <= 0 || pxH <= 0 || !bitmap) return;

		if (!surface) {
			auto d2d = D2D::get();
			surface = d2d->createDrawingSurface(win->compositor, static_cast<float>(pxW), static_cast<float>(pxH));
			auto brush = win->compositor.CreateSurfaceBrush(surface);
			// surface 和 visual 尺寸恒等，Stretch 选谁都一样；给 None 是防止别人再套一层 visual 时被拉。
			brush.Stretch(winrt::Windows::UI::Composition::CompositionStretch::None);
			visual.Brush(brush);
		}
		else {
			auto sz = surface.SizeInt32();
			if (sz.Width != pxW || sz.Height != pxH) {
				surface.Resize({ pxW, pxH });
			}
		}
		auto s = surface.as<ABI::Windows::UI::Composition::ICompositionDrawingSurfaceInterop>();
		ComPtr<ID2D1DeviceContext> ctx;
		POINT offset{};
		if (FAILED(s->BeginDraw(nullptr, __uuidof(ID2D1DeviceContext), reinterpret_cast<void**>(ctx.GetAddressOf()), &offset)) || !ctx) {
			return;
		}
		ctx->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(offset.x), static_cast<float>(offset.y)));
		ctx->Clear(0);
		// 从 bitmap 原生 → surface 尺寸；等比缩由 measure 保证过，这里 D2D 只是把 src 全画到 dst。
		D2D1_RECT_F dstRect{ 0.f, 0.f, static_cast<float>(pxW), static_cast<float>(pxH) };
		ctx->DrawBitmap(bitmap.Get(), dstRect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
		s->EndDraw();
	}

	void Image::layout()
	{
		Node::layout();
		paint();
	}
}
