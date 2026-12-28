// 画面を撮って、上に重ねた窓が写っているかを見分ける道具。
// 緑一色の背景を別プロセスで出し、その範囲だけを撮る。緑でないものが1画素でもあれば、何かが写っている。
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace probe {

enum class Sight { Background, Window, Black };

inline const char *Name(Sight sight) {
	return sight == Sight::Background ? "背景だけ" : sight == Sight::Window ? "窓が写った" : "黒い四角";
}

// 撮り方ごとの結果
struct Count {
	std::string method;
	bool usable = false;
	std::string why;		// 使えない、または途中で撮れなかった理由
	int frames = 0;			// 撮れたコマ
	int failures = 0;		// 撮るのに失敗した回数
	int window = 0;			// 窓が写ったコマ
	int black = 0;			// 黒い四角が写ったコマ
	int magenta = 0;		// そのうち、赤紫が写ったコマ
	int missed = 0;			// 撮り終える前に次へ変わったコマ（DXGIだけが数えられる）
	double longestGap = 0;	// 画面を見ていなかった時間の最大（ミリ秒）。始めから止めるまで
	bool everyFrame = false;	// 1コマだけ写ったものも、見逃していないと言える
	Sight last = Sight::Background;	// 最後のコマ
	RECT first = {};		// 初めて写ったものを囲む範囲

	// これより長く目を離したら、「写っていない」とは言えない。確かめる窓は、どれもこれより長く出しておく
	static constexpr double longestAllowed = 200;

	bool Seen() const { return window > 0 || black > 0; }
	bool Watched() const { return usable && frames > 0 && failures == 0 && longestGap <= longestAllowed; }
	bool Clean() const { return Watched() && !Seen(); }
};

struct Pixels {
	std::vector<uint32_t> data;	// 上から順。0x00RRGGBB
	int width = 0;
	int height = 0;
};

struct Judged {
	Sight sight = Sight::Background;
	bool magenta = false;
};

// 背景の緑。色の補正が効いた画面では、少しずれる
inline bool IsGreen(uint32_t pixel) {
	return ((pixel >> 16) & 0xFF) <= 0x10 && ((pixel >> 8) & 0xFF) >= 0xF0 && (pixel & 0xFF) <= 0x10;
}

inline Judged Judge(const Pixels &pixels) {
	size_t black = 0;
	size_t magenta = 0;
	size_t foreign = 0;
	for (const uint32_t pixel : pixels.data) {
		if ((pixel & 0xFFFFFF) == 0x00FF00 || IsGreen(pixel)) {
			continue;
		}
		const int red = (pixel >> 16) & 0xFF;
		const int green = (pixel >> 8) & 0xFF;
		const int blue = pixel & 0xFF;
		foreign++;
		black += red <= 0x10 && green <= 0x10 && blue <= 0x10;
		magenta += red >= 0xF0 && green <= 0x10 && blue >= 0xF0;
	}
	Judged out;
	if (foreign > 0) {
		out.sight = black * 2 > foreign ? Sight::Black : Sight::Window;
	}
	out.magenta = magenta >= 1000;
	return out;
}

// 写ったものを囲む範囲
inline RECT Bounds(const Pixels &pixels) {
	RECT out = {};
	for (LONG y = 0; y < pixels.height; y++) {
		for (LONG x = 0; x < pixels.width; x++) {
			if (!IsGreen(pixels.data[static_cast<size_t>(y) * pixels.width + x])) {
				const RECT dot = { x, y, x + 1, y + 1 };
				UnionRect(&out, &out, &dot);
			}
		}
	}
	return out;
}

inline bool SaveBmp(const std::filesystem::path &path, const Pixels &pixels) {
	const DWORD bytes = static_cast<DWORD>(pixels.data.size() * 4);
	BITMAPINFOHEADER info = {};
	info.biSize = sizeof(info);
	info.biWidth = pixels.width;
	info.biHeight = -pixels.height;
	info.biPlanes = 1;
	info.biBitCount = 32;
	info.biCompression = BI_RGB;
	BITMAPFILEHEADER file = {};
	file.bfType = 0x4D42;
	file.bfOffBits = sizeof(file) + sizeof(info);
	file.bfSize = file.bfOffBits + bytes;
	std::ofstream out(path, std::ios::binary);
	out.write(reinterpret_cast<const char *>(&file), sizeof(file));
	out.write(reinterpret_cast<const char *>(&info), sizeof(info));
	out.write(reinterpret_cast<const char *>(pixels.data.data()), bytes);
	return out.good();
}

inline std::string Hex(HRESULT result) {
	char text[16];
	std::snprintf(text, sizeof(text), "0x%08lX", static_cast<unsigned long>(result));
	return text;
}

enum class Taken { Frame, Unchanged, Failed };

class BitBltCamera {
public:
	static constexpr const char *method = "BitBlt";
	static constexpr bool countsMissed = false;

	BitBltCamera() = default;
	BitBltCamera(const BitBltCamera &) = delete;
	BitBltCamera &operator=(const BitBltCamera &) = delete;
	~BitBltCamera() {
		if (memory) {
			SelectObject(memory, old);
			DeleteDC(memory);
		}
		if (bitmap) {
			DeleteObject(bitmap);
		}
		if (screen) {
			ReleaseDC(nullptr, screen);
		}
	}

	bool Open(const RECT &target, Pixels &pixels, std::string &why) {
		area = target;
		screen = GetDC(nullptr);
		if (!screen) {
			why = "画面のDCが取れない";
			return false;
		}
		BITMAPINFO info = {};
		info.bmiHeader.biSize = sizeof(info.bmiHeader);
		info.bmiHeader.biWidth = pixels.width;
		info.bmiHeader.biHeight = -pixels.height;
		info.bmiHeader.biPlanes = 1;
		info.bmiHeader.biBitCount = 32;
		info.bmiHeader.biCompression = BI_RGB;
		bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
		memory = bitmap ? CreateCompatibleDC(screen) : nullptr;
		if (!memory) {
			why = "撮る先の画像が作れない";
			return false;
		}
		old = SelectObject(memory, bitmap);
		return true;
	}

	Taken Take(Pixels &pixels, int &, std::string &why) {
		// CAPTUREBLT がないと、半透明にできる窓（WS_EX_LAYERED）を撮り落とす環境がある
		if (!BitBlt(memory, 0, 0, pixels.width, pixels.height, screen, area.left, area.top, SRCCOPY | CAPTUREBLT)) {
			why = "BitBlt が失敗した（エラー " + std::to_string(GetLastError()) + "）";
			return Taken::Failed;
		}
		GdiFlush();
		std::memcpy(pixels.data.data(), bits, pixels.data.size() * 4);
		return Taken::Frame;
	}

private:
	RECT area = {};
	HDC screen = nullptr;
	HDC memory = nullptr;
	HBITMAP bitmap = nullptr;
	HGDIOBJ old = nullptr;
	void *bits = nullptr;
};

class DxgiCamera {
public:
	static constexpr const char *method = "DXGI";
	static constexpr bool countsMissed = true;

	bool Open(const RECT &target, Pixels &, std::string &why) {
		area = target;
		// 前に使ったものの後片付けが残っていると、一時的に断られる
		for (int i = 0; i < 3; i++) {
			if (Connect(why)) {
				return true;
			}
			Sleep(50);
		}
		return false;
	}

	Taken Take(Pixels &pixels, int &missed, std::string &why) {
		if (!duplication && !Connect(why)) {
			Sleep(20);
			return Taken::Failed;
		}
		DXGI_OUTDUPL_FRAME_INFO info = {};
		Microsoft::WRL::ComPtr<IDXGIResource> resource;
		HRESULT result = duplication->AcquireNextFrame(50, &info, &resource);
		if (result == DXGI_ERROR_WAIT_TIMEOUT) {
			return Taken::Unchanged;
		}
		if (FAILED(result)) {
			// 画面の構成が変わると切れる。次に撮るときにつなぎ直す
			why = "AcquireNextFrame が失敗した（" + Hex(result) + "）";
			duplication.Reset();
			return Taken::Failed;
		}
		// 0 は、カーソルだけが動いたか、まだ画面の絵が入っていない
		const bool updated = info.LastPresentTime.QuadPart != 0;
		if (updated) {
			if (info.AccumulatedFrames > 1) {
				missed += static_cast<int>(info.AccumulatedFrames - 1);
			}
			result = Copy(resource.Get(), pixels);
		}
		duplication->ReleaseFrame();
		if (FAILED(result)) {
			why = "撮った絵を読めない（" + Hex(result) + "）";
			return Taken::Failed;
		}
		return updated ? Taken::Frame : Taken::Unchanged;
	}

private:
	bool Connect(std::string &why) {
		using CreateFactory = HRESULT(WINAPI *)(REFIID, void **);
		// 使えない環境でも起動できるよう、その場で読み込む
		const HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		const HMODULE d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		const auto createFactory = dxgi ? reinterpret_cast<CreateFactory>(
			reinterpret_cast<void *>(GetProcAddress(dxgi, "CreateDXGIFactory1"))) : nullptr;
		const auto createDevice = d3d ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(
			reinterpret_cast<void *>(GetProcAddress(d3d, "D3D11CreateDevice"))) : nullptr;
		if (!createFactory || !createDevice) {
			why = "d3d11.dll か dxgi.dll がない";
			return false;
		}
		Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
		HRESULT result = createFactory(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(factory.ReleaseAndGetAddressOf()));
		if (FAILED(result)) {
			why = "CreateDXGIFactory1 が失敗した（" + Hex(result) + "）";
			return false;
		}
		why = "この範囲を映しているモニターが見つからない";
		Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
		for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; i++) {
			Microsoft::WRL::ComPtr<IDXGIOutput> output;
			for (UINT j = 0; adapter->EnumOutputs(j, output.ReleaseAndGetAddressOf()) == S_OK; j++) {
				DXGI_OUTPUT_DESC desc = {};
				RECT common = {};
				if (FAILED(output->GetDesc(&desc)) || !IntersectRect(&common, &desc.DesktopCoordinates, &area)
					|| !EqualRect(&common, &area)) {
					continue;
				}
				origin = { desc.DesktopCoordinates.left, desc.DesktopCoordinates.top };
				device.Reset();
				context.Reset();
				staging.Reset();
				result = createDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
					D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, context.GetAddressOf());
				if (FAILED(result)) {
					why = "D3D11CreateDevice が失敗した（" + Hex(result) + "）";
					return false;
				}
				Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
				result = output.As(&output1);
				if (SUCCEEDED(result)) {
					result = output1->DuplicateOutput(device.Get(), duplication.ReleaseAndGetAddressOf());
				}
				if (FAILED(result)) {
					why = "DuplicateOutput が失敗した（" + Hex(result) + "）";
					return false;
				}
				why.clear();
				return true;
			}
		}
		return false;
	}

	HRESULT Copy(IDXGIResource *resource, Pixels &pixels) {
		Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
		HRESULT result = resource->QueryInterface(__uuidof(ID3D11Texture2D),
			reinterpret_cast<void **>(texture.ReleaseAndGetAddressOf()));
		if (FAILED(result)) {
			return result;
		}
		if (!staging) {
			D3D11_TEXTURE2D_DESC desc = {};
			texture->GetDesc(&desc);
			desc.Width = static_cast<UINT>(pixels.width);
			desc.Height = static_cast<UINT>(pixels.height);
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.BindFlags = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			desc.MiscFlags = 0;
			result = device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf());
			if (FAILED(result)) {
				return result;
			}
		}
		const D3D11_BOX box = {
			static_cast<UINT>(area.left - origin.x), static_cast<UINT>(area.top - origin.y), 0,
			static_cast<UINT>(area.right - origin.x), static_cast<UINT>(area.bottom - origin.y), 1
		};
		context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture.Get(), 0, &box);
		D3D11_MAPPED_SUBRESOURCE mapped = {};
		result = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
		if (FAILED(result)) {
			return result;
		}
		for (int y = 0; y < pixels.height; y++) {
			std::memcpy(pixels.data.data() + static_cast<size_t>(pixels.width) * y,
				static_cast<const uint8_t *>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * y,
				static_cast<size_t>(pixels.width) * 4);
		}
		context->Unmap(staging.Get(), 0);
		return S_OK;
	}

	RECT area = {};
	POINT origin = {};
	Microsoft::WRL::ComPtr<ID3D11Device> device;
	Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
	Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication;
};

