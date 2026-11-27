#include "NtcDecode.h"

#include <mutex>

#if !NTC_WITH_LIBNTC

namespace
{
std::string GMissing = "LibNTC SDK is not in Plugins/NTC/ThirdParty/LibNTC.";
}

bool ntc_prepare_runtime(std::string& OutError)
{
	OutError = GMissing;
	return false;
}

void ntc_runtime_shutdown()
{
}

bool ntc_decode_file(const uint8_t*, size_t, NtcDecodeResult&, std::string& OutError)
{
	OutError = GMissing;
	return false;
}

#else

#pragma push_macro("NTC_API")
#undef NTC_API
#include <libntc/ntc.h>
#include <libntc/shaders/Bindings.h>
#include <libntc/shaders/DecompressConstants.h>
#pragma pop_macro("NTC_API")

#include "Windows/AllowWindowsPlatformTypes.h"
#include <d3d12.h>
#include <dxgi1_6.h>
#include "Windows/HideWindowsPlatformTypes.h"

#include "Templates/RefCounting.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

static_assert(DECOMPRESS_CS_MAX_OUTPUTS == 12, "Decompress UAV table is sized to the LibNTC shader output array.");

namespace
{

constexpr uint32_t kMaxDescriptors = 4096;
constexpr uint32_t kConstantUploadBytes = 1024 * 1024;

uint32_t AlignUp(const uint32_t Value, const uint32_t Alignment)
{
	return (Value + Alignment - 1u) & ~(Alignment - 1u);
}

uint64_t AlignUp64(const uint64_t Value, const uint64_t Alignment)
{
	return (Value + Alignment - 1u) & ~(Alignment - 1u);
}

const char* HrText(const HRESULT Hr, char* Buffer, const size_t BufferSize)
{
	snprintf(Buffer, BufferSize, "hr=0x%08X", static_cast<unsigned>(Hr));
	return Buffer;
}

struct FGpuImage
{
	TRefCountPtr<ID3D12Resource> Resource;
	D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
	int Width = 0;
	int Height = 0;
	int Mips = 1;
	int Layers = 1;
	DXGI_FORMAT Format = DXGI_FORMAT_UNKNOWN;
};

struct FGpuBuffer
{
	TRefCountPtr<ID3D12Resource> Resource;
	D3D12_RESOURCE_STATES State = D3D12_RESOURCE_STATE_COMMON;
	uint64_t Size = 0;
};

class FNtcDx12
{
public:
	TRefCountPtr<ID3D12Device> Device;
	TRefCountPtr<ID3D12CommandQueue> Queue;
	TRefCountPtr<ID3D12CommandAllocator> Allocator;
	TRefCountPtr<ID3D12GraphicsCommandList> Cmd;
	TRefCountPtr<ID3D12Fence> Fence;
	TRefCountPtr<ID3D12DescriptorHeap> Heap;
	TRefCountPtr<ID3D12RootSignature> DecompressRoot;
	TRefCountPtr<ID3D12RootSignature> BlockRoot;
	TRefCountPtr<ID3D12Resource> ConstantUpload;
	std::unordered_map<const void*, TRefCountPtr<ID3D12PipelineState>> Pipelines;
	HANDLE FenceEvent = nullptr;
	uint64_t FenceValue = 0;
	uint32_t DescriptorIncrement = 0;
	uint32_t DescriptorCursor = 0;
	bool bRecording = false;

	~FNtcDx12()
	{
		Pipelines.clear();
		if (FenceEvent)
		{
			CloseHandle(FenceEvent);
			FenceEvent = nullptr;
		}
	}

