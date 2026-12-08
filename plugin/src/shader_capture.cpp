#include "shader_capture.h"
#include "shader_card.h"
#include "shader_startup.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <cstring>

namespace Startup
{
	using namespace winrt;
	using namespace winrt::Windows::Graphics::Capture;
	using namespace winrt::Windows::Graphics::DirectX;
	using namespace winrt::Windows::Graphics::DirectX::Direct3D11;

	struct ShaderCapture::Impl
	{
		HWND game{};
		com_ptr<ID3D11Device> device;
		com_ptr<ID3D11DeviceContext> context;
		com_ptr<ID3D11Texture2D> staging;
		IDirect3DDevice winDevice{ nullptr };
		GraphicsCaptureItem item{ nullptr };
		Direct3D11CaptureFramePool pool{ nullptr };
		GraphicsCaptureSession session{ nullptr };
		winrt::Windows::Graphics::SizeInt32 frameSize{};
		HBITMAP bitmap{};
		std::uint32_t* pixels{};
		int width{}, height{};
		bool visible{};
		CardShapeHistory shape;

		~Impl()
		{
			// Close может вернуть RO_E_CLOSED при уничтожении HWND.
			try { if (session) session.Close(); } catch (const hresult_error&) {}
			try { if (pool) pool.Close(); } catch (const hresult_error&) {}
			if (bitmap) DeleteObject(bitmap);
		}

		bool Resize(int w, int h)
		{
			if (w == width && h == height) return true;
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = w;
			desc.Height = h;
			desc.MipLevels = desc.ArraySize = 1;
			desc.SampleDesc.Count = 1;
			desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			com_ptr<ID3D11Texture2D> next;
			if (FAILED(device->CreateTexture2D(&desc, nullptr, next.put()))) return false;
			BITMAPINFO bi{};
			bi.bmiHeader = { sizeof(bi.bmiHeader), w, -h, 1, 32, BI_RGB };
			void* bits = nullptr;
			const auto dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
			if (!dib) return false;
			if (bitmap) DeleteObject(bitmap);
			bitmap = dib;
			pixels = static_cast<std::uint32_t*>(bits);
			std::memset(bits, 0, std::size_t(w) * h * sizeof(std::uint32_t));
			staging = std::move(next);
			width = w;
			height = h;
			visible = false;
			shape.Reset(h);
			return true;
		}
	};

	ShaderCapture::ShaderCapture() = default;
	ShaderCapture::~ShaderCapture() = default;

