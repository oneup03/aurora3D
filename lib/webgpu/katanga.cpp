#include "katanga.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <d3d11.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <dawn/native/D3D12Backend.h>

#include "../logging.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>

namespace aurora::webgpu::katanga {
namespace {
Module Log("aurora::katanga");

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

// The viewers' rendezvous names. All three are created by the producer.
constexpr wchar_t kMappedFileName[] = L"Local\\KatangaMappedFile";
constexpr wchar_t kSetupMutexName[] = L"KatangaSetupMutex";
constexpr wchar_t kFrameReadyName[] = L"Local\\KatangaFrameReady";

// The one format every known viewer accepts.
constexpr DXGI_FORMAT kSharedFormat = DXGI_FORMAT_B8G8R8A8_UNORM;

constexpr auto kRetryDelay = std::chrono::seconds(5);

// Dawn's device and queue, and the D3D11 device layered on them.
ComPtr<ID3D12Device> g_d3d12;
ComPtr<ID3D12CommandQueue> g_queue12;
ComPtr<ID3D11Device> g_d3d11;
ComPtr<ID3D11DeviceContext> g_context;
ComPtr<ID3D11On12Device> g_on12;

// Named objects.
HANDLE g_mappedFile = nullptr;
void* g_mappedView = nullptr;
HANDLE g_setupMutex = nullptr;
HANDLE g_frameReady = nullptr;

// The staging image: a D3D12 texture Dawn renders the pair into, seen from D3D11
// through the wrap.
ComPtr<ID3D12Resource> g_staging;
wgpu::SharedTextureMemory g_stagingMemory;
wgpu::Texture g_stagingTexture;
bool g_stagingInDawnAccess = false;
ComPtr<ID3D11Texture2D> g_staging11;
ComPtr<ID3D11ShaderResourceView> g_stagingSrv;

// What the viewer opens.
ComPtr<ID3D11Texture2D> g_shared;
ComPtr<ID3D11RenderTargetView> g_sharedRtv;

// The pass from one to the other.
ComPtr<ID3D11VertexShader> g_vs;
ComPtr<ID3D11PixelShader> g_ps;
ComPtr<ID3D11SamplerState> g_sampler;
ComPtr<ID3D11RasterizerState> g_rasterizer;

uint32_t g_eyeWidth = 0;
uint32_t g_eyeHeight = 0;
wgpu::TextureFormat g_format = wgpu::TextureFormat::Undefined;
Clock::time_point g_retryAt{};
// Latched: the bridge itself can't be built on this device.
bool g_unsupported = false;

DXGI_FORMAT to_dxgi_format(wgpu::TextureFormat format) noexcept {
  switch (format) {
  case wgpu::TextureFormat::RGBA8Unorm:
    return DXGI_FORMAT_R8G8B8A8_UNORM;
  case wgpu::TextureFormat::BGRA8Unorm:
    return DXGI_FORMAT_B8G8R8A8_UNORM;
  default:
    return DXGI_FORMAT_UNKNOWN;
  }
}

// A fullscreen triangle from the vertex id, uv.y = 0 at the top so the image
// stays upright. Alpha is forced to 1: what the game left in the EFB's alpha is
// not coverage, and the viewers expect an opaque picture.
constexpr char kShader[] = R"(
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut vs_main(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.uv = uv;
    return o;
}

Texture2D    src  : register(t0);
SamplerState samp : register(s0);

float4 ps_main(VSOut i) : SV_Target {
    return float4(src.Sample(samp, i.uv).rgb, 1.0);
}
)";

bool setup_ipc() {
  if (g_mappedView != nullptr && g_setupMutex != nullptr) {
    return true;
  }
  // 8 bytes, not 4: VRScreenCap maps a usize, and a view larger than the mapping
  // fails. Katanga.exe reads the low 4 and is content either way.
  const HANDLE mapping =
      CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(uint64_t), kMappedFileName);
  if (mapping == nullptr) {
    Log.warn("Katanga: CreateFileMappingW failed ({:#x})", static_cast<uint32_t>(GetLastError()));
    return false;
  }
  void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(uint64_t));
  if (view == nullptr) {
    Log.warn("Katanga: MapViewOfFile failed ({:#x})", static_cast<uint32_t>(GetLastError()));
    CloseHandle(mapping);
    return false;
  }
  // "Not ready" for a viewer that is already polling.
  *static_cast<volatile uint64_t*>(view) = 0;

  // Not owned at creation, so whichever side starts first makes the object and
  // the other attaches to it.
  const HANDLE mutex = CreateMutexW(nullptr, FALSE, kSetupMutexName);
  if (mutex == nullptr) {
    Log.warn("Katanga: CreateMutexW failed ({:#x})", static_cast<uint32_t>(GetLastError()));
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return false;
  }

  // Optional. Auto-reset, so one waiter wakes once per frame.
  const HANDLE frameReady = CreateEventW(nullptr, FALSE, FALSE, kFrameReadyName);
  if (frameReady == nullptr) {
    Log.warn("Katanga: CreateEventW(KatangaFrameReady) failed ({:#x}); viewers will poll",
             static_cast<uint32_t>(GetLastError()));
  }

  g_mappedFile = mapping;
  g_mappedView = view;
  g_setupMutex = mutex;
  g_frameReady = frameReady;
  return true;
}

