#include "pch.h"
#include "../include/D2D.h"
#include "../include/Util.h"
#include <climits>
#include <cwctype>
#include <wincodec.h>
namespace Ling {
	static std::unique_ptr<D2D> d2d;
	std::vector<std::wstring> D2D::fontNames;

	D2D::D2D(bool withDevice)
	{
		initFactory();
		if (withDevice) {
			initDevice();
		}
		initFont();
		loadFonts();
	}

	D2D::~D2D()
	{
		deviceContext.Reset();
		d2dDevice.Reset();
		dxgiFactory.Reset();
		d3dDevice.Reset();
		d2dFactory.Reset();
		customFormats.clear();
		baseTextFormat.Reset();
		customFontCollection.Reset();
		if (dwriteFactory && fontLoader) {
			dwriteFactory->UnregisterFontFileLoader(fontLoader.Get());
		}
		fontLoader.Reset();
		dwriteFactory.Reset();
	}

	D2D* D2D::get()
	{
		if (!d2d) {
			d2d.reset(new D2D(true));
		}
		else if (!d2d->d3dDevice) {
			d2d->initDevice();
		}
		return d2d.get();
	}

	D2D* D2D::getNoDevice()
	{
		if (!d2d) {
			d2d.reset(new D2D(false));
		}
		return d2d.get();
	}

	void D2D::dispose()
	{
		auto local = std::move(d2d);
	}