// 2つの撮り方で、同時に撮って数える。
// Start から Stop までの全コマを見るので、一瞬だけ写ったものも残る。
class Recorder {
public:
	// pictures が空でなければ、写った最初のコマを BMP で残す
	Recorder(const RECT &target, std::filesystem::path pictures) : area(target), folder(std::move(pictures)) {}
	Recorder(const Recorder &) = delete;
	Recorder &operator=(const Recorder &) = delete;
	~Recorder() { Stop(); }

	// どちらの撮り方も1コマ目を撮り終えてから戻る。戻った後に出した窓は、最初から撮れる
	void Start(const std::wstring &name) {
		Stop();
		Begin(name, false);
	}

	std::vector<Count> Stop() {
		stopping = true;
		for (std::thread &thread : threads) {
			thread.join();
		}
		threads.clear();
		return std::move(counts);
	}

	// 1枚だけ撮る
	std::vector<Count> Once(const std::wstring &name) {
		Stop();
		Begin(name, true);
		return Stop();
	}

private:
	void Begin(const std::wstring &name, bool once) {
		stopping = false;
		counts.assign(2, {});
		std::promise<void> first;
		std::promise<void> second;
		const std::future<void> firstReady = first.get_future();
		const std::future<void> secondReady = second.get_future();
		threads.emplace_back(&Recorder::Watch<BitBltCamera>, this, name, once, std::ref(counts[0]), std::move(first));
		threads.emplace_back(&Recorder::Watch<DxgiCamera>, this, name, once, std::ref(counts[1]), std::move(second));
		firstReady.wait();
		secondReady.wait();
	}

