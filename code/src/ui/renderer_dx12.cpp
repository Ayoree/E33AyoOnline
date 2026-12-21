#include "renderer_dx12.hpp"

#include "input.hpp"
#include "internal.hpp"
#include "ui_logic.hpp"

#include <e33/core/hook.hpp>
#include <e33/core/log.hpp>
#include <e33/core/perf.hpp>
#include <e33/core/text.hpp>

#include <windows.h>

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace e33::ui::renderer
{

namespace
{

using Microsoft::WRL::ComPtr;

// The overlay's frames in flight, each with its own allocator and render target slot
constexpr UINT frames_in_flight = 4;

struct Frame
{
	ComPtr<ID3D12CommandAllocator> allocator;
	UINT64 fence_value = 0;
};

std::atomic<bool> g_active = false;
std::atomic<unsigned> g_pending_dpi = 0;
std::atomic<bool> g_rebuild_fonts = false;

core::hook::Hook g_present;
core::hook::Hook g_present1; // only to log its failures: the overlay draws at Present
core::hook::Hook g_create_swapchain;
core::hook::Hook g_create_for_hwnd;
core::hook::Hook g_create_for_core_window;
core::hook::Hook g_create_for_composition;
core::hook::Hook g_execute_command_lists;

// Each swapchain dxgi made, by the command queue it presents with. The overlay draws on that queue, so its work comes
// after whatever that frame put on the swapchain's buffers, a frame generator's included.
std::mutex g_queues_mutex;
std::unordered_map<IDXGISwapChain*, ID3D12CommandQueue*> g_queues;
// Use the first direct queue when the creation hooks missed the swapchain.
std::atomic<ID3D12CommandQueue*> g_first_queue = nullptr;

// The overlay's own state: one Present at a time, as a frame generator may present from a thread of its own
std::mutex g_render_mutex;
bool g_imgui_ready = false;
bool g_fallback_warned = false;
bool g_device_warned = false;
ComPtr<ID3D12Device> g_device;
ComPtr<ID3D12DescriptorHeap> g_rtv_heap;
ComPtr<ID3D12DescriptorHeap> g_srv_heap;
ComPtr<ID3D12GraphicsCommandList> g_cmd_list;
ComPtr<ID3D12Fence> g_fence;
HANDLE g_fence_event = nullptr;
UINT64 g_fence_last = 0;
std::array<Frame, frames_in_flight> g_frames;
UINT g_frame = 0;
DXGI_FORMAT g_format = DXGI_FORMAT_UNKNOWN;
std::string g_ini_path;

UINT dpi_for(HWND hwnd)
{
	const UINT dpi = GetDpiForWindow(hwnd);
	return dpi != 0 ? dpi : 96;
}

void remember(IUnknown* device, void* swapchain)
{
	ComPtr<ID3D12CommandQueue> queue;
	if (swapchain == nullptr || device == nullptr || FAILED(device->QueryInterface(IID_PPV_ARGS(&queue))))
	{
		return; // made for a D3D11 device: not the game's
	}
	const std::scoped_lock lock(g_queues_mutex);
	g_queues[static_cast<IDXGISwapChain*>(swapchain)] = queue.Get();
	core::log::debug("ui: a swapchain made on a D3D12 queue");
}

// The swapchain holds a reference to its queue, so the queue lives while the swapchain presents
ID3D12CommandQueue* queue_of(IDXGISwapChain* swapchain)
{
	const std::scoped_lock lock(g_queues_mutex);
	const auto it = g_queues.find(swapchain);
	return it != g_queues.end() ? it->second : nullptr;
}

void wait_for(UINT64 value)
{
	if (value != 0 && g_fence->GetCompletedValue() < value)
	{
		g_fence->SetEventOnCompletion(value, g_fence_event);
		WaitForSingleObject(g_fence_event, INFINITE);
	}
}

bool init_device(ID3D12Device* device)
{
	g_device = device;
	D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
	rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	rtv_desc.NumDescriptors = frames_in_flight;
	D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
	srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	srv_desc.NumDescriptors = 1; // one SRV for the font texture
	srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	if (FAILED(g_device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&g_rtv_heap)))
		|| FAILED(g_device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&g_srv_heap))))
	{
		return false;
	}
	for (Frame& frame : g_frames)
	{
		if (FAILED(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator))))
		{
			return false;
		}
	}
	if (FAILED(g_device->CreateCommandList(
			0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_frames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&g_cmd_list))))
	{
		return false;
	}
	g_cmd_list->Close();
	if (FAILED(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence))))
	{
		return false;
	}
	g_fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	return g_fence_event != nullptr;
}