	void D2D::initFactory()
	{
		if (d2dFactory) return;
		D2D1_FACTORY_OPTIONS options{};
		auto hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_ID2D1Factory1, &options, reinterpret_cast<void**>(d2dFactory.ReleaseAndGetAddressOf()));
		if (FAILED(hr)) {
			_ASSERT_EXPR(FALSE, L"D2D1CreateFactory，error");
		}
	}

	void D2D::initDevice()
	{
		if (d3dDevice && d2dDevice && deviceContext && dxgiFactory) return;
		initFactory();
		if (!d2dFactory) return;
		D3D_FEATURE_LEVEL levels[]{ D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_10_1 };
		const UINT count = static_cast<UINT>(std::size(levels));
		auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, count, D3D11_SDK_VERSION, d3dDevice.ReleaseAndGetAddressOf(), nullptr, nullptr);
		if (FAILED(hr)) {
			hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, count, D3D11_SDK_VERSION, d3dDevice.ReleaseAndGetAddressOf(), nullptr, nullptr);
		}
		if (FAILED(hr) || !d3dDevice) {
			_ASSERT_EXPR(FALSE, L"D3D11CreateDevice，error");
			return;
		}
		ComPtr<IDXGIDevice> dxgiDevice;
		hr = d3dDevice->QueryInterface(dxgiDevice.ReleaseAndGetAddressOf());
		if (FAILED(hr) || !dxgiDevice) {
			_ASSERT_EXPR(FALSE, L"QueryInterface IDXGIDevice，error");
			return;
		}
		// 顺着 device -> adapter -> factory 拿到 IDXGIFactory2，createSwapChain 要用它
		ComPtr<IDXGIAdapter> adapter;
		if (SUCCEEDED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) && adapter) {
			adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(dxgiFactory.ReleaseAndGetAddressOf()));
		}
		hr = d2dFactory->CreateDevice(dxgiDevice.Get(), d2dDevice.ReleaseAndGetAddressOf());
		if (FAILED(hr) || !d2dDevice) {
			_ASSERT_EXPR(FALSE, L"D2D1CreateFactory CreateDevice，error");
			return;
		}
		hr = d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, deviceContext.ReleaseAndGetAddressOf());
		if (FAILED(hr)) {
			_ASSERT_EXPR(FALSE, L"CreateDeviceContext，error");
		}
	}
    // 1. 初始化：只建工厂和默认 TextFormat。
    // CreateTextFormat 的字体集合传 nullptr = 直接用 DWrite 的系统字体集合。
    // 早先的做法是把系统字体集经 FontSetBuilder 在进程内重建一份再绑上去，那份副本
    // （每个 face 的族名/样式/文件引用等元数据）随机器上装的字体数量增长，能占好几 MB，
    // 而且 addFonts 一来还要以它为基底再重建一遍。自定义字体现在单独成集合，见 loadFonts
    void D2D::initFont()
    {
        auto hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED,__uuidof(IDWriteFactory5),reinterpret_cast<::IUnknown**>(dwriteFactory.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) {
            _ASSERT_EXPR(FALSE, L"DWriteCreateFactory, error");
            return;
        }
        hr = dwriteFactory->CreateTextFormat(L"Microsoft YaHei", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            12.f, L"zh-CN", baseTextFormat.GetAddressOf());
    }

    // 2. 附加：只把资源名记下来，真正的加载交给 loadFonts。设备可能还没建（启动到托盘时
    //    就是这样），这里绝不能因为加字体就把整套 D3D 拉起来
    void D2D::addFonts(const std::vector<std::wstring>& fontResourceNames)
    {
        if (fontResourceNames.empty()) return;
        fontNames.insert(fontNames.end(), fontResourceNames.begin(), fontResourceNames.end());
        if (d2d) d2d->loadFonts();
    }

    // 自定义字体单独成一个集合，不与系统字体合并（合并的代价见 initFont 的注释）。
    // 每次都按 fontNames 全量重建，所以不必操心与上一份集合的合并
    void D2D::loadFonts()
    {
        if (fontNames.empty() || !dwriteFactory) return;
        ComPtr<IDWriteFontSetBuilder1> builder;
        if (FAILED(dwriteFactory->CreateFontSetBuilder(&builder))) {
            _ASSERT_EXPR(FALSE, L"CreateFontSetBuilder, error");
            return;
        }
        if (!fontLoader) {
            dwriteFactory->CreateInMemoryFontFileLoader(fontLoader.GetAddressOf());
            dwriteFactory->RegisterFontFileLoader(fontLoader.Get());
        }
        // 逐个加载并追加自定义字体
        for (const auto& resName : fontNames) {
            auto [pData, size] = Util::getRes(resName.c_str());
            if (pData == nullptr || size == 0) {
                _ASSERT_EXPR(FALSE, L"load font res, error");
                return;
            }
            ComPtr<IDWriteFontFile> fontFile;
            auto hr = fontLoader->CreateInMemoryFontFileReference(dwriteFactory.Get(), pData, size, nullptr, fontFile.GetAddressOf());
            if (FAILED(hr)) {
                _ASSERT_EXPR(FALSE, L"font res decode, error");
                continue;
            }
            builder->AddFontFile(fontFile.Get());
        }
        ComPtr<IDWriteFontSet> customFontSet;
        if (FAILED(builder->CreateFontSet(&customFontSet))) {
            _ASSERT_EXPR(FALSE, L"CreateFontSet, error");
            return;
        }
        if (FAILED(dwriteFactory->CreateFontCollectionFromFontSet(customFontSet.Get(), customFontCollection.ReleaseAndGetAddressOf()))) {
            _ASSERT_EXPR(FALSE, L"CreateFontCollectionFromFontSet, error");
            return;
        }
        makeCustomFormats();
    }

    void D2D::makeCustomFormats()
    {
        customFormats.clear();
        if (!customFontCollection) return;
        auto familyCount = customFontCollection->GetFontFamilyCount();
        for (UINT32 i = 0; i < familyCount; i++) {
            ComPtr<IDWriteFontFamily> family;
            if (FAILED(customFontCollection->GetFontFamily(i, family.GetAddressOf()))) continue;
            ComPtr<IDWriteLocalizedStrings> names;
            if (FAILED(family->GetFamilyNames(names.GetAddressOf()))) continue;
            auto nameCount = names->GetCount();
            if (nameCount == 0) continue;
            // 先取第 0 个名字建 format
            UINT32 len{ 0 };
            if (FAILED(names->GetStringLength(0, &len))) continue;
            std::wstring first(len, L'\0');
            if (FAILED(names->GetString(0, first.data(), len + 1))) continue;
            ComPtr<IDWriteTextFormat> format;
            if (FAILED(dwriteFactory->CreateTextFormat(first.data(), customFontCollection.Get(),
                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                12.f, L"zh-CN", format.GetAddressOf()))) continue;
            // 各本地化名字都登记一份（同一个 format），调用方写哪个名字都能命中
            for (UINT32 j = 0; j < nameCount; j++) {
                if (FAILED(names->GetStringLength(j, &len))) continue;
                std::wstring name(len, L'\0');
                if (FAILED(names->GetString(j, name.data(), len + 1))) continue;
                std::transform(name.begin(), name.end(), name.begin(), ::towlower);
                customFormats[name] = format;
            }
        }
    }

    IDWriteTextFormat* D2D::getTextFormat(const std::wstring& fontFamily)
    {
        if (fontFamily.empty() || customFormats.empty()) return baseTextFormat.Get();
        std::wstring key{ fontFamily };
        std::transform(key.begin(), key.end(), key.begin(), ::towlower);
        auto it = customFormats.find(key);
        return it == customFormats.end() ? baseTextFormat.Get() : it->second.Get();
    }

	Composition::CompositionDrawingSurface D2D::createDrawingSurface(const Composition::Compositor& comp, float w, float h)
	{
		if (!d2dDevice) return Composition::CompositionDrawingSurface{ nullptr };
		Composition::CompositionGraphicsDevice graphicsDevice{ nullptr };
		auto interop = comp.as<ABI::Windows::UI::Composition::ICompositorInterop>();
		interop->CreateGraphicsDevice(d2dDevice.Get(), reinterpret_cast<ABI::Windows::UI::Composition::ICompositionGraphicsDevice**>(winrt::put_abi(graphicsDevice)));
		if (!graphicsDevice) return Composition::CompositionDrawingSurface{ nullptr };
		return graphicsDevice.CreateDrawingSurface(
			winrt::Windows::Foundation::Size{ w, h },
			winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
			winrt::Windows::Graphics::DirectX::DirectXAlphaMode::Premultiplied
		);
	}

	ComPtr<IDXGISwapChain1> D2D::createSwapChain(UINT w, UINT h)
	{
		ComPtr<IDXGISwapChain1> swap;
		if (!dxgiFactory || !d3dDevice || w == 0 || h == 0) return swap;
		DXGI_SWAP_CHAIN_DESC1 scd{
			.Width{ w },
			.Height{ h },
			.Format{ DXGI_FORMAT_B8G8R8A8_UNORM },
			.SampleDesc{ .Count{ 1 } },
			.BufferUsage{ DXGI_USAGE_RENDER_TARGET_OUTPUT },
			// 双缓冲：一张给合成器读，一张给我们画。Present 只是换指针，没有拷贝
			.BufferCount{ 2 },
			.Scaling{ DXGI_SCALING_STRETCH },
			.SwapEffect{ DXGI_SWAP_EFFECT_FLIP_DISCARD },
			// 窗口是 WS_EX_NOREDIRECTIONBITMAP 的分层窗口，得让 swap chain 也带 alpha
			.AlphaMode{ DXGI_ALPHA_MODE_PREMULTIPLIED }
		};
		auto hr = dxgiFactory->CreateSwapChainForComposition(d3dDevice.Get(), &scd, nullptr, swap.ReleaseAndGetAddressOf());
		if (FAILED(hr)) {
			_ASSERT_EXPR(FALSE, L"CreateSwapChainForComposition，error");
			swap.Reset();
		}
		return swap;
	}

	Composition::ICompositionSurface D2D::createSurfaceForSwapChain(const Composition::Compositor& comp, IDXGISwapChain1* swap)
	{
		Composition::ICompositionSurface surface{ nullptr };
		if (!swap) return surface;
		auto interop = comp.as<ABI::Windows::UI::Composition::ICompositorInterop>();
		interop->CreateCompositionSurfaceForSwapChain(swap, reinterpret_cast<ABI::Windows::UI::Composition::ICompositionSurface**>(winrt::put_abi(surface)));
		return surface;
	}

    ComPtr<IDWriteTextLayout> D2D::makeTextLayout(const std::wstring& text, float fontSize, float w, float h)
    {
        ComPtr<IDWriteTextLayout> layout;
        auto* inst = d2d ? d2d.get() : getNoDevice();
        if (!inst || !inst->dwriteFactory || !inst->baseTextFormat) return layout;
        inst->dwriteFactory->CreateTextLayout(text.data(), static_cast<UINT32>(text.length()), inst->baseTextFormat.Get(), w, h, layout.GetAddressOf());
        if (!layout) return layout;
        layout->SetFontSize(fontSize, { 0, static_cast<UINT32>(INT_MAX) });
        return layout;
    }

}