void close_ipc() noexcept {
  if (g_frameReady != nullptr) {
    CloseHandle(g_frameReady);
    g_frameReady = nullptr;
  }
  if (g_setupMutex != nullptr) {
    CloseHandle(g_setupMutex);
    g_setupMutex = nullptr;
  }
  if (g_mappedView != nullptr) {
    UnmapViewOfFile(g_mappedView);
    g_mappedView = nullptr;
  }
  if (g_mappedFile != nullptr) {
    CloseHandle(g_mappedFile);
    g_mappedFile = nullptr;
  }
}

// Dawn's device and queue, and D3D11On12 on top. False latches g_unsupported.
bool init_bridge() {
  if (g_on12) {
    return true;
  }
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12CommandQueue> queue;
  try {
    device = dawn::native::d3d12::GetD3D12Device(g_device.Get());
    queue = dawn::native::d3d12::GetD3D12CommandQueue(g_device.Get());
  } catch (const std::exception& e) {
    Log.warn("Katanga output unavailable: Dawn D3D12 interop threw: {}", e.what());
    return false;
  }
  if (!device || !queue) {
    Log.warn("Katanga output unavailable: Dawn returned no D3D12 device or queue");
    return false;
  }
  if (!g_device.HasFeature(wgpu::FeatureName::SharedTextureMemoryD3D12Resource)) {
    Log.warn("Katanga output unavailable: the device lacks SharedTextureMemoryD3D12Resource");
    return false;
  }

  // The shared texture is BGRA, which a D3D11 device only handles when asked to.
  IUnknown* queues[] = {queue.Get()};
  ComPtr<ID3D11Device> d3d11;
  ComPtr<ID3D11DeviceContext> context;
  HRESULT hr = D3D11On12CreateDevice(device.Get(), D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, queues, 1, 0,
                                     &d3d11, &context, nullptr);
  if (FAILED(hr) || !d3d11 || !context) {
    Log.warn("Katanga output unavailable: D3D11On12CreateDevice failed ({:#010x})", static_cast<uint32_t>(hr));
    return false;
  }
  ComPtr<ID3D11On12Device> on12;
  hr = d3d11.As(&on12);
  if (FAILED(hr) || !on12) {
    Log.warn("Katanga output unavailable: no ID3D11On12Device ({:#010x})", static_cast<uint32_t>(hr));
    return false;
  }

  ComPtr<ID3DBlob> vsBlob;
  ComPtr<ID3DBlob> psBlob;
  ComPtr<ID3DBlob> errors;
  const auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
    errors.Reset();
    const HRESULT chr =
        D3DCompile(kShader, std::strlen(kShader), "katanga", nullptr, nullptr, entry, target, 0, 0, &out, &errors);
    if (FAILED(chr)) {
      Log.warn("Katanga output unavailable: shader {} failed to compile: {}", entry,
               errors ? static_cast<const char*>(errors->GetBufferPointer()) : "unknown error");
      return false;
    }
    return true;
  };
  if (!compile("vs_main", "vs_5_0", vsBlob) || !compile("ps_main", "ps_5_0", psBlob)) {
    return false;
  }
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps;
  if (FAILED(d3d11->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs)) ||
      FAILED(d3d11->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps))) {
    Log.warn("Katanga output unavailable: creating the shaders failed");
    return false;
  }
  D3D11_SAMPLER_DESC samplerDesc{};
  samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
  ComPtr<ID3D11SamplerState> sampler;
  // No culling: the triangle's winding is whatever the y flip above made it.
  D3D11_RASTERIZER_DESC rasterDesc{};
  rasterDesc.FillMode = D3D11_FILL_SOLID;
  rasterDesc.CullMode = D3D11_CULL_NONE;
  rasterDesc.DepthClipEnable = TRUE;
  ComPtr<ID3D11RasterizerState> rasterizer;
  if (FAILED(d3d11->CreateSamplerState(&samplerDesc, &sampler)) ||
      FAILED(d3d11->CreateRasterizerState(&rasterDesc, &rasterizer))) {
    Log.warn("Katanga output unavailable: creating the sampler or rasterizer state failed");
    return false;
  }

  g_d3d12 = std::move(device);
  g_queue12 = std::move(queue);
  g_d3d11 = std::move(d3d11);
  g_context = std::move(context);
  g_on12 = std::move(on12);
  g_vs = std::move(vs);
  g_ps = std::move(ps);
  g_sampler = std::move(sampler);
  g_rasterizer = std::move(rasterizer);
  return true;
}