	template <class Camera>
	void Watch(std::wstring name, bool once, Count &count, std::promise<void> ready) {
		using Clock = std::chrono::steady_clock;
		count.method = Camera::method;
		Pixels pixels;
		pixels.width = area.right - area.left;
		pixels.height = area.bottom - area.top;
		pixels.data.resize(static_cast<size_t>(pixels.width) * pixels.height);
		Camera camera;
		if (!camera.Open(area, pixels, count.why)) {
			ready.set_value();
			return;
		}
		count.usable = true;
		bool told = false;
		bool saved[2] = {};
		std::string why;
		const Clock::time_point begin = Clock::now();
		Clock::time_point previous = begin;
		for (;;) {
			// 止める合図の後に、もう1コマ撮る。最後の状態を見落とさないため
			const bool finishing = stopping;
			const Taken taken = camera.Take(pixels, count.missed, why);
			const Clock::time_point now = Clock::now();
			if (taken == Taken::Frame) {
				Add(name, pixels, count, saved);
			} else if (taken == Taken::Failed) {
				count.why = why;
			}
			// 合図より前は、まだ何も出していないので数えない
			if (told) {
				count.failures += taken == Taken::Failed;
				count.longestGap = std::max(count.longestGap, std::chrono::duration<double, std::milli>(now - previous).count());
			}
			if (!told || taken != Taken::Failed) {
				previous = now;
			}
			const bool giveUp = now - begin > std::chrono::seconds(2);
			if (!told && (count.frames > 0 || giveUp)) {
				if (count.frames == 0) {
					count.failures++;
					if (count.why.empty()) {
						count.why = "2秒待っても、1コマも撮れない";
					}
				}
				count.missed = 0;
				told = true;
				ready.set_value();
			}
			if (told && (once || finishing)) {
				break;
			}
			if (taken != Taken::Unchanged) {
				Sleep(1);
			}
		}
		count.everyFrame = count.Watched() && (Camera::countsMissed ? count.missed == 0 : count.longestGap <= FrameLength());
	}