bool init_backend(DXGI_FORMAT format)
{
	return ImGui_ImplDX12_Init(g_device.Get(), static_cast<int>(frames_in_flight), format, g_srv_heap.Get(),
		g_srv_heap->GetCPUDescriptorHandleForHeapStart(), g_srv_heap->GetGPUDescriptorHandleForHeapStart());
}

bool init_imgui(HWND hwnd, DXGI_FORMAT format)
{
	ImGui::CreateContext();
	ImGuiIO& io = ImGui::GetIO();
	// The cursor's flag as input::new_frame sets it for a closed overlay: the window procedure is ours before that
	// frame
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NoMouseCursorChange;
	const std::wstring& ini = internal::config().ini_path;
	if (!ini.empty())
	{
		g_ini_path = core::text::to_utf8(ini);
		io.IniFilename = g_ini_path.c_str();
	}
	else
	{
		io.IniFilename = nullptr;
	}
	internal::on_first_present(hwnd);
	internal::configure_fonts(dpi_for(hwnd));
	return init_backend(format);
}

void render_draw_data(IDXGISwapChain3* swapchain, ID3D12CommandQueue* queue)
{
	const UINT slot = g_frame;
	g_frame = (g_frame + 1) % frames_in_flight;
	Frame& frame = g_frames[slot];
	wait_for(frame.fence_value);

	ComPtr<ID3D12Resource> buffer;
	if (FAILED(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer))))
	{
		return;
	}
	D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
	rtv.ptr += static_cast<SIZE_T>(slot) * g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	g_device->CreateRenderTargetView(buffer.Get(), nullptr, rtv);

	frame.allocator->Reset();
	g_cmd_list->Reset(frame.allocator.Get(), nullptr);
	D3D12_RESOURCE_BARRIER barrier{};
	barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	barrier.Transition.pResource = buffer.Get();
	barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
	barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
	g_cmd_list->ResourceBarrier(1, &barrier);

	g_cmd_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
	ID3D12DescriptorHeap* heaps[] = { g_srv_heap.Get() };
	g_cmd_list->SetDescriptorHeaps(1, heaps);
	ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_cmd_list.Get());

	std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
	g_cmd_list->ResourceBarrier(1, &barrier);
	g_cmd_list->Close();

	ID3D12CommandList* lists[] = { g_cmd_list.Get() };
	queue->ExecuteCommandLists(1, lists);
	const UINT64 value = ++g_fence_last;
	queue->Signal(g_fence.Get(), value);
	frame.fence_value = value;
}