	bool Init(std::string& Error);
	bool Begin(std::string& Error);
	bool SubmitAndWait(std::string& Error);
	void Transition(ID3D12Resource* Resource, D3D12_RESOURCE_STATES& State, D3D12_RESOURCE_STATES Next);
	bool CreateTexture(int Width, int Height, int Layers, int Mips, DXGI_FORMAT Format, D3D12_RESOURCE_FLAGS Flags, FGpuImage& Out, std::string& Error);
	bool CreateBuffer(uint64_t Size, D3D12_HEAP_TYPE HeapType, D3D12_RESOURCE_FLAGS Flags, D3D12_RESOURCE_STATES Initial, FGpuBuffer& Out, std::string& Error);
	uint32_t AllocDescriptors(uint32_t Count, std::string& Error);
	D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle(uint32_t Index) const;
	D3D12_GPU_DESCRIPTOR_HANDLE GpuHandle(uint32_t Index) const;
	ID3D12PipelineState* GetPipeline(ID3D12RootSignature* Root, const void* Shader, size_t ShaderSize, std::string& Error);
};

bool FNtcDx12::Init(std::string& Error)
{
	char HrBuffer[64];
	TRefCountPtr<IDXGIAdapter1> Adapter;

	// 优先通过 IDXGIFactory6 申请高性能独显，避免双 GPU（核显+独显）设备误选集显执行 DX12 解码。
	TRefCountPtr<IDXGIFactory6> Factory6;
	if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(Factory6.GetInitReference()))))
	{
		for (UINT Index = 0;; ++Index)
		{
			TRefCountPtr<IDXGIAdapter1> Candidate;
			if (Factory6->EnumAdapterByGpuPreference(Index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(Candidate.GetInitReference())) == DXGI_ERROR_NOT_FOUND)
			{
				break;
			}
			DXGI_ADAPTER_DESC1 Desc{};
			Candidate->GetDesc1(&Desc);
			if (Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			{
				continue;
			}
			if (SUCCEEDED(D3D12CreateDevice(Candidate, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(Device.GetInitReference()))))
			{
				Adapter = Candidate;
				break;
			}
		}
	}

	HRESULT Hr = S_OK;
	if (!Device)
	{
		TRefCountPtr<IDXGIFactory1> Factory;
		Hr = CreateDXGIFactory1(IID_PPV_ARGS(Factory.GetInitReference()));
		if (FAILED(Hr))
		{
			Error = std::string("CreateDXGIFactory1 failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
			return false;
		}
		for (UINT Index = 0;; ++Index)
		{
			TRefCountPtr<IDXGIAdapter1> Candidate;
			if (Factory->EnumAdapters1(Index, Candidate.GetInitReference()) == DXGI_ERROR_NOT_FOUND)
			{
				break;
			}
			DXGI_ADAPTER_DESC1 Desc{};
			Candidate->GetDesc1(&Desc);
			if (Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			{
				continue;
			}
			if (SUCCEEDED(D3D12CreateDevice(Candidate, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(Device.GetInitReference()))))
			{
				Adapter = Candidate;
				break;
			}
		}
	}
	if (!Device)
	{
		Error = "D3D12CreateDevice failed. On-Load needs a Direct3D 12 GPU.";
		return false;
	}

	D3D12_COMMAND_QUEUE_DESC QueueDesc{};
	QueueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
	Hr = Device->CreateCommandQueue(&QueueDesc, IID_PPV_ARGS(Queue.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = std::string("CreateCommandQueue failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	Hr = Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(Allocator.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = std::string("CreateCommandAllocator failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	Hr = Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, Allocator, nullptr, IID_PPV_ARGS(Cmd.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = std::string("CreateCommandList failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	Cmd->Close();
	Hr = Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(Fence.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = std::string("CreateFence failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	FenceEvent = CreateEvent(nullptr, false, false, nullptr);
	if (!FenceEvent)
	{
		Error = "CreateEvent failed.";
		return false;
	}

	D3D12_DESCRIPTOR_HEAP_DESC HeapDesc{};
	HeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	HeapDesc.NumDescriptors = kMaxDescriptors;
	HeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	Hr = Device->CreateDescriptorHeap(&HeapDesc, IID_PPV_ARGS(Heap.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = std::string("CreateDescriptorHeap failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	DescriptorIncrement = Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

	D3D12_DESCRIPTOR_RANGE DecompressRanges[2]{};
	DecompressRanges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
	DecompressRanges[0].NumDescriptors = 1;
	DecompressRanges[0].BaseShaderRegister = NTC_BINDING_DECOMPRESSION_CONSTANT_BUFFER;
	DecompressRanges[0].OffsetInDescriptorsFromTableStart = 0;
	DecompressRanges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	DecompressRanges[1].NumDescriptors = 2;
	DecompressRanges[1].BaseShaderRegister = NTC_BINDING_DECOMPRESSION_LATENT_TEXTURE;
	DecompressRanges[1].OffsetInDescriptorsFromTableStart = 1;

	D3D12_DESCRIPTOR_RANGE DecompressOutputs{};
	DecompressOutputs.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	DecompressOutputs.NumDescriptors = DECOMPRESS_CS_MAX_OUTPUTS;
	DecompressOutputs.BaseShaderRegister = NTC_BINDING_DECOMPRESSION_OUTPUT_TEXTURES;
	DecompressOutputs.RegisterSpace = NTC_BINDING_DECOMPRESSION_OUTPUT_SPACE;
	DecompressOutputs.OffsetInDescriptorsFromTableStart = 0;

	D3D12_STATIC_SAMPLER_DESC Sampler{};
	Sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	Sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	Sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	Sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	Sampler.ShaderRegister = NTC_BINDING_DECOMPRESSION_LATENT_SAMPLER;
	Sampler.RegisterSpace = NTC_BINDING_DECOMPRESSION_INPUT_SPACE;
	Sampler.MaxLOD = D3D12_FLOAT32_MAX;
	Sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_ROOT_PARAMETER DecompressParams[2]{};
	DecompressParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	DecompressParams[0].DescriptorTable.NumDescriptorRanges = 2;
	DecompressParams[0].DescriptorTable.pDescriptorRanges = DecompressRanges;
	DecompressParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	DecompressParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	DecompressParams[1].DescriptorTable.NumDescriptorRanges = 1;
	DecompressParams[1].DescriptorTable.pDescriptorRanges = &DecompressOutputs;
	DecompressParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_ROOT_SIGNATURE_DESC DecompressDesc{};
	DecompressDesc.NumParameters = 2;
	DecompressDesc.pParameters = DecompressParams;
	DecompressDesc.NumStaticSamplers = 1;
	DecompressDesc.pStaticSamplers = &Sampler;

	TRefCountPtr<ID3DBlob> Blob;
	TRefCountPtr<ID3DBlob> BlobError;
	Hr = D3D12SerializeRootSignature(&DecompressDesc, D3D_ROOT_SIGNATURE_VERSION_1, Blob.GetInitReference(), BlobError.GetInitReference());
	if (FAILED(Hr))
	{
		Error = "D3D12SerializeRootSignature (decompress) failed.";
		return false;
	}
	Hr = Device->CreateRootSignature(0, Blob->GetBufferPointer(), Blob->GetBufferSize(), IID_PPV_ARGS(DecompressRoot.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = "CreateRootSignature (decompress) failed.";
		return false;
	}

	D3D12_DESCRIPTOR_RANGE BlockRanges[2]{};
	BlockRanges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
	BlockRanges[0].NumDescriptors = 1;
	BlockRanges[0].BaseShaderRegister = NTC_BINDING_BC_CONSTANT_BUFFER;
	BlockRanges[0].OffsetInDescriptorsFromTableStart = 0;
	BlockRanges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	BlockRanges[1].NumDescriptors = 2;
	BlockRanges[1].BaseShaderRegister = NTC_BINDING_BC_INPUT_TEXTURE;
	BlockRanges[1].OffsetInDescriptorsFromTableStart = 1;

	D3D12_DESCRIPTOR_RANGE BlockOutput{};
	BlockOutput.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	BlockOutput.NumDescriptors = 1;
	BlockOutput.BaseShaderRegister = NTC_BINDING_BC_OUTPUT_TEXTURE;
	BlockOutput.OffsetInDescriptorsFromTableStart = 0;

	D3D12_ROOT_PARAMETER BlockParams[2]{};
	BlockParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	BlockParams[0].DescriptorTable.NumDescriptorRanges = 2;
	BlockParams[0].DescriptorTable.pDescriptorRanges = BlockRanges;
	BlockParams[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	BlockParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	BlockParams[1].DescriptorTable.NumDescriptorRanges = 1;
	BlockParams[1].DescriptorTable.pDescriptorRanges = &BlockOutput;
	BlockParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

	D3D12_ROOT_SIGNATURE_DESC BlockDesc{};
	BlockDesc.NumParameters = 2;
	BlockDesc.pParameters = BlockParams;
	Blob = nullptr;
	BlobError = nullptr;
	Hr = D3D12SerializeRootSignature(&BlockDesc, D3D_ROOT_SIGNATURE_VERSION_1, Blob.GetInitReference(), BlobError.GetInitReference());
	if (FAILED(Hr))
	{
		Error = "D3D12SerializeRootSignature (BCn) failed.";
		return false;
	}
	Hr = Device->CreateRootSignature(0, Blob->GetBufferPointer(), Blob->GetBufferSize(), IID_PPV_ARGS(BlockRoot.GetInitReference()));
	if (FAILED(Hr))
	{
		Error = "CreateRootSignature (BCn) failed.";
		return false;
	}

	FGpuBuffer Upload;
	if (!CreateBuffer(kConstantUploadBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, Upload, Error))
	{
		return false;
	}
	ConstantUpload = Upload.Resource;
	return true;
}

bool FNtcDx12::CreateBuffer(const uint64_t Size, const D3D12_HEAP_TYPE HeapType, const D3D12_RESOURCE_FLAGS Flags, const D3D12_RESOURCE_STATES Initial, FGpuBuffer& Out, std::string& Error)
{
	D3D12_HEAP_PROPERTIES HeapProps{};
	HeapProps.Type = HeapType;
	D3D12_RESOURCE_DESC Desc{};
	Desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	Desc.Width = std::max<uint64_t>(Size, 256);
	Desc.Height = 1;
	Desc.DepthOrArraySize = 1;
	Desc.MipLevels = 1;
	Desc.SampleDesc.Count = 1;
	Desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	Desc.Flags = Flags;
	const HRESULT Hr = Device->CreateCommittedResource(&HeapProps, D3D12_HEAP_FLAG_NONE, &Desc, Initial, nullptr, IID_PPV_ARGS(Out.Resource.GetInitReference()));
	if (FAILED(Hr))
	{
		char HrBuffer[64];
		Error = std::string("CreateCommittedResource (buffer) failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	Out.State = Initial;
	Out.Size = Desc.Width;
	return true;
}

bool FNtcDx12::CreateTexture(const int Width, const int Height, const int Layers, const int Mips, const DXGI_FORMAT Format, const D3D12_RESOURCE_FLAGS Flags, FGpuImage& Out, std::string& Error)
{
	D3D12_HEAP_PROPERTIES HeapProps{};
	HeapProps.Type = D3D12_HEAP_TYPE_DEFAULT;
	D3D12_RESOURCE_DESC Desc{};
	Desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	Desc.Width = static_cast<uint64_t>(std::max(Width, 1));
	Desc.Height = static_cast<UINT>(std::max(Height, 1));
	Desc.DepthOrArraySize = static_cast<UINT16>(std::max(Layers, 1));
	Desc.MipLevels = static_cast<UINT16>(std::max(Mips, 1));
	Desc.Format = Format;
	Desc.SampleDesc.Count = 1;
	Desc.Flags = Flags;
	const HRESULT Hr = Device->CreateCommittedResource(&HeapProps, D3D12_HEAP_FLAG_NONE, &Desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(Out.Resource.GetInitReference()));
	if (FAILED(Hr))
	{
		char HrBuffer[64];
		Error = std::string("CreateCommittedResource (texture) failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	Out.State = D3D12_RESOURCE_STATE_COMMON;
	Out.Width = Width;
	Out.Height = Height;
	Out.Mips = Mips;
	Out.Layers = Layers;
	Out.Format = Format;
	return true;
}

bool FNtcDx12::Begin(std::string& Error)
{
	if (bRecording)
	{
		Cmd->Close();
		bRecording = false;
	}
	HRESULT Hr = Allocator->Reset();
	char HrBuffer[64];
	if (FAILED(Hr))
	{
		Error = std::string("CommandAllocator::Reset failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	Hr = Cmd->Reset(Allocator, nullptr);
	if (FAILED(Hr))
	{
		Error = std::string("CommandList::Reset failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return false;
	}
	ID3D12DescriptorHeap* Heaps[] = {Heap.GetReference()};
	Cmd->SetDescriptorHeaps(1, Heaps);
	bRecording = true;
	return true;
}

bool FNtcDx12::SubmitAndWait(std::string& Error)
{
	if (bRecording)
	{
		const HRESULT CloseHr = Cmd->Close();
		bRecording = false;
		if (FAILED(CloseHr))
		{
			char HrBuffer[64];
			Error = std::string("CommandList::Close failed ") + HrText(CloseHr, HrBuffer, sizeof(HrBuffer));
			return false;
		}
	}
	ID3D12CommandList* Lists[] = {Cmd.GetReference()};
	Queue->ExecuteCommandLists(1, Lists);
	const uint64_t Value = ++FenceValue;
	if (FAILED(Queue->Signal(Fence, Value)))
	{
		Error = "Queue::Signal failed.";
		return false;
	}
	if (Fence->GetCompletedValue() < Value)
	{
		if (FAILED(Fence->SetEventOnCompletion(Value, FenceEvent)))
		{
			Error = "SetEventOnCompletion failed.";
			return false;
		}
		WaitForSingleObject(FenceEvent, INFINITE);
	}
	return true;
}

void FNtcDx12::Transition(ID3D12Resource* Resource, D3D12_RESOURCE_STATES& State, const D3D12_RESOURCE_STATES Next)
{
	if (!Resource || State == Next)
	{
		return;
	}
	D3D12_RESOURCE_BARRIER Barrier{};
	Barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	Barrier.Transition.pResource = Resource;
	Barrier.Transition.StateBefore = State;
	Barrier.Transition.StateAfter = Next;
	Barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	Cmd->ResourceBarrier(1, &Barrier);
	State = Next;
}

uint32_t FNtcDx12::AllocDescriptors(const uint32_t Count, std::string& Error)
{
	if (DescriptorCursor + Count > kMaxDescriptors)
	{
		Error = "Descriptor heap exhausted.";
		return UINT32_MAX;
	}
	const uint32_t Start = DescriptorCursor;
	DescriptorCursor += Count;
	return Start;
}

D3D12_CPU_DESCRIPTOR_HANDLE FNtcDx12::CpuHandle(const uint32_t Index) const
{
	D3D12_CPU_DESCRIPTOR_HANDLE Handle = Heap->GetCPUDescriptorHandleForHeapStart();
	Handle.ptr += static_cast<SIZE_T>(Index) * DescriptorIncrement;
	return Handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE FNtcDx12::GpuHandle(const uint32_t Index) const
{
	D3D12_GPU_DESCRIPTOR_HANDLE Handle = Heap->GetGPUDescriptorHandleForHeapStart();
	Handle.ptr += static_cast<UINT64>(Index) * DescriptorIncrement;
	return Handle;
}

ID3D12PipelineState* FNtcDx12::GetPipeline(ID3D12RootSignature* Root, const void* Shader, const size_t ShaderSize, std::string& Error)
{
	if (!Shader || ShaderSize == 0)
	{
		Error = "Compute pass has no shader bytecode.";
		return nullptr;
	}
	const auto Found = Pipelines.find(Shader);
	if (Found != Pipelines.end())
	{
		return Found->second.GetReference();
	}
	D3D12_COMPUTE_PIPELINE_STATE_DESC Desc{};
	Desc.pRootSignature = Root;
	Desc.CS.pShaderBytecode = Shader;
	Desc.CS.BytecodeLength = ShaderSize;
	TRefCountPtr<ID3D12PipelineState> Pipeline;
	const HRESULT Hr = Device->CreateComputePipelineState(&Desc, IID_PPV_ARGS(Pipeline.GetInitReference()));
	if (FAILED(Hr))
	{
		char HrBuffer[64];
		Error = std::string("CreateComputePipelineState failed ") + HrText(Hr, HrBuffer, sizeof(HrBuffer));
		return nullptr;
	}
	ID3D12PipelineState* Raw = Pipeline.GetReference();
	Pipelines.emplace(Shader, Pipeline);
	return Raw;
}

struct FTexWork
{
	FGpuImage Color;
	FGpuImage Blocks;
	NtcDecodedTexture Decoded;
	int BcFormat = 7;
};

struct FMetadataScope
{
	ntc::IContext* Context = nullptr;
	ntc::IStream* Stream = nullptr;
	ntc::ITextureSetMetadata* Meta = nullptr;

	~FMetadataScope()
	{
		if (Context && Meta)
		{
			Context->DestroyTextureSetMetadata(Meta);
		}
		if (Context && Stream)
		{
			Context->CloseMemory(Stream);
		}
	}
};

int BcFormatValue(const ntc::BlockCompressedFormat Format, const int NumChannels)
{
	switch (Format)
	{
	case ntc::BlockCompressedFormat::BC1: return 1;
	case ntc::BlockCompressedFormat::BC4: return 4;
	case ntc::BlockCompressedFormat::BC5: return 5;
	case ntc::BlockCompressedFormat::BC7: return 7;
	default: return NumChannels <= 1 ? 4 : 7;
	}
}

bool IsSmallBc(const int Format)
{
	return Format == 1 || Format == 4;
}

bool ReadStreamRange(ntc::IStream* Stream, const ntc::BufferFootprint& Footprint, ntc::IContext* Context, std::vector<uint8_t>& Out, std::string& Error)
{
	std::vector<uint8_t> Stored(static_cast<size_t>(Footprint.rangeInStream.size));
	if (!Stream->Seek(Footprint.rangeInStream.offset) || !Stream->Read(Stored.data(), Stored.size()))
	{
		Error = "Failed to read NTC stream range.";
		return false;
	}
	if (Footprint.compressionType == ntc::CompressionType::None)
	{
		Out = std::move(Stored);
		return true;
	}
	Out.resize(static_cast<size_t>(Footprint.uncompressedSize));
	const ntc::Status Status = Context->DecompressBuffer(Footprint.compressionType, Stored.data(), Stored.size(), Out.data(), Out.size(), Footprint.uncompressedCrc32);
	if (Status != ntc::Status::Ok)
	{
		Error = std::string("GDeflate decompress failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		return false;
	}
	return true;
}

FNtcDx12* GDevice = nullptr;
ntc::IContext* GContext = nullptr;
std::mutex GMutex;
bool GAttempted = false;
bool GReady = false;
std::string GRuntimeError;

bool PrepareLocked(std::string& Error)
{
	if (GAttempted)
	{
		Error = GRuntimeError;
		return GReady;
	}
	GAttempted = true;
	if (!ntc_is_library_loaded())
	{
		GRuntimeError = "libntc.dll is not loaded. Phase=LoadLibrary";
		Error = GRuntimeError;
		return false;
	}

	GDevice = new FNtcDx12();
	if (!GDevice->Init(GRuntimeError))
	{
		delete GDevice;
		GDevice = nullptr;
		Error = GRuntimeError;
		return false;
	}

	ntc::ContextParameters Params;
	Params.cudaDevice = ntc::DisableCudaDevice;
	Params.graphicsApi = ntc::GraphicsAPI::D3D12;
	Params.d3d12Device = GDevice->Device.GetReference();
	// 发货路径不用 CoopVec。DX12 的那条要预览版 Agility SDK，普通驱动上会把设备创建打失败。
	Params.enableCooperativeVector = false;

	const ntc::Status Status = ntc::CreateContext(&GContext, Params);
	if (!GContext || (Status != ntc::Status::Ok && Status != ntc::Status::CudaUnavailable))
	{
		GRuntimeError = std::string("CreateContext failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		if (GContext)
		{
			ntc::DestroyContext(GContext);
			GContext = nullptr;
		}
		delete GDevice;
		GDevice = nullptr;
		Error = GRuntimeError;
		return false;
	}
	GReady = true;
	Error.clear();
	return true;
}

} // namespace

bool ntc_prepare_runtime(std::string& OutError)
{
	std::lock_guard<std::mutex> Lock(GMutex);
	return PrepareLocked(OutError);
}

void ntc_runtime_shutdown()
{
	std::lock_guard<std::mutex> Lock(GMutex);
	if (GContext)
	{
		ntc::DestroyContext(GContext);
		GContext = nullptr;
	}
	delete GDevice;
	GDevice = nullptr;
	GAttempted = false;
	GReady = false;
	GRuntimeError.clear();
}

bool ntc_decode_file(const uint8_t* FileBytes, const size_t FileSize, NtcDecodeResult& Out, std::string& Error)
{
	Out = {};
	std::lock_guard<std::mutex> Lock(GMutex);
	if (!PrepareLocked(Error))
	{
		return false;
	}
	if (!FileBytes || FileSize == 0)
	{
		Error = "NTC payload is empty.";
		return false;
	}

	FNtcDx12& Device = *GDevice;
	FMetadataScope Scope;
	Scope.Context = GContext;
	ntc::Status Status = GContext->OpenReadOnlyMemory(FileBytes, FileSize, &Scope.Stream);
	if (Status != ntc::Status::Ok || !Scope.Stream)
	{
		Error = std::string("OpenReadOnlyMemory: ") + ntc::GetLastErrorMessage();
		return false;
	}
	Status = GContext->CreateTextureSetMetadataFromStream(Scope.Stream, &Scope.Meta);
	if (Status != ntc::Status::Ok || !Scope.Meta)
	{
		Error = std::string("CreateTextureSetMetadataFromStream: ") + ntc::GetLastErrorMessage();
		return false;
	}

	const ntc::TextureSetDesc& Desc = Scope.Meta->GetDesc();
	Out.width = Desc.width;
	Out.height = Desc.height;
	Out.mips = Desc.mips;
	Out.channels = Desc.channels;
	Out.bits_per_pixel = ntc::GetLatentShapeBitsPerPixel(Scope.Meta->GetLatentShape());

	ntc::InferenceWeightType WeightType = ntc::InferenceWeightType::GenericInt8;
	if (!Scope.Meta->IsInferenceWeightTypeSupported(WeightType))
	{
		WeightType = Scope.Meta->GetBestSupportedWeightType();
	}
	if (WeightType == ntc::InferenceWeightType::Unknown)
	{
		Error = "No supported inference weight type in this .ntc file.";
		return false;
	}
	Out.weight_type = ntc::InferenceWeightTypeToString(WeightType);

	const void* WeightData = nullptr;
	size_t WeightUpload = 0;
	size_t WeightConverted = 0;
	Status = Scope.Meta->GetInferenceWeights(WeightType, &WeightData, &WeightUpload, &WeightConverted);
	if (Status != ntc::Status::Ok || !WeightData || WeightUpload == 0)
	{
		Error = std::string("GetInferenceWeights: ") + ntc::GetLastErrorMessage();
		return false;
	}

	const int TextureCount = Scope.Meta->GetTextureCount();
	if (TextureCount <= 0 || TextureCount > DECOMPRESS_CS_MAX_OUTPUTS)
	{
		Error = "Texture count is outside 1..12.";
		return false;
	}

	const ntc::LatentTextureDesc LatentDesc = Scope.Meta->GetLatentTextureDesc();
	FGpuImage Latent;
	if (!Device.CreateTexture(LatentDesc.width, LatentDesc.height, LatentDesc.arraySize, LatentDesc.mipLevels, DXGI_FORMAT_B4G4R4A4_UNORM, D3D12_RESOURCE_FLAG_NONE, Latent, Error))
	{
		return false;
	}

	std::vector<FTexWork> Works(static_cast<size_t>(TextureCount));
	for (int Index = 0; Index < TextureCount; ++Index)
	{
		const ntc::ITextureMetadata* Meta = Scope.Meta->GetTexture(Index);
		FTexWork& Work = Works[static_cast<size_t>(Index)];
		Work.Decoded.name = (Meta->GetName() && Meta->GetName()[0]) ? Meta->GetName() : ("texture_" + std::to_string(Index));
		Work.Decoded.first_channel = Meta->GetFirstChannel();
		Work.Decoded.num_channels = Meta->GetNumChannels();
		Work.Decoded.width = Desc.width;
		Work.Decoded.height = Desc.height;
		Work.Decoded.mips = Desc.mips;
		Work.Decoded.srgb = Meta->GetRgbColorSpace() == ntc::ColorSpace::sRGB;
		Work.BcFormat = BcFormatValue(Meta->GetBlockCompressedFormat(), Work.Decoded.num_channels);
		Work.Decoded.bc_format = Work.BcFormat;
		const DXGI_FORMAT BlockFormat = IsSmallBc(Work.BcFormat) ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R32G32B32A32_UINT;
		if (!Device.CreateTexture(Desc.width, Desc.height, 1, Desc.mips, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, Work.Color, Error))
		{
			return false;
		}
		if (!Device.CreateTexture((Desc.width + 3) / 4, (Desc.height + 3) / 4, 1, Desc.mips, BlockFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, Work.Blocks, Error))
		{
			return false;
		}
	}

	FGpuImage Dummy;
	if (!Device.CreateTexture(4, 4, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, Dummy, Error))
	{
		return false;
	}

	size_t StagingNeed = AlignUp64(WeightUpload, 256) + 4096;
	for (int Mip = 0; Mip < LatentDesc.mipLevels; ++Mip)
	{
		for (int Layer = 0; Layer < LatentDesc.arraySize; ++Layer)
		{
			ntc::LatentTextureFootprint Footprint{};
			if (Scope.Meta->GetLatentTextureFootprint(Mip, Layer, Footprint) == ntc::Status::Ok)
			{
				const uint32_t RowPitch = AlignUp(static_cast<uint32_t>(std::max(Footprint.width, 1) * 2), D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
				StagingNeed += static_cast<size_t>(RowPitch) * static_cast<size_t>(std::max(Footprint.height, 1)) + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
			}
		}
	}

	FGpuBuffer Staging;
	FGpuBuffer Weights;
	FGpuBuffer ModeBuffer;
	if (!Device.CreateBuffer(StagingNeed, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, Staging, Error))
	{
		return false;
	}
	if (!Device.CreateBuffer(AlignUp64(WeightUpload, 256), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, Weights, Error))
	{
		return false;
	}
	if (!Device.CreateBuffer(256, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON, ModeBuffer, Error))
	{
		return false;
	}

	void* StagingMapped = nullptr;
	if (FAILED(Staging.Resource->Map(0, nullptr, &StagingMapped)) || !StagingMapped)
	{
		Error = "Failed to map the upload buffer.";
		return false;
	}

	// 屏障顺序跟 Vulkan 参考一致：上传 latent → 上传权重 → 解压 → 块压缩 → readback。
	if (!Device.Begin(Error))
	{
		Staging.Resource->Unmap(0, nullptr);
		return false;
	}
	Device.Transition(Latent.Resource, Latent.State, D3D12_RESOURCE_STATE_COPY_DEST);

	size_t Pack = 0;
	for (int Mip = 0; Mip < LatentDesc.mipLevels; ++Mip)
	{
		for (int Layer = 0; Layer < LatentDesc.arraySize; ++Layer)
		{
			ntc::LatentTextureFootprint Footprint{};
			if (Scope.Meta->GetLatentTextureFootprint(Mip, Layer, Footprint) != ntc::Status::Ok)
			{
				continue;
			}
			std::vector<uint8_t> Pixels;
			if (!ReadStreamRange(Scope.Stream, Footprint.buffer, GContext, Pixels, Error))
			{
				Device.Cmd->Close();
				Device.bRecording = false;
				Staging.Resource->Unmap(0, nullptr);
				return false;
			}
			const uint32_t SrcPitch = Footprint.rowPitch ? static_cast<uint32_t>(Footprint.rowPitch) : static_cast<uint32_t>(Footprint.width * 2);
			const uint32_t DstPitch = AlignUp(static_cast<uint32_t>(Footprint.width * 2), D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
			Pack = static_cast<size_t>(AlignUp64(Pack, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT));
			const size_t SliceBytes = static_cast<size_t>(DstPitch) * static_cast<size_t>(Footprint.height);
			if (Pack + SliceBytes > Staging.Size)
			{
				Error = "Latent slice exceeds the upload buffer.";
				Device.Cmd->Close();
				Device.bRecording = false;
				Staging.Resource->Unmap(0, nullptr);
				return false;
			}
			uint8_t* Dest = static_cast<uint8_t*>(StagingMapped) + Pack;
			for (int Row = 0; Row < Footprint.height; ++Row)
			{
				if (static_cast<size_t>(Row) * SrcPitch + static_cast<size_t>(Footprint.width) * 2 > Pixels.size())
				{
					Error = "Latent row is truncated.";
					Device.Cmd->Close();
					Device.bRecording = false;
					Staging.Resource->Unmap(0, nullptr);
					return false;
				}
				memcpy(Dest + static_cast<size_t>(Row) * DstPitch, Pixels.data() + static_cast<size_t>(Row) * SrcPitch, static_cast<size_t>(Footprint.width) * 2);
			}
			D3D12_TEXTURE_COPY_LOCATION Src{};
			Src.pResource = Staging.Resource;
			Src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
			Src.PlacedFootprint.Offset = Pack;
			Src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B4G4R4A4_UNORM;
			Src.PlacedFootprint.Footprint.Width = static_cast<UINT>(Footprint.width);
			Src.PlacedFootprint.Footprint.Height = static_cast<UINT>(Footprint.height);
			Src.PlacedFootprint.Footprint.Depth = 1;
			Src.PlacedFootprint.Footprint.RowPitch = DstPitch;
			D3D12_TEXTURE_COPY_LOCATION Dst{};
			Dst.pResource = Latent.Resource;
			Dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
			Dst.SubresourceIndex = static_cast<UINT>(Mip + Layer * LatentDesc.mipLevels);
			Device.Cmd->CopyTextureRegion(&Dst, 0, 0, 0, &Src, nullptr);
			Pack += SliceBytes;
		}
	}

	Pack = static_cast<size_t>(AlignUp64(Pack, 256));
	if (Pack + WeightUpload > Staging.Size)
	{
		Error = "Weight upload exceeds the upload buffer.";
		Device.Cmd->Close();
		Device.bRecording = false;
		Staging.Resource->Unmap(0, nullptr);
		return false;
	}
	memcpy(static_cast<uint8_t*>(StagingMapped) + Pack, WeightData, WeightUpload);
	Device.Transition(Weights.Resource, Weights.State, D3D12_RESOURCE_STATE_COPY_DEST);
	Device.Cmd->CopyBufferRegion(Weights.Resource, 0, Staging.Resource, Pack, WeightUpload);
	Device.Transition(Weights.Resource, Weights.State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	Device.Transition(Latent.Resource, Latent.State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	Device.Transition(Dummy.Resource, Dummy.State, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	for (FTexWork& Work : Works)
	{
		Device.Transition(Work.Color.Resource, Work.Color.State, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		Device.Transition(Work.Blocks.Resource, Work.Blocks.State, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
	}
	Staging.Resource->Unmap(0, nullptr);
	if (!Device.SubmitAndWait(Error))
	{
		return false;
	}

	void* ConstantMapped = nullptr;
	if (FAILED(Device.ConstantUpload->Map(0, nullptr, &ConstantMapped)) || !ConstantMapped)
	{
		Error = "Failed to map the constant upload buffer.";
		return false;
	}
	size_t ConstantCursor = 0;
	Device.DescriptorCursor = 0;

	auto WriteConstants = [&](const ntc::ComputePassDesc& Pass, uint64_t& OutGpuAddress, uint32_t& OutBytes) -> bool
	{
		const uint32_t Bytes = std::max(256u, AlignUp(static_cast<uint32_t>(Pass.constantBufferSize), 256u));
		if (ConstantCursor + Bytes > kConstantUploadBytes)
		{
			Error = "Constant upload buffer exhausted.";
			return false;
		}
		memset(static_cast<uint8_t*>(ConstantMapped) + ConstantCursor, 0, Bytes);
		if (Pass.constantBufferSize > 0)
		{
			memcpy(static_cast<uint8_t*>(ConstantMapped) + ConstantCursor, Pass.constantBufferData, Pass.constantBufferSize);
		}
		OutGpuAddress = Device.ConstantUpload->GetGPUVirtualAddress() + ConstantCursor;
		OutBytes = Bytes;
		ConstantCursor += Bytes;
		return true;
	};

	if (!Device.Begin(Error))
	{
		Device.ConstantUpload->Unmap(0, nullptr);
		return false;
	}
	Device.Cmd->SetComputeRootSignature(Device.DecompressRoot);

	D3D12_SHADER_RESOURCE_VIEW_DESC LatentSrv{};
	LatentSrv.Format = DXGI_FORMAT_B4G4R4A4_UNORM;
	LatentSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
	LatentSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	LatentSrv.Texture2DArray.MipLevels = static_cast<UINT>(LatentDesc.mipLevels);
	LatentSrv.Texture2DArray.ArraySize = static_cast<UINT>(LatentDesc.arraySize);

	D3D12_SHADER_RESOURCE_VIEW_DESC WeightSrv{};
	WeightSrv.Format = DXGI_FORMAT_R32_TYPELESS;
	WeightSrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	WeightSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	WeightSrv.Buffer.NumElements = static_cast<UINT>(Weights.Size / 4);
	WeightSrv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;

	for (int Mip = 0; Mip < Desc.mips; ++Mip)
	{
		std::vector<ntc::OutputTextureDesc> Outputs(Works.size());
		for (size_t Index = 0; Index < Works.size(); ++Index)
		{
			Outputs[Index].descriptorIndex = static_cast<int>(Index);
			Outputs[Index].firstChannel = Works[Index].Decoded.first_channel;
			Outputs[Index].numChannels = Works[Index].Decoded.num_channels;
			Outputs[Index].rgbColorSpace = Works[Index].Decoded.srgb ? ntc::ColorSpace::sRGB : ntc::ColorSpace::Linear;
			Outputs[Index].alphaColorSpace = ntc::ColorSpace::Linear;
			Outputs[Index].ditherScale = 1.f / 255.f;
			Outputs[Index].quantizationScale = 1.f / 255.f;
		}
		ntc::MakeDecompressionComputePassParameters PassParams{};
		PassParams.textureSetMetadata = Scope.Meta;
		PassParams.weightType = WeightType;
		PassParams.mipLevel = Mip;
		PassParams.pOutputTextures = Outputs.data();
		PassParams.numOutputTextures = static_cast<int>(Outputs.size());
		ntc::ComputePassDesc Pass{};
		Status = GContext->MakeDecompressionComputePass(PassParams, &Pass);
		if ((Status != ntc::Status::Ok && Status != ntc::Status::ShaderUnavailable) || !Pass.computeShader)
		{
			Error = std::string("MakeDecompressionComputePass: ") + ntc::GetLastErrorMessage();
			Device.Cmd->Close();
			Device.bRecording = false;
			Device.ConstantUpload->Unmap(0, nullptr);
			return false;
		}
		ID3D12PipelineState* Pipeline = Device.GetPipeline(Device.DecompressRoot, Pass.computeShader, Pass.computeShaderSize, Error);
		if (!Pipeline)
		{
			Device.Cmd->Close();
			Device.bRecording = false;
			Device.ConstantUpload->Unmap(0, nullptr);
			return false;
		}
		uint64_t ConstantAddress = 0;
		uint32_t ConstantBytes = 0;
		if (!WriteConstants(Pass, ConstantAddress, ConstantBytes))
		{
			Device.Cmd->Close();
			Device.bRecording = false;
			Device.ConstantUpload->Unmap(0, nullptr);
			return false;
		}
		const uint32_t Table = Device.AllocDescriptors(1 + 2, Error);
		const uint32_t OutputTable = Device.AllocDescriptors(DECOMPRESS_CS_MAX_OUTPUTS, Error);
		if (Table == UINT32_MAX || OutputTable == UINT32_MAX)
		{
			Device.Cmd->Close();
			Device.bRecording = false;
			Device.ConstantUpload->Unmap(0, nullptr);
			return false;
		}
		D3D12_CONSTANT_BUFFER_VIEW_DESC Cbv{};
		Cbv.BufferLocation = ConstantAddress;
		Cbv.SizeInBytes = ConstantBytes;
		Device.Device->CreateConstantBufferView(&Cbv, Device.CpuHandle(Table));
		Device.Device->CreateShaderResourceView(Latent.Resource, &LatentSrv, Device.CpuHandle(Table + 1));
		Device.Device->CreateShaderResourceView(Weights.Resource, &WeightSrv, Device.CpuHandle(Table + 2));
		for (uint32_t Slot = 0; Slot < DECOMPRESS_CS_MAX_OUTPUTS; ++Slot)
		{
			D3D12_UNORDERED_ACCESS_VIEW_DESC Uav{};
			Uav.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			Uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
			ID3D12Resource* Resource = Dummy.Resource;
			if (Slot < Works.size())
			{
				Uav.Texture2D.MipSlice = static_cast<UINT>(Mip);
				Resource = Works[Slot].Color.Resource;
			}
			Device.Device->CreateUnorderedAccessView(Resource, nullptr, &Uav, Device.CpuHandle(OutputTable + Slot));
		}
		Device.Cmd->SetPipelineState(Pipeline);
		Device.Cmd->SetComputeRootDescriptorTable(0, Device.GpuHandle(Table));
		Device.Cmd->SetComputeRootDescriptorTable(1, Device.GpuHandle(OutputTable));
		Device.Cmd->Dispatch(static_cast<UINT>(std::max(Pass.dispatchWidth, 1)), static_cast<UINT>(std::max(Pass.dispatchHeight, 1)), 1);
	}

	for (FTexWork& Work : Works)
	{
		Device.Transition(Work.Color.Resource, Work.Color.State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	}

	Device.Transition(ModeBuffer.Resource, ModeBuffer.State, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	Device.Cmd->SetComputeRootSignature(Device.BlockRoot);
	D3D12_SHADER_RESOURCE_VIEW_DESC ModeSrv = WeightSrv;
	ModeSrv.Buffer.NumElements = static_cast<UINT>(ModeBuffer.Size / 4);

	for (FTexWork& Work : Works)
	{
		for (int Mip = 0; Mip < Desc.mips; ++Mip)
		{
			const int MipWidth = std::max(Desc.width >> Mip, 1);
			const int MipHeight = std::max(Desc.height >> Mip, 1);
			ntc::MakeBlockCompressionComputePassParameters BlockParams{};
			BlockParams.srcRect.width = MipWidth;
			BlockParams.srcRect.height = MipHeight;
			switch (Work.BcFormat)
			{
			case 1: BlockParams.dstFormat = ntc::BlockCompressedFormat::BC1; break;
			case 4: BlockParams.dstFormat = ntc::BlockCompressedFormat::BC4; break;
			case 5: BlockParams.dstFormat = ntc::BlockCompressedFormat::BC5; break;
			default: BlockParams.dstFormat = ntc::BlockCompressedFormat::BC7; break;
			}
			BlockParams.alphaThreshold = 1.f / 255.f;
			ntc::ComputePassDesc Pass{};
			Status = GContext->MakeBlockCompressionComputePass(BlockParams, &Pass);
			if ((Status != ntc::Status::Ok && Status != ntc::Status::ShaderUnavailable) || !Pass.computeShader)
			{
				Error = std::string("MakeBlockCompressionComputePass: ") + ntc::GetLastErrorMessage();
				Device.Cmd->Close();
				Device.bRecording = false;
				Device.ConstantUpload->Unmap(0, nullptr);
				return false;
			}
			ID3D12PipelineState* Pipeline = Device.GetPipeline(Device.BlockRoot, Pass.computeShader, Pass.computeShaderSize, Error);
			if (!Pipeline)
			{
				Device.Cmd->Close();
				Device.bRecording = false;
				Device.ConstantUpload->Unmap(0, nullptr);
				return false;
			}
			uint64_t ConstantAddress = 0;
			uint32_t ConstantBytes = 0;
			if (!WriteConstants(Pass, ConstantAddress, ConstantBytes))
			{
				Device.Cmd->Close();
				Device.bRecording = false;
				Device.ConstantUpload->Unmap(0, nullptr);
				return false;
			}
			const uint32_t Table = Device.AllocDescriptors(3, Error);
			const uint32_t OutputTable = Device.AllocDescriptors(1, Error);
			if (Table == UINT32_MAX || OutputTable == UINT32_MAX)
			{
				Device.Cmd->Close();
				Device.bRecording = false;
				Device.ConstantUpload->Unmap(0, nullptr);
				return false;
			}
			D3D12_CONSTANT_BUFFER_VIEW_DESC Cbv{};
			Cbv.BufferLocation = ConstantAddress;
			Cbv.SizeInBytes = ConstantBytes;
			Device.Device->CreateConstantBufferView(&Cbv, Device.CpuHandle(Table));

			D3D12_SHADER_RESOURCE_VIEW_DESC InputSrv{};
			InputSrv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			InputSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			InputSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			InputSrv.Texture2D.MipLevels = 1;
			InputSrv.Texture2D.MostDetailedMip = static_cast<UINT>(Mip);
			Device.Device->CreateShaderResourceView(Work.Color.Resource, &InputSrv, Device.CpuHandle(Table + 1));
			Device.Device->CreateShaderResourceView(ModeBuffer.Resource, &ModeSrv, Device.CpuHandle(Table + 2));

			D3D12_UNORDERED_ACCESS_VIEW_DESC Uav{};
			Uav.Format = Work.Blocks.Format;
			Uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
			Uav.Texture2D.MipSlice = static_cast<UINT>(Mip);
			Device.Device->CreateUnorderedAccessView(Work.Blocks.Resource, nullptr, &Uav, Device.CpuHandle(OutputTable));

			Device.Cmd->SetPipelineState(Pipeline);
			Device.Cmd->SetComputeRootDescriptorTable(0, Device.GpuHandle(Table));
			Device.Cmd->SetComputeRootDescriptorTable(1, Device.GpuHandle(OutputTable));
			Device.Cmd->Dispatch(static_cast<UINT>(std::max(Pass.dispatchWidth, 1)), static_cast<UINT>(std::max(Pass.dispatchHeight, 1)), 1);
		}
	}

	for (FTexWork& Work : Works)
	{
		Device.Transition(Work.Blocks.Resource, Work.Blocks.State, D3D12_RESOURCE_STATE_COPY_SOURCE);
	}
	Device.ConstantUpload->Unmap(0, nullptr);
	if (!Device.SubmitAndWait(Error))
	{
		return false;
	}

	struct FReadSlice
	{
		size_t WorkIndex = 0;
		int Mip = 0;
		uint64_t Offset = 0;
		UINT RowPitch = 0;
		int BlocksW = 0;
		int BlocksH = 0;
		int BlockBytes = 0;
	};
	std::vector<FReadSlice> Slices;
	uint64_t ReadbackBytes = 0;
	for (size_t WorkIndex = 0; WorkIndex < Works.size(); ++WorkIndex)
	{
		const D3D12_RESOURCE_DESC BlockDesc = Works[WorkIndex].Blocks.Resource->GetDesc();
		for (int Mip = 0; Mip < Desc.mips; ++Mip)
		{
			const int MipWidth = std::max(Desc.width >> Mip, 1);
			const int MipHeight = std::max(Desc.height >> Mip, 1);
			D3D12_PLACED_SUBRESOURCE_FOOTPRINT Footprint{};
			UINT NumRows = 0;
			UINT64 RowSize = 0;
			UINT64 Total = 0;
			const UINT Subresource = static_cast<UINT>(Mip);
			Device.Device->GetCopyableFootprints(&BlockDesc, Subresource, 1, 0, &Footprint, &NumRows, &RowSize, &Total);
			FReadSlice Slice;
			Slice.WorkIndex = WorkIndex;
			Slice.Mip = Mip;
			Slice.Offset = AlignUp64(ReadbackBytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
			Slice.RowPitch = Footprint.Footprint.RowPitch;
			Slice.BlocksW = (MipWidth + 3) / 4;
			Slice.BlocksH = (MipHeight + 3) / 4;
			Slice.BlockBytes = IsSmallBc(Works[WorkIndex].BcFormat) ? 8 : 16;
			ReadbackBytes = Slice.Offset + Total;
			Slices.push_back(Slice);
		}
	}

	FGpuBuffer Readback;
	if (!Device.CreateBuffer(std::max<uint64_t>(ReadbackBytes, 256), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, Readback, Error))
	{
		return false;
	}
	if (!Device.Begin(Error))
	{
		return false;
	}
	for (const FReadSlice& Slice : Slices)
	{
		const D3D12_RESOURCE_DESC BlockDesc = Works[Slice.WorkIndex].Blocks.Resource->GetDesc();
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT Footprint{};
		UINT NumRows = 0;
		UINT64 RowSize = 0;
		UINT64 Total = 0;
		Device.Device->GetCopyableFootprints(&BlockDesc, static_cast<UINT>(Slice.Mip), 1, Slice.Offset, &Footprint, &NumRows, &RowSize, &Total);
		D3D12_TEXTURE_COPY_LOCATION Src{};
		Src.pResource = Works[Slice.WorkIndex].Blocks.Resource;
		Src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		Src.SubresourceIndex = static_cast<UINT>(Slice.Mip);
		D3D12_TEXTURE_COPY_LOCATION Dst{};
		Dst.pResource = Readback.Resource;
		Dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		Dst.PlacedFootprint = Footprint;
		Device.Cmd->CopyTextureRegion(&Dst, 0, 0, 0, &Src, nullptr);
	}
	if (!Device.SubmitAndWait(Error))
	{
		return false;
	}

	void* ReadMapped = nullptr;
	if (FAILED(Readback.Resource->Map(0, nullptr, &ReadMapped)) || !ReadMapped)
	{
		Error = "Failed to map the readback buffer.";
		return false;
	}
	for (FTexWork& Work : Works)
	{
		Work.Decoded.mip_bytes.assign(static_cast<size_t>(Desc.mips), 0);
	}
	for (const FReadSlice& Slice : Slices)
	{
		FTexWork& Work = Works[Slice.WorkIndex];
		const int TightRow = Slice.BlocksW * Slice.BlockBytes;
		const int MipBytes = TightRow * Slice.BlocksH;
		const size_t OldSize = Work.Decoded.bc_bytes.size();
		Work.Decoded.bc_bytes.resize(OldSize + static_cast<size_t>(MipBytes));
		const uint8_t* Src = static_cast<uint8_t*>(ReadMapped) + Slice.Offset;
		uint8_t* Dst = Work.Decoded.bc_bytes.data() + OldSize;
		for (int Row = 0; Row < Slice.BlocksH; ++Row)
		{
			memcpy(Dst + static_cast<size_t>(Row) * TightRow, Src + static_cast<size_t>(Row) * Slice.RowPitch, static_cast<size_t>(TightRow));
		}
		Work.Decoded.mip_bytes[static_cast<size_t>(Slice.Mip)] = MipBytes;
	}
	Readback.Resource->Unmap(0, nullptr);

	Out.textures.clear();
	Out.textures.reserve(Works.size());
	for (FTexWork& Work : Works)
	{
		Out.textures.push_back(std::move(Work.Decoded));
	}
	Error.clear();
	return true;
}

#endif