	// 画面が1コマを映す長さ（ミリ秒）
	static double FrameLength() {
		const HDC screen = GetDC(nullptr);
		const int rate = GetDeviceCaps(screen, VREFRESH);
		ReleaseDC(nullptr, screen);
		return 1000.0 / (rate > 1 ? rate : 60);	// 0 と 1 は「決まっていない」の印
	}

	void Add(const std::wstring &name, const Pixels &pixels, Count &count, bool (&saved)[2]) {
		const Judged judged = Judge(pixels);
		count.frames++;
		count.window += judged.sight == Sight::Window;
		count.black += judged.sight == Sight::Black;
		count.magenta += judged.magenta;
		count.last = judged.sight;
		if (judged.sight != Sight::Background && IsRectEmpty(&count.first)) {
			count.first = Bounds(pixels);
		}
		if (judged.sight == Sight::Background || folder.empty()) {
			return;
		}
		bool &done = saved[judged.sight == Sight::Black];
		if (!done) {
			done = true;
			const std::wstring method(count.method.begin(), count.method.end());
			SaveBmp(folder / (name + L"-" + method + (judged.sight == Sight::Black ? L"-black.bmp" : L"-window.bmp")), pixels);
		}
	}

	RECT area;
	std::filesystem::path folder;
	std::atomic<bool> stopping = false;
	std::vector<std::thread> threads;
	std::vector<Count> counts;
};

inline std::vector<std::wstring> Arguments() {
	int count = 0;
	wchar_t **values = CommandLineToArgvW(GetCommandLineW(), &count);
	std::vector<std::wstring> out(values, values + count);
	LocalFree(values);
	return out;
}

// 緑一色の背景。同じプロセスの窓だと隠す処理の影響を受けるので、自分のexeをもう1つ起動して出す
class Backdrop {
public:
	// 下の端のこの高さは、毎回色を変えて画面を更新し続ける。撮る範囲には入れない
	static constexpr int beat = 8;

	Backdrop() = default;
	Backdrop(const Backdrop &) = delete;
	Backdrop &operator=(const Backdrop &) = delete;
	~Backdrop() { Close(); }