void on_present(IDXGISwapChain* swapchain)
{
	ID3D12CommandQueue* queue = queue_of(swapchain);
	const bool own_queue = queue != nullptr;
	if (queue == nullptr)
	{
		queue = g_first_queue.load(std::memory_order_acquire);
		if (queue == nullptr)
		{
			return; // the command queue is needed to submit our draws; wait for ExecuteCommandLists to capture it
		}
		if (!std::exchange(g_fallback_warned, true))
		{
			core::log::warn(
				"ui: the presenting swapchain was not made through the hooked factory calls; drawing on the "
				"first direct queue that ran, which a frame generator's swapchain does not present with");
		}
	}
	ComPtr<IDXGISwapChain3> swapchain3;
	ComPtr<ID3D12Device> device;
	if (FAILED(swapchain->QueryInterface(IID_PPV_ARGS(&swapchain3))) || FAILED(queue->GetDevice(IID_PPV_ARGS(&device))))
	{
		return;
	}
	DXGI_SWAP_CHAIN_DESC desc{};
	swapchain->GetDesc(&desc);

	{
		const std::scoped_lock lock(internal::imgui_lock());
		if (!g_imgui_ready)
		{
			if (!init_device(device.Get()) || !init_imgui(desc.OutputWindow, desc.BufferDesc.Format))
			{
				g_active.store(false, std::memory_order_release);
				core::log::error("ui: ImGui initialization failed, overlay disabled");
				return;
			}
			g_format = desc.BufferDesc.Format;
			g_imgui_ready = true;
			core::log::info("ui: first present, imgui init, {}x{} format {}, {} buffers, on {}", desc.BufferDesc.Width,
				desc.BufferDesc.Height, static_cast<int>(g_format), desc.BufferCount,
				own_queue ? "the swapchain's own queue" : "the first direct queue");
		}
		else if (device.Get() != g_device.Get())
		{
			if (!std::exchange(g_device_warned, true))
			{
				core::log::warn("ui: a swapchain of another D3D12 device presents; no overlay on it");
			}
			return;
		}
		else if (desc.BufferDesc.Format != g_format)
		{
			// The pipeline is built for one render target format
			wait_for(g_fence_last);
			ImGui_ImplDX12_Shutdown();
			if (!init_backend(desc.BufferDesc.Format))
			{
				g_active.store(false, std::memory_order_release);
				core::log::error("ui: ImGui could not take the swapchain's new format, overlay disabled");
				return;
			}
			core::log::info("ui: the swapchain's format is now {}", static_cast<int>(desc.BufferDesc.Format));
			g_format = desc.BufferDesc.Format;
		}

		unsigned dpi = g_pending_dpi.exchange(0);
		if (g_rebuild_fonts.exchange(false) && dpi == 0)
		{
			dpi = dpi_for(desc.OutputWindow);
		}
		if (dpi != 0)
		{
			// The backend releases the font texture and every frame's buffers at once
			wait_for(g_fence_last);
			ImGui_ImplDX12_InvalidateDeviceObjects();
			internal::configure_fonts(dpi);
		}

		ImGui_ImplDX12_NewFrame();
		ImGui_ImplWin32_NewFrame();
		input::new_frame();
		ImGui::NewFrame();
		internal::build_ui();
		ImGui::Render();
	}
	// The draw data is the frame's own; the GPU wait in here must not hold up the window procedure
	render_draw_data(swapchain3.Get(), queue);
}

// Read on the presenting thread before the caller sees the result: the engine makes most present errors fatal, and a
// frame generator presents from a thread of its own
void log_failure(IDXGISwapChain* swapchain, bool present1, HRESULT result, UINT sync_interval, UINT flags)
{
	PresentFailure failure;
	failure.present1 = present1;
	failure.result = result;
	failure.sync_interval = sync_interval;
	failure.flags = flags;
	failure.thread = GetCurrentThreadId();
	PWSTR description = nullptr;
	if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &description)) && description != nullptr)
	{
		failure.thread_name = core::text::to_utf8(description);
		LocalFree(description);
	}
	BOOL fullscreen = FALSE;
	if (SUCCEEDED(swapchain->GetFullscreenState(&fullscreen, nullptr)))
	{
		failure.fullscreen = fullscreen != FALSE;
	}
	DXGI_SWAP_CHAIN_DESC desc{};
	if (SUCCEEDED(swapchain->GetDesc(&desc)))
	{
		failure.swapchain_flags = desc.Flags;
	}
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12Device> device;
	if ((result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET)
		&& SUCCEEDED(swapchain->GetDevice(IID_PPV_ARGS(&queue))) && SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device))))
	{
		failure.removed_reason = device->GetDeviceRemovedReason();
	}
	core::log::error("{}", present_failure_text(failure));
}

void check_result(IDXGISwapChain* swapchain, bool present1, HRESULT result, UINT sync_interval, UINT flags) noexcept
{
	if (!present_failed(result, flags))
	{
		return;
	}
	try
	{
		log_failure(swapchain, present1, result, sync_interval, flags);
	}
	catch (...)
	{}
}

HRESULT STDMETHODCALLTYPE present1_detour(
	IDXGISwapChain1* swapchain, UINT sync_interval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters)
{
	using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
	const HRESULT result = g_present1.original<Fn>()(swapchain, sync_interval, flags, parameters);
	check_result(swapchain, true, result, sync_interval, flags);
	return result;
}