	bool ShaderCapture::Start(HWND game)
	{
		Stop();
		try {
			if (!GraphicsCaptureSession::IsSupported()) return false;
			auto next = std::make_unique<Impl>();
			next->game = game;
			check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
				nullptr, 0, D3D11_SDK_VERSION, next->device.put(), nullptr, next->context.put()));
			const auto dxgi = next->device.as<IDXGIDevice>();
			com_ptr<::IInspectable> inspectable;
			check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
			next->winDevice = inspectable.as<IDirect3DDevice>();
			const auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
			check_hresult(factory->CreateForWindow(game, guid_of<GraphicsCaptureItem>(), put_abi(next->item)));
			next->frameSize = next->item.Size();
			if (next->frameSize.Width <= 0 || next->frameSize.Height <= 0) return false;
			next->pool = Direct3D11CaptureFramePool::CreateFreeThreaded(next->winDevice,
				DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, next->frameSize);
			next->session = next->pool.CreateCaptureSession(next->item);
			using winrt::Windows::Foundation::Metadata::ApiInformation;
			if (ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsCursorCaptureEnabled")) {
				next->session.IsCursorCaptureEnabled(false);
			}
			// На новых Windows без дополнительного запроса разрешений. На Win10 граница остаётся под заставкой.
			if (ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession", L"IsBorderRequired")) {
				try { next->session.IsBorderRequired(false); } catch (const hresult_error&) {}
			}
			next->session.StartCapture();
			impl = std::move(next);
			return true;
		} catch (const hresult_error&) {
			return false;
		}
	}

	void ShaderCapture::Stop() { impl.reset(); }

	ShaderCapture::Result ShaderCapture::Poll(SIZE client)
	{
		if (!impl) return Result::Failed;
		auto& s = *impl;
		try {
			auto frame = s.pool.TryGetNextFrame();
			if (!frame) return Result::NoFrame;
			// Pool из двух буферов: берём наиболее свежий, не накапливаем очередь кадров.
			if (auto latest = s.pool.TryGetNextFrame()) {
				frame.Close();
				frame = std::move(latest);
			}
			const auto content = frame.ContentSize();
			if (content.Width <= 0 || content.Height <= 0) return Result::NoFrame;
			if (content.Width != s.frameSize.Width || content.Height != s.frameSize.Height) {
				frame.Close();
				s.pool.Recreate(s.winDevice, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, content);
				s.frameSize = content;
				return Result::NoFrame;
			}
			POINT offset{};
			if (content.Width != client.cx || content.Height != client.cy) {
				RECT bounds{};
				if (FAILED(DwmGetWindowAttribute(s.game, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) ||
					!ClientToScreen(s.game, &offset)) return Result::NoFrame;
				offset.x -= bounds.left;
				offset.y -= bounds.top;
			}
			const auto area = NativeShaderArea(client.cx, client.cy);
			if (area.width <= 0 || area.height <= 0 || offset.x < 0 || offset.y < 0 ||
				offset.x + area.width > content.Width || offset.y + area.height > content.Height) return Result::NoFrame;
			const bool resized = area.width != s.width || area.height != s.height;
			if (!s.Resize(area.width, area.height)) return Result::Failed;
			const auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
			com_ptr<ID3D11Texture2D> source;
			check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D), source.put_void()));
			D3D11_TEXTURE2D_DESC desc{};
			source->GetDesc(&desc);
			if (static_cast<UINT>(offset.x + area.width) > desc.Width || static_cast<UINT>(offset.y + area.height) > desc.Height) return Result::NoFrame;
			const D3D11_BOX box{ static_cast<UINT>(offset.x), static_cast<UINT>(offset.y), 0,
				static_cast<UINT>(offset.x + area.width), static_cast<UINT>(offset.y + area.height), 1 };
			s.context->CopySubresourceRegion(s.staging.get(), 0, 0, 0, 0, source.get(), 0, &box);
			D3D11_MAPPED_SUBRESOURCE mapped{};
			check_hresult(s.context->Map(s.staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
			const auto mask = s.shape.Observe(static_cast<const std::uint32_t*>(mapped.pData), mapped.RowPitch / sizeof(std::uint32_t),
				s.pixels, s.width, s.height);
			s.context->Unmap(s.staging.get(), 0);
			s.visible = mask.visible;
			return resized || mask.changed ? Result::Updated : Result::Unchanged;
		} catch (const hresult_error&) {
			return Result::Failed;
		}
	}

	void ShaderCapture::Draw(HDC dc) const
	{
		if (!impl || !impl->visible) return;
		const auto& s = *impl;
		const auto mem = CreateCompatibleDC(dc);
		if (!mem) return;
		const auto old = SelectObject(mem, s.bitmap);
		AlphaBlend(dc, 0, 0, s.width, s.height, mem, 0, 0, s.width, s.height, { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA });
		SelectObject(mem, old);
		DeleteDC(mem);
	}

	RECT ShaderCapture::Bounds() const { return impl ? RECT{ 0, 0, impl->width, impl->height } : RECT{}; }
	bool ShaderCapture::Visible() const { return impl && impl->visible; }

	void ShaderCapture::ForgetCardRegion()
	{
		if (impl) impl->shape.Forget();
	}

	HRGN ShaderCapture::CopyLastCardRegion() const
	{
		if (!impl || impl->shape.Last().empty()) return nullptr;
		const auto region = CreateRectRgn(0, 0, 0, 0);
		if (!region) return nullptr;
		for (const auto& strip : impl->shape.Last()) {
			const auto part = CreateRectRgn(strip.left, strip.top, strip.right, strip.bottom);
			const bool ok = part && CombineRgn(region, region, part, RGN_OR) != ERROR;
			if (part) DeleteObject(part);
			if (!ok) {
				DeleteObject(region);
				return nullptr;
			}
		}
		return region;
	}
}