	// main の最初に呼ぶ。背景として起動されていれば、終わるまで背景を出し、終了コードを返す
	static std::optional<int> RunIfAsked() {
		const std::vector<std::wstring> args = Arguments();
		if (args.size() != 7 || args[1] != L"/backdrop") {
			return std::nullopt;
		}
		SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		int numbers[5] = {};
		for (int i = 0; i < 5; i++) {
			numbers[i] = static_cast<int>(std::wcstol(args[i + 2].c_str(), nullptr, 10));
		}
		const HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(numbers[0]));
		if (!parent) {
			return 1;
		}
		WNDCLASSW type = {};
		type.lpfnWndProc = Proc;
		type.hInstance = GetModuleHandleW(nullptr);
		type.hCursor = LoadCursor(nullptr, IDC_ARROW);
		type.lpszClassName = className;
		RegisterClassW(&type);
		const HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, className,
			args[2].c_str(), WS_POPUP, numbers[1], numbers[2], numbers[3], numbers[4], nullptr, nullptr, type.hInstance, nullptr);
		if (!hwnd) {
			return 1;
		}
		SetTimer(hwnd, 1, 10, nullptr);
		ShowWindow(hwnd, SW_SHOWNOACTIVATE);
		for (;;) {
			// 親が終わったら、異常終了でも一緒に終わる
			if (MsgWaitForMultipleObjects(1, &parent, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0 + 1) {
				return 0;
			}
			MSG message;
			while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
				if (message.message == WM_QUIT) {
					return 0;
				}
				DispatchMessageW(&message);
			}
		}
	}

	// 主モニターの左上。通知の出る右下とタスクバーは避ける
	static RECT DefaultArea() {
		return { 0, 0, std::min(900, GetSystemMetrics(SM_CXSCREEN) - 60), std::min(600, GetSystemMetrics(SM_CYSCREEN) - 120) };
	}

	bool Open(const RECT &outer) {
		Close();
		wchar_t path[MAX_PATH * 4] = L"";
		GetModuleFileNameW(nullptr, path, MAX_PATH * 4);
		const std::wstring id = std::to_wstring(GetCurrentProcessId());
		std::wstring line = L"\"" + std::wstring(path) + L"\" /backdrop " + id
			+ L" " + std::to_wstring(outer.left) + L" " + std::to_wstring(outer.top)
			+ L" " + std::to_wstring(outer.right - outer.left) + L" " + std::to_wstring(outer.bottom - outer.top);
		STARTUPINFOW startup = {};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION info = {};
		if (!CreateProcessW(path, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info)) {
			return false;
		}
		CloseHandle(info.hThread);
		process = info.hProcess;
		for (int i = 0; i < 200 && WaitForSingleObject(process, 50) == WAIT_TIMEOUT; i++) {
			hwnd = FindWindowW(className, id.c_str());
			if (hwnd && IsWindowVisible(hwnd)) {
				area = outer;
				area.bottom -= beat;
				return true;
			}
		}
		Close();
		return false;
	}

	void Close() {
		if (!process) {
			return;
		}
		if (hwnd) {
			PostMessageW(hwnd, WM_CLOSE, 0, 0);
		}
		if (WaitForSingleObject(process, 2000) != WAIT_OBJECT_0) {
			TerminateProcess(process, 1);
		}
		CloseHandle(process);
		process = nullptr;
		hwnd = nullptr;
	}

	// 撮る範囲
	RECT Area() const { return area; }
	HWND Window() const { return hwnd; }

private:
	static constexpr const wchar_t *className = L"ScreenProbeBackdrop";

	static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
		static bool odd = false;
		RECT rect = {};
		GetClientRect(hwnd, &rect);
		RECT strip = rect;
		strip.top = strip.bottom - beat;
		switch (message) {
		case WM_TIMER:
			odd = !odd;
			InvalidateRect(hwnd, &strip, FALSE);
			return 0;
		case WM_ERASEBKGND:
			return 1;
		case WM_PAINT: {
			PAINTSTRUCT paint;
			const HDC dc = BeginPaint(hwnd, &paint);
			rect.bottom = strip.top;
			SetDCBrushColor(dc, RGB(0, 255, 0));
			FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			SetDCBrushColor(dc, odd ? RGB(255, 255, 255) : RGB(0, 0, 255));
			FillRect(dc, &strip, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			EndPaint(hwnd, &paint);
			return 0;
		}
		case WM_MOUSEACTIVATE:
			return MA_NOACTIVATE;
		case WM_DESTROY:
			PostQuitMessage(0);
			return 0;
		default:
			return DefWindowProcW(hwnd, message, wParam, lParam);
		}
	}

	HANDLE process = nullptr;
	HWND hwnd = nullptr;
	RECT area = {};
};

}