HRESULT STDMETHODCALLTYPE present_detour(IDXGISwapChain* swapchain, UINT sync_interval, UINT flags)
{
	using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
	if (g_active.load(std::memory_order_acquire))
	{
		try
		{
			const std::scoped_lock lock(g_render_mutex);
			static core::perf::Section& overlay
				= core::perf::section("overlay", core::perf::Kind::total, core::perf::Thread::render);
			{
				const core::perf::Span span(overlay);
				on_present(swapchain);
			}
			core::perf::end_frame(core::perf::Thread::render);
		}
		catch (...)
		{
			g_active.store(false, std::memory_order_release);
			core::log::error("ui: an exception while rendering, overlay disabled");
		}
	}
	const HRESULT result = g_present.original<Fn>()(swapchain, sync_interval, flags);
	check_result(swapchain, false, result, sync_interval, flags);
	return result;
}

HRESULT STDMETHODCALLTYPE create_swapchain_detour(
	IDXGIFactory* self, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** out)
{
	using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
	const HRESULT hr = g_create_swapchain.original<Fn>()(self, device, desc, out);
	if (SUCCEEDED(hr) && out != nullptr)
	{
		remember(device, *out);
	}
	return hr;
}

HRESULT STDMETHODCALLTYPE create_for_hwnd_detour(IDXGIFactory2* self, IUnknown* device, HWND hwnd,
	const DXGI_SWAP_CHAIN_DESC1* desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output,
	IDXGISwapChain1** out)
{
	using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
		const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
	const HRESULT hr = g_create_for_hwnd.original<Fn>()(self, device, hwnd, desc, fullscreen, output, out);
	if (SUCCEEDED(hr) && out != nullptr)
	{
		remember(device, *out);
	}
	return hr;
}