// Withdraws the shared texture: the mapping reads 0 before the texture goes, so a
// viewer that reconnects never opens a handle that is on its way out.
void release_shared() noexcept {
  if (g_mappedView != nullptr) {
    *static_cast<volatile uint64_t*>(g_mappedView) = 0;
  }
  g_sharedRtv.Reset();
  g_shared.Reset();
}

void release_staging() noexcept {
  g_stagingSrv.Reset();
  g_staging11.Reset();
  g_stagingTexture = {};
  g_stagingMemory = {};
  g_staging.Reset();
  g_stagingInDawnAccess = false;
}

// Everything sized by the eye. Under the setup mutex when a viewer may be
// reading, best effort when it does not answer.
void release_images() noexcept {
  if (g_shared && g_setupMutex != nullptr && WaitForSingleObject(g_setupMutex, 250) == WAIT_OBJECT_0) {
    release_shared();
    ReleaseMutex(g_setupMutex);
  } else {
    release_shared();
  }
  release_staging();
  if (g_context) {
    // The wrap and its views are released on the next flush.
    g_context->Flush();
  }
  g_eyeWidth = g_eyeHeight = 0;
  g_format = wgpu::TextureFormat::Undefined;
}

bool create_staging(uint32_t width, uint32_t height, DXGI_FORMAT dxgiFormat, wgpu::TextureFormat format) {
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = dxgiFormat;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  // As leiasr.cpp's images: SIMULTANEOUS_ACCESS is what Dawn's D3D12-resource
  // import requires, and it lets the texture rest in COMMON between Dawn's access
  // and the D3D11 wrap's.
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
  HRESULT hr = g_d3d12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                nullptr, IID_PPV_ARGS(&g_staging));
  if (FAILED(hr) || !g_staging) {
    Log.warn("Katanga: creating the {}x{} staging image failed ({:#010x})", width, height, static_cast<uint32_t>(hr));
    return false;
  }

  dawn::native::d3d12::SharedTextureMemoryD3D12ResourceDescriptor d3dDesc;
  d3dDesc.resource = g_staging;
  wgpu::SharedTextureMemoryDescriptor memoryDesc{};
  memoryDesc.nextInChain = &d3dDesc;
  memoryDesc.label = "Katanga staging image";
  g_stagingMemory = g_device.ImportSharedTextureMemory(&memoryDesc);
  if (!g_stagingMemory) {
    Log.warn("Katanga: Dawn could not import the staging image");
    return false;
  }
  const wgpu::TextureDescriptor textureDesc{
      .label = "Katanga staging image",
      .usage = wgpu::TextureUsage::RenderAttachment,
      .dimension = wgpu::TextureDimension::e2D,
      .size = {width, height, 1},
      .format = format,
      .mipLevelCount = 1,
      .sampleCount = 1,
  };
  g_stagingTexture = g_stagingMemory.CreateTexture(&textureDesc);
  if (!g_stagingTexture) {
    Log.warn("Katanga: Dawn could not create a texture on the staging image");
    return false;
  }

  // D3D11's view of it. COMMON on both sides of an acquire, which is where Dawn
  // leaves it after EndAccess and expects it at BeginAccess.
  D3D11_RESOURCE_FLAGS flags{};
  flags.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  hr = g_on12->CreateWrappedResource(g_staging.Get(), &flags, D3D12_RESOURCE_STATE_COMMON,
                                     D3D12_RESOURCE_STATE_COMMON, IID_PPV_ARGS(&g_staging11));
  if (FAILED(hr) || !g_staging11) {
    Log.warn("Katanga: wrapping the staging image for D3D11 failed ({:#010x})", static_cast<uint32_t>(hr));
    return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
  srvDesc.Format = dxgiFormat;
  srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srvDesc.Texture2D.MipLevels = 1;
  hr = g_d3d11->CreateShaderResourceView(g_staging11.Get(), &srvDesc, &g_stagingSrv);
  if (FAILED(hr) || !g_stagingSrv) {
    Log.warn("Katanga: creating the staging image's view failed ({:#010x})", static_cast<uint32_t>(hr));
    return false;
  }
  return true;
}