HRESULT STDMETHODCALLTYPE create_for_core_window_detour(IDXGIFactory2* self, IUnknown* device, IUnknown* window,
	const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* output, IDXGISwapChain1** out)
{
	using Fn = HRESULT(STDMETHODCALLTYPE*)(
		IDXGIFactory2*, IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
	const HRESULT hr = g_create_for_core_window.original<Fn>()(self, device, window, desc, output, out);
	if (SUCCEEDED(hr) && out != nullptr)
	{
		remember(device, *out);
	}
	return hr;
}

HRESULT STDMETHODCALLTYPE create_for_composition_detour(IDXGIFactory2* self, IUnknown* device,
	const DXGI_SWAP_CHAIN_DESC1* desc, IDXGIOutput* output, IDXGISwapChain1** out)
{
	using Fn = HRESULT(STDMETHODCALLTYPE*)(
		IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*, IDXGISwapChain1**);
	const HRESULT hr = g_create_for_composition.original<Fn>()(self, device, desc, output, out);
	if (SUCCEEDED(hr) && out != nullptr)
	{
		remember(device, *out);
	}
	return hr;
}

void STDMETHODCALLTYPE execute_command_lists_detour(
	ID3D12CommandQueue* self, UINT count, ID3D12CommandList* const* lists)
{
	using Fn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
	if (self != nullptr && g_first_queue.load(std::memory_order_acquire) == nullptr
		&& self->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
	{
		g_first_queue.store(self, std::memory_order_release);
		core::log::info("ui: command queue captured");
	}
	g_execute_command_lists.original<Fn>()(self, count, lists);
}

} // namespace

std::expected<void, std::string> install()
{
	ComPtr<IDXGIFactory2> factory;
	if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
	{
		return std::unexpected("CreateDXGIFactory2 failed");
	}
	ComPtr<ID3D12Device> device;
	if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
	{
		return std::unexpected("D3D12CreateDevice failed");
	}
	D3D12_COMMAND_QUEUE_DESC queue_desc{};
	queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	ComPtr<ID3D12CommandQueue> queue;
	if (FAILED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))))
	{
		return std::unexpected("CreateCommandQueue failed");
	}

	// A throwaway window and swapchain, only to read the Present vtable slot. Inline hooks on that shared dxgi
	// function and on the factory's swapchain makers then catch the game's real swapchain and its queue, whoever made
	// it (the game, or a frame generator's proxy that makes the real one through dxgi).
	WNDCLASSEXW window_class{};
	window_class.cbSize = sizeof(window_class);
	window_class.lpfnWndProc = DefWindowProcW;
	window_class.hInstance = GetModuleHandleW(nullptr);
	window_class.lpszClassName = L"E33OverlayProbe";
	RegisterClassExW(&window_class);
	HWND window = CreateWindowExW(0, window_class.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 16, 16, nullptr,
		nullptr, window_class.hInstance, nullptr);
	if (window == nullptr)
	{
		UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
		return std::unexpected("probe window creation failed");
	}

	DXGI_SWAP_CHAIN_DESC1 probe_desc{};
	probe_desc.Width = 16;
	probe_desc.Height = 16;
	probe_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	probe_desc.SampleDesc.Count = 1;
	probe_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	probe_desc.BufferCount = 2;
	probe_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	ComPtr<IDXGISwapChain1> probe;
	const HRESULT made = factory->CreateSwapChainForHwnd(queue.Get(), window, &probe_desc, nullptr, nullptr, &probe);
	if (FAILED(made) || probe == nullptr)
	{
		DestroyWindow(window);
		UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
		return std::unexpected("probe swapchain creation failed");
	}

	void** factory_vtable = *reinterpret_cast<void***>(factory.Get());
	void** swap_vtable = *reinterpret_cast<void***>(probe.Get());
	void** queue_vtable = *reinterpret_cast<void***>(queue.Get());
	struct Target
	{
		const char* name;
		void* function;
		void* detour;
		core::hook::Hook* hook;
	};
	void* present1 = swap_vtable[22];
	const std::array<Target, 6> targets{ {
		{ "dxgi.present", swap_vtable[8], reinterpret_cast<void*>(&present_detour), &g_present },
		{ "dxgi.create_swapchain", factory_vtable[10], reinterpret_cast<void*>(&create_swapchain_detour),
			&g_create_swapchain },
		{ "dxgi.create_swapchain_for_hwnd", factory_vtable[15], reinterpret_cast<void*>(&create_for_hwnd_detour),
			&g_create_for_hwnd },
		{ "dxgi.create_swapchain_for_core_window", factory_vtable[16],
			reinterpret_cast<void*>(&create_for_core_window_detour), &g_create_for_core_window },
		{ "dxgi.create_swapchain_for_composition", factory_vtable[24],
			reinterpret_cast<void*>(&create_for_composition_detour), &g_create_for_composition },
		{ "d3d12.execute_command_lists", queue_vtable[10], reinterpret_cast<void*>(&execute_command_lists_detour),
			&g_execute_command_lists },
	} };

	probe.Reset();
	DestroyWindow(window);
	UnregisterClassW(window_class.lpszClassName, window_class.hInstance);

	for (const Target& target : targets)
	{
		auto hook = core::hook::install(target.name, target.function, target.detour);
		if (!hook)
		{
			return std::unexpected(std::move(hook.error()));
		}
		*target.hook = *hook;
	}
	// Only a log: the overlay goes on without it
	auto hook1 = core::hook::install("dxgi.present1", present1, reinterpret_cast<void*>(&present1_detour));
	if (hook1)
	{
		g_present1 = *hook1;
	}
	else
	{
		core::log::warn("ui: {}; a failed Present1 is not logged", hook1.error());
	}

	core::log::info("ui: present, {}swapchain and queue hooks installed", hook1 ? "present1, " : "");
	g_active.store(true, std::memory_order_release);
	return {};
}

void shutdown()
{
	if (!g_active.exchange(false))
	{
		return;
	}
	input::shutdown();
	// The inline hooks stay installed but their detours now pass through. The D3D and ImGui objects are left for
	// process teardown: freeing them here would race a frame in flight on the render thread.
}

void set_pending_dpi(unsigned dpi)
{
	g_pending_dpi.store(dpi, std::memory_order_release);
}

void rebuild_fonts()
{
	g_rebuild_fonts.store(true, std::memory_order_release);
}

} // namespace e33::ui::renderer