// The texture the viewer opens, and its handle into the mapping, under the setup
// mutex so a viewer cannot open it half made.
bool publish_shared(uint32_t width, uint32_t height) {
  const DWORD wait = WaitForSingleObject(g_setupMutex, 1000);
  if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
    Log.warn("Katanga: the setup mutex did not come free ({:#x})", static_cast<uint32_t>(wait));
    return false;
  }
  release_shared();

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = kSharedFormat;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED; // the legacy handle the viewers open

  HANDLE handle = nullptr;
  ComPtr<IDXGIResource> dxgi;
  HRESULT hr = g_d3d11->CreateTexture2D(&desc, nullptr, &g_shared);
  if (SUCCEEDED(hr) && g_shared) {
    hr = g_d3d11->CreateRenderTargetView(g_shared.Get(), nullptr, &g_sharedRtv);
  }
  if (SUCCEEDED(hr) && g_sharedRtv) {
    hr = g_shared.As(&dxgi);
  }
  if (SUCCEEDED(hr) && dxgi) {
    hr = dxgi->GetSharedHandle(&handle);
  }
  if (FAILED(hr) || handle == nullptr) {
    Log.warn("Katanga: creating the {}x{} shared texture failed ({:#010x})", width, height,
             static_cast<uint32_t>(hr));
    release_shared();
    ReleaseMutex(g_setupMutex);
    return false;
  }

  // The low 32 bits are the handle; the high 32 stay 0.
  *static_cast<volatile uint64_t*>(g_mappedView) = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  ReleaseMutex(g_setupMutex);
  Log.info("Katanga output ready: {}x{} per eye, shared texture {}x{} BGRA8, handle {:#x}", width / 2, height, width,
           height, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(handle)));
  return true;
}

} // namespace

bool is_available() { return g_backendType == wgpu::BackendType::D3D12; }

bool ensure_ready(uint32_t eyeWidth, uint32_t eyeHeight, wgpu::TextureFormat format) {
  if (g_shared && eyeWidth == g_eyeWidth && eyeHeight == g_eyeHeight && format == g_format) {
    return true;
  }
  if (g_shared || g_staging) {
    release_images();
  }
  if (g_unsupported || !is_available() || !g_device || eyeWidth == 0 || eyeHeight == 0 || Clock::now() < g_retryAt) {
    return false;
  }
  const DXGI_FORMAT dxgiFormat = to_dxgi_format(format);
  if (dxgiFormat == DXGI_FORMAT_UNKNOWN) {
    Log.warn("Katanga output unavailable: unsupported surface format {}", static_cast<uint32_t>(format));
    g_unsupported = true;
    return false;
  }
  if (!init_bridge()) {
    g_unsupported = true;
    return false;
  }
  if (!setup_ipc() || !create_staging(eyeWidth * 2, eyeHeight, dxgiFormat, format) ||
      !publish_shared(eyeWidth * 2, eyeHeight)) {
    release_images();
    g_retryAt = Clock::now() + kRetryDelay;
    return false;
  }
  g_eyeWidth = eyeWidth;
  g_eyeHeight = eyeHeight;
  g_format = format;
  return true;
}

wgpu::TextureView begin_frame() {
  if (!g_stagingTexture || !g_shared) {
    return {};
  }
  if (g_stagingInDawnAccess) {
    // The previous begin_frame() was not followed by end_frame(); let go before
    // beginning again.
    wgpu::SharedTextureMemoryEndAccessState state{};
    g_stagingMemory.EndAccess(g_stagingTexture, &state);
    g_stagingInDawnAccess = false;
  }
  wgpu::SharedTextureMemoryBeginAccessDescriptor desc{};
  desc.initialized = true;
  desc.concurrentRead = false;
  desc.fenceCount = 0;
  if (g_stagingMemory.BeginAccess(g_stagingTexture, &desc) != wgpu::Status::Success) {
    return {};
  }
  g_stagingInDawnAccess = true;
  return g_stagingTexture.CreateView();
}

void end_frame() {
  if (!g_stagingInDawnAccess) {
    return;
  }
  wgpu::SharedTextureMemoryEndAccessState state{};
  g_stagingMemory.EndAccess(g_stagingTexture, &state);
  g_stagingInDawnAccess = false;
  if (!g_shared || !g_sharedRtv || !g_staging11 || !g_stagingSrv) {
    return;
  }

  // Dawn's commands for this frame are already on the queue; what D3D11On12
  // submits at the flush below runs after them.
  ID3D11Resource* wrapped[] = {g_staging11.Get()};
  g_on12->AcquireWrappedResources(wrapped, 1);

  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(g_eyeWidth * 2);
  viewport.Height = static_cast<float>(g_eyeHeight);
  viewport.MaxDepth = 1.f;
  g_context->OMSetRenderTargets(1, g_sharedRtv.GetAddressOf(), nullptr);
  g_context->RSSetViewports(1, &viewport);
  g_context->RSSetState(g_rasterizer.Get());
  g_context->IASetInputLayout(nullptr);
  g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  g_context->VSSetShader(g_vs.Get(), nullptr, 0);
  g_context->PSSetShader(g_ps.Get(), nullptr, 0);
  g_context->PSSetSamplers(0, 1, g_sampler.GetAddressOf());
  g_context->PSSetShaderResources(0, 1, g_stagingSrv.GetAddressOf());
  g_context->Draw(3, 0);

  // Unbound before the release: a wrapped resource may not stay bound across it.
  ID3D11ShaderResourceView* noSrv = nullptr;
  g_context->PSSetShaderResources(0, 1, &noSrv);
  ID3D11RenderTargetView* noRtv = nullptr;
  g_context->OMSetRenderTargets(1, &noRtv, nullptr);

  g_on12->ReleaseWrappedResources(wrapped, 1);
  // Nothing presents this texture, so without the flush the viewer would see it
  // change only when the driver happened to submit.
  g_context->Flush();

  if (g_frameReady != nullptr) {
    SetEvent(g_frameReady);
  }
}

void shutdown() {
  if (!g_on12 && g_mappedFile == nullptr) {
    return;
  }
  const bool wasPublishing = g_shared != nullptr;
  release_images();
  g_vs.Reset();
  g_ps.Reset();
  g_sampler.Reset();
  g_rasterizer.Reset();
  if (g_context) {
    g_context->ClearState();
    g_context->Flush();
  }
  g_on12.Reset();
  g_context.Reset();
  g_d3d11.Reset();
  g_queue12.Reset();
  g_d3d12.Reset();
  close_ipc();
  g_retryAt = {};
  g_unsupported = false;
  if (wasPublishing) {
    Log.info("Katanga output stopped");
  }
}

} // namespace aurora::webgpu::katanga
